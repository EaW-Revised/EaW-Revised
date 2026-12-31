#include "../support/result.hpp"
#include "../support/reverse_partition_executor.hpp"
#include "galactic_support.hpp"
#include "../../src/campaign/galactic_ai_runtime.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/galactic/production.hpp"
#include "eawr/sim/galactic/replay.hpp"
#include "eawr/sim/galactic/observer.hpp"
#include "galactic_ai_actions.hpp"
#include "galactic_ai_economic_replay.hpp"
#include "galactic_ai_execution.hpp"
#include "galactic_ai_freestore.hpp"
#include "galactic_ai_intent_commit.hpp"
#include "galactic_ai_intent_refusal.hpp"
#include "galactic_ai_outbox.hpp"
#include "galactic_ai_world.hpp"
#include "tactical_ai_internal.hpp"
#include "galactic_ai_outbox_state.hpp"

#include <atomic>
#include <functional>
#include <semaphore>
#include <thread>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <tuple>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

// Fixtures below are the native control/force fixtures of control_tests.cpp, kept in step by hand.
namespace {
namespace gc = eawr::sim::galactic;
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

// ---------------------------------------------------------------------------------------------
// GFS-A22 / S9b-2: the ordered AI-intent commit. These cases drive commit_ordered_intents with
// accepted and refused intents of every kind and check that the outcomes, the world and the
// journal are identical at 1/2/4/8 workers, when the intents arrive in reverse registration and
// submission order, and under a partition order that runs the highest partition first.
// ---------------------------------------------------------------------------------------------
namespace ga = eawr::script::foc::galactic_ai;
using Shadow = gc::GalacticSession::NativeActionShadow;
using Placement = gc::GalacticSession::NativeForcePlacement;
using OptionalPlacement = eawr::core::Result<std::optional<Placement>>;
using eawr::testing::take;

// Movement fixture and path inputs of ai_movement_tests.cpp, kept in step by hand.
gc::GalacticSetup movement_fixture() {
    gc::GalacticSetup s;
    s.players = {{1, 1, 0}, {2, 2, 0}, {3, 3, 0}};
    s.seats = {{gc::SeatId{1}, 1, gc::SeatKind::ai, 0, true, 0}, {gc::SeatId{2}, 2, gc::SeatKind::ai, 1, true, 0}};
    s.planets = {{1, {}, 1}, {2, {f(12), {}, {}}, 1}, {3, {f(24), {}, {}}, 1}};
    s.rules.maximum_fleet_movement_distance = f(12); s.rules.fiscal_cycle_frames = 100;
    s.fleets = {{10, 1, 1, {{20, 1}, {21, 2}, {22, 2}}}, {11, 1, 1, {{23, 1}}}};
    s.fleet_control.emplace(); s.fleet_control->types = {{1, false, true, false}, {2, true, true, false}};
    s.movement.emplace(); auto& m = *s.movement;
    m.mode_modifier = f(1); m.types = {{1, f(1), f(100), 0, true, false, false, false}, {2, f(1), f(50), 0, true, false, false, false, true}};
    m.players = {{1, f(1), f(1), false}, {2, f(1), f(1), false}, {3, f(1), f(1), false}};
    m.planets = {{1, f(1), false}, {2, f(1), false}, {3, f(1), false}};
    m.contents = {{21, {}}, {22, {}}};
    for (const auto& p : s.players) for (const auto& q : s.planets) m.access.push_back({p.player_id, q.id, true, false});
    s.control.emplace(); auto& c = *s.control; c.change_seconds = f(7); c.max_ground_forces = 2;
    c.players = {{1, false, true, 1}, {2, false, true, 2}, {3, true, false, 3}};
    for (const auto& a : c.players) for (const auto& b : c.players) c.relations.push_back({a.player, b.player, a.player == b.player});
    c.types = {{1, 1, false, false}, {2, 0, false, true}};
    for (const auto& p : s.planets) {
        gc::ControlPlanet row; row.planet = p.id; row.type = 100 + p.id; row.surface_accessible = true; row.ground_base = {1, 1};
        c.planets.push_back(row);
    }
    return s;
}
ga::NativeActions::MovementInput movement_input(gc::PlayerId player, const gc::GalacticSnapshot& snapshot) {
    ga::NativeActions::MovementInput input; input.ai_player = true;
    const auto* control = snapshot.control();
    if (!control || !snapshot.movement()) throw std::runtime_error("movement control inputs missing");
    const auto allied = [&](gc::PlayerId other) {
        return std::any_of(control->relations.begin(), control->relations.end(), [&](const auto& r) { return r.player == player && r.other == other && r.allied; });
    };
    const auto neutral = [&](gc::PlayerId other) {
        return std::any_of(control->players.begin(), control->players.end(), [&](const auto& r) { return r.player == other && r.neutral; });
    };
    for (const auto& p : snapshot.planets()) {
        gc::PathPlanet row; row.id = p.id;
        row.relation = allied(p.owner) ? gc::PathRelation::allied : neutral(p.owner) ? gc::PathRelation::neutral : gc::PathRelation::hostile;
        row.ai_classification_succeeded = false; // WGM-19's explicit unavailable-classifier input
        for (const auto& q : control->planets) if (q.planet == p.id && q.starbase.level)
            row.starbase_relation = allied(q.starbase.owner) ? gc::PathRelation::allied : gc::PathRelation::hostile;
        for (const auto& fleet : snapshot.fleets()) if (fleet.orbit == p.id) {
            row.fleet_presence_visible = true; row.nonallied_fleet = row.nonallied_fleet || !allied(fleet.owner);
        }
        // Harness observations are complete; absent defense is an explicit
        // observation, not the conservative unavailable-AI-perception default.
        row.ai_enemy_space_force = row.nonallied_fleet;
        for (const auto& q : snapshot.movement()->planets) if (q.planet == p.id) row.corrupted = q.corrupted;
        input.access.push_back(row); input.orbital_occupants[p.id] = 0;
    }
    for (const auto& state : control->state) input.orbital_occupants[state.planet] = state.orbital_player;
    for (const auto& p : snapshot.movement()->players) if (p.player == player) input.benefits_from_corruption = p.benefits_from_corruption;
    input.multiplayer = std::count_if(snapshot.seats().begin(), snapshot.seats().end(), [](const auto& seat) { return seat.kind == gc::SeatKind::human && seat.active; }) > 1;
    return input;
}
// Control fixture with a pay-as-you-go player 1 that can queue one ship at planet 2.
gc::GalacticSetup commit_fixture() {
    auto config = native_force_fixture();
    config.production->players[0].human = false; config.production->players[0].pay_as_you_go = true;
    config.seats[0].kind = gc::SeatKind::ai; config.seats[0].human_side_id = 0;
    config.production->maximum_human_queue = 1;
    gc::ProductionOffer offer; offer.type = 1; offer.domain = gc::ProductionDomain::space;
    offer.population = f(1);
    offer.price = f(4); offer.seconds = f(10); offer.affiliated = true; offer.direct_build_allowed = true;
    config.production->planets[1].offers = {offer};
    return config;
}
const gc::GalacticSession::NativeProductionRequest production_request{1, 2, 1, f(4)};
const gc::GalacticSession::NativeProductionRequest force_request{1, 2, 1, {}};
// A reserved AI identity can arrive after a larger one. The blocker query runs
// during creation, before the finished movement table reaches a snapshot.
void native_force_payload_order() {
    auto config = commit_fixture();
    config.production->fleet_blockers.emplace();
    auto world = take(gc::GalacticSession::create(config));
    const auto transports = [](auto first) {
        Placement result;
        result.next_id = first + 3;
        result.fleets.push_back({first, 1, 2, {{first + 1, 2}, {first + 2, 2}}});
        result.contents = {{first + 2, {}}, {first + 1, {}}};
        for (auto id = first; id < result.next_id; ++id) {
            gc::CensusObject actor;
            actor.id = id;
            actor.original_type = actor.current_type = id == first ? 1 : 2;
            actor.owner = 1;
            actor.planet = 2;
            actor.container = id == first ? 2 : first;
            actor.combat_role = id == first ? gc::ActorCombatRole::fleet : gc::ActorCombatRole::transport;
            result.originals.push_back(actor);
        }
        return result;
    };
    const auto reserved = world.next_entity_id();
    take(world.reserve_native_identity_frontier(reserved, reserved + 3));
    const auto fleet = world.next_entity_id();
    (void)take(world.create_native_force(force_request, [&](const auto&, auto first) {
        return eawr::core::Result<Placement>::success(transports(first));
    }));
    const auto snapshot = world.snapshot();
    expect(!take(snapshot->fleet_combat_skip(fleet)), "empty transports participate in combat after creation");
    const auto& rows = snapshot->movement()->contents;
    expect(rows.size() == config.movement->contents.size() + 2 && rows[rows.size() - 2].container == fleet + 1
        && rows.back().container == fleet + 2, "both out-of-order payloads are retained in identity order");

    // A later AI admission fills the earlier reservation after the larger IDs are live.
    const auto invasion = world.next_native_invasion_id();
    auto force = std::make_shared<Shadow::Force>(Shadow::Force{force_request, transports(reserved)});
    const Shadow::IntentRecord intent{Shadow::ForceRequest{force, {reserved}}, reserved, reserved + 3, invasion, invasion};
    const eawr::sim::InlineExecutor executor;
    const auto receipt = take(world.readmit_native_force(intent, [&](const auto&, auto first) {
        return OptionalPlacement::success(transports(first));
    }, executor));
    const auto after = world.snapshot();
    const auto& merged = after->movement()->contents;
    expect(receipt.admitted && world.next_entity_id() == fleet + 3 && merged.size() == rows.size() + 2
        && merged[merged.size() - 4].container == reserved + 1 && merged[merged.size() - 3].container == reserved + 2
        && merged[merged.size() - 2].container == fleet + 1 && merged.back().container == fleet + 2,
        "readmission merges lower payload identities without disturbing the live fleet or allocator");
    expect(!take(after->fleet_combat_skip(reserved)) && !take(after->fleet_combat_skip(fleet)),
        "both fleets retain their cargo rows after the reserved identities arrive");
    const auto& blockers = *after->production()->fleet_blockers;
    expect(blockers.size() == 2 && blockers[0].fleet == reserved && blockers[1].fleet == fleet,
        "the earlier reservation's fleet blocker goes before the later fleet's, as a restore requires");
}
gc::GalacticSession::NativeProductionPayment no_payment() { return {}; }

Placement placement_at(eawr::sim::EntityId first, const std::vector<Fixed>& special) {
    Placement result; result.next_id = first + 1; result.special_control = special;
    result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
    gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
    actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
    result.originals.push_back(actor); return result;
}

// What each captured intent is expected to do on the commit world.
struct Expected { ga::IntentKind kind; ga::IntentFate fate; };

using Streams = std::map<gc::PlayerId, std::vector<Shadow::IntentRecord>>;

Shadow::IntentRecord forged(const Shadow::IntentRecord& previous, Shadow::Intent request) {
    // A retained non-allocating record continues the player's identity chain.
    return Shadow::IntentRecord{std::move(request), previous.next_id, previous.next_id, previous.next_invasion, previous.next_invasion};
}

// Both players decide over the same frozen root, each in its own identity block.
Streams capture(gc::GalacticSession& world, const eawr::sim::PartitionExecutor& executor) {
    Streams out;
    auto root = take(world.begin_native_actions(1, 64));
    const auto base = world.next_entity_id() + 4 * gc::galactic_max_objects;
    const auto sink = [&](gc::PlayerId player) {
        return [&out, player](auto, auto intent) { out[player].push_back(std::move(intent)); };
    };
    auto one = take(root.fork_player(1, base, 64, {}, sink(1)));
    auto two = take(root.fork_player(2, base + gc::galactic_max_objects, 64, {}, sink(2)));
    // player 1
    static_cast<void>(take(one.add_credits(1, f(50), f(1))));
    expect(take(one.launch_transport(1, 51, 0, false)).admitted, "player 1 projects a surface launch");
    expect(take(one.admit_fleet(1, gc::RemoveFleetMembers{10, {31}}, false)).admitted, "player 1 projects a member removal");
    expect(take(one.admit_fleet(1, gc::RemoveFleetMembers{10, {21}}, false)).admitted, "player 1 projects a second removal");
    static_cast<void>(take(one.create_force(force_request, [&](const auto& view, auto first) {
        return eawr::core::Result<Placement>::success(placement_at(first, view.presence.special_control));
    }, executor)));
    static_cast<void>(take(one.admit_production(production_request, executor, [](const auto&) {
        return eawr::core::Result<gc::GalacticSession::NativeProductionPayment>::success(no_payment());
    })));
    // A derived journal row of the launch (dropped when the launch is refused) and one of the build.
    out[1].insert(out[1].begin() + 2, forged(out[1][1],
        Shadow::JournalRequest{gc::NativeEffectKind::launch, {1, 2, 3}, gc::NativeEffectPhase::barrier}));
    out[1].push_back(forged(out[1].back(), Shadow::JournalRequest{gc::NativeEffectKind::production, {4, 5, 6}, gc::NativeEffectPhase::barrier}));
    // A finish of a build that never reached the queue, and a derived row behind it.
    out[1].push_back(forged(out[1].back(), Shadow::FinishRequest{987654, false, f(1)}));
    out[1].push_back(forged(out[1].back(), Shadow::JournalRequest{gc::NativeEffectKind::production_finish, {7}, gc::NativeEffectPhase::barrier}));
    // player 2
    static_cast<void>(take(two.add_credits(2, f(7), f(1))));
    take(two.recheck_orbit(2, 11));
    expect(take(two.admit_fleet(2, gc::RemoveFleetMembers{11, {22}}, false)).admitted, "player 2 projects a member removal");
    expect(take(two.admit_fleet(2, gc::CreateFleet{3, {22}, 0}, false)).admitted, "player 2 projects a fleet creation");
    out[2].push_back(forged(out[2].back(), Shadow::OrbitRecheckRequest{2, 987654}));
    return out;
}

// Earlier canonical work on the commit world: it consumes what some captured intents wanted.
void earlier_work(gc::GalacticSession& world) {
    expect(take(world.launch_native_transport(1, 51, 10)).admitted, "earlier work consumes the surface actor");
    expect(take(world.admit_native_fleet(1, gc::RemoveFleetMembers{10, {31}}, false)).admitted, "earlier work removes a member");
    static_cast<void>(take(world.add_credits(1, f(5000), f(1))));
}

const std::map<gc::PlayerId, std::vector<Expected>>& expectations() {
    using K = ga::IntentKind; using F = ga::IntentFate;
    static const std::map<gc::PlayerId, std::vector<Expected>> table{
        {1, {{K::cash, F::adjusted}, {K::control, F::refused}, {K::journal, F::dropped}, {K::fleet, F::refused},
             {K::fleet, F::admitted}, {K::force, F::admitted}, {K::production, F::admitted}, {K::journal, F::journaled},
             {K::finish, F::refused}, {K::journal, F::dropped}}},
        {2, {{K::cash, F::admitted}, {K::orbit_recheck, F::admitted}, {K::fleet, F::admitted}, {K::fleet, F::admitted},
             {K::orbit_recheck, F::refused}}}};
    return table;
}

struct Run {
    ga::IntentCommitReport report;
    std::vector<std::uint8_t> state;
    gc::GalacticReplay record;
    std::vector<std::string> log;
};

enum class Arrival { ascending, descending, partitions };

Run commit_run(const eawr::sim::PartitionExecutor& executor, const std::array<gc::PlayerId, 2>& registration, Arrival arrival,
    bool preflight_ok = true) {
    auto capture_world = take(gc::GalacticSession::create(commit_fixture()));
    const auto streams = capture(capture_world, executor);
    auto world = take(gc::GalacticSession::create(commit_fixture()));
    earlier_work(world);
    world.set_native_production_handler([](const auto&) {
        return eawr::core::Result<gc::GalacticSession::NativeProductionPayment>::success(no_payment());
    });
    Run run;
    ga::IntentLedger ledger(registration);
    // Closures are created at the player's turn, one per retained intent.
    for (const auto player : registration) ledger.bind_hooks(player, [&run, player, preflight_ok](const auto& record, std::size_t index) {
        ga::IntentHooks hooks;
        const auto label = [player, index](const char* what, const ga::IntentOutcome& outcome) {
            return std::string(what) + ":" + std::to_string(player) + "/" + std::to_string(index) + "/"
                + ga::intent_kind_name(outcome.kind);
        };
        hooks.on_refused = [&run, label](const ga::IntentOutcome& outcome) {
            run.log.push_back(label("refused", outcome)); return eawr::core::Result<bool>::success(false);
        };
        hooks.on_admitted = [&run, label](const ga::IntentOutcome& outcome) {
            run.log.push_back(label("admitted", outcome)); return eawr::core::Result<void>::success();
        };
        if (ga::intent_kind(record) == ga::IntentKind::force)
            hooks.force_builder = [](const auto& view, auto first) {
                return OptionalPlacement::success(placement_at(first, view.presence.special_control));
            };
        if (ga::intent_kind(record) == ga::IntentKind::production)
            hooks.production_preflight = [preflight_ok](const auto&) { return eawr::core::Result<bool>::success(preflight_ok); };
        return hooks;
    });
    const auto submit = [&](gc::PlayerId player) {
        for (const auto& record : streams.at(player)) ledger.submit(player, record);
    };
    if (arrival == Arrival::ascending) { submit(1); submit(2); }
    else if (arrival == Arrival::descending) { submit(2); submit(1); }
    else {
        const std::array<gc::PlayerId, 2> players{registration[1], registration[0]};
        take(executor.execute_phase("test-intent-submit", eawr::sim::tick_partition_count, [&](std::size_t partition) {
            const auto range = eawr::sim::partition_range(partition, players.size());
            for (auto index = range.begin; index < range.end; ++index) submit(players[index]);
        }));
    }
    run.report = take(ga::commit_ordered_intents(world, ledger, executor));
    run.state = world.canonical_state_bytes();
    run.record = world.record();
    return run;
}

void ordered_commit_matrix() {
    const eawr::sim::InlineExecutor serial;
    const auto reference = commit_run(serial, {1, 2}, Arrival::ascending);
    // Every kind, accepted and refused, in the player's own order.
    for (const auto& [player, expected] : expectations()) {
        std::vector<ga::IntentOutcome> own;
        for (const auto& outcome : reference.report.outcomes) if (outcome.player == player) own.push_back(outcome);
        expect(own.size() == expected.size(), "every captured intent of the player has exactly one outcome");
        for (std::size_t i = 0; i < std::min(own.size(), expected.size()); ++i) {
            expect(own[i].index == i && own[i].kind == expected[i].kind && own[i].fate == expected[i].fate,
                "outcome " + std::to_string(player) + "/" + std::to_string(i) + " is " + ga::intent_kind_name(expected[i].kind)
                + " with the expected fate (got " + ga::intent_kind_name(own[i].kind) + ", fate " + std::to_string(static_cast<int>(own[i].fate)) + ")");
        }
    }
    bool ascending = true;
    for (std::size_t i = 1; i < reference.report.outcomes.size(); ++i)
        ascending = ascending && reference.report.outcomes[i - 1].player <= reference.report.outcomes[i].player;
    expect(ascending, "outcomes are in ascending player order");
    expect(reference.report.refused == 4 && reference.report.adjusted == 1 && reference.report.journaled == 1,
        "the report counts refused, adjusted and journaled intents");
    // Each hook ran once, for its own outcome, in commit order.
    std::size_t hook_calls{};
    for (const auto& outcome : reference.report.outcomes) if (outcome.kind != ga::IntentKind::journal) ++hook_calls;
    expect(reference.log.size() == hook_calls, "every non-journal intent runs exactly one hook");
    expect(!reference.log.empty() && reference.log.front().rfind("admitted:1/0/cash", 0) == 0,
        "player 1's first closure runs before any of player 2's");

    // A refused production keeps the speculative build out of the queue and out of the journal.
    const auto refused_build = commit_run(serial, {1, 2}, Arrival::ascending, false);
    std::size_t production_refused{};
    for (const auto& outcome : refused_build.report.outcomes)
        if (outcome.kind == ga::IntentKind::production && outcome.fate == ga::IntentFate::refused) ++production_refused;
    expect(production_refused == 1, "a failing preflight refuses the production intent");
    const auto journaled_row = [](const Run& run) {
        return std::count_if(run.report.outcomes.begin(), run.report.outcomes.end(),
            [](const auto& outcome) { return outcome.fate == ga::IntentFate::journaled; });
    };
    expect(journaled_row(refused_build) == 0 && journaled_row(reference) == 1,
        "the derived row of a refused build is dropped, the one of an admitted build is appended");

    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (const auto& registration : {std::array<gc::PlayerId, 2>{1, 2}, std::array<gc::PlayerId, 2>{2, 1}})
            for (const auto arrival : {Arrival::ascending, Arrival::descending, Arrival::partitions}) {
                const auto run = commit_run(executor, registration, arrival);
                expect(run.report == reference.report && run.state == reference.state && run.record == reference.record
                    && run.log == reference.log,
                    "outcomes, world, journal and hook order equal the reference at " + std::to_string(workers)
                    + " workers for any registration and arrival order");
            }
    }
    const eawr::test_support::ReverseOrderExecutor reverse(8);
    const auto flipped = commit_run(reverse, {2, 1}, Arrival::partitions);
    expect(flipped.report == reference.report && flipped.state == reference.state && flipped.record == reference.record,
        "a partition order that runs the highest partition first gives the same commit");

    // Intents from a player the barrier does not know fail the commit instead of vanishing.
    auto world = take(gc::GalacticSession::create(commit_fixture()));
    const std::array<gc::PlayerId, 1> only{1};
    ga::IntentLedger ledger(only);
    ledger.submit(9, Shadow::IntentRecord{Shadow::CashRequest{9, f(1), f(1), f(1)}, 1, 1, 1, 1});
    expect(!ga::commit_ordered_intents(world, ledger, serial), "an unknown player's intent fails the commit");
    // A force intent cannot be readmitted without its placement owner.
    std::vector<ga::PlayerIntent> missing;
    auto capture_world = take(gc::GalacticSession::create(commit_fixture()));
    auto streams = capture(capture_world, serial);
    for (const auto& record : streams.at(1)) if (ga::intent_kind(record) == ga::IntentKind::force) missing.push_back({1, record, {}});
    auto fresh = take(gc::GalacticSession::create(commit_fixture()));
    expect(!ga::commit_ordered_intents(fresh, std::move(missing), serial), "a force intent without a placement builder is refused loudly");
}

// The independent-players barrier feeds the ledger through its IntentSink from the worker threads.
std::vector<std::uint8_t> barrier_run(const eawr::sim::PartitionExecutor& executor, const std::array<gc::PlayerId, 2>& registration,
    gc::GalacticReplay& record, ga::IntentCommitReport& report) {
    const auto require = [](const auto& result) { if (!result) throw std::runtime_error(result.error().message); };
    const std::array<gc::PlayerId, 2> players{1, 2};
    auto world = take(gc::GalacticSession::create(native_control_fixture()));
    auto barrier = take(world.begin_native_barrier(players, 64));
    const auto prelude = take(world.add_credits(1, f(5), f(1)));
    require(world.append_native_effect(gc::NativeEffectKind::cash, ga::economic_replay::cash(1, f(5), f(1), prelude)));
    ga::IntentLedger ledger(registration);
    require(barrier->begin_independent_players(executor, ledger.sink()));
    require(executor.execute_phase("test-native-player-decisions", eawr::sim::tick_partition_count, [&](std::size_t partition) {
        const auto range = eawr::sim::partition_range(partition, players.size());
        for (auto index = range.begin; index < range.end; ++index) {
            auto scope = take(barrier->player_scope(players[index]));
            static_cast<void>(take(world.add_credits(players[index], f(static_cast<int>((index + 1) * 10)), f(1))));
            const auto fleet = index ? 11U : 10U, actor = index ? 22U : 20U, planet = index ? 3U : 2U;
            if (!take(world.admit_native_fleet(players[index], gc::RemoveFleetMembers{fleet, {actor}}, false)).admitted)
                throw std::runtime_error("independent member removal refused");
            if (!take(world.admit_native_fleet(players[index], gc::CreateFleet{planet, {actor}, 0}, false)).admitted)
                throw std::runtime_error("independent fleet creation refused");
        }
    }));
    require(barrier->finish_independent_players([&]() -> eawr::core::Result<void> {
        auto committed = ga::commit_ordered_intents(world, ledger, executor);
        if (!committed) return eawr::core::Result<void>::failure(committed.error());
        report = std::move(committed).value();
        return eawr::core::Result<void>::success();
    }));
    require(barrier->commit());
    record = world.record();
    return world.canonical_state_bytes();
}

void barrier_commit() {
    const eawr::sim::InlineExecutor serial;
    gc::GalacticReplay reference_record; ga::IntentCommitReport reference_report;
    const auto reference = barrier_run(serial, {1, 2}, reference_record, reference_report);
    expect(reference_report.refused == 0 && reference_report.admitted == 6 && reference_report.dropped == 4,
        "the barrier fixture admits every cash and fleet intent and drops the world's derived fleet rows");
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (const auto& registration : {std::array<gc::PlayerId, 2>{1, 2}, std::array<gc::PlayerId, 2>{2, 1}}) {
            gc::GalacticReplay record; ga::IntentCommitReport report;
            const auto state = barrier_run(executor, registration, record, report);
            expect(state == reference && record == reference_record && report == reference_report,
                "the independent barrier commits the same world at " + std::to_string(workers) + " workers in any registration order");
        }
    }
}

// #6388: a refusal that arrives after the purchase completed (a late production or finish intent) must not turn the row into
// "failed" with its object still set; the restore of a save made after that refuses such a row.
void refusal_after_completion() {
    const eawr::sim::InlineExecutor executor;
    auto world = take(gc::GalacticSession::create(commit_fixture()));
    auto funding = std::make_shared<eawr::script::foc::ai::GalacticFunding>();
    const std::array policy{eawr::script::foc::ai::EvaluatedFundingTemplate{1, {{1, f(1)}}, {}}};
    take(funding->initialize(1, policy, f(200))); take(funding->reserve(1, {7, 1, f(100), {}, {}, {}}));
    ga::NativeActions actions(world, funding, {}, {{1, f(1)}}, {}, &executor,
        [](auto) { return eawr::core::Result<Fixed>::success(f(4)); });
    actions.bind_handlers();
    ga::ActionRequest request; request.kind = ga::ActionKind::produce; request.player = 1; request.target = 2; request.type = 1;
    const auto accepted = take(actions.admit_paid(request, 7));
    expect(accepted.admitted && actions.purchases().contains(accepted.request), "the build is retained by the native owner");
    if (!accepted.admitted) return;
    const auto build = accepted.request;
    gc::GalacticSession::NativeProductionOutcome done; done.player = 1; done.build = build; done.object = 777; done.completed = true;
    take(actions.apply_delivery(ga::NativeActions::Delivery{done}));
    expect(actions.purchases().at(build).completed && actions.purchases().at(build).object == 777, "the outcome completes the purchase with its object");
    const Shadow::IntentRecord production{Shadow::ProductionRequest{production_request,
        {gc::ProductionAdmission::allowed, build, f(4)}}, build, build + 1, 1, 1};
    const Shadow::IntentRecord finish{Shadow::FinishRequest{build, false, f(1)}, build + 1, build + 1, 1, 1};
    ga::IntentOutcome outcome; outcome.player = 1; outcome.fate = ga::IntentFate::refused;
    const auto revision = actions.build_state_revision();
    expect(!take(ga::refusal::production(actions, production)(outcome)) && !take(ga::refusal::finish(actions, finish)(outcome)),
        "a late refusal has no consequence for a completed purchase");
    const auto& purchase = actions.purchases().at(build);
    expect(purchase.completed && !purchase.failed && purchase.object == 777 && actions.build_state_revision() == revision,
        "the completed purchase keeps its object and is not marked failed");
}

// #8588: the AI's purchase row is failed as soon as its window finishes (cancels) the build, but the world's queue entry stays until
// the window's slice applies. A save in that gap holds the failed row beside the live queue entry: the restore accepts the pair only
// while a pending slice finishes that build, and still refuses it otherwise.
void restore_of_a_cancel_waiting_in_the_outbox() {
    const eawr::sim::InlineExecutor executor;
    auto world = take(gc::GalacticSession::create(commit_fixture()));
    auto funding = std::make_shared<eawr::script::foc::ai::GalacticFunding>();
    const std::array policy{eawr::script::foc::ai::EvaluatedFundingTemplate{1, {{1, f(1)}}, {}}};
    take(funding->initialize(1, policy, f(200))); take(funding->reserve(1, {7, 1, f(100), {}, {}, {}}));
    ga::NativeActions actions(world, funding, {}, {{1, f(1)}}, {}, &executor,
        [](auto) { return eawr::core::Result<Fixed>::success(f(4)); });
    actions.bind_handlers();
    ga::ActionRequest request; request.kind = ga::ActionKind::produce; request.player = 1; request.target = 2; request.type = 1;
    const auto accepted = take(actions.admit_paid(request, 7));
    expect(accepted.admitted && actions.purchases().contains(accepted.request), "the build is retained by the native owner");
    if (!accepted.admitted) return;
    const auto build = accepted.request;
    const Shadow::IntentRecord finish{Shadow::FinishRequest{build, false, f(1)}, build + 1, build + 1, 1, 1};
    ga::IntentOutbox outbox(ga::standard_async_schedule);
    expect(!outbox.holds_finish(build), "an empty outbox holds no finish");
    ga::OutboxBatch batch(ga::standard_async_schedule);
    static_cast<void>(batch.begin(10, {}, 0, {build + 2, 1}));
    batch.begin_virtual_tick(1);
    batch.sink()(1, finish);
    expect(batch.holds_finish(build) && !batch.holds_finish(build + 1) && !batch.holds_finish(0),
        "a batch holds the finish of exactly the build its intent names");
    batch.end();
    outbox.adopt(batch.take());
    expect(outbox.holds_finish(build) && !outbox.holds_finish(build + 1), "the outbox holds the adopted finish until its slice applies");
    // The AI's window fails the purchase at once (the world's outcome arrives in the window); the world still queues the entry.
    gc::GalacticSession::NativeProductionOutcome cancelled; cancelled.player = 1; cancelled.build = build; cancelled.completed = false;
    take(actions.apply_delivery(ga::NativeActions::Delivery{cancelled}));
    expect(actions.purchases().at(build).failed, "the window failed the purchase row");
    const auto saved = take(actions.capture());
    const auto refused = actions.restore(saved);
    expect(!refused && refused.error().message.find("its purchase already failed") != std::string::npos,
        "without a pending finish the failed row beside a live queue entry is refused");
    actions.bind_pending_finish([&outbox](eawr::sim::EntityId id) { return outbox.holds_finish(id); });
    expect(actions.restore(saved).has_value(), "with the finish still waiting in the outbox the same save restores");
    expect(take(actions.capture()).components == saved.components, "the restored purchase rows are exactly the saved ones");
}

// The refusal consequences map onto fields the native owner already persists.
void refusal_consequences() {
    const eawr::sim::InlineExecutor executor;
    auto world = take(gc::GalacticSession::create(commit_fixture()));
    auto funding = std::make_shared<eawr::script::foc::ai::GalacticFunding>();
    const std::array policy{eawr::script::foc::ai::EvaluatedFundingTemplate{1, {{1, f(1)}}, {}}};
    take(funding->initialize(1, policy, f(200))); take(funding->reserve(1, {7, 1, f(100), {}, {}, {}}));
    ga::NativeActions actions(world, funding, {}, {{1, f(1)}}, {}, &executor,
        [](auto) { return eawr::core::Result<Fixed>::success(f(4)); });
    actions.bind_handlers();
    ga::ActionRequest request; request.kind = ga::ActionKind::produce; request.player = 1; request.target = 2; request.type = 1;
    const auto accepted = take(actions.admit_paid(request, 7));
    expect(accepted.admitted && actions.purchases().contains(accepted.request), "the speculative build is retained by the native owner");
    if (!accepted.admitted) return;
    const auto build = accepted.request;
    const Shadow::IntentRecord production{Shadow::ProductionRequest{production_request,
        {gc::ProductionAdmission::allowed, build, f(4)}}, build, build + 1, 1, 1};
    const Shadow::IntentRecord finish{Shadow::FinishRequest{build, false, f(1)}, build + 1, build + 1, 1, 1};
    ga::IntentOutcome outcome; outcome.player = 1; outcome.fate = ga::IntentFate::refused;
    const auto revision = actions.build_state_revision();
    expect(!actions.purchases().at(build).failed, "an accepted build is not failed");
    expect(take(ga::refusal::production(actions, production)(outcome)) && actions.purchases().at(build).failed
        && !actions.purchases().at(build).completed && actions.build_state_revision() != revision,
        "a refused production fails its retained purchase so the goal refunds the mark");
    expect(!take(ga::refusal::production(actions, production)(outcome)) && !take(ga::refusal::finish(actions, finish)(outcome)),
        "refusal consequences are idempotent");
    ga::IntentOutcome foreign = outcome; foreign.player = 2;
    expect(!take(ga::refusal::finish(actions, finish)(foreign)), "another player's refusal cannot fail the purchase");
    {   // Async step 2: with a sink that queues the consequence for the AI's window start, the world side writes nothing, and the AI
        // ends in the same state after the drain as after the direct write (credits exact across the delay: the refusal fails the purchase
        // row only; the mark refunds at the goal's next service). Three identical fixtures: direct, queued then drained, declining sink.
        struct Rig {
            std::unique_ptr<gc::GalacticSession> world;
            std::shared_ptr<eawr::script::foc::ai::GalacticFunding> funding;
            std::unique_ptr<ga::NativeActions> actions;
            ga::ActionReceipt purchase;
        };
        const auto make = [&]() {
            Rig rig;
            rig.world = std::make_unique<gc::GalacticSession>(take(gc::GalacticSession::create(commit_fixture())));
            rig.funding = std::make_shared<eawr::script::foc::ai::GalacticFunding>();
            take(rig.funding->initialize(1, policy, f(200))); take(rig.funding->reserve(1, {7, 1, f(100), {}, {}, {}}));
            rig.actions.reset(new ga::NativeActions(*rig.world, rig.funding, {}, {{1, f(1)}}, {}, &executor,
                [](auto) { return eawr::core::Result<Fixed>::success(f(4)); }));
            rig.actions->bind_handlers();
            rig.purchase = take(rig.actions->admit_paid(request, 7));
            return rig;
        };
        auto direct = make(); auto queued_rig = make(); auto declined_rig = make();
        expect(direct.purchase.admitted && queued_rig.purchase.admitted && declined_rig.purchase.admitted,
            "the build is admitted in all three identical fixtures");
        if (!direct.purchase.admitted || !queued_rig.purchase.admitted || !declined_rig.purchase.admitted) return;
        const auto record = [&](const Rig& rig) {
            return Shadow::IntentRecord{Shadow::ProductionRequest{production_request,
                {gc::ProductionAdmission::allowed, rig.purchase.request, f(4)}}, rig.purchase.request, rig.purchase.request + 1, 1, 1};
        };
        ga::refusal::Consequence queued;
        const auto sink = [&](const ga::refusal::Consequence& consequence) { queued = consequence; return true; };
        const auto declining = [](const ga::refusal::Consequence&) { return false; };
        const auto ledger_before = *queued_rig.funding->ledger(1);
        const auto revision_before = queued_rig.actions->build_state_revision();
        expect(take(ga::refusal::production(*direct.actions, record(direct))(outcome)) && direct.actions->purchases().at(direct.purchase.request).failed,
            "the direct write fails the purchase row");
        expect(take(ga::refusal::production(*queued_rig.actions, record(queued_rig), sink)(outcome)),
            "a queued refusal still counts as a persisted consequence (the commit's tally)");
        expect(!queued_rig.actions->purchases().at(queued_rig.purchase.request).failed && queued_rig.actions->build_state_revision() == revision_before
            && *queued_rig.funding->ledger(1) == ledger_before, "a queued refusal consequence writes no AI row and no ledger");
        expect(queued.kind == ga::refusal::Consequence::Kind::purchase && queued.player == 1 && queued.id == queued_rig.purchase.request,
            "the queued consequence names the purchase");
        expect(take(ga::refusal::apply(*queued_rig.actions, queued)) && queued_rig.actions->purchases().at(queued_rig.purchase.request).failed,
            "applying the queued consequence at the window start fails the purchase");
        expect(queued_rig.actions->purchases().at(queued_rig.purchase.request) == direct.actions->purchases().at(direct.purchase.request)
            && queued_rig.actions->build_state_revision() == direct.actions->build_state_revision()
            && *queued_rig.funding->ledger(1) == *direct.funding->ledger(1),
            "after the drain the AI holds the same purchase row, revision and credits as after the direct write");
        expect(!take(ga::refusal::apply(*queued_rig.actions, queued)), "applying it twice is a no-op");
        expect(take(ga::refusal::production(*declined_rig.actions, record(declined_rig), declining)(outcome))
            && declined_rig.actions->purchases().at(declined_rig.purchase.request).failed
            && *declined_rig.funding->ledger(1) == *direct.funding->ledger(1), "a sink that declines leaves the direct write, with the same credits");
    }

    // A refused hop ends the player's movement block for that fleet.
    auto mover = take(gc::GalacticSession::create(movement_fixture()));
    // A pending global conflict holds every hop (the block stays open, the fleet stays in orbit), so several movements of one fleet can be admitted in a row.
    const bool hold_conflict = true;
    ga::NativeActions moves(mover, std::make_shared<eawr::script::foc::ai::GalacticFunding>(), ga::NativeActions::Placement{},
        std::map<gc::PlayerId, Fixed>{});
    moves.bind_admission_gate([] { return false; });
    moves.bind_movement([](gc::PlayerId player, const gc::GalacticSnapshot& snapshot) {
        return eawr::core::Result<ga::NativeActions::MovementInput>::success(movement_input(player, snapshot));
    }, [&] { return hold_conflict; }, [&](auto player, auto actor) { return mover.recheck_native_orbit(player, actor); });
    ga::ActionRequest move; move.kind = ga::ActionKind::move; move.player = 1; move.object = 10; move.target = 3;
    move.plan = 7; move.taskforce = 8; move.block = 9; move.members = {20, 21, 22};
    const auto moved = take(moves.admit(move));
    expect(moved.admitted && !moves.movements().at(moved.request).finished, "the speculative move is a retained unfinished block");
    if (!moved.admitted) return;
    const Shadow::IntentRecord hop{Shadow::FleetRequest{1, gc::MoveFleet{10, {1, 3}, {}}, false, {true, 0, {}}},
        production.next_id + 1, production.next_id + 1, 1, 1};
    expect(take(ga::refusal::fleet(moves, hop)(outcome)) && moves.movements().at(moved.request).finished,
        "a refused hop finishes the player's movement block");
    expect(!take(ga::refusal::fleet(moves, hop)(outcome)), "a finished movement block is left alone");
    {   // Review: a deferred movement consequence resolves only the blocks that existed when the world refused, never a later movement of the same fleet.
        ga::refusal::Consequence queued;
        const auto sink = [&](const ga::refusal::Consequence& consequence) { queued = consequence; return true; };
        const auto second = take(moves.admit(move));
        expect(second.admitted, "a second movement of the same fleet is admitted");
        if (!second.admitted) return;
        expect(take(ga::refusal::fleet(moves, hop, sink)(outcome)) && !moves.movements().at(second.request).finished
            && queued.kind == ga::refusal::Consequence::Kind::movement && queued.requests == std::vector<std::uint64_t>{second.request},
            "the queued consequence names the movement block that was open, and writes nothing");
        const auto later = take(moves.admit(move));
        expect(later.admitted, "a third movement of the same fleet is admitted before the drain");
        if (!later.admitted) return;
        expect(take(ga::refusal::apply(moves, queued)) && moves.movements().at(second.request).finished && !moves.movements().at(later.request).finished,
            "the drain finishes the refused movement only, a later movement of the fleet stays open");
        expect(!take(ga::refusal::apply(moves, queued)), "applying it twice is a no-op");
        expect(take(ga::refusal::fleet(moves, hop)(outcome)) && moves.movements().at(later.request).finished,
            "a refusal after the drain finishes the later movement (the checks below start with every block closed)");
    }
    const Shadow::IntentRecord merge{Shadow::FleetRequest{1, gc::MergeFleets{10, 11}, false, {true, 0, {}}}, hop.first_id, hop.first_id, 1, 1};
    expect(!take(ga::refusal::fleet(moves, merge)(outcome)), "a refused merge has no persisted consequence");
    expect(!take(ga::refusal::for_intent(moves, hop)(outcome)), "for_intent selects the fleet handler");
    const auto hooks = ga::refusal::standard_hooks(actions, production);
    expect(static_cast<bool>(hooks.on_refused) && !hooks.force_builder, "standard hooks carry only the refusal handler");
}


// #6684: a bill is limited by the queue entry's own price. The last slice of rounded pro-rata bills pays exactly what is left (never
// past the price); only a bill for a build already billed past its price is refused (nothing paid, no ledger effect, a diagnostic
// text) rather than failing the session; a recorded row that lags the entry's price does not refuse a bill the entry's price covers.
gc::GalacticSession::NativeProductionNotice bill_notice(const Fixed amount, const Fixed price) {
    gc::GalacticSession::NativeProductionNotice input;
    input.kind = gc::GalacticSession::NativeProductionNotice::Kind::billed;
    input.player = 1; input.build = 5; input.amount = amount; input.price = price; input.remaining = f(1);
    return input;
}
ga::BillRow bill_row_of(const Fixed price, const Fixed billed) {
    ga::BillRow bill; bill.player = 1; bill.goal = 7; bill.price = price; bill.billed = billed;
    return bill;
}
gc::funding::Ledger bill_ledger() {
    gc::funding::Ledger ledger;
    gc::funding::Goal goal; goal.cost = f(1000); goal.capital = f(1000);
    ledger.goals.emplace(7, goal);
    return ledger;
}
void bill_overrun_is_refused() {
    const auto ledger = bill_ledger();
    const ga::BillLedgers ledgers = [&](gc::PlayerId player) -> const gc::funding::Ledger* { return player == 1 ? &ledger : nullptr; };
    const std::vector<gc::ProductionPlayer> players;
    auto past = ga::decide_bill(bill_row_of(f(100), f(101)), bill_notice(f(5), f(100)), ledgers, players);
    expect(static_cast<bool>(past) && !past.value().payment.accepted && past.value().effect.kind == ga::BillEffect::Kind::none
        && past.value().refusal.find("player=1 build=5") != std::string::npos,
        "a bill for a build already billed past its price is refused with a diagnostic, not a session failure");
    auto last = ga::decide_bill(bill_row_of(f(100), f(99)), bill_notice(f(5), f(100)), ledgers, players);
    expect(static_cast<bool>(last) && last.value().payment.accepted && last.value().payment.amount == f(1) && last.value().refusal.empty(),
        "the last slice pays exactly what is left of the price");
    auto exact = ga::decide_bill(bill_row_of(f(100), f(95)), bill_notice(f(5), f(100)), ledgers, players);
    expect(static_cast<bool>(exact) && exact.value().payment.accepted && exact.value().payment.amount == f(5) && exact.value().refusal.empty(),
        "a bill that reaches the price exactly is paid in full");
    auto spent = ga::decide_bill(bill_row_of(f(100), f(100)), bill_notice(f(5), f(100)), ledgers, players);
    expect(static_cast<bool>(spent) && spent.value().payment.accepted && spent.value().payment.amount == f(0) && spent.value().refusal.empty(),
        "a slice after the price is fully billed pays nothing and does not stall the build");
    auto lagging = ga::decide_bill(bill_row_of(f(90), f(95)), bill_notice(f(5), f(100)), ledgers, players);
    expect(static_cast<bool>(lagging) && lagging.value().payment.accepted && lagging.value().payment.amount == f(5) && lagging.value().refusal.empty(),
        "a recorded row below the entry's price does not refuse a bill the entry's price covers");
    auto lower = ga::decide_bill(bill_row_of(f(120), f(96)), bill_notice(f(5), f(100)), ledgers, players);
    expect(static_cast<bool>(lower) && lower.value().payment.accepted && lower.value().payment.amount == f(4),
        "the entry's price is the limit even when the recorded row is higher");
}

// The rounded pro-rata slices of a build whose price does not divide evenly never bill past the price, and every slice is paid:
// nothing is refused and no slice stalls the build.
void bill_slices_never_pass_the_price() {
    for (const auto price : {Fixed::from_raw(7 * Fixed::scale + 1), Fixed::from_raw(Fixed::scale), Fixed::from_raw(3), Fixed::from_raw(64013)}) {
        const auto full = Fixed::from_raw(3 * Fixed::scale + 17);
        const auto ledger = bill_ledger();
        const ga::BillLedgers ledgers = [&](gc::PlayerId player) -> const gc::funding::Ledger* { return player == 1 ? &ledger : nullptr; };
        const std::vector<gc::ProductionPlayer> players;
        auto row = bill_row_of(price, Fixed{});
        auto last_remaining = full;
        bool all_paid = true, never_past = true;
        // Slices of a few raw units of build time, as many as the frames of a long build.
        for (std::int64_t step = 1; step < 400; ++step) {
            const auto current = Fixed::from_raw(full.raw() - step * (full.raw() / 400));
            const auto elapsed = eawr::sim::math::subtract(last_remaining, current).value();
            const auto due = eawr::sim::math::multiply(price, eawr::sim::math::divide(elapsed, full).value()).value();
            const auto decided = ga::decide_bill(row, bill_notice(due, price), ledgers, players);
            if (!decided || !decided.value().refusal.empty() || !decided.value().payment.accepted) { all_paid = false; break; }
            ga::apply_bill_row(row, decided.value().effect);
            if (row.billed > price) never_past = false;
            last_remaining = current;
        }
        expect(all_paid && never_past, "pro-rata slices of price raw " + std::to_string(price.raw()) + " are all paid and never pass the price");
    }
}

// #6684: the canonical admission's price becomes the purchase row's price, and the bills of the entry then complete with no refusal.
void adopted_price_bills_to_completion() {
    const eawr::sim::InlineExecutor executor;
    auto world = take(gc::GalacticSession::create(commit_fixture()));
    auto funding = std::make_shared<eawr::script::foc::ai::GalacticFunding>();
    const std::array policy{eawr::script::foc::ai::EvaluatedFundingTemplate{1, {{1, f(1)}}, {}}};
    take(funding->initialize(1, policy, f(200))); take(funding->reserve(1, {7, 1, f(100), {}, {}, {}}));
    ga::NativeActions actions(world, funding, {}, {{1, f(1)}}, {}, &executor,
        [](auto) { return eawr::core::Result<Fixed>::success(f(4)); });
    actions.bind_handlers();
    ga::ActionRequest request; request.kind = ga::ActionKind::produce; request.player = 1; request.target = 2; request.type = 1;
    const auto accepted = take(actions.admit_paid(request, 7));
    expect(accepted.admitted && actions.purchases().contains(accepted.request), "the build is retained by the native owner");
    if (!accepted.admitted) return;
    const auto build = accepted.request;
    const auto shadow_price = actions.purchases().at(build).price;
    const auto entry_price = eawr::sim::math::add(shadow_price, f(1)).value(); // the canonical entry is dearer than the AI's view
    const Shadow::IntentRecord production{Shadow::ProductionRequest{production_request,
        {gc::ProductionAdmission::allowed, build, shadow_price}}, build, build + 1, 1, 1};
    const auto hooks = ga::refusal::standard_hooks(actions, production);
    expect(static_cast<bool>(hooks.on_admitted), "an admitted production intent adopts the canonical price");
    if (!hooks.on_admitted) return;
    ga::IntentOutcome outcome; outcome.player = 1; outcome.kind = ga::IntentKind::production; outcome.fate = ga::IntentFate::admitted;
    outcome.object = build; outcome.actual = entry_price;
    const auto revision = actions.build_state_revision();
    take(hooks.on_admitted(outcome));
    expect(actions.purchases().at(build).price == entry_price && actions.build_state_revision() != revision, "the purchase row takes the entry's price");
    const auto settled = actions.build_state_revision();
    take(hooks.on_admitted(outcome));
    expect(actions.purchases().at(build).price == entry_price && actions.build_state_revision() == settled, "adopting the same price again changes nothing");
    // The entry bills its whole price in slices: all accepted, none refused.
    const auto ledger = bill_ledger();
    const ga::BillLedgers ledgers = [&](gc::PlayerId player) -> const gc::funding::Ledger* { return player == 1 ? &ledger : nullptr; };
    const std::vector<gc::ProductionPlayer> players;
    auto row = ga::NativeActions::bill_row(actions.purchases().at(build));
    row.billed = Fixed{};
    const auto slice = Fixed::from_raw(entry_price.raw() / 4);
    bool refused = false;
    for (int i = 0; i < 6; ++i) {
        const auto decided = ga::decide_bill(row, bill_notice(slice, entry_price), ledgers, players);
        if (!decided || !decided.value().refusal.empty() || !decided.value().payment.accepted) refused = true;
        else ga::apply_bill_row(row, decided.value().effect);
    }
    expect(!refused && row.billed == entry_price, "the entry's bills complete at exactly its price with no refusal");
}

// The Test33 save (preview 0.3.14-1): the AI's shadow view priced a build without a production-time reduction the world applied when
// it admitted the build, so the purchase row held the shadow's build time (80 s) beside a queue entry with the reduced one (64 s). No
// bill had landed yet, so nothing had set the row's remaining time to the entry's, and the restore of a save made in that gap refused
// the whole game. Here the row is skewed the same way: the world's entry keeps its 10 s, the saved row says 12 s.
constexpr std::size_t purchase_rows_at = 8 + 19 + 8 + 8; // the production component: name size, name, version, row count
constexpr std::size_t purchase_billed_word = 4, purchase_remaining_word = 6;
void put_word(std::vector<std::uint8_t>& bytes, std::size_t row, std::size_t word, const Fixed value) {
    const auto at = purchase_rows_at + row * 16 * 8 + word * 8;
    for (unsigned i = 0; i < 8; ++i) bytes[at + i] = static_cast<std::uint8_t>(static_cast<std::uint64_t>(value.raw()) >> (i * 8));
}
void unbilled_entry_under_a_time_reduction() {
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const std::string label = " (" + std::to_string(workers) + " workers)";
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = take(gc::GalacticSession::create(commit_fixture()));
        auto funding = std::make_shared<eawr::script::foc::ai::GalacticFunding>();
        const std::array policy{eawr::script::foc::ai::EvaluatedFundingTemplate{1, {{1, f(1)}}, {}}};
        take(funding->initialize(1, policy, f(200))); take(funding->reserve(1, {7, 1, f(100), {}, {}, {}}));
        ga::NativeActions actions(world, funding, {}, {{1, f(1)}}, {}, &executor,
            [](auto) { return eawr::core::Result<Fixed>::success(f(4)); });
        actions.bind_handlers();
        ga::ActionRequest request; request.kind = ga::ActionKind::produce; request.player = 1; request.target = 2; request.type = 1;
        const auto accepted = take(actions.admit_paid(request, 7));
        expect(accepted.admitted && actions.purchases().contains(accepted.request), "the build is retained by the native owner" + label);
        if (!accepted.admitted) return;
        const auto build = accepted.request;
        expect(actions.purchases().at(build).remaining == f(10), "an admitted row holds the entry's whole build time" + label);
        const auto exact = take(actions.capture());
        const std::string component = "galactic-production";
        // The save of the gap: the row says 12 s, the world's unbilled entry says 10 s.
        auto skewed = exact;
        put_word(skewed.components.at(component), 0, purchase_remaining_word, f(12));
        expect(actions.restore(skewed).has_value(), "a row beside an entry no bill has touched restores whatever build time it holds" + label);
        expect(take(actions.capture()).components == skewed.components, "the restore keeps the saved row as it is (no state change at load)" + label);
        // Once a bill has landed the row's remaining time is the entry's: a differing row beside a billed row is still refused.
        auto billed = skewed;
        put_word(billed.components.at(component), 0, purchase_billed_word, f(1));
        const auto refused = actions.restore(billed);
        expect(!refused && refused.error().message.find("remaining time differs") != std::string::npos,
            "a billed row whose remaining time differs from its entry's is still refused" + label);
        expect(actions.restore(skewed).has_value(), "the refused restore leaves the owner able to restore the gap save" + label);
        // The commit gives the row the canonical entry's build time with its price, so the row and the entry agree from the start.
        const Shadow::IntentRecord production{Shadow::ProductionRequest{production_request,
            {gc::ProductionAdmission::allowed, build, f(4)}}, build, build + 1, 1, 1};
        const auto hooks = ga::refusal::standard_hooks(actions, production);
        expect(static_cast<bool>(hooks.on_admitted), "an admitted production intent adopts the canonical admission" + label);
        if (!hooks.on_admitted) return;
        ga::IntentOutcome outcome; outcome.player = 1; outcome.kind = ga::IntentKind::production; outcome.fate = ga::IntentFate::admitted;
        outcome.object = build; outcome.actual = f(4); outcome.seconds = f(10);
        const auto revision = actions.build_state_revision();
        take(hooks.on_admitted(outcome));
        expect(actions.purchases().at(build).remaining == f(10) && actions.build_state_revision() != revision,
            "the purchase row takes the entry's build time" + label);
        expect(take(actions.capture()).components == exact.components, "the adopted row equals the row of an admission with no skew" + label);
        const auto settled = actions.build_state_revision();
        take(hooks.on_admitted(outcome));
        expect(actions.build_state_revision() == settled, "adopting the same build time again changes nothing" + label);
        // An entry the commit reports without a build time (zero) leaves the row's own.
        ga::IntentOutcome unknown = outcome; unknown.seconds = Fixed{};
        take(actions.restore(skewed));
        take(hooks.on_admitted(unknown));
        expect(actions.purchases().at(build).remaining == f(12), "an unknown entry build time leaves the row's remaining time alone" + label);
    }
}

// #8596: a failed row beside the live queue entry of a cancel that still waits is the same build as that entry: its builder, producer,
// type and channel are compared as for any other row. Its price is not, because a row that failed before the commit's admission takes
// no canonical price (adopt_purchase_price), so a valid save can hold two prices.
constexpr std::size_t purchase_player_word = 1, purchase_price_word = 3, purchase_marked_word = 5, purchase_producer_word = 11,
    purchase_type_word = 12, purchase_channel_word = 13;
void cancelled_row_still_names_its_entry() {
    const eawr::sim::InlineExecutor executor;
    auto world = take(gc::GalacticSession::create(commit_fixture()));
    auto funding = std::make_shared<eawr::script::foc::ai::GalacticFunding>();
    const std::array policy{eawr::script::foc::ai::EvaluatedFundingTemplate{1, {{1, f(1)}}, {}}};
    take(funding->initialize(1, policy, f(200))); take(funding->reserve(1, {7, 1, f(100), {}, {}, {}}));
    take(funding->initialize(2, policy, f(200)));
    ga::NativeActions actions(world, funding, {}, {{1, f(1)}}, {}, &executor,
        [](auto) { return eawr::core::Result<Fixed>::success(f(4)); });
    actions.bind_handlers();
    ga::ActionRequest request; request.kind = ga::ActionKind::produce; request.player = 1; request.target = 2; request.type = 1;
    const auto accepted = take(actions.admit_paid(request, 7));
    expect(accepted.admitted && actions.purchases().contains(accepted.request), "the build is retained by the native owner");
    if (!accepted.admitted) return;
    const auto build = accepted.request;
    gc::GalacticSession::NativeProductionOutcome cancelled; cancelled.player = 1; cancelled.build = build; cancelled.completed = false;
    take(actions.apply_delivery(ga::NativeActions::Delivery{cancelled}));
    const auto saved = take(actions.capture());
    actions.bind_pending_finish([build](eawr::sim::EntityId id) { return id == build + 1; });
    const auto other = actions.restore(saved);
    expect(!other && other.error().message.find("its purchase already failed") != std::string::npos,
        "a waiting cancel of another build does not admit the failed row");
    actions.bind_pending_finish([build](eawr::sim::EntityId id) { return id == build; });
    const auto edited = [&](std::initializer_list<std::pair<std::size_t, std::int64_t>> words) {
        auto state = saved;
        for (const auto& [word, value] : words) put_word(state.components.at("galactic-production"), 0, word, Fixed::from_raw(value));
        return state;
    };
    const auto refuses = [&](const ga::NativeState& state, const std::string& difference) {
        const auto result = actions.restore(state);
        expect(!result && result.error().message.find(difference) != std::string::npos,
            "a failed row whose cancel waits is refused when its " + difference);
    };
    refuses(edited({{purchase_player_word, 2}, {purchase_marked_word, 0}}), "builder differs");
    refuses(edited({{purchase_producer_word, 1}}), "producer differs");
    refuses(edited({{purchase_type_word, 2}}), "type differs");
    refuses(edited({{purchase_channel_word, static_cast<std::int64_t>(gc::ProductionDomain::ground)}}), "channel differs");
    // The commit's admission arrives after the cancel: the failed row keeps the shadow's price beside the entry's own.
    const auto dearer = edited({{purchase_price_word, f(5).raw()}});
    expect(actions.restore(dearer).has_value(), "a failed row that never took the entry's price restores while its cancel waits");
    take(actions.adopt_purchase_price(1, build, f(4), f(10)));
    expect(actions.purchases().at(build).price == f(5), "a failed row takes no price from a later admission");
    expect(actions.restore(saved).has_value(), "the untouched row restores");
}

// #8596: the same gap through the campaign runtime. A save made while the AI's cancel waits is restored through the runtime's own
// pending-finish reader, once with the cancel in a finished window the world has not adopted yet and once in the outbox behind it.
// A synthetic setup and providers; the AI has no scripts and no plans. Its one decision per window is made where the runtime asks for the
// player's route input (the player's own turn inside the window): buy one ship, then cancel it in a later window, when the world queues it.
namespace runtime_cancel {
namespace cp = eawr::campaign;
namespace ck = eawr::checkpoint;
namespace ai = eawr::script::foc::ai;
namespace core = eawr::core;
constexpr gc::PlayerId player = 1;
constexpr std::uint64_t cancel_from = 60; // the purchase of the first window has applied by then on every schedule below
constexpr std::uint64_t goal = 7;

gc::GalacticSetup world_setup() {
    auto config = commit_fixture();
    // A queued ship needs its builder's space station; the build time keeps it queued whenever the cancel is decided.
    config.control->planets[1].starbase = {player, 1};
    config.production->planets[1].starbase_owner = player; config.production->planets[1].space_level = 1;
    config.production->planets[1].offers[0].seconds = f(1000);
    return config;
}
bool queued(const gc::GalacticSnapshot& snapshot, eawr::sim::EntityId build) {
    for (const auto& planet : snapshot.production()->planets) for (const auto& queue : planet.queues) for (const auto& entry : queue)
        if (entry.build_id == build) return true;
    return false;
}
std::shared_ptr<const cp::GalacticAiRuntimeSetup> runtime_setup(const gc::GalacticSetup& world, const ga::AsyncSchedule& schedule,
    std::shared_ptr<const eawr::sim::PartitionExecutor> executor) {
    auto out = std::make_shared<cp::GalacticAiRuntimeSetup>();
    auto& lifecycle = out->lifecycle;
    lifecycle.players = {{player, "ORDINARY", "NORMAL", 2, 2}};
    lifecycle.categories = {{"OFFENSIVE", 0}};
    lifecycle.schedule = schedule;
    lifecycle.xml = {
        {"data/xml/ai/players/fixture.xml", R"(<AIPlayerType><Name>Ordinary</Name><Templates><Galactic>Default</Galactic></Templates><Difficulty_Adjustments><Normal>Normal</Normal></Difficulty_Adjustments></AIPlayerType>)"},
        {"data/xml/ai/templates/fixture.xml", R"(<AITemplates><Default><Priority>1</Priority><Trigger>One</Trigger><Budget><Offensive>One</Offensive></Budget></Default></AITemplates>)"},
        {"data/xml/ai/perceptualequations/fixture.xml", R"(<PerceptualEquations><One>1</One></PerceptualEquations>)"},
        {"data/xml/difficultyadjustments.xml", R"(<Difficulty_Adjustments><Difficulty_Adjustment Name="Normal"/></Difficulty_Adjustments>)"}};
    for (const auto& [path, bytes] : lifecycle.xml) { static_cast<void>(bytes); lifecycle.xml_paths.push_back(path); }
    for (const auto& row : world.players)
        out->perception.players.push_back({row.player_id, row.faction_id, "P" + std::to_string(row.player_id), "Normal", false,
            row.player_id == player, false, 0});
    for (const auto& planet : world.planets)
        out->perception.planets.push_back({planet.id, "PLANET" + std::to_string(planet.id), 0, {}, {}, {}, {}, {}});
    auto content = std::make_shared<ai::GalacticSelectionContent>();
    for (const auto type : {gc::TypeId{1}, gc::TypeId{2}, gc::TypeId{3}}) content->types[type].name = "TYPE" + std::to_string(type);
    content->types[1].value.cost = ai::real(4);
    out->content = std::move(content);
    out->modules.emplace("Data/Scripts/Library/Fixture.lua", "-- empty\n");
    out->content_identity = std::string(64, 'a');
    out->executor = std::move(executor);
    out->immediate_instances = out->immediate_requests = 64;
    return out;
}
struct Observed { cp::GalacticAiRuntimeView view; };

// The decision depends on the AI's own saved rows and the window's snapshot only, so a restored campaign decides the same.
void decide(ga::NativeActions& actions, ai::GalacticFunding& funding, const gc::GalacticSnapshot& snapshot) {
    if (!funding.ledger(player)) return;
    if (actions.purchases().empty()) {
        take(funding.reserve(player, {goal, 0, f(10), {}, {}, {}}));
        ga::ActionRequest request; request.kind = ga::ActionKind::produce; request.player = player; request.target = 2; request.type = 1;
        expect(take(actions.admit_paid(request, goal)).admitted, "the window buys the ship");
        // No engine goal stands behind it, so it may not stay live. The build then gets no payment and stays queued.
        take(funding.remove_goal(player, goal));
        return;
    }
    const auto& [build, row] = *actions.purchases().begin();
    // The window's snapshot already shows what the AI decided and the world has not applied, so the queue alone does not tell.
    if (row.task_finished || snapshot.completed_tick() < cancel_from || !queued(snapshot, build)) return;
    take(actions.finish_task(build, false));
}

cp::GalacticAiRuntimeProviderFactory providers(std::shared_ptr<Observed> observed) {
    return [observed] {
        struct Owners { ga::NativeActions* actions{}; std::weak_ptr<const ai::GalacticFunding> funding; };
        const auto owners = std::make_shared<Owners>();
        cp::GalacticAiRuntimeProviders out;
        out.execution_input = [owners](auto who, const auto& snapshot, const auto&, const auto&, const auto* reconstruction) {
            ga::ExecutionRouteInput input; input.player = who; input.maximum_distance = ai::real(12);
            for (const auto& planet : snapshot.planets()) {
                ga::ExecutionPlanet row; row.planet = planet.id; row.position = planet.position; row.usable = true;
                input.planets.push_back(row);
            }
            // The runtime made the funding owner; its view is read-only and only this stand-in for a plan reserves a goal in it.
            if (const auto funding = std::const_pointer_cast<ai::GalacticFunding>(owners->funding.lock()); funding && owners->actions && !reconstruction)
                decide(*owners->actions, *funding, snapshot);
            return core::Result<ga::ExecutionRouteInput>::success(std::move(input));
        };
        out.prepare_connectivity = [](const auto&, auto&, auto&, const auto&) { return core::Result<ai::GalacticConnectivity>::success({}); };
        out.bind_actions = [owners](auto&, auto&, auto& actions, auto, auto, auto) {
            owners->actions = &actions;
            actions.bind_actor_changes([](const auto&, auto) { return core::Result<ga::NativeActions::ActorFacts>::success({}); },
                [](auto&, auto, const auto&) { return core::Result<void>::success(); });
            return core::Result<void>::success();
        };
        out.prepare_battle = [](auto, auto, auto) -> cp::GalacticAiRuntimeProviders::BattleListener {
            return [](const auto&) { return core::Result<void>::success(); };
        };
        out.prepare_child_scripts = [](auto, auto, auto) {
            cp::GalacticAiRuntimeProviders::ChildScripts scripts;
            scripts.parent_queries = [](const auto&) { return cp::GalacticParentQuery{}; };
            return core::Result<cp::GalacticAiRuntimeProviders::ChildScripts>::success(std::move(scripts));
        };
        out.placement = [](const auto&, const auto&, auto first) { return core::Result<Placement>::success(placement_at(first, {})); };
        out.shadow_placement = [](const auto&, const auto&, auto first) { return core::Result<Placement>::success(placement_at(first, {})); };
        out.freestore_types = {{1, ga::FreestoreKind::unit, false}, {2, ga::FreestoreKind::unit, true}, {3, ga::FreestoreKind::unit, false}};
        out.execution_writers_tracked = true;
        out.watch = [owners, observed](cp::GalacticAiRuntimeView view) { owners->funding = view.funding; observed->view = std::move(view); };
        return core::Result<cp::GalacticAiRuntimeProviders>::success(std::move(out));
    };
}

enum class Place { none, finished_window, outbox };
// Where the saved AI state holds the cancel.
Place place_of_the_cancel(const cp::GalacticAiRuntimeView& view, eawr::sim::EntityId build) {
    const auto saved = take(view.state.lock()->capture());
    const auto lane = take(ga::decode_outbox_state(saved.components.at("galactic-async"), true));
    ga::IntentOutbox outbox(lane.schedule);
    outbox.restore(lane.frontier, lane.floor, lane.slices);
    return outbox.holds_finish(build) ? Place::outbox : Place::finished_window;
}

// The places a save was restored from; the per-tick hashes of the campaign that kept running.
std::pair<std::vector<Place>, std::vector<std::string>> run(const ga::AsyncSchedule& schedule, std::size_t workers) {
    const auto executor = std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers);
    const auto world = world_setup();
    const auto observed = std::make_shared<Observed>();
    eawr::platform::CampaignServiceConfiguration configuration;
    take(cp::configure_galactic_ai_runtime(configuration, runtime_setup(world, schedule, executor), providers(observed)));
    auto game = take(cp::GameSession::create(world));
    take(configuration.configure_native_ai(game));
    const auto live = observed->view; // a restore observes its own runtime
    const auto identities = ck::game_identities(game.galaxy().setup());
    std::vector<Place> places;
    std::vector<std::string> hashes;
    std::vector<ck::GameRestore> restored;
    for (unsigned tick = 0; tick < 400; ++tick) {
        hashes.push_back(take(game.step(*executor)).state_hash.get());
        for (auto& other : restored)
            expect(take(other.session.step(*executor)).state_hash.get() == hashes.back(), "the restored campaign continues equally");
        const auto actions = live.actions.lock();
        if (!actions || actions->purchases().empty()) continue;
        const auto& [build, row] = *actions->purchases().begin();
        if (!row.failed) continue;
        if (!queued(*game.galaxy().snapshot(), build)) {
            for (const auto& other : restored)
                expect(!queued(*other.session.galaxy().snapshot(), build), "the cancel leaves the restored queue at the same tick");
            return {places, hashes};
        }
        const auto place = place_of_the_cancel(live, build);
        if (std::find(places.begin(), places.end(), place) != places.end()) continue;
        const auto bytes = take(ck::save_game_checkpoint(game, identities));
        auto loaded = ck::load_game_checkpoint(bytes, identities, configuration.restore, *executor);
        expect(loaded.has_value(), std::string("a save with the cancel waiting in the ") + (place == Place::outbox ? "outbox" : "finished window")
            + " restores through the campaign runtime" + (loaded ? "" : ": " + loaded.error().message));
        places.push_back(place);
        if (!loaded) continue;
        expect(take(ck::save_game_checkpoint(loaded.value().session, identities)) == bytes, "the restored campaign saves the same bytes");
        restored.push_back(std::move(loaded).value());
    }
    expect(false, "the cancelled build leaves the world's queue");
    return {places, hashes};
}
} // namespace runtime_cancel

void restore_of_a_waiting_cancel_through_the_runtime() {
    using runtime_cancel::Place;
    // Adopted as the window ends, one tick later (the test schedule), and a whole window later (the production schedule).
    const std::vector<std::pair<ga::AsyncSchedule, std::vector<Place>>> cases{
        {ga::standard_async_schedule, {Place::outbox}},
        {{15, 30, 1}, {Place::finished_window, Place::outbox}},
        {ga::lane_async_schedule, {Place::finished_window, Place::outbox}}};
    for (const auto& [schedule, places] : cases) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const auto [reached, hashes] = runtime_cancel::run(schedule, workers);
            expect(reached == places, "the save meets the cancel in every place it waits in (adoption delay "
                + std::to_string(schedule.adopt_delay) + ")");
            if (reference.empty()) reference = hashes;
            expect(!hashes.empty() && hashes == reference, "the campaign hashes are equal on 1, 2, 4 and 8 workers");
        }
    }
}

// Async AI A2.2: the outbox keeps a batch's intents per virtual tick and releases them at their apply tick.
// The async-lane determinism counts: the standard set plus 10 sim workers, as every W1 lane step proves.
std::vector<std::size_t> lane_worker_counts() {
    auto counts = eawr::platform::determinism_worker_counts();
    if (std::find(counts.begin(), counts.end(), std::size_t{10}) == counts.end()) counts.push_back(10);
    return counts;
}

Shadow::IntentRecord cash_record(gc::PlayerId player, eawr::sim::EntityId id, std::uint64_t invasion) {
    return Shadow::IntentRecord{Shadow::CashRequest{player, f(1), f(1), f(1)}, id, id, invasion, invasion};
}

void outbox_slices() {
    const auto gap = ga::async_identity_gap;
    expect(ga::identity_gap(ga::synchronous_reference_schedule) == 0 && ga::identity_gap(ga::standard_async_schedule) == gap,
        "only a deferred schedule leaves an identity gap");
    ga::IntentOutbox outbox(ga::standard_async_schedule);
    std::size_t hooks{};
    outbox.bind_hooks([&](gc::PlayerId, const Shadow::IntentRecord&) { ++hooks; return ga::IntentHooks{}; });
    expect(!outbox.next_apply_tick() && outbox.slices() == 0 && outbox.pending_intents() == 0, "a new outbox is empty");

    const auto start = outbox.begin_batch(100, {50, 7});
    expect(start.id == 50 + gap && start.invasion == 7 + gap && outbox.open(), "a deferred batch starts above the live frontier plus the gap");
    const auto sink = outbox.sink();
    sink(1, cash_record(1, start.id, start.invasion)); // outside a virtual tick: nothing to apply
    expect(outbox.slices() == 0, "an intent recorded outside a virtual tick is not retained");
    outbox.begin_virtual_tick(1);
    sink(1, cash_record(1, start.id, start.invasion));
    sink(2, cash_record(2, start.id + 3, start.invasion + 1));
    outbox.begin_virtual_tick(3);
    sink(1, cash_record(1, start.id + 5, start.invasion + 1));
    expect(outbox.slices() == 2 && outbox.pending_intents() == 3 && hooks == 3, "slices open per virtual tick and every intent gets its hooks");
    expect(outbox.take_due(1000).empty(), "an open batch is never released");
    outbox.end_batch();
    const auto block = ga::async_identity_block;
    expect(!outbox.open() && outbox.frontier() == ga::LaneIdentities{start.id + block, start.invasion + block},
        "the lane frontier is the end of the batch's fixed identity block, known from the batch start");
    expect(ga::identity_block(ga::synchronous_reference_schedule) == 0 && ga::identity_block(ga::standard_async_schedule) == block,
        "only a deferred schedule owns an identity block");
    expect(outbox.next_apply_tick() == std::optional<std::uint64_t>{130}, "the first slice applies at snapshot + delay");
    expect(outbox.take_due(129).empty(), "nothing is due before its apply tick");
    auto due = outbox.take_due(130);
    expect(due.size() == 1 && due[0].virtual_tick == 1 && due[0].apply_tick == 130 && due[0].snapshot_tick == 100
        && due[0].intents.size() == 2 && due[0].intents[0].player == 1 && due[0].intents[1].player == 2,
        "the first virtual tick applies at 130 with its two intents in stream order");
    expect(outbox.take_due(131).empty() && outbox.slices() == 1, "the third virtual tick is not due at 131");
    due = outbox.take_due(900);
    expect(due.size() == 1 && due[0].virtual_tick == 3 && due[0].apply_tick == 132, "the third virtual tick applies at 132");
    expect(outbox.slices() == 0 && outbox.pending_intents() == 0 && !outbox.next_apply_tick(), "released slices leave the outbox");

    // The lane frontier is monotone: a later batch never restarts below what the lane already used.
    const auto second = outbox.begin_batch(115, {10, 1});
    expect(second.id == start.id + block && second.invasion == start.invasion + block, "a later batch continues above the previous block");
    outbox.begin_virtual_tick(2);
    sink(1, cash_record(1, second.id, second.invasion));
    outbox.abandon_batch();
    expect(!outbox.open() && outbox.slices() == 0 && outbox.frontier() == ga::LaneIdentities{start.id + block, start.invasion + block},
        "an abandoned batch leaves neither slices nor identities behind");
    const auto third = outbox.begin_batch(115, {start.id + block + 10, 9});
    expect(third.id == start.id + block + 10 + gap, "the live frontier plus the gap wins when the world is ahead");
    outbox.end_batch();

    // The synchronous reference decides and applies in the same tick, with no gap.
    ga::IntentOutbox reference(ga::synchronous_reference_schedule);
    const auto now = reference.begin_batch(5, {50, 7});
    expect(now.id == 50 && now.invasion == 7, "the reference allocates the identities the unbatched barrier did");
    reference.begin_virtual_tick(1);
    reference.sink()(1, cash_record(1, now.id, now.invasion));
    reference.end_batch();
    expect(reference.next_apply_tick() == std::optional<std::uint64_t>{5} && reference.take_due(5).size() == 1,
        "the reference slice applies in its own tick");
}

// A lane decides in a serial barrier over the live world, keeps its intents and discards the barrier;
// the slices commit later through the ordered readmit.
struct LaneRun {
    ga::IntentCommitReport report;
    std::vector<std::uint8_t> before, discarded, after;
    eawr::sim::EntityId lane_first{}, live_next{}, reserved{}, final_next{};
    std::size_t reservations{};
    bool replay_matches{};
};

// bump: the world reserves the whole identity block when the batch begins and the sim allocates between two slices.
LaneRun lane_run(const eawr::sim::PartitionExecutor& executor, const ga::AsyncSchedule& schedule, bool world_allocates, bool bump = false, bool reload = false) {
    const std::array<gc::PlayerId, 2> players{1, 2};
    LaneRun run;
    auto world = take(gc::GalacticSession::create(native_control_fixture()));
    run.before = world.canonical_state_bytes();
    ga::IntentOutbox outbox(schedule);
    const auto start = outbox.begin_batch(100, {world.next_entity_id(), world.next_native_invasion_id()});
    run.lane_first = start.id;
    {
        gc::GalacticSession::NativeBarrierOptions options;
        options.first_id = start.id; options.first_invasion = start.invasion; options.intent_sink = outbox.sink(); options.lane = true;
        if (schedule.apply_delay != 0) { options.id_end = outbox.frontier().id; options.invasion_end = outbox.frontier().invasion; }
        // The block is reserved when the window begins, not after it.
        if (bump) take(world.reserve_native_frontiers(world.next_entity_id(), outbox.frontier().id,
            world.next_native_invasion_id(), outbox.frontier().invasion));
        auto barrier = take(world.begin_native_barrier(players, 64, std::move(options)));
        take(barrier->begin_players());
        // Virtual tick 1: both players, then the tail.
        outbox.begin_virtual_tick(1);
        take(barrier->select_player(1));
        expect(take(world.admit_native_fleet(1, gc::RemoveFleetMembers{10, {20}}, false)).admitted, "the lane removes a member");
        expect(take(world.admit_native_fleet(1, gc::CreateFleet{2, {20}, 0}, false)).admitted, "the lane creates a fleet");
        take(barrier->select_player(2));
        expect(take(world.admit_native_fleet(2, gc::RemoveFleetMembers{11, {22}}, false)).admitted, "the lane removes a second member");
        take(barrier->begin_tail());
        // Virtual tick 2: a new turn over what tick 1 decided; the players take it in the opposite order.
        outbox.begin_virtual_tick(2);
        take(barrier->begin_turn());
        take(barrier->select_player(2));
        expect(take(world.admit_native_fleet(2, gc::CreateFleet{3, {22}, 0}, false)).admitted, "the lane creates a second fleet from its own earlier removal");
        take(barrier->select_player(1));
        expect(take(world.admit_native_fleet(1, gc::RemoveFleetMembers{10, {21}}, false)).admitted, "player 1 acts again after player 2");
        take(barrier->discard());
    }
    outbox.end_batch();
    run.discarded = world.canonical_state_bytes();
    if (world_allocates) {
        // The world allocates an identity between the snapshot and the apply tick.
        expect(take(world.admit_native_fleet(1, gc::RemoveFleetMembers{10, {31}}, false)).admitted, "the world removes a member");
        expect(take(world.admit_native_fleet(1, gc::CreateFleet{2, {31}, 0}, false)).admitted, "the world creates a fleet");
    }
    run.live_next = world.next_entity_id(); run.reserved = outbox.frontier().id;
    // reload: the pending work goes through its saved form first, as after a save in the middle of the window.
    ga::IntentOutbox reloaded(schedule);
    ga::IntentOutbox* pending = &outbox;
    if (reload) {
        auto decoded = take(ga::decode_outbox_state(take(ga::encode_outbox_state(outbox, 0))));
        reloaded.restore(decoded.frontier, decoded.floor, std::move(decoded.slices));
        pending = &reloaded;
    }
    ga::IntentCommitOptions options; options.refuse_stale_identities = true;
    if (bump) { options.identity_floor = pending->lane_floor(); options.invasion_floor = pending->lane_invasion_floor(); }
    bool first_slice = true;
    for (auto& slice : pending->take_due(1000)) {
        auto committed = take(ga::commit_ordered_intents(world, std::move(slice.intents), executor, options));
        if (bump && first_slice) {
            first_slice = false;
            // The sim's own allocation between two apply ticks: it must land above the whole lane range.
            expect(world.next_entity_id() == run.reserved, "a readmitted slice leaves the world counter above the lane range");
            expect(take(world.admit_native_fleet(1, gc::RemoveFleetMembers{10, {31}}, false)).admitted, "the sim removes a member between slices");
            expect(take(world.admit_native_fleet(1, gc::CreateFleet{2, {31}, 0}, false)).admitted, "the sim creates a fleet between slices");
            expect(world.next_entity_id() == run.reserved + 1, "the sim allocated above the lane range");
        }
        run.report.admitted += committed.admitted; run.report.refused += committed.refused;
        run.report.dropped += committed.dropped; run.report.stale += committed.stale;
        run.report.outcomes.insert(run.report.outcomes.end(), committed.outcomes.begin(), committed.outcomes.end());
    }
    run.after = world.canonical_state_bytes();
    run.final_next = world.next_entity_id();
    if (bump) {
        // The journal reproduces every counter move: reservation, rewinds, returns and the sim's own allocation.
        auto replay = take(gc::GalacticSession::from_replay(world.record()));
        take(replay.replay_native_barrier(executor));
        run.replay_matches = replay.canonical_state_bytes() == run.after && replay.next_entity_id() == run.final_next;
    }
    for (const auto& effect : world.native_effects()) if (effect.kind == gc::NativeEffectKind::identity_reservation) ++run.reservations;
    return run;
}

// The saved form of the pending work: every request kind, commands, timing validation, no closure saved.
// WGS-P10 (#13153): the script commands of a slice planned before a human took the faction go with its orders, from its plans and from
// its free store, whatever the verb. Another AI's commands of the same slice run, in their order.
void stood_down_commands() {
    namespace auth = eawr::script::authoritative;
    namespace foc = eawr::script::foc;
    const std::array<gc::PlayerId, 2> players{1, 2}, slots{1, 2};
    const auto run = [&](const std::vector<gc::PlayerId>& stood_down, const bool reload) {
        auto world = take(gc::GalacticSession::create(native_control_fixture()));
        ga::IntentOutbox outbox(ga::standard_async_schedule);
        static_cast<void>(outbox.begin_batch(100, {world.next_entity_id(), world.next_native_invasion_id()}));
        outbox.begin_virtual_tick(1);
        const auto command = [](std::uint64_t issuer, std::uint64_t sequence, std::string_view verb, eawr::sim::EntityId unit) {
            auth::ScriptCommand row; row.tick = 1; row.issuer = issuer; row.sequence = sequence; row.verb = std::string(verb);
            row.arguments = {auth::Value::number(ga::Number(1)), auth::Value{auth::Handle{foc::handle_game_object, unit}}};
            return row;
        };
        const auto plan = [](std::uint32_t slot) { return foc::ai::galactic_instance_base(slot) + 5; };
        std::vector<auth::ScriptCommand> commands{command(players[0], 0, foc::verb_despawn, 20), command(plan(0), 0, foc::verb_despawn, 21),
            command(plan(0), 1, foc::verb_story_event, 21), command(plan(1), 0, foc::verb_story_event, 31), command(plan(1), 1, foc::verb_despawn, 31)};
        expect(outbox.add_commands(commands), "the slice keeps the commands");
        outbox.end_batch();
        ga::IntentOutbox loaded(ga::standard_async_schedule);
        if (reload) {
            auto decoded = take(ga::decode_outbox_state(take(ga::encode_outbox_state(outbox, 0))));
            loaded.restore(decoded.frontier, decoded.floor, std::move(decoded.slices));
        }
        std::vector<std::pair<std::uint64_t, std::string>> kept;
        for (auto& slice : (reload ? loaded : outbox).take_due(1000)) {
            ga::drop_stood_down_commands(slice.commands, stood_down, slots);
            take(ga::apply_script_despawns(world, slice.commands));
            for (const auto& row : slice.commands) kept.emplace_back(row.issuer, row.verb);
        }
        const auto lives = [&](eawr::sim::EntityId id) { return static_cast<bool>(world.snapshot()->current_type(id)); };
        return std::tuple(std::move(kept), lives(20), lives(21), lives(31), world.canonical_state_bytes());
    };
    const auto played = run({}, false), taken = run({1}, false);
    expect(std::get<0>(played).size() == 5 && !std::get<1>(played) && !std::get<2>(played) && !std::get<3>(played), "every AI's commands run while the AIs play");
    const auto other = foc::ai::galactic_instance_base(1) + 5;
    expect(std::get<0>(taken) == std::vector<std::pair<std::uint64_t, std::string>>{{other, std::string(foc::verb_story_event)}, {other, std::string(foc::verb_despawn)}},
        "neither a story event nor a despawn of the taken faction's AI is left, the other AI's are");
    expect(std::get<1>(taken) && std::get<2>(taken) && !std::get<3>(taken), "the taken faction keeps its units");
    expect(run({1}, true) == taken, "a save of the planned slice drops the same commands");
}

void outbox_state() {
    const auto& A = ga::standard_async_schedule;
    ga::IntentOutbox outbox(A);
    std::size_t derived{};
    outbox.bind_hooks([&](gc::PlayerId, const Shadow::IntentRecord&) { ++derived; return ga::IntentHooks{}; });
    const auto start = outbox.begin_batch(40, {1000, 7});
    const auto sink = outbox.sink();
    const gc::GalacticSession::NativeProductionRequest production{2, 5, 9, f(3)};
    auto id = start.id; auto inv = start.invasion;
    const auto record = [&](Shadow::Intent request, int ids, int invasions) {
        Shadow::IntentRecord row{std::move(request), id, id + ids, inv, inv + invasions};
        id += ids; inv += invasions; return row;
    };
    outbox.begin_virtual_tick(1);
    sink(1, record(Shadow::FleetRequest{1, gc::MoveFleet{10, {1, 3}, {}}, true, {true, 77, gc::GalacticRejectReason::none}}, 0, 0));
    sink(1, record(Shadow::ControlRequest{Shadow::ControlRequest::Kind::actor_land, 1, 51, 3, false, 4, {false, 0, gc::GalacticRejectReason::unknown_subject}, true}, 0, 0));
    sink(1, record(Shadow::CashRequest{1, f(5), f(2), f(4)}, 0, 0));
    sink(2, record(Shadow::ForceRequest{std::make_shared<const Shadow::Force>(Shadow::Force{production, {}}), {41, 42}}, 2, 0));
    sink(2, record(Shadow::ProductionRequest{production, {gc::ProductionAdmission::allowed, 55, f(3)}}, 1, 0));
    sink(2, record(Shadow::FinishRequest{55, true, f(1)}, 0, 0));
    outbox.begin_virtual_tick(2);
    sink(3, record(Shadow::InvasionRequest{false, 3, 12, {61, 62}, false, {true, 8, true, gc::GalacticRejectReason::none}, 8}, 0, 1));
    sink(3, record(Shadow::JournalRequest{gc::NativeEffectKind::cash, {1, 2, 3}, gc::NativeEffectPhase::world_service}, 0, 0));
    sink(3, record(Shadow::OrbitRecheckRequest{3, 12}, 0, 0));
    {
        std::vector<eawr::script::authoritative::ScriptCommand> commands;
        eawr::script::authoritative::ScriptCommand command;
        command.tick = 41; command.issuer = 7; command.sequence = 3; command.verb = "Spawn";
        command.arguments = {eawr::script::authoritative::Value::text("Unit"), eawr::script::authoritative::Value{true},
            eawr::script::authoritative::Value{eawr::script::authoritative::Handle{2, 9}},
            eawr::script::authoritative::Value{eawr::script::authoritative::ValueList{eawr::script::authoritative::Value{}}}};
        commands.push_back(command);
        expect(outbox.add_commands(commands) && commands.empty(), "the open virtual tick keeps the commands");
    }
    outbox.end_batch();
    derived = 0;
    const auto bytes = take(ga::encode_outbox_state(outbox, 123));
    const auto again = take(ga::encode_outbox_state(outbox, 123));
    expect(bytes == again && take(ga::encode_outbox_state(outbox, 124)) != bytes, "the saved form is canonical and holds the batch counter");

    const auto decoded = take(ga::decode_outbox_state(bytes));
    expect(decoded.schedule == A && decoded.ai_ticks == 123 && decoded.frontier == outbox.frontier() && decoded.slices.size() == 2,
        "the header, the batch counter, the frontier and both slices survive");
    expect(decoded.slices[0].intents.size() == 6 && decoded.slices[1].intents.size() == 3 && decoded.slices[1].commands.size() == 1
        && decoded.slices[0].apply_tick == 70 && decoded.slices[1].apply_tick == 71, "intents, commands and apply ticks survive");
    ga::IntentOutbox loaded(A);
    loaded.bind_hooks([&](gc::PlayerId, const Shadow::IntentRecord&) { ++derived; return ga::IntentHooks{}; });
    expect(decoded.floor == 1000, "the lane floor survives");
    loaded.restore(decoded.frontier, decoded.floor, decoded.slices);
    expect(outbox.lane_invasion_floor() == start.invasion && loaded.lane_invasion_floor() == start.invasion,
        "the invasion floor is the lowest pending handle, the same after a load");
    expect(derived == 9, "every retained intent gets its hooks derived again on load");
    expect(take(ga::encode_outbox_state(loaded, 123)) == bytes, "a loaded outbox saves the same bytes");
    expect(loaded.pending_slices()[0].intents[3].player == 2
        && std::get<Shadow::ForceRequest>(loaded.pending_slices()[0].intents[3].record.request).actors == std::vector<eawr::sim::EntityId>({41, 42}),
        "a force intent keeps its request and actors");

    auto cut = bytes; cut.pop_back();
    expect(!ga::decode_outbox_state(cut), "a truncated state is refused");
    auto trailing = bytes; trailing.push_back(0);
    expect(!ga::decode_outbox_state(trailing), "trailing bytes are refused");
    auto wrong = bytes; wrong[0] = 9;
    expect(!ga::decode_outbox_state(wrong), "an unknown version is refused");
    auto timing = bytes; timing[8] = 31; // apply_delay 30 -> 31: the slice apply ticks no longer follow the schedule
    expect(!ga::decode_outbox_state(timing), "slice timing that differs from the schedule is refused");

    // Async step 3b: the same batch as a lane batch finished and not adopted yet. Its saved form reloads to the same bytes (hooks
    // derived again), and adopting it gives the outbox the batch built inline.
    ga::OutboxBatch::Contents finished{decoded.slices[0].snapshot_tick, decoded.frontier, decoded.floor, decoded.slices};
    const auto batch_bytes = take(ga::encode_outbox_batch(finished));
    auto batch_back = take(ga::decode_outbox_batch(batch_bytes, A));
    expect(batch_back.snapshot_tick == finished.snapshot_tick && batch_back.frontier == finished.frontier && batch_back.floor == 1000
        && batch_back.slices.size() == 2 && take(ga::encode_outbox_batch(batch_back)) == batch_bytes, "a finished batch saves and reloads");
    ga::OutboxBatch waiting(A);
    derived = 0;
    waiting.bind_hooks([&](gc::PlayerId, const Shadow::IntentRecord&) { ++derived; return ga::IntentHooks{}; });
    waiting.restore_closed(std::move(batch_back));
    expect(waiting.closed() && !waiting.open() && waiting.intents() == 9 && derived == 9 && waiting.holds_slice(finished.snapshot_tick, 2)
        && waiting.lowest_invasion() == start.invasion, "a reloaded finished batch is closed, holds its slices and derives its hooks");
    ga::IntentOutbox adopted(A);
    adopted.adopt(waiting.take());
    expect(!waiting.active() && take(ga::encode_outbox_state(adopted, 123)) == bytes, "adopting the finished batch gives the inline outbox");
    auto other_snapshot = batch_bytes; other_snapshot[0] ^= 1;
    expect(!ga::decode_outbox_batch(other_snapshot, A), "a slice of another snapshot tick is refused");
    auto batch_trailing = batch_bytes; batch_trailing.push_back(0);
    expect(!ga::decode_outbox_batch(batch_trailing, A), "trailing bytes after a finished batch are refused");
}

void deferred_lane() {
    const eawr::sim::InlineExecutor serial;
    const auto quiet = lane_run(serial, ga::standard_async_schedule, false);
    expect(quiet.discarded == quiet.before, "a discarded lane barrier leaves the live world untouched");
    expect(quiet.report.admitted == 5 && quiet.report.refused == 0 && quiet.report.stale == 0 && quiet.after != quiet.before,
        "the deferred slices commit all five fleet intents of two turns on an unchanged world");
    expect(quiet.lane_first == quiet.live_next + ga::async_identity_gap, "the lane identities start above the gap");

    const auto busy = lane_run(serial, ga::standard_async_schedule, true);
    expect(busy.report.admitted == 5 && busy.report.refused == 0 && busy.report.stale == 0,
        "identities the world allocated meanwhile stay below the lane's gap: nothing is refused");
    expect(busy.after != quiet.after, "the world's own work is part of the result");

    // The world reserves the lane range once the batch has ended: the sim allocates between two apply ticks and no
    // slice is refused, every slice is readmitted at its own identities.
    const auto bumped = lane_run(serial, ga::standard_async_schedule, false, true);
    expect(bumped.report.admitted == 5 && bumped.report.refused == 0 && bumped.report.stale == 0,
        "a reserved lane range: the sim allocates between slices and nothing is refused or stale");
    expect(bumped.reserved > bumped.lane_first && bumped.final_next == bumped.reserved + 1,
        "the world counter ends above the lane range plus the sim's one identity");
    expect(bumped.reservations >= 3, "the reservation and every rewind are journaled");
    expect(bumped.replay_matches, "replaying the journal reproduces the identities and the world of the rewind path");
    const auto reloaded = lane_run(serial, ga::standard_async_schedule, false, true, true);
    expect(reloaded.after == bumped.after && reloaded.report.outcomes == bumped.report.outcomes && reloaded.replay_matches,
        "pending slices saved and loaded in the middle of the window apply to the same world");
    for (const auto workers : lane_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto again = lane_run(executor, ga::standard_async_schedule, false, true);
        expect(again.after == bumped.after && again.report.outcomes == bumped.report.outcomes,
            "the reserved lane range gives the same world at " + std::to_string(workers) + " workers");
    }

    // Without the gap the world's allocation reaches the lane's first identity: a refusal, not a world error.
    const auto reached = lane_run(serial, ga::synchronous_reference_schedule, true);
    expect(reached.report.stale >= 1 && reached.report.refused >= reached.report.stale,
        "an intent the world's identities have reached is refused as stale");
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto again = lane_run(executor, ga::standard_async_schedule, true);
        expect(again.after == busy.after && again.report.outcomes == busy.report.outcomes,
            "the deferred commit gives the same world at " + std::to_string(workers) + " workers");
    }
}

// A readmitted span that ends exactly at the value the counter was rewound from closes the rewind: the flag must not stay set
// (a later reservation would be refused), and the journal must replay to the same world and flag.
void rewind_closes_at_counter() {
    const eawr::sim::InlineExecutor serial;
    const std::array<gc::PlayerId, 2> players{1, 2};
    auto world = take(gc::GalacticSession::create(native_control_fixture()));
    ga::IntentOutbox outbox(ga::standard_async_schedule);
    const auto start = outbox.begin_batch(100, {world.next_entity_id(), world.next_native_invasion_id()});
    {
        gc::GalacticSession::NativeBarrierOptions options;
        options.first_id = start.id; options.first_invasion = start.invasion; options.intent_sink = outbox.sink(); options.lane = true;
        auto barrier = take(world.begin_native_barrier(players, 64, std::move(options)));
        take(barrier->begin_players());
        outbox.begin_virtual_tick(1);
        take(barrier->select_player(1));
        expect(take(world.admit_native_fleet(1, gc::RemoveFleetMembers{10, {20}}, false)).admitted, "close: the lane removes a member");
        expect(take(world.admit_native_fleet(1, gc::CreateFleet{2, {20}, 0}, false)).admitted, "close: the lane creates a fleet");
        take(barrier->discard());
    }
    outbox.end_batch();
    // The world's counter sits exactly at the end of the last lane span (not at the end of the whole lane range).
    take(world.reserve_native_identity_frontier(world.next_entity_id(), start.id + 1));
    ga::IntentCommitOptions options; options.refuse_stale_identities = true; options.identity_floor = outbox.lane_floor();
    for (auto& slice : outbox.take_due(1000)) take(ga::commit_ordered_intents(world, std::move(slice.intents), serial, options));
    expect(world.next_entity_id() == start.id + 1, "close: the counter ends where it was reserved");
    expect(static_cast<bool>(world.reserve_native_identity_frontier(world.next_entity_id(), world.next_entity_id() + 4)),
        "close: a later identity reservation is not refused by a rewind flag left set");
    auto replay = take(gc::GalacticSession::from_replay(world.record()));
    take(replay.replay_native_barrier(serial));
    expect(replay.canonical_state_bytes() == world.canonical_state_bytes() && replay.next_entity_id() == world.next_entity_id(),
        "close: the journal replays to the same world");
}

// #10250: the lane creates a free force and a paid build, the world readmits them with its counter rewound to their
// identities, and a full replay of the journal (economic owners only, no AI) allocates the same ones.
void lane_creation_replays() {
    const eawr::sim::InlineExecutor serial;
    const std::array<gc::PlayerId, 2> players{1, 2};
    const auto special = commit_fixture().control->planets[1].special_control;
    const ga::NativeActions::Placement replay_placement = [&](const ga::ActionRequest&, const auto&, auto first) {
        return eawr::core::Result<Placement>::success(placement_at(first, special));
    };
    const auto run = [&](const eawr::sim::PartitionExecutor& executor) {
        auto world = take(gc::GalacticSession::create(commit_fixture()));
        world.set_native_production_handler([](const auto&) {
            return eawr::core::Result<gc::GalacticSession::NativeProductionPayment>::success(no_payment());
        });
        ga::IntentOutbox outbox(ga::standard_async_schedule);
        outbox.bind_hooks([&](gc::PlayerId, const Shadow::IntentRecord& record) {
            ga::IntentHooks hooks;
            if (ga::intent_kind(record) == ga::IntentKind::force)
                hooks.force_builder = [&](const auto&, auto first) {
                    return OptionalPlacement::success(placement_at(first, special));
                };
            return hooks;
        });
        const auto start = outbox.begin_batch(100, {world.next_entity_id(), world.next_native_invasion_id()});
        {
            gc::GalacticSession::NativeBarrierOptions options;
            options.first_id = start.id; options.first_invasion = start.invasion; options.intent_sink = outbox.sink(); options.lane = true;
            options.id_end = outbox.frontier().id; options.invasion_end = outbox.frontier().invasion;
            take(world.reserve_native_frontiers(world.next_entity_id(), options.id_end,
                world.next_native_invasion_id(), options.invasion_end));
            auto barrier = take(world.begin_native_barrier(players, 64, std::move(options)));
            take(barrier->begin_players());
            outbox.begin_virtual_tick(1);
            take(barrier->select_player(1));
            const auto made = take(world.create_native_force(force_request, [&](const auto&, auto first) {
                return eawr::core::Result<Placement>::success(placement_at(first, special));
            }));
            ga::ActionRequest magic; magic.kind = ga::ActionKind::magic; magic.player = force_request.player;
            magic.target = force_request.planet; magic.type = force_request.type;
            take(world.append_native_effect(gc::NativeEffectKind::magic, ga::economic_replay::magic(magic, made)));
            const auto build = take(world.admit_native_production(production_request, executor));
            expect(build.admission == gc::ProductionAdmission::allowed, "creation replay: the lane queues a build");
            take(world.append_native_effect(gc::NativeEffectKind::production,
                ga::economic_replay::production(production_request, build)));
            take(barrier->discard());
        }
        outbox.end_batch();
        ga::IntentCommitOptions options; options.refuse_stale_identities = true;
        options.identity_floor = outbox.lane_floor(); options.invasion_floor = outbox.lane_invasion_floor();
        std::size_t admitted{}, journaled{};
        for (auto& slice : outbox.take_due(1000)) {
            const auto report = take(ga::commit_ordered_intents(world, std::move(slice.intents), executor, options));
            admitted += report.admitted; journaled += report.journaled;
        }
        expect(admitted == 2 && journaled == 2, "creation replay: the world admits both creations and journals both rows");
        auto replay = take(gc::GalacticSession::from_replay(world.record()));
        ga::NativeActions::bind_economic_replay_owners(replay, replay_placement);
        const auto replayed = replay.replay_native_barrier(executor);
        expect(static_cast<bool>(replayed), "creation replay: " + (replayed ? std::string("replays") : replayed.error().message));
        expect(replay.canonical_state_bytes() == world.canonical_state_bytes() && replay.next_entity_id() == world.next_entity_id(),
            "creation replay: the journal replays to the same world and identity counter");
        return world.canonical_state_bytes();
    };
    const auto reference = run(serial);
    for (const auto workers : lane_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(run(executor) == reference, "creation replay: the same world at " + std::to_string(workers) + " workers");
    }
}

ga::NativeActions::Placement hero_plan_placement(const gc::GalacticSetup& setup) {
    return [special = setup.control->planets[1].special_control](const ga::ActionRequest& action, const auto&, auto first) {
        auto result = placement_at(first, special);
        result.structures.front().type = action.type;
        result.originals.front().original_type = result.originals.front().current_type = action.type;
        return eawr::core::Result<Placement>::success(std::move(result));
    };
}

void leader_creation_with_cash_replays() {
    using eawr::campaign::GameSession;
    namespace auth = eawr::script::authoritative;
    namespace foc = eawr::script::foc;
    auto config = commit_fixture();
    auto& victory = config.victory.emplace();
    victory.context.players = {{1, "First", false, true, false, true}, {2, "Second"}, {3, "Third"}};
    auto& owner = victory.context.players.front();
    owner.leader_company = owner.leader_unit_type = 3;
    owner.leader_unit = "Leader";
    for (const auto& planet : config.control->planets) victory.context.planets.push_back({planet.planet, planet.type});
    gc::GalacticVictoryCondition credits;
    credits.kind = gc::VictoryKind::credits; credits.player = 1; credits.parameters.credits = 150;
    victory.installed.push_back(credits);
    const auto place = hero_plan_placement(config);
    for (const bool waiting : {true, false}) {
        std::vector<std::uint8_t> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto live = take(GameSession::create(config));
            if (waiting) {
                gc::HeroDefeat defeat; defeat.named = true; defeat.id = 40; defeat.owner = 1;
                defeat.type = defeat.respawn_type = 3; defeat.planet = 2; defeat.seconds = f(1);
                expect(take(live.schedule_hero_defeat(defeat, executor)).scheduled, "the plan's leader awaits return");
                const auto& rows = live.galaxy().snapshot()->victory()->context.leaders;
                expect(rows.size() == 1 && rows.front().scheduled_return, "victory sees the pending leader before creation");
            }
            const auto before = take(live.save_return_state());
            const auto first = live.galaxy().next_entity_id();
            take(live.configure_native_replay_owners([&](gc::GalacticSession& world) {
                auto funding = std::make_shared<foc::ai::GalacticFunding>();
                foc::ai::EvaluatedFundingTemplate policy; policy.equations = {{1, f(1)}};
                take(funding->initialize(1, std::span(&policy, 1), world.snapshot()->player_economy()->players.front().credits));
                ga::NativeActions actions(world, funding, place, {{1, f(1)}}, {}, &executor);
                auto host = actions.immediate_host([&](const auto& action, const auto&, auto id) {
                    return place(action, *world.snapshot(), id);
                }, 8);
                auto batch = take(host->capture());
                const auth::Value player{auth::Handle{foc::handle_player, 1}};
                const auth::Value planet{auth::Handle{foc::handle_game_object, 2}};
                const auth::Value type{auth::Handle{foc::handle_type, 3}};
                if (waiting)
                    take(batch->apply("galactic.magic_force", {player, planet, auth::Value{auth::ValueList{type}}}));
                else
                    take(batch->apply("galactic.spawn_unit", {player, planet, type}));
                take(batch->apply("galactic.give_money", {player, auth::Value::number(ga::Number(50))}));
                return host->publish(std::move(batch));
            }));
            auto replay = take(GameSession::from_replay(live.record()));
            take(replay.restore_return_state(before));
            take(replay.configure_native_replay_owners([&](gc::GalacticSession& world) {
                ga::NativeActions::bind_economic_replay_owners(world, place);
                return eawr::core::Result<void>::success();
            }));
            take(replay.finish_native_reconstruction(executor));
            for (const auto* game : {&live, &replay}) {
                const auto snapshot = game->galaxy().snapshot();
                const auto& state = snapshot->victory().value();
                const auto& rows = state.context.leaders;
                expect(game->return_state().heroes.empty() && rows.size() == 1 && !rows.front().scheduled_return
                    && rows.front().object == first, "only the newly active leader counts immediately after payment");
                expect(snapshot->player_economy()->players.front().credits == f(150) && state.pending
                    && state.pending->kind == gc::VictoryKind::credits, "the same batch still registers credit victory");
                const auto bytes = game->galaxy().canonical_state_bytes();
                if (reference.empty()) reference = bytes;
                expect(bytes == reference, "leader and cash state agrees in live play and replay at every worker count");
            }
        }
    }
}

void legacy_plan_creation_replays() {
    using eawr::campaign::GameSession;
    const auto setup = commit_fixture();
    const auto place = hero_plan_placement(setup);
    ga::ActionRequest request; request.kind = ga::ActionKind::magic;
    request.player = 1; request.target = 2; request.type = 3;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto live = take(GameSession::create(setup));
        gc::HeroDefeat defeat; defeat.named = true; defeat.id = 40; defeat.owner = request.player;
        defeat.type = defeat.respawn_type = request.type; defeat.planet = request.target; defeat.seconds = f(1);
        expect(take(live.schedule_hero_defeat(defeat, executor)).scheduled, "the legacy plan's hero is waiting to return");
        const auto pending = take(live.save_return_state());
        // Before bit 62, a plan announced construction but neither its request nor its journal entry cancelled returns.
        take(live.configure_native_replay_owners([&](gc::GalacticSession& world) {
            const gc::GalacticSession::NativeAuthorScope author(world, {gc::NativeWriter::ai, 0});
            const auto made = take(world.create_native_force({request.player, request.target, request.type, {}},
                [&](const auto& snapshot, auto first) {
                    auto placed = place(request, snapshot, first);
                    if (placed) placed.value().announce_construction = true;
                    return placed;
                }));
            expect(made.size() == 1, "the legacy plan creates one hero");
            return world.append_native_effect(gc::NativeEffectKind::magic, ga::economic_replay::magic(request, made, true, false));
        }));
        std::array<std::string, 3> hashes;
        for (auto& hash : hashes) {
            hash = take(live.step(executor)).state_hash.get();
            expect(!hash.empty() && take(live.save_return_state()) == pending, "the legacy game keeps the pending return");
        }
        const auto recording = take(gc::parse_replay(take(gc::write_replay(live.record()))));
        constexpr auto count_high_byte = 5 * sizeof(std::uint64_t) - 1;
        expect(recording.native_effects.at(0).payload.at(count_high_byte) == (ga::economic_replay::magic_announces >> 56),
            "only the story announcement is set in the legacy actor count");
        auto replay = take(GameSession::from_replay(recording));
        take(replay.restore_return_state(pending));
        take(replay.configure_native_replay_owners([&](gc::GalacticSession& world) {
            ga::NativeActions::bind_economic_replay_owners(world, place);
            return eawr::core::Result<void>::success();
        }));
        for (const auto& hash : hashes) {
            expect(take(replay.step(executor)).state_hash.get() == hash, "the legacy plan replay matches each live step");
            expect(take(replay.save_return_state()) == pending, "playback without bit 62 keeps the pending return");
        }
    }
}

// The defeat is supplied by the campaign in all three runs. Only the creation goes through the native journal.
void magic_cancels_named_return() {
    using eawr::campaign::GameSession;
    namespace ck = eawr::checkpoint;
    const auto setup = commit_fixture();
    ga::ActionRequest request; request.kind = ga::ActionKind::magic;
    request.player = 1; request.target = 2; request.type = 3;
    const auto place = hero_plan_placement(setup);
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool scripted : {false, true}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto live = take(GameSession::create(setup));
        gc::HeroDefeat defeat; defeat.named = true; defeat.id = 40; defeat.owner = request.player;
        defeat.type = defeat.respawn_type = request.type; defeat.planet = request.target;
        expect(take(live.schedule_hero_defeat(defeat, executor)).scheduled, "named hero waits for the next return service");
        defeat.id = 41; defeat.owner = 3; defeat.planet = 3;
        expect(take(live.schedule_hero_defeat(defeat, executor)).scheduled, "another player waits for the same type");
        defeat.id = 42; defeat.named = false; defeat.structure = 1; defeat.owned_structures = 1;
        expect(take(live.schedule_hero_defeat(defeat, executor)).scheduled, "a structure also supplies this type");
        const auto pending = take(live.save_return_state());
        const auto identities = ck::game_identities(live.galaxy().setup());
        const auto bytes = take(ck::save_game_checkpoint(live, identities));
        auto loaded = take(ck::load_game_checkpoint(bytes, identities, {}, executor));
        for (auto* game : {&live, &loaded.session}) {
            expect(take(game->save_return_state()) == pending, "the checkpoint keeps all pending returns");
            take(game->configure_native_replay_owners([&](gc::GalacticSession& world) {
                ga::NativeActions actions(world, {}, place, {}, {}, &executor);
                if (scripted) {
                    namespace auth = eawr::script::authoritative;
                    namespace foc = eawr::script::foc;
                    auto host = actions.immediate_host([&](const auto& action, const auto&, auto first) {
                        return place(action, *world.snapshot(), first);
                    }, 8);
                    auto batch = take(host->capture());
                    const auto made = take(batch->apply("galactic.spawn_unit", {auth::Value{auth::Handle{foc::handle_player, request.player}},
                        auth::Value{auth::Handle{foc::handle_game_object, request.target}}, auth::Value{auth::Handle{foc::handle_type, request.type}}}));
                    expect(made.size() == 1, "the AI script receives its spawned hero");
                    take(host->publish(std::move(batch)));
                } else expect(take(actions.admit(request)).admitted, "the plan creates its named hero");
                return eawr::core::Result<void>::success();
            }));
        }
        const auto recording = live.record();
        expect(recording.native_effects.size() == 1 && recording.native_effects.front().kind == gc::NativeEffectKind::magic,
            "both creation paths use one magic entry");
        auto replay = take(GameSession::from_replay(recording));
        take(replay.restore_return_state(pending));
        take(replay.configure_native_replay_owners([&](gc::GalacticSession& world) {
            ga::NativeActions::bind_economic_replay_owners(world, place);
            return eawr::core::Result<void>::success();
        }));
        take(replay.finish_native_reconstruction(executor));
        for (auto* game : {&live, &loaded.session, &replay}) {
            if (scripted) {
                expect(take(game->save_return_state()) == pending, "Spawn_Unit preserves every pending return in live play and replay");
                continue;
            }
            const auto& returns = game->return_state().heroes;
            expect(returns.empty(), "the plan cancels every return of this type, including another player's and a structure's");
            std::vector<gc::PlayerId> placed;
            game->set_hero_placement([&](const auto& hero, auto) {
                placed.push_back(hero.owner);
                return eawr::core::Result<bool>::success(true);
            });
            take(game->step(executor));
            expect(placed.empty(), "no player receives a second hero at the return service");
            const auto actors = game->galaxy().snapshot()->commissioned_originals();
            expect(std::count_if(actors.begin(), actors.end(), [&](const auto& actor) {
                return actor.owner == request.player && actor.original_type == request.type;
            }) == 1, "one hero remains after the return service");
        }
    }
}

// A window owns a fixed identity block: allocating past its end refuses the command, deterministically, and the world stays usable.
struct BlockRun { bool first{}, second{}, third{}; std::vector<std::uint8_t> after; eawr::sim::EntityId live_after_window{}, end{}; };
BlockRun block_run() {
    const std::array<gc::PlayerId, 2> players{1, 2};
    BlockRun run;
    auto world = take(gc::GalacticSession::create(native_control_fixture()));
    ga::IntentOutbox outbox(ga::standard_async_schedule);
    const auto start = outbox.begin_batch(100, {world.next_entity_id(), world.next_native_invasion_id()});
    gc::GalacticSession::NativeBarrierOptions options;
    options.first_id = start.id; options.first_invasion = start.invasion; options.intent_sink = outbox.sink(); options.lane = true;
    options.id_end = start.id + 2; options.invasion_end = start.invasion + 2; // room for exactly two identities
    run.end = options.id_end;
    take(world.reserve_native_identity_frontier(world.next_entity_id(), run.end));
    auto barrier = take(world.begin_native_barrier(players, 64, std::move(options)));
    take(barrier->begin_players());
    outbox.begin_virtual_tick(1);
    take(barrier->select_player(1));
    expect(take(world.admit_native_fleet(1, gc::RemoveFleetMembers{10, {20, 21, 31}}, false)).admitted, "block: detach player 1 members");
    run.first = take(world.admit_native_fleet(1, gc::CreateFleet{2, {20}, 0}, false)).admitted;
    run.second = take(world.admit_native_fleet(1, gc::CreateFleet{2, {21}, 0}, false)).admitted;
    take(barrier->select_player(2));
    expect(take(world.admit_native_fleet(2, gc::RemoveFleetMembers{11, {22}}, false)).admitted, "block: detach player 2 member");
    run.third = take(world.admit_native_fleet(2, gc::CreateFleet{3, {22}, 0}, false)).admitted;
    take(barrier->discard());
    outbox.end_batch();
    run.live_after_window = world.next_entity_id();
    run.after = world.canonical_state_bytes();
    return run;
}

// The invasion block: a window reserves its invasion handles at its start too, so a human invasion between the window and the
// slice's apply tick takes a handle above the block, and the AI invasion is still readmitted at its own lane handle.
struct InvasionRun {
    ga::IntentCommitReport report;
    std::vector<std::uint8_t> after;
    std::uint64_t lane_handle{}, block_end{}, human_handle{}, final_next{};
    bool reserved{}, replay_matches{}, lane_held{}, human_held{}, held_after_apply{};
    gc::PlayerId segment{}, orderer{}; bool refused_by_overlay{};
};
InvasionRun invasion_block_run(const eawr::sim::PartitionExecutor& executor, bool reload, std::vector<gc::PlayerId> stood_down = {},
    bool shared = false) {
    const std::array<gc::PlayerId, 2> players{1, 2};
    InvasionRun run;
    auto config = native_control_fixture(); config.control->planets[1].ground_base.owner = 2;
    auto world = take(gc::GalacticSession::create(config)); world.enable_native_invasions(true);
    ga::IntentOutbox outbox(ga::standard_async_schedule);
    const auto start = outbox.begin_batch(100, {world.next_entity_id(), world.next_native_invasion_id()});
    run.lane_handle = start.invasion; run.block_end = outbox.frontier().invasion;
    {
        gc::GalacticSession::NativeBarrierOptions options;
        options.first_id = start.id; options.first_invasion = start.invasion; options.intent_sink = outbox.sink(); options.lane = true;
        options.id_end = outbox.frontier().id; options.invasion_end = outbox.frontier().invasion;
        take(world.reserve_native_frontiers(world.next_entity_id(), options.id_end, world.next_native_invasion_id(), options.invasion_end));
        auto barrier = take(world.begin_native_barrier(players, 64, std::move(options)));
        take(barrier->begin_players());
        outbox.begin_virtual_tick(1);
        // `shared`: the shared script phase after player 2's turn. Player 1's request then sits in an intent of player 2.
        take(barrier->select_player(shared ? 2 : 1));
        if (shared) take(barrier->begin_tail());
        const std::array<eawr::sim::EntityId, 1> lane_transports{31};
        const auto staged = take(world.admit_native_invasion(1, 10, lane_transports, false));
        expect(staged.admitted && staged.request == run.lane_handle, "invasion block: the lane invasion takes the block's first handle");
        take(barrier->discard());
    }
    outbox.end_batch();
    run.reserved = world.next_native_invasion_id() == run.block_end;
    // A human invasion between the window and the apply tick.
    const std::array<eawr::sim::EntityId, 1> human_transports{21};
    const auto human = take(world.admit_native_invasion(1, 10, human_transports, false));
    expect(human.admitted, "invasion block: the human invasion is admitted");
    run.human_handle = human.request;
    ga::IntentOutbox reloaded(ga::standard_async_schedule);
    ga::IntentOutbox* pending = &outbox;
    if (reload) {
        auto decoded = take(ga::decode_outbox_state(take(ga::encode_outbox_state(outbox, 0))));
        reloaded.restore(decoded.frontier, decoded.floor, std::move(decoded.slices));
        pending = &reloaded;
    }
    ga::IntentCommitOptions options; options.refuse_stale_identities = true;
    options.identity_floor = pending->lane_floor(); options.invasion_floor = pending->lane_invasion_floor(); options.stood_down = std::move(stood_down);
    run.lane_held = pending->holds_invasion(run.lane_handle); run.human_held = pending->holds_invasion(run.human_handle);
    for (auto& slice : pending->take_due(1000)) {
        for (const auto& intent : slice.intents) if (ga::intent_kind(intent.record) == ga::IntentKind::invasion) {
            run.segment = intent.player; run.orderer = ga::ordering_player(intent);
            run.refused_by_overlay = ga::slice_step_refused(world, intent, options); // the question the window overlay asks
        }
        auto committed = take(ga::commit_ordered_intents(world, std::move(slice.intents), executor, options));
        run.report.admitted += committed.admitted; run.report.refused += committed.refused; run.report.stale += committed.stale;
        run.report.outcomes.insert(run.report.outcomes.end(), committed.outcomes.begin(), committed.outcomes.end());
    }
    run.held_after_apply = pending->holds_invasion(run.lane_handle);
    run.after = world.canonical_state_bytes();
    run.final_next = world.next_native_invasion_id();
    auto replay = take(gc::GalacticSession::from_replay(world.record()));
    ga::NativeActions::bind_economic_replay_owners(replay);
    take(replay.replay_native_barrier(executor));
    run.replay_matches = replay.canonical_state_bytes() == run.after && replay.next_native_invasion_id() == run.final_next;
    return run;
}

void invasion_block() {
    const eawr::sim::InlineExecutor serial;
    const auto run = invasion_block_run(serial, false);
    expect(run.reserved, "the world invasion counter is reserved to the block end when the window begins");
    expect(run.human_handle == run.block_end, "a human invasion between the window and its apply lands above the lane block");
    // The world counter already stands at the block end, so only the outbox can say the lane handle is pending (goal-state check).
    expect(run.lane_held && !run.human_held && !run.held_after_apply,
        "the outbox holds the lane invasion handle until its slice applies, and never the human's");
    // The lane may also hand over non-allocating records (journal, finish); only the invasion intent is judged here.
    std::size_t invasions{};
    const ga::IntentOutcome* invasion{};
    for (const auto& outcome : run.report.outcomes)
        if (outcome.kind == ga::IntentKind::invasion) { ++invasions; invasion = &outcome; }
    const auto described = "outcomes=" + std::to_string(run.report.outcomes.size()) + " invasions=" + std::to_string(invasions)
        + " stale=" + std::to_string(run.report.stale) + " fate=" + std::to_string(invasion ? static_cast<int>(invasion->fate) : -1)
        + " reason=" + std::to_string(invasion ? static_cast<int>(invasion->reason) : -1)
        + " request=" + std::to_string(invasion ? invasion->request : 0) + " lane=" + std::to_string(run.lane_handle)
        + " human=" + std::to_string(run.human_handle) + " end=" + std::to_string(run.block_end);
    expect(invasions == 1 && run.report.stale == 0 && invasion->fate == ga::IntentFate::admitted && invasion->request == run.lane_handle,
        "the AI invasion is readmitted at its own lane handle, not refused as stale (" + described + ")");
    expect(run.final_next == run.block_end + 1, "the world invasion counter returns above the human's handle");
    expect(run.replay_matches, "the journal replays the reservation, the rewind and the return to the same world");
    const auto reloaded = invasion_block_run(serial, true);
    expect(reloaded.after == run.after && reloaded.report.outcomes == run.report.outcomes && reloaded.replay_matches
        && reloaded.lane_held && !reloaded.human_held && !reloaded.held_after_apply,
        "the pending invasion saved and loaded in the middle of the window applies to the same world");
    for (const auto workers : lane_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto again = invasion_block_run(executor, false);
        expect(again.after == run.after && again.report.outcomes == run.report.outcomes,
            "the invasion block gives the same world at " + std::to_string(workers) + " workers");
    }
}

// WGS-P10: a human took the faction over between the window and the apply tick. What the faction's AI ordered is refused (not as
// stale), the world is the one without it, and another player's stand-down changes nothing. The same holds for an order given in the
// shared script phase, whose intent belongs to the player selected last (2) and not to the one who ordered (1).
void stood_down_player() {
    for (const bool shared : {false, true}) {
        const std::string what = shared ? "in the shared phase: " : "in the player's own turn: ";
        const eawr::sim::InlineExecutor serial;
        const auto played = invasion_block_run(serial, false, {}, shared);
        const auto taken = invasion_block_run(serial, false, {1}, shared);
        const auto other = invasion_block_run(serial, false, {2}, shared);
        const auto invasion = [](const auto& run) {
            const auto found = std::find_if(run.report.outcomes.begin(), run.report.outcomes.end(),
                [](const auto& outcome) { return outcome.kind == ga::IntentKind::invasion; });
            return found == run.report.outcomes.end() ? ga::IntentOutcome{} : *found;
        };
        expect(played.segment == (shared ? 2U : 1U) && played.orderer == 1, what + "player 1 orders, whoever's intent holds it");
        expect(invasion(played).fate == ga::IntentFate::admitted && invasion(taken).fate == ga::IntentFate::refused
            && !invasion(taken).stale_identity && taken.report.stale == 0 && taken.report.admitted + 1 == played.report.admitted,
            what + "an order the AI gave before a human took its faction is refused, not applied and not counted as stale");
        expect(!played.refused_by_overlay && taken.refused_by_overlay && !other.refused_by_overlay, what + "the window overlay leaves out the same order");
        expect(taken.after != played.after && taken.replay_matches && !taken.held_after_apply, what + "the refused order leaves a world the journal replays");
        expect(other.after == played.after && other.report.outcomes == played.report.outcomes && other.replay_matches,
            what + "another player's stand-down changes nothing");
        for (const auto* run : {&taken, &other}) {
            const std::vector<gc::PlayerId> players{run == &taken ? 1U : 2U};
            const auto reloaded = invasion_block_run(serial, true, players, shared);
            expect(reloaded.after == run->after && reloaded.report.outcomes == run->report.outcomes && reloaded.segment == run->segment,
                what + "a save in the middle of the window decides the same");
            for (const auto workers : lane_worker_counts()) {
                const eawr::platform::ThreadWorkerAdapter executor(workers);
                const auto again = invasion_block_run(executor, false, players, shared);
                expect(again.after == run->after && again.report.outcomes == run->report.outcomes,
                    what + "the same world at " + std::to_string(workers) + " workers");
            }
        }
    }
}

// A landing or launch and a fleet order of player 1 in the shared phase after player 2's turn (what a plan's script commands and a freestore
// move make there): player 1's takeover refuses both, player 2's neither.
void stood_down_shared_phase_orders() {
    const std::array<gc::PlayerId, 2> players{1, 2};
    struct Result { std::vector<std::uint8_t> after; std::vector<ga::IntentOutcome> orders; bool overlay_agrees{true}, of_player_2{true}; };
    const auto run = [&](const eawr::sim::PartitionExecutor& executor, const bool reload, const std::vector<gc::PlayerId>& stood_down) {
        Result result;
        auto world = take(gc::GalacticSession::create(commit_fixture()));
        ga::IntentOutbox outbox(ga::standard_async_schedule);
        const auto start = outbox.begin_batch(100, {world.next_entity_id(), world.next_native_invasion_id()});
        {
            gc::GalacticSession::NativeBarrierOptions options;
            options.first_id = start.id; options.first_invasion = start.invasion; options.intent_sink = outbox.sink(); options.lane = true;
            options.id_end = outbox.frontier().id; options.invasion_end = outbox.frontier().invasion;
            take(world.reserve_native_frontiers(world.next_entity_id(), options.id_end, world.next_native_invasion_id(), options.invasion_end));
            auto barrier = take(world.begin_native_barrier(players, 64, std::move(options)));
            take(barrier->begin_players());
            outbox.begin_virtual_tick(1);
            take(barrier->select_player(2)); take(barrier->begin_tail());
            expect(take(world.launch_native_transport(1, 51, 10)).admitted, "shared phase: player 1's transport launches");
            expect(take(world.admit_native_fleet(1, gc::RemoveFleetMembers{10, {31}}, false)).admitted, "shared phase: player 1's fleet order is admitted");
            take(barrier->discard());
        }
        outbox.end_batch();
        if (reload) {
            auto decoded = take(ga::decode_outbox_state(take(ga::encode_outbox_state(outbox, 0))));
            outbox.restore(decoded.frontier, decoded.floor, std::move(decoded.slices));
        }
        ga::IntentCommitOptions options; options.refuse_stale_identities = true;
        options.identity_floor = outbox.lane_floor(); options.invasion_floor = outbox.lane_invasion_floor(); options.stood_down = stood_down;
        const auto ordered = [](const ga::IntentKind kind) { return kind == ga::IntentKind::control || kind == ga::IntentKind::fleet; };
        for (auto& slice : outbox.take_due(1000)) {
            for (const auto& intent : slice.intents) if (ordered(ga::intent_kind(intent.record))) {
                result.of_player_2 = result.of_player_2 && intent.player == 2 && ga::ordering_player(intent) == 1;
                result.overlay_agrees = result.overlay_agrees && ga::slice_step_refused(world, intent, options) == (stood_down == std::vector<gc::PlayerId>{1});
            }
            for (auto& outcome : take(ga::commit_ordered_intents(world, std::move(slice.intents), executor, options)).outcomes)
                if (ordered(outcome.kind)) result.orders.push_back(std::move(outcome));
        }
        result.after = world.canonical_state_bytes();
        return result;
    };
    const eawr::sim::InlineExecutor serial;
    const auto played = run(serial, false, {});
    for (const gc::PlayerId taken : {1U, 2U}) {
        const auto what = "shared phase, player " + std::to_string(taken) + " taken: ";
        const auto wanted = taken == 1 ? ga::IntentFate::refused : ga::IntentFate::admitted;
        const auto first = run(serial, false, {taken});
        expect(first.orders.size() == 2 && first.orders[0].kind == ga::IntentKind::control && first.orders[1].kind == ga::IntentKind::fleet
            && std::all_of(first.orders.begin(), first.orders.end(), [&](const auto& row) { return row.fate == wanted && !row.stale_identity; }),
            what + (taken == 1 ? "both orders are refused" : "both orders are carried out"));
        expect(first.of_player_2 && first.overlay_agrees && (first.after == played.after) == (taken == 2), what + "the overlay and the world agree");
        const auto reloaded = run(serial, true, {taken});
        expect(reloaded.after == first.after && reloaded.orders == first.orders, what + "a save in between changes nothing");
        for (const auto workers : lane_worker_counts()) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            const auto again = run(executor, false, {taken});
            expect(again.after == first.after && again.orders == first.orders, what + "the same at " + std::to_string(workers) + " workers");
        }
    }
}

// Every kind of request that names a player: the one it names counts, not the one whose intent holds it. Records that settle something
// are never refused for a takeover.
void ordering_players() {
    const auto world = take(gc::GalacticSession::create(native_control_fixture()));
    const auto force = std::make_shared<const Shadow::Force>(Shadow::Force{force_request, {}});
    const auto check = [&](Shadow::Intent request, const bool order, const gc::PlayerId named, const char* what) {
        const ga::PlayerIntent intent{2, ga::IntentRecord{std::move(request), 100, 100, 1, 1}, {}};
        ga::IntentCommitOptions one, two; one.stood_down = {1}; two.stood_down = {2};
        expect(ga::ordering_player(intent) == named && ga::slice_step_refused(world, intent, one) == order && !ga::slice_step_refused(world, intent, two), what);
    };
    check(Shadow::FleetRequest{1, gc::MergeFleets{10, 11}, false, {}}, true, 1, "a fleet request belongs to the player it names");
    check(Shadow::ControlRequest{Shadow::ControlRequest::Kind::fleet_land, 1, 10, 0, false, {}, {}, false}, true, 1, "a control request too");
    check(Shadow::InvasionRequest{false, 1, 10, {}, false, {}, 0}, true, 1, "an invasion too");
    check(Shadow::ProductionRequest{production_request, {}}, true, 1, "a production request too");
    check(Shadow::ForceRequest{force, {}}, true, 1, "a created force too");
    check(Shadow::CashRequest{1, f(1), f(1), f(1)}, false, 1, "a payment is settled whoever was taken");
    check(Shadow::OrbitRecheckRequest{1, 10}, false, 1, "an orbit recheck too");
    check(Shadow::InvasionRequest{true, 0, 0, {}, false, {}, 1}, false, 2, "a release names no player and is settled");
    check(Shadow::FinishRequest{5, false, f(1)}, false, 2, "a finish too");
    check(Shadow::JournalRequest{gc::NativeEffectKind::launch, {1}, gc::NativeEffectPhase::barrier}, false, 2, "a journal row too");
}

void identity_block_exhaustion() {
    const auto a = block_run(); const auto b = block_run();
    expect(a.first && a.second && !a.third, "the window takes identities up to the end of its block and refuses the next command");
    expect(a.live_after_window == a.end, "the world counter was reserved to the block end when the window began");
    expect(a.first == b.first && a.second == b.second && a.third == b.third && a.after == b.after, "block exhaustion is deterministic");
}

// The window overlay (T2): a lane window starts from the world plus the still-pending slices of earlier windows, so a decision that
// a pending slice already consumed is refused by the lane itself instead of being admitted and refused at the real apply.
struct OverlayWindow {
    bool second_admitted{}, player2_admitted{}, create_admitted{}, fresh_admitted{}; std::size_t records{}, replayed{}, refused{};
};
OverlayWindow overlay_window(const eawr::sim::PartitionExecutor& executor, bool with_overlay, bool reload = false) {
    const std::array<gc::PlayerId, 2> players{1, 2};
    OverlayWindow out;
    auto world = take(gc::GalacticSession::create(native_control_fixture()));
    ga::IntentOutbox outbox(ga::standard_async_schedule);
    {   // Window 1 removes member 20 of fleet 10.
        const auto start = outbox.begin_batch(100, {world.next_entity_id(), world.next_native_invasion_id()});
        gc::GalacticSession::NativeBarrierOptions options;
        options.first_id = start.id; options.first_invasion = start.invasion; options.intent_sink = outbox.sink(); options.lane = true;
        auto barrier = take(world.begin_native_barrier(players, 64, std::move(options)));
        take(barrier->begin_players());
        outbox.begin_virtual_tick(1);
        take(barrier->select_player(1));
        expect(take(world.admit_native_fleet(1, gc::RemoveFleetMembers{10, {20}}, false)).admitted, "window 1 removes a member");
        take(barrier->select_player(2));
        expect(take(world.admit_native_fleet(2, gc::RemoveFleetMembers{11, {22}}, false)).admitted, "window 1: player 2 removes its own member");
        take(barrier->begin_tail());
        take(barrier->discard());
        outbox.end_batch();
    }
    // Case (f): the pending slices go through their saved form (a save in the middle of the window) before the overlay is built.
    ga::IntentOutbox reloaded(ga::standard_async_schedule);
    ga::IntentOutbox* pending = &outbox;
    if (reload) {
        auto decoded = take(ga::decode_outbox_state(take(ga::encode_outbox_state(outbox, 0))));
        reloaded.restore(decoded.frontier, decoded.floor, std::move(decoded.slices));
        pending = &reloaded;
    }
    std::optional<gc::GalacticSession::NativeActionShadow> overlay;
    if (with_overlay) {
        ga::IntentCommitOptions commit; commit.refuse_stale_identities = true; commit.identity_floor = pending->lane_floor();
        std::vector<gc::GalacticSession::NativeOverlayRecord> records;
        for (const auto& slice : pending->pending_slices())
            for (const auto& step : ga::plan_slice(slice.intents)) {
                if (ga::slice_step_stale(world, step.intent->record, commit)) continue;
                records.push_back({step.intent->player, &step.intent->record});
            }
        gc::GalacticSession::NativeOverlayStats stats;
        overlay.emplace(take(world.build_native_overlay(1, records, executor, stats)));
        out.records = stats.records; out.replayed = stats.replayed; out.refused = stats.refused;
    }
    {   // Window 2 tries the same removal over the same world.
        const auto start = outbox.begin_batch(115, {world.next_entity_id(), world.next_native_invasion_id()});
        gc::GalacticSession::NativeBarrierOptions options;
        options.first_id = start.id; options.first_invasion = start.invasion; options.intent_sink = outbox.sink(); options.lane = true;
        options.overlay = std::move(overlay);
        auto barrier = take(world.begin_native_barrier(players, 64, std::move(options)));
        take(barrier->begin_players());
        outbox.begin_virtual_tick(1);
        take(barrier->select_player(1));
        auto again = world.admit_native_fleet(1, gc::RemoveFleetMembers{10, {20}}, false);
        out.second_admitted = again && again.value().admitted;
        // T3 (the lost-actor pattern): the freed member is seen as freed (creation from it differs), and a refusal leaves nothing:
        // a different member of the same fleet is still free (case (c)).
        auto created = world.admit_native_fleet(1, gc::CreateFleet{2, {20}, 0}, false);
        out.create_admitted = created && created.value().admitted;
        auto fresh = world.admit_native_fleet(1, gc::RemoveFleetMembers{10, {21}}, false);
        out.fresh_admitted = fresh && fresh.value().admitted;
        // Mixed players on one overlay chain (the b19-b21 launch-layer regression): player 2's consumed member.
        take(barrier->select_player(2));
        auto other = world.admit_native_fleet(2, gc::RemoveFleetMembers{11, {22}}, false);
        out.player2_admitted = other && other.value().admitted;
        take(barrier->discard());
        outbox.abandon_batch();
    }
    return out;
}

void overlay_stale_fleet() {
    const eawr::sim::InlineExecutor serial;
    const auto bare = overlay_window(serial, false);
    expect(bare.second_admitted, "negative control: without the overlay the lane re-admits a removal a pending slice already made");
    const auto overlaid = overlay_window(serial, true);
    expect(overlaid.records >= 1 && overlaid.replayed >= 1, "the overlay replays the pending record(s): records=" + std::to_string(overlaid.records) + " replayed=" + std::to_string(overlaid.replayed));
    expect(!overlaid.second_admitted, "with the overlay the lane refuses the removal itself");
    // T3 finding (b29): creating a fleet from the freed member is admitted with and without the overlay (the member is free in both),
    // so only the removal and the second player are decisive; create_admitted is kept to show the refusal path leaves it usable.
    expect(bare.player2_admitted && !overlaid.player2_admitted, "the second player's pending removal is part of the overlay (mixed players on one chain)");
    expect(bare.fresh_admitted && overlaid.fresh_admitted, "a refusal leaves no rows: an untouched member is still removable");
    expect(overlaid.refused == 0, "every pending record replays");
    const auto saved = overlay_window(serial, true, true);
    expect(saved.second_admitted == overlaid.second_admitted && saved.create_admitted == overlaid.create_admitted
        && saved.player2_admitted == overlaid.player2_admitted && saved.records == overlaid.records,
        "a save in the middle of the window gives the same overlay decisions");
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto again = overlay_window(executor, true);
        expect(again.second_admitted == overlaid.second_admitted && again.records == overlaid.records,
            "the overlay gives the same decision at " + std::to_string(workers) + " workers");
    }
}

// T1: the overlaid root equals the really-applied world. Projection compared: every fleet row (id, owner, orbit, members, slot,
// motion, raid destination). Excluded and why: payments/ledger rows (the overlay replays shadow verbs with a no-op payment, the world
// charges), journal/native-effect rows (the overlay root clears its logs), identity counters (the barrier resets them) and
// everything the fixture does not write. Negative control: dropping the last record (player 2's removal) must make them differ.
struct ProjectionRun { bool fleets_equal{}; bool control_differs{}; std::size_t fleets{}; std::size_t replayed{}; };
ProjectionRun overlay_projection(const eawr::sim::PartitionExecutor& executor) {
    const std::array<gc::PlayerId, 2> players{1, 2};
    ProjectionRun out;
    auto world = take(gc::GalacticSession::create(native_control_fixture()));
    ga::IntentOutbox outbox(ga::standard_async_schedule);
    {
        const auto start = outbox.begin_batch(100, {world.next_entity_id(), world.next_native_invasion_id()});
        gc::GalacticSession::NativeBarrierOptions options;
        options.first_id = start.id; options.first_invasion = start.invasion; options.intent_sink = outbox.sink(); options.lane = true;
        auto barrier = take(world.begin_native_barrier(players, 64, std::move(options)));
        take(barrier->begin_players());
        outbox.begin_virtual_tick(1);
        take(barrier->select_player(1));
        expect(take(world.admit_native_fleet(1, gc::RemoveFleetMembers{10, {20}}, false)).admitted, "T1 window removes a member");
        expect(take(world.admit_native_fleet(1, gc::CreateFleet{2, {20}, 0}, false)).admitted, "T1 window creates a fleet");
        take(barrier->select_player(2));
        expect(take(world.admit_native_fleet(2, gc::RemoveFleetMembers{11, {22}}, false)).admitted, "T1 player 2 removes its member");
        take(barrier->begin_tail());
        take(barrier->discard());
        outbox.end_batch();
    }
    ga::IntentCommitOptions commit; commit.refuse_stale_identities = true; commit.identity_floor = outbox.lane_floor();
    std::vector<gc::GalacticSession::NativeOverlayRecord> records;
    for (const auto& slice : outbox.pending_slices())
        for (const auto& step : ga::plan_slice(slice.intents)) {
            if (ga::slice_step_stale(world, step.intent->record, commit)) continue;
            records.push_back({step.intent->player, &step.intent->record});
        }
    gc::GalacticSession::NativeOverlayStats stats;
    auto overlay = take(world.build_native_overlay(1, records, executor, stats));
    auto control_records = records;
    // Drop the last record that really changes fleets (the tail of the stream may be journal/orbit records the overlay only counts).
    for (auto at = control_records.size(); at-- > 0;)
        if (std::holds_alternative<Shadow::FleetRequest>(control_records[at].record->request)) { control_records.erase(control_records.begin() + static_cast<std::ptrdiff_t>(at)); break; }
    gc::GalacticSession::NativeOverlayStats control_stats;
    auto control = take(world.build_native_overlay(1, control_records, executor, control_stats));
    // The really-applied world: the same slices through the ordered readmit on an identical fresh world.
    auto applied = take(gc::GalacticSession::create(native_control_fixture()));
    for (const auto& slice : outbox.pending_slices()) {
        auto intents = slice.intents;
        take(ga::commit_ordered_intents(applied, std::move(intents), executor, commit));
    }
    out.replayed = stats.replayed;
    const auto applied_snapshot = applied.snapshot();
    const auto overlay_snapshot = overlay.snapshot();
    const auto control_snapshot = control.snapshot();
    const auto expected = applied_snapshot->fleets();
    const auto got = overlay_snapshot->fleets();
    out.fleets = expected.size();
    out.fleets_equal = std::vector<gc::Fleet>(expected.begin(), expected.end()) == std::vector<gc::Fleet>(got.begin(), got.end());
    const auto wrong = control_snapshot->fleets();
    out.control_differs = std::vector<gc::Fleet>(expected.begin(), expected.end()) != std::vector<gc::Fleet>(wrong.begin(), wrong.end());
    return out;
}

void overlay_projection_equals_applied() {
    const eawr::sim::InlineExecutor serial;
    const auto run = overlay_projection(serial);
    expect(run.fleets >= 2, "T1 the applied world has fleets to compare");
    expect(run.replayed >= 2, "T1 the overlay really replayed the pending records");
    expect(run.fleets_equal, "T1 the overlaid root's fleets equal the really-applied world's");
    expect(run.control_differs, "T1 negative control: without the last record the overlay differs from the applied world");
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto again = overlay_projection(executor);
        expect(again.fleets_equal && again.control_differs, "T1 holds at " + std::to_string(workers) + " workers");
    }
}

// L1 (A2.5): a lane barrier on the detached shell never sees what the live session does meanwhile. The lane script runs on a second
// thread with a gate after every step; between gates the main thread mutates the live session. The recorded intents (the canonical
// saved form of the outbox) must equal those of the same script run alone on an identically refreshed shell.
std::vector<std::uint8_t> run_lane_script(gc::GalacticSession& lane, const std::function<void()>& gate) {
    const std::array<gc::PlayerId, 2> players{1, 2};
    ga::IntentOutbox outbox(ga::standard_async_schedule);
    const auto start = outbox.begin_batch(100, {lane.next_entity_id(), lane.next_native_invasion_id()});
    gc::GalacticSession::NativeBarrierOptions options;
    options.first_id = start.id; options.first_invasion = start.invasion; options.intent_sink = outbox.sink(); options.lane = true;
    auto barrier = take(lane.begin_native_barrier(players, 64, std::move(options)));
    take(barrier->begin_players()); gate();
    outbox.begin_virtual_tick(1);
    take(barrier->select_player(1));
    (void)take(lane.admit_native_fleet(1, gc::RemoveFleetMembers{10, {20}}, false)); gate();
    (void)take(lane.admit_native_fleet(1, gc::CreateFleet{2, {20}, 0}, false)); gate();
    take(barrier->select_player(2));
    (void)take(lane.admit_native_fleet(2, gc::RemoveFleetMembers{11, {22}}, false)); gate();
    take(barrier->begin_tail()); gate();
    outbox.begin_virtual_tick(2);
    take(barrier->begin_turn());
    take(barrier->select_player(2));
    (void)take(lane.admit_native_fleet(2, gc::CreateFleet{3, {22}, 0}, false)); gate();
    take(barrier->select_player(1));
    (void)take(lane.admit_native_fleet(1, gc::RemoveFleetMembers{10, {21}}, false)); gate();
    take(barrier->discard());
    outbox.end_batch();
    return take(ga::encode_outbox_state(outbox, 0));
}

void native_actions_lane_isolation() {
    for (const std::size_t workers : {1, 2, 4, 8}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto live = take(gc::GalacticSession::create(native_control_fixture()));
        ga::NativeActions actions(live, std::make_shared<eawr::script::foc::ai::GalacticFunding>(), {}, {});
        bool pending{}; std::size_t gate_reads{};
        actions.bind_admission_gate([&] { ++gate_reads; return pending; });
        actions.capture_conflict_inputs(); pending = true;
        const auto before_cut = live.canonical_state_bytes();
        ga::OutboxBatch batch(ga::standard_async_schedule);
        const ga::LaneIdentities before{live.next_entity_id(), live.next_native_invasion_id()};
        const auto start = batch.begin(1, {}, 0, before);
        const auto end = batch.contents().frontier;
        take(live.reserve_native_frontiers(before.id, end.id, before.invasion, end.invasion));
        const auto after_cut = live.canonical_state_bytes();
        expect(after_cut != before_cut, "the sim cut reserves the world identity blocks before the body");
        auto shell = take(gc::GalacticSession::create_lane_shell(live)); take(shell.refresh_lane(live));
        struct Reader final : ga::NativeActions::WorldReader {
            const gc::GalacticSession& session;
            explicit Reader(const gc::GalacticSession& value) : session(value) {}
            std::shared_ptr<const gc::GalacticSnapshot> snapshot() const override { return session.snapshot(); }
            const gc::PlanetGraph* graph() const override { return session.graph(); }
            const gc::GalacticSetup& setup() const override { return session.setup(); }
            std::uint64_t completed_tick() const override { return session.completed_tick(); }
            eawr::sim::EntityId next_entity_id() const override { return session.next_entity_id(); }
            std::uint64_t pause_depth() const override { return session.clock().pause_depth; }
        } reader(shell);
        actions.bind_world_reader(&reader); actions.bind_lane_session(&shell);
        auto output = take(shell.begin_native_output_phase());
        gc::GalacticSession::NativeBarrierOptions options;
        options.first_id = start.id; options.first_invasion = start.invasion;
        options.id_end = end.id; options.invasion_end = end.invasion;
        options.lane = true; options.intent_sink = batch.sink();
        const std::array<gc::PlayerId, 1> players{1};
        auto barrier = take(shell.begin_native_barrier(players, gc::galactic_max_commands, std::move(options)));
        batch.begin_virtual_tick(1); take(barrier->select_player(1));
        ga::ActionRequest request; request.kind = ga::ActionKind::land; request.player = 1; request.object = 10;
        expect(take(actions.admit(request)).admitted, "lane admission uses the conflict predicate frozen before the live predicate changed");
        expect(gate_reads == 1, "the body never calls the live conflict reader");
        take(barrier->discard()); barrier.reset(); batch.end();
        actions.bind_world_reader(nullptr); actions.bind_lane_session(nullptr);
        const auto bypasses = actions.take_body_live_accesses();
        expect(!bypasses.reads && !bypasses.writes && live.canonical_state_bytes() == after_cut,
            "NativeActions reads and writes only its shell after the one sim-cut reservation");
        // Negative control: dropping the runtime's binding must be visible even when live and shell happen to agree.
        actions.bind_lane_session(&shell);
        (void)actions.snapshot();
        const auto missing_bind = actions.take_body_live_accesses();
        expect(missing_bind.reads == 1 && !missing_bind.window_reads,
            "a missing NativeActions window binding fails the body-live-read and native-input gates");
        actions.bind_world_reader(&reader);
        (void)actions.snapshot();
        const auto bound_read = actions.take_body_live_accesses();
        expect(!bound_read.reads && bound_read.window_reads == 1,
            "the native-input gate counts only reads through the bound window input");
        actions.bind_world_reader(nullptr); actions.bind_lane_session(nullptr);
        ga::IntentOutbox outbox(ga::standard_async_schedule); outbox.adopt(batch.take());
        const auto due_tick = ga::apply_tick(ga::standard_async_schedule, 1, 1);
        for (std::uint64_t tick = 1; tick < due_tick; ++tick)
            expect(outbox.take_due(tick).empty() && live.canonical_state_bytes() == after_cut,
                "finished output cannot mutate the world before its ordered apply tick");
        auto due = outbox.take_due(due_tick);
        expect(due.size() == 1 && !due.front().intents.empty(), "the lane retained its native action for ordered readmission");
        for (auto& slice : due) static_cast<void>(take(ga::commit_ordered_intents(live, std::move(slice.intents), executor)));
        expect(live.canonical_state_bytes() != after_cut, "ordered readmission applies the retained action to the world");
        // Write-side negative control: an admission with the window input bound but no lane shell reaches the live session through
        // its one write door, and the gate must count it (the same gate that stays 0 above).
        (void)actions.take_body_live_accesses();
        actions.bind_world_reader(&reader);
        (void)actions.admit(request);
        actions.bind_world_reader(nullptr);
        const auto live_write = actions.take_body_live_accesses();
        expect(live_write.writes >= 1, "a live admission outside the lane shell fails the body-live-write gate");
    }
}
void lane_isolation() {
    auto live = take(gc::GalacticSession::create(native_control_fixture()));
    auto shell = take(gc::GalacticSession::create_lane_shell(live));
    expect(!shell.refresh_lane(shell), "a session cannot refresh itself as the lane shell");
    take(shell.refresh_lane(live));
    expect(shell.next_entity_id() == live.next_entity_id() && shell.completed_tick() == live.completed_tick(),
        "the refreshed shell reads the live frontier and tick");
    const auto reference = run_lane_script(shell, [] {});
    take(shell.refresh_lane(live));
    expect(run_lane_script(shell, [] {}) == reference, "the shell gives the same intents every time it is refreshed from the same world");

    for (int pattern = 0; pattern < 3; ++pattern) {
        // Every pattern starts from a fresh world and pattern_shell.
        auto pattern_live = take(gc::GalacticSession::create(native_control_fixture()));
        auto pattern_shell = take(gc::GalacticSession::create_lane_shell(pattern_live));
        take(pattern_shell.refresh_lane(pattern_live));
        const auto before = pattern_live.canonical_state_bytes();
        std::counting_semaphore<> lane_ready(0), main_go(0);
        std::atomic<bool> done{false};
        std::exception_ptr failure;
        std::vector<std::uint8_t> interleaved;
        std::thread lane([&] {
            try { interleaved = run_lane_script(pattern_shell, [&] { lane_ready.release(); main_go.acquire(); }); }
            catch (...) { failure = std::current_exception(); }
            done = true; lane_ready.release();
        });
        int round = 0;
        for (;;) {
            lane_ready.acquire();
            if (done) break;
            // The sim thread keeps working on the pattern_live session while the lane is paused: every mutation S shares.
            if ((round + pattern) % 3 == 0) (void)pattern_live.admit_native_fleet(1, gc::RemoveFleetMembers{10, {21}}, false);
            if ((round + pattern) % 3 == 1) (void)pattern_live.admit_native_fleet(1, gc::CreateFleet{2, {20}, 0}, false);
            if ((round + pattern) % 3 == 2) (void)pattern_live.admit_native_fleet(2, gc::RemoveFleetMembers{11, {22}}, false);
            ++round;
            main_go.release();
        }
        lane.join();
        if (failure) std::rethrow_exception(failure);
        expect(pattern_live.canonical_state_bytes() != before, "the pattern_live session really changed while the lane was paused (pattern " + std::to_string(pattern) + ")");
        expect(interleaved == reference, "the interleaved lane decides exactly what the quiescent lane decided (pattern " + std::to_string(pattern) + ")");
        // The pattern_live session stays usable: its own barrier opens and closes while the pattern_shell is idle.
        const std::array<gc::PlayerId, 2> players{1, 2};
        auto own = take(pattern_live.begin_native_barrier(players, 64));
        take(own->begin_players());
        take(own->discard());
    }
}

// An immediate Lua batch inside the lane (a magic force, a cash write) is part of the player's decisions: its force and cash
// must reach the outbox as intents, because the lane barrier is discarded and the world takes only intents. Without them the AI
// keeps an actor (and a funding change) the world never got.
void lane_immediate_effects() {
    const eawr::sim::InlineExecutor executor;
    const std::array<gc::PlayerId, 2> players{1, 2};
    auto world = take(gc::GalacticSession::create(commit_fixture()));
    ga::IntentOutbox outbox(ga::standard_async_schedule);
    outbox.bind_hooks([](gc::PlayerId, const Shadow::IntentRecord& record) {
        ga::IntentHooks hooks;
        if (ga::intent_kind(record) == ga::IntentKind::force)
            hooks.force_builder = [](const auto& view, auto first) {
                return OptionalPlacement::success(placement_at(first, view.presence.special_control));
            };
        return hooks;
    });
    const auto start = outbox.begin_batch(100, {world.next_entity_id(), world.next_native_invasion_id()});
    {
        gc::GalacticSession::NativeBarrierOptions options;
        options.first_id = start.id; options.first_invasion = start.invasion; options.intent_sink = outbox.sink(); options.lane = true;
        options.id_end = outbox.frontier().id; options.invasion_end = outbox.frontier().invasion;
        auto barrier = take(world.begin_native_barrier(players, 64, std::move(options)));
        take(barrier->begin_players());
        outbox.begin_virtual_tick(1);
        take(barrier->select_player(1));
        auto batch = take(world.begin_native_actions(64));
        static_cast<void>(take(batch.add_credits(1, f(50), f(1))));
        static_cast<void>(take(batch.create_force(force_request, [&](const auto& view, auto first) {
            return eawr::core::Result<Placement>::success(placement_at(first, view.presence.special_control));
        }, executor)));
        take(world.commit_native_actions(batch, false, true));
        take(barrier->begin_tail());
        take(barrier->discard());
    }
    outbox.end_batch();
    std::size_t forces{}, cash{};
    eawr::sim::EntityId born{}; // the actor id the lane gave the force at decision time
    for (const auto& slice : outbox.pending_slices())
        for (const auto& intent : slice.intents) {
            forces += ga::intent_kind(intent.record) == ga::IntentKind::force;
            cash += ga::intent_kind(intent.record) == ga::IntentKind::cash;
            if (ga::intent_kind(intent.record) == ga::IntentKind::force) born = intent.record.first_id;
        }
    expect(forces == 1, "the immediate magic force reaches the outbox as one force intent");
    expect(cash == 1, "the immediate cash write reaches the outbox as one cash intent");
    // The world takes them through the ordered readmit and gets the actor the AI holds.
    auto applied = take(gc::GalacticSession::create(commit_fixture()));
    const auto before = applied.snapshot()->actor_records().size();
    ga::IntentCommitOptions commit; commit.refuse_stale_identities = true;
    std::size_t admitted{};
    std::vector<eawr::sim::EntityId> made;
    for (auto& slice : outbox.take_due(1000)) {
        const auto report = take(ga::commit_ordered_intents(applied, std::move(slice.intents), executor, commit));
        admitted += report.admitted;
        for (const auto& outcome : report.outcomes)
            if (outcome.kind == ga::IntentKind::force) made.insert(made.end(), outcome.actors.begin(), outcome.actors.end());
    }
    expect(admitted >= 1 && applied.snapshot()->actor_records().size() == before + 1,
        "the readmitted force creates the actor the lane's AI holds");
    expect(born != 0 && made.size() == 1 && made.front() == born,
        "the readmitted actor has the id the lane gave it at decision time");
    const auto rows = applied.snapshot()->actor_records();
    expect(std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.id == born; }),
        "the world holds the actor under the lane's id");
}

// The AI's scripts publish their immediate effects through the native owner inside the lane barrier: each effect leaves as one
// intent, so the world pays a Give_Money once and creates a magic force once.
void lane_published_batch_leaves_once() {
    namespace auth = eawr::script::authoritative;
    namespace foc = eawr::script::foc;
    const eawr::sim::InlineExecutor executor;
    const std::array<gc::PlayerId, 2> players{1, 2};
    auto world = take(gc::GalacticSession::create(commit_fixture()));
    const auto credits = [&] { return world.snapshot()->player_economy()->players.front().credits; };
    const auto before = credits();
    auto funding = std::make_shared<eawr::script::foc::ai::GalacticFunding>();
    eawr::script::foc::ai::EvaluatedFundingTemplate policy; policy.equations = {{1, f(1)}};
    take(funding->initialize(1, std::span(&policy, 1), before));
    ga::NativeActions actions(world, funding, {}, {{1, f(1)}});
    const auto constructed_at = [](eawr::sim::EntityId first, const std::vector<Fixed>& special) {
        auto placed = placement_at(first, special); placed.constructed = {{1, 0}}; return placed;
    };
    std::vector<gc::TypeId> told;
    world.set_construct_story_handler([&](const auto& notice) { told.push_back(notice.type); return eawr::core::Result<void>::success(); });
    const auto host = actions.immediate_host([&](const auto&, const auto& view, auto first) {
        return eawr::core::Result<Placement>::success(constructed_at(first, view.presence.special_control));
    }, 8);
    ga::IntentOutbox outbox(ga::standard_async_schedule);
    outbox.bind_hooks([&](gc::PlayerId, const Shadow::IntentRecord& record) {
        ga::IntentHooks hooks;
        if (ga::intent_kind(record) == ga::IntentKind::force)
            hooks.force_builder = [&](const auto& view, auto first) {
                return OptionalPlacement::success(constructed_at(first, view.presence.special_control));
            };
        return hooks;
    });
    const auto start = outbox.begin_batch(100, {world.next_entity_id(), world.next_native_invasion_id()});
    {
        gc::GalacticSession::NativeBarrierOptions options;
        options.first_id = start.id; options.first_invasion = start.invasion; options.intent_sink = outbox.sink(); options.lane = true;
        options.id_end = outbox.frontier().id; options.invasion_end = outbox.frontier().invasion;
        take(world.reserve_native_frontiers(world.next_entity_id(), options.id_end, world.next_native_invasion_id(), options.invasion_end));
        auto barrier = take(world.begin_native_barrier(players, 64, std::move(options)));
        take(barrier->begin_players());
        outbox.begin_virtual_tick(1);
        take(barrier->select_player(1));
        take(barrier->begin_tail()); // the scripts are serviced after the players' own turns
        auto batch = take(host->capture());
        const auth::Value player{auth::Handle{foc::handle_player, 1}};
        static_cast<void>(take(batch->apply("galactic.give_money", {player, auth::Value::number(ga::Number(50))})));
        static_cast<void>(take(batch->apply("galactic.magic_force", {player, auth::Value{auth::Handle{foc::handle_game_object, 2}},
            auth::Value{auth::ValueList{auth::Value{auth::Handle{foc::handle_type, 1}}}}})));
        take(host->publish(std::move(batch)));
        take(barrier->discard());
    }
    outbox.end_batch();
    std::size_t forces{}, cash{};
    for (const auto& slice : outbox.pending_slices())
        for (const auto& intent : slice.intents) {
            forces += ga::intent_kind(intent.record) == ga::IntentKind::force;
            cash += ga::intent_kind(intent.record) == ga::IntentKind::cash;
        }
    expect(cash == 1, "a published Give_Money is one cash intent, got " + std::to_string(cash));
    expect(forces == 1, "a published magic force is one force intent, got " + std::to_string(forces));
    expect(told.empty(), "the story hears nothing before the slice applies");
    auto saved = take(ga::decode_outbox_state(take(ga::encode_outbox_state(outbox, 0))));
    outbox.restore(saved.frontier, saved.floor, std::move(saved.slices));
    std::vector<gc::TypeId> cancelled;
    world.set_free_creation_handler([&](gc::TypeId type) { cancelled.push_back(type); });
    ga::IntentCommitOptions options; options.refuse_stale_identities = true;
    options.identity_floor = outbox.lane_floor(); options.invasion_floor = outbox.lane_invasion_floor();
    const auto actors = world.snapshot()->actor_records().size();
    for (auto& slice : outbox.take_due(1000)) {
        const auto applied = ga::commit_ordered_intents(world, std::move(slice.intents), executor, options);
        expect(static_cast<bool>(applied), "the slice applies" + (applied ? std::string{} : ": " + applied.error().message));
    }
    expect(credits().raw() - before.raw() == f(50).raw(), "the world pays the published amount once");
    expect(world.snapshot()->actor_records().size() == actors + 1, "the world creates the published force once");
    expect(cancelled == std::vector<gc::TypeId>{1}, "the saved plan's force still cancels returns when the slice applies");
    expect(told == std::vector<gc::TypeId>{1}, "WST-33 (#12770) the story hears a magic plan's force as a construction, once");
    auto replay = take(gc::GalacticSession::from_replay(world.record()));
    std::vector<gc::TypeId> retold;
    replay.set_construct_story_handler([&](const auto& notice) { retold.push_back(notice.type); return eawr::core::Result<void>::success(); });
    const auto special = commit_fixture().control->planets[1].special_control;
    ga::NativeActions::bind_economic_replay_owners(replay, [&](const ga::ActionRequest&, const auto&, auto first) {
        return eawr::core::Result<Placement>::success(constructed_at(first, special));
    });
    const auto replayed = replay.replay_native_barrier(executor);
    expect(static_cast<bool>(replayed) && retold == told && replay.canonical_state_bytes() == world.canonical_state_bytes(),
        "the journal tells the same construction again" + (replayed ? std::string{} : ": " + replayed.error().message));
}

// #11905: a plan's Lua replaces a unit: it despawns the old one and calls Spawn_Unit for the new one (RGC-176..178). The script gets a
// one-element table with the identity the world then gives the unit, the story hears of the constructed type once, when the world
// takes the slice (RGC-91), and the old unit leaves on the same tick. The journal replays to the same world.
void lane_script_replaces_a_unit() {
    namespace auth = eawr::script::authoritative;
    namespace foc = eawr::script::foc;
    const std::array<gc::PlayerId, 2> players{1, 2};
    constexpr eawr::sim::EntityId old_unit = 50; // player 2's landed transport, see native_control_fixture
    const auto constructed_at = [](eawr::sim::EntityId first, const std::vector<Fixed>& special) {
        auto placed = placement_at(first, special); placed.constructed = {{1, 0}}; return placed;
    };
    const auto special = commit_fixture().control->planets[1].special_control;
    const auto run = [&](const eawr::sim::PartitionExecutor& executor) {
        const eawr::sim::InlineExecutor serial;
        auto world = take(gc::GalacticSession::create(commit_fixture()));
        std::vector<gc::TypeId> told;
        world.set_construct_story_handler([&](const auto& notice) { told.push_back(notice.type); return eawr::core::Result<void>::success(); });
        ga::NativeActions actions(world, {}, {}, {});
        auth::ModuleManifest manifest;
        take(manifest.add("Replace.lua", R"(
function Replace(type, planet, player)
    local units = Spawn_Unit(type, planet, player)
    assert(table.getn(units) == 1)
    New = units[1]
end
)"));
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = take(auth::ScriptScheduler::create(config, std::move(manifest)));
        take(ga::register_spawn_unit_binding(scripts));
        take(scripts.set_immediate_effect_host(actions.immediate_host([&](const auto&, const auto& view, auto first) {
            return eawr::core::Result<Placement>::success(constructed_at(first, view.presence.special_control));
        }, 8), 1));
        take(scripts.create_instance(1, "Replace.lua"));
        ga::IntentOutbox outbox(ga::standard_async_schedule);
        outbox.bind_hooks([&](gc::PlayerId, const Shadow::IntentRecord& record) {
            ga::IntentHooks hooks;
            if (ga::intent_kind(record) == ga::IntentKind::force)
                hooks.force_builder = [&](const auto& view, auto first) {
                    return OptionalPlacement::success(constructed_at(first, view.presence.special_control));
                };
            return hooks;
        });
        const auto start = outbox.begin_batch(100, {world.next_entity_id(), world.next_native_invasion_id()});
        {
            gc::GalacticSession::NativeBarrierOptions options;
            options.first_id = start.id; options.first_invasion = start.invasion; options.intent_sink = outbox.sink(); options.lane = true;
            options.id_end = outbox.frontier().id; options.invasion_end = outbox.frontier().invasion;
            take(world.reserve_native_frontiers(world.next_entity_id(), options.id_end, world.next_native_invasion_id(), options.invasion_end));
            auto barrier = take(world.begin_native_barrier(players, 64, std::move(options)));
            take(barrier->begin_players());
            outbox.begin_virtual_tick(1);
            take(barrier->select_player(1));
            auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, 1, 0};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Replace";
            event.arguments = {auth::Value{auth::Handle{foc::handle_type, 1}}, auth::Value{auth::Handle{foc::handle_game_object, 2}},
                auth::Value{auth::Handle{foc::handle_player, 1}}};
            take(scripts.submit_event(std::move(event)));
            const auto report = take(scripts.service(serial));
            expect(report.diagnostics.empty(), "Spawn_Unit in a plan raises nothing"
                + (report.diagnostics.empty() ? std::string{} : ": " + report.diagnostics.front().message));
            auth::ScriptCommand despawn; despawn.tick = 1; despawn.issuer = 1; despawn.verb = foc::verb_despawn;
            despawn.arguments = {auth::Value::number(ga::Number(1)), auth::Value{auth::Handle{foc::handle_game_object, old_unit}}};
            auto planet = despawn; planet.arguments[1] = auth::Value{auth::Handle{foc::handle_game_object, 2}};
            // The second call for the same unit and one for a planet change nothing.
            std::vector<auth::ScriptCommand> commands{despawn, despawn, planet};
            expect(outbox.add_commands(commands), "the slice keeps the script's commands");
            take(barrier->begin_tail());
            take(barrier->discard());
        }
        outbox.end_batch();
        expect(told.empty() && world.snapshot()->current_type(old_unit), "nothing reaches the world or the story before the slice applies");
        const auto born = take(scripts.read_global(1, "New"));
        const auto* unit = born ? std::get_if<auth::Handle>(&born->data) : nullptr;
        ga::IntentCommitOptions options; options.refuse_stale_identities = true;
        options.identity_floor = outbox.lane_floor(); options.invasion_floor = outbox.lane_invasion_floor();
        // As the AI runtime applies a due slice, after a save and load of the outbox: the row alone says that the story is told.
        for (auto& slice : outbox.take_due(1000)) {
            for (auto& intent : slice.intents)
                if (auto* force = std::get_if<Shadow::ForceRequest>(&intent.record.request))
                    force->force = std::make_shared<const Shadow::Force>(Shadow::Force{force->force->request, {}});
            take(ga::commit_ordered_intents(world, std::move(slice.intents), executor, options));
            take(ga::apply_script_despawns(world, slice.commands));
        }
        expect(unit && world.snapshot()->current_type(unit->id), "the world holds the unit under the identity the script got");
        expect(told == std::vector<gc::TypeId>{1}, "RGC-91 the story hears of the unit once");
        expect(!world.snapshot()->current_type(old_unit), "the despawned unit left the world");
        auto replay = take(gc::GalacticSession::from_replay(world.record()));
        std::vector<gc::TypeId> retold;
        replay.set_construct_story_handler([&](const auto& notice) { retold.push_back(notice.type); return eawr::core::Result<void>::success(); });
        ga::NativeActions::bind_economic_replay_owners(replay, [&](const ga::ActionRequest&, const auto&, auto first) {
            return eawr::core::Result<Placement>::success(constructed_at(first, special));
        });
        const auto replayed = replay.replay_native_barrier(executor);
        expect(static_cast<bool>(replayed) && replay.canonical_state_bytes() == world.canonical_state_bytes() && retold == told,
            "the journal replays the replacement" + (replayed ? std::string{} : ": " + replayed.error().message));
        return world.canonical_state_bytes();
    };
    const eawr::sim::InlineExecutor serial;
    const auto reference = run(serial);
    for (const auto workers : lane_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(run(executor) == reference, "the replacement gives the same world at " + std::to_string(workers) + " workers");
    }

    // RGC-176: a planet that is none ends the script with a report; nothing is created.
    auto world = take(gc::GalacticSession::create(commit_fixture()));
    ga::NativeActions actions(world, {}, {}, {});
    auth::ModuleManifest manifest;
    take(manifest.add("Refused.lua", "function Refused(type, player) Spawn_Unit(type, player, player) Reached = true end"));
    auth::SessionConfig config; config.tick_duration = {1, 30};
    auto scripts = take(auth::ScriptScheduler::create(config, std::move(manifest)));
    take(ga::register_spawn_unit_binding(scripts));
    take(scripts.set_immediate_effect_host(actions.immediate_host({}, 8), 1));
    take(scripts.create_instance(1, "Refused.lua"));
    const auto before = world.canonical_state_bytes();
    auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, 1, 0};
    event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Refused";
    event.arguments = {auth::Value{auth::Handle{foc::handle_type, 1}}, auth::Value{auth::Handle{foc::handle_player, 1}}};
    take(scripts.submit_event(std::move(event)));
    expect(!take(scripts.service(serial)).diagnostics.empty() && world.canonical_state_bytes() == before,
        "RGC-176 a refused Spawn_Unit is reported and creates nothing");
}

// #11905: the calls of a mod's replacement plan in their own order, with the AI runtime's bindings, free store and script-error policy:
// the new unit, the old one's Despawn from Lua, the new unit's free store settings, then the price. An error after Spawn_Unit would
// keep the new unit and skip the payment, so the script must reach its end. The journal holds the one payment whether the script
// pays after Spawn_Unit or before it, with the actual delta when the account changed before the slice applies.
void lane_replacement_plan_runs_to_its_end() {
    namespace auth = eawr::script::authoritative;
    namespace foc = eawr::script::foc;
    namespace ai = eawr::script::foc::ai;
    const std::array<gc::PlayerId, 2> players{1, 2};
    constexpr eawr::sim::EntityId old_unit = 50; // player 2's landed transport, see native_control_fixture
    struct Plan { bool prevent{}, pay_first{}, drained{}; };
    const auto run = [&](Plan plan, const eawr::sim::PartitionExecutor& executor) {
        const eawr::sim::InlineExecutor serial;
        auto world = take(gc::GalacticSession::create(commit_fixture()));
        const auto credits = [&] { return world.snapshot()->player_economy()->players.front().credits; };
        const auto before = credits();
        const auto special = commit_fixture().control->planets[1].special_control;
        auto funding = std::make_shared<ai::GalacticFunding>();
        ai::EvaluatedFundingTemplate policy; policy.equations = {{1, f(1)}};
        take(funding->initialize(1, std::span(&policy, 1), before));
        ga::NativeActions actions(world, funding, {}, {{1, f(1)}});
        actions.bind_freestore_validation([](const auto&) { return eawr::core::Result<void>::success(); });
        actions.bind_freestore_births([](ga::QualifiedFreestore& store, const auto&, const auto&, auto births, const auto&) {
            for (const auto& birth : births) {
                ga::FreestoreFacts row; row.object.id = birth.actor; row.object.type = row.current_type = 1; row.object.owner = 1;
                row.object.planet = row.parent = 2; row.parent_is_planet = row.object.directly_parented_to_planet = true;
                row.object.kind = ga::FreestoreKind::unit; row.object.safe = true; row.qualified = true; row.unit_ai = true;
                if (auto kept = store.update(ga::ordinary_freestore_birth(row)); !kept) return kept;
                if (auto offered = store.offer(1, birth.actor); !offered) return eawr::core::Result<void>::failure(offered.error());
            }
            return eawr::core::Result<void>::success();
        });
        take(actions.qualified_freestore().initialize(1, {}));
        auth::ModuleManifest manifest;
        take(manifest.add("Cycle.lua", R"(
function Cycle(type, planet, player, old, prevent, pay_first)
    if pay_first then player.Give_Money(-20) end
    local made = Spawn_Unit(type, planet, player)
    old.Despawn()
    made[1].Prevent_AI_Usage(prevent)
    made[1].Set_Prefer_Ground_Over_Space(false)
    if not pay_first then player.Give_Money(-20) end
    New = made[1]
    Finished = true
end
)"));
        auth::SessionConfig config; config.tick_duration = {1, 30}; config.galactic_clock = true;
        config.retire_on_lua_error = false; config.preserve_output_on_lua_error = true;
        auto scripts = take(auth::ScriptScheduler::create(config, std::move(manifest)));
        auto host = std::make_shared<foc::detail::Host>();
        host->ai_world = std::make_shared<ai::GalacticWorld>(ai::GalacticPerceptionSetup{});
        auto view = std::make_shared<foc::detail::WorldView>();
        foc::detail::ViewUnit seen; seen.id = old_unit; seen.type = 1; seen.owner = 1; view->units.push_back(seen);
        host->view = view;
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts, host, errors, true, false);
        foc::tactical_ai_detail::register_methods(scripts, host, errors);
        expect(errors.empty(), "the AI's script bindings register");
        take(ga::register_spawn_unit_binding(scripts));
        take(ga::register_qualified_freestore_bindings(scripts, [&actions] { return actions.freestore_owner().lock(); }));
        take(scripts.set_immediate_effect_host(actions.immediate_host([](const auto&, const auto& now, auto first) {
            return eawr::core::Result<Placement>::success(placement_at(first, now.presence.special_control));
        }, 16), 1));
        take(scripts.create_instance(1, "Cycle.lua"));
        ga::IntentOutbox outbox(ga::standard_async_schedule);
        outbox.bind_hooks([](gc::PlayerId, const Shadow::IntentRecord& record) {
            ga::IntentHooks hooks;
            if (ga::intent_kind(record) == ga::IntentKind::force)
                hooks.force_builder = [](const auto& now, auto first) {
                    return OptionalPlacement::success(placement_at(first, now.presence.special_control));
                };
            return hooks;
        });
        const auto start = outbox.begin_batch(100, {world.next_entity_id(), world.next_native_invasion_id()});
        {
            gc::GalacticSession::NativeBarrierOptions options;
            options.first_id = start.id; options.first_invasion = start.invasion; options.intent_sink = outbox.sink(); options.lane = true;
            options.id_end = outbox.frontier().id; options.invasion_end = outbox.frontier().invasion;
            take(world.reserve_native_frontiers(world.next_entity_id(), options.id_end, world.next_native_invasion_id(), options.invasion_end));
            auto barrier = take(world.begin_native_barrier(players, 64, std::move(options)));
            take(barrier->begin_players());
            outbox.begin_virtual_tick(1);
            take(barrier->select_player(1));
            auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, 1, 0};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Cycle";
            event.arguments = {auth::Value{auth::Handle{foc::handle_type, 1}}, auth::Value{auth::Handle{foc::handle_game_object, 2}},
                auth::Value{auth::Handle{foc::handle_player, 1}}, auth::Value{auth::Handle{foc::handle_game_object, old_unit}},
                auth::Value{plan.prevent}, auth::Value{plan.pay_first}};
            take(scripts.submit_event(std::move(event)));
            auto report = take(scripts.service(serial));
            expect(report.diagnostics.empty(), "the replacement plan raises nothing"
                + (report.diagnostics.empty() ? std::string{} : ": " + report.diagnostics.front().message));
            expect(outbox.add_commands(report.commands), "the slice keeps the plan's Despawn");
            take(barrier->begin_tail());
            take(barrier->discard());
        }
        outbox.end_batch();
        const auto finished = take(scripts.read_global(1, "Finished"));
        expect(finished && std::holds_alternative<bool>(finished->data) && std::get<bool>(finished->data), "the replacement plan runs to its end");
        const auto born = take(scripts.read_global(1, "New"));
        const auto* unit = born ? std::get_if<auth::Handle>(&born->data) : nullptr;
        expect(unit != nullptr, "the plan holds its new unit");
        const auto* facts = unit ? actions.qualified_freestore().facts(unit->id) : nullptr;
        expect(facts && !facts->prefer_ground, "WGA-409 Set_Prefer_Ground_Over_Space on the new unit is kept");
        expect(unit && actions.qualified_freestore().contains(1, unit->id) == !plan.prevent, "WGA-311 Prevent_AI_Usage decides whether the AI may use the new unit");
        // What the player spends elsewhere between the decision and its slice leaves 5 of the price's 20.
        Fixed spent{};
        if (plan.drained) {
            spent = Fixed::from_raw(before.raw() - f(5).raw());
            const auto delta = Fixed::from_raw(-spent.raw());
            expect(take(world.add_credits(1, delta, f(1))) == delta, "the player spends elsewhere");
            take(world.append_native_effect(gc::NativeEffectKind::cash, ga::economic_replay::cash(1, delta, f(1), delta)));
        }
        ga::IntentCommitOptions options; options.refuse_stale_identities = true;
        options.identity_floor = outbox.lane_floor(); options.invasion_floor = outbox.lane_invasion_floor();
        for (auto& slice : outbox.take_due(1000)) {
            take(ga::commit_ordered_intents(world, std::move(slice.intents), executor, options));
            take(ga::apply_script_despawns(world, slice.commands));
        }
        expect(unit && world.snapshot()->current_type(unit->id), "the world holds the new unit");
        expect(!world.snapshot()->current_type(old_unit), "the old unit left the world");
        const auto price = plan.drained ? f(5) : f(20);
        expect(before.raw() - spent.raw() - credits().raw() == price.raw(), "the replacement is paid once");
        std::vector<std::vector<std::uint8_t>> paid, wanted;
        for (const auto& effect : world.native_effects()) if (effect.kind == gc::NativeEffectKind::cash) paid.push_back(effect.payload);
        if (plan.drained) wanted.push_back(ga::economic_replay::cash(1, Fixed::from_raw(-spent.raw()), f(1), Fixed::from_raw(-spent.raw())));
        wanted.push_back(ga::economic_replay::cash(1, f(-20), f(1), Fixed::from_raw(-price.raw())));
        expect(paid == wanted, "the journal holds the payment once, with its actual delta; cash rows: " + std::to_string(paid.size()));
        auto replay = take(gc::GalacticSession::from_replay(world.record()));
        ga::NativeActions::bind_economic_replay_owners(replay, [&](const ga::ActionRequest&, const auto&, auto first) {
            return eawr::core::Result<Placement>::success(placement_at(first, special));
        });
        const auto replayed = replay.replay_native_barrier(executor);
        expect(replayed && replay.snapshot()->player_economy()->players.front().credits == credits()
            && replay.canonical_state_bytes() == world.canonical_state_bytes(),
            "the journal replays the paid replacement" + (replayed ? std::string{} : ": " + replayed.error().message));
        return world.canonical_state_bytes();
    };
    const eawr::sim::InlineExecutor serial;
    static_cast<void>(run({.prevent = true}, serial));
    static_cast<void>(run({.drained = true}, serial));
    static_cast<void>(run({.pay_first = true, .drained = true}, serial));
    const auto reference = run({}, serial), paid_first = run({.pay_first = true}, serial);
    for (const auto workers : lane_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(run({}, executor) == reference && run({.pay_first = true}, executor) == paid_first, "the replacement plan gives the same world at " + std::to_string(workers) + " workers");
    }
}

// #11911, WST-98: Assemble_Fleet in the AI's scripts. The script has the fleet at the call; its merges and lifts leave with the AI's
// other decisions of the turn, the world journals each one once, and a refused call leaves nothing behind.
void lane_script_assembles_fleets() {
    namespace auth = eawr::script::authoritative;
    namespace foc = eawr::script::foc;
    using Id = eawr::sim::EntityId;
    const std::array<gc::PlayerId, 2> players{1, 2};
    // Player 1: fleet 10 (20, 21, 31) and fleet 12 (24) over planet 2 with transport 51 on its surface, fleet 13 (25) over planet 1.
    const auto fixture = [] {
        auto config = commit_fixture();
        config.fleets.push_back({12, 1, 2, {{24, 1}}}); config.fleets.push_back({13, 1, 1, {{25, 1}}});
        for (const auto& [unit, fleet, planet] : {std::tuple{Id{24}, Id{12}, Id{2}}, std::tuple{Id{25}, Id{13}, Id{1}}}) {
            gc::CensusObject actor; actor.id = unit; actor.original_type = actor.current_type = 1; actor.owner = 1;
            actor.planet = planet; actor.container = fleet; actor.combat_role = gc::ActorCombatRole::ordinary;
            config.census->objects.push_back(actor);
        }
        std::sort(config.census->objects.begin(), config.census->objects.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        return config;
    };
    const auto fleet_of = [](const gc::GalacticSession& world, Id unit) -> Id {
        const auto snapshot = world.snapshot();
        for (const auto& fleet : snapshot->fleets())
            if (std::any_of(fleet.members.begin(), fleet.members.end(), [&](const auto& member) { return member.id == unit; })) return fleet.id;
        return 0;
    };
    const auto exists = [](const gc::GalacticSession& world, Id id) {
        const auto snapshot = world.snapshot();
        return std::any_of(snapshot->fleets().begin(), snapshot->fleets().end(), [&](const auto& fleet) { return fleet.id == id; });
    };
    struct Run { Id answer{}, again{}, first_new{}; std::string error; std::size_t intents{}; std::vector<gc::NativeEffectKind> journal;
        std::vector<Id> merged; std::vector<std::uint8_t> before, state; std::map<Id, Id> parent; std::map<Id, Id> fleet; bool gone{};
        bool operator==(const Run&) const = default;
    };
    struct Plan { std::vector<Id> units; bool moving{}, reloaded{}, once{}; };
    const auto run = [&](const Plan& plan, const eawr::sim::PartitionExecutor& executor) {
        const eawr::sim::InlineExecutor serial;
        Run out;
        auto world = take(gc::GalacticSession::create(fixture()));
        if (plan.moving) expect(take(world.admit_native_fleet(1, gc::MoveFleet{13, {1, 2}, {}}, false)).admitted, "fleet 13 is under way");
        ga::NativeActions actions(world, {}, {}, {});
        actions.bind_admission_gate([] { return false; });
        // The free store hears of the changes on the batch's own copy, with the facts of the batch.
        const auto facts = [](const gc::CensusObject& actor) {
            ga::FreestoreFacts row; row.object.id = actor.id; row.object.type = row.current_type = actor.current_type; row.object.owner = actor.owner;
            row.object.planet = actor.planet; row.parent = actor.container;
            row.parent_is_planet = row.object.directly_parented_to_planet = actor.container == actor.planet;
            row.object.kind = ga::FreestoreKind::unit; row.object.safe = true; row.qualified = true; row.unit_ai = true;
            return row;
        };
        actions.bind_freestore_validation([](const auto&) { return eawr::core::Result<void>::success(); });
        actions.bind_freestore_births([&facts](ga::QualifiedFreestore& store, const auto&, const Shadow& shadow, auto changes, const auto& workers) {
            return eawr::campaign::apply_galactic_ai_actor_changes(store, changes, [&](auto id) {
                const auto* actor = shadow.actor(id);
                if (!actor) throw std::runtime_error("a changed actor has no row in its batch");
                return eawr::core::Result<ga::FreestoreFacts>::success(facts(*actor));
            }, workers);
        });
        {
            const auto snapshot = world.snapshot();
            for (const auto& actor : snapshot->actor_records())
                if (actor.owner == 1) take(actions.qualified_freestore().update(ga::ordinary_freestore_birth(facts(actor))));
            take(actions.qualified_freestore().initialize(1, {}));
        }
        auth::ModuleManifest manifest;
        take(manifest.add("Rescue.lua", R"(
function Rescue(once, a, b, c)
    local units = {}
    if a then table.insert(units, a) end
    if b then table.insert(units, b) end
    if c then table.insert(units, c) end
    Answer = Assemble_Fleet(units)
    if not once then Again = Assemble_Fleet(units) end
end
)"));
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = take(auth::ScriptScheduler::create(config, std::move(manifest)));
        take(ga::register_assemble_fleet_binding(scripts));
        const auto host = actions.immediate_host({}, 16);
        take(scripts.set_immediate_effect_host(host, 1));
        take(scripts.create_instance(1, "Rescue.lua"));
        auto journaled = world.native_effects().size();
        auth::ValueList units;
        for (const auto id : plan.units) units.push_back(auth::Value{auth::Handle{foc::handle_game_object, id}});
        ga::IntentOutbox outbox(ga::standard_async_schedule);
        outbox.bind_hooks([](gc::PlayerId, const Shadow::IntentRecord&) { return ga::IntentHooks{}; });
        const auto start = outbox.begin_batch(100, {world.next_entity_id(), world.next_native_invasion_id()});
        out.first_new = start.id;
        {
            gc::GalacticSession::NativeBarrierOptions options;
            options.first_id = start.id; options.first_invasion = start.invasion; options.intent_sink = outbox.sink(); options.lane = true;
            options.id_end = outbox.frontier().id; options.invasion_end = outbox.frontier().invasion;
            take(world.reserve_native_frontiers(world.next_entity_id(), options.id_end, world.next_native_invasion_id(), options.invasion_end));
            // The lane reserves its block even for a call that issues no orders. Start both comparisons after that setup.
            expect(world.native_effects().size() == journaled + 1 && world.native_effects().back().kind == gc::NativeEffectKind::identity_reservation,
                "the assembly batch reserves its identities once");
            journaled = world.native_effects().size();
            out.before = world.canonical_state_bytes();
            auto barrier = take(world.begin_native_barrier(players, 64, std::move(options)));
            take(barrier->begin_players());
            outbox.begin_virtual_tick(1);
            take(barrier->select_player(1));
            // A service attempt that is dropped and run again starts from the same world: the same answer, and nothing of the first stays.
            std::optional<Id> dropped;
            {
                auto attempt = take(host->capture());
                const auto tried = attempt->apply("galactic.assemble_fleet", {auth::Value{std::vector<auth::Value>(units.begin(), units.end())}});
                if (tried && !tried.value().empty()) dropped = std::get<auth::Handle>(tried.value().front().data).id;
            }
            auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, 1, 0};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Rescue"; event.arguments = units;
            event.arguments.insert(event.arguments.begin(), auth::Value{plan.once});
            take(scripts.submit_event(std::move(event)));
            const auto report = take(scripts.service(serial));
            if (!report.diagnostics.empty()) out.error = report.diagnostics.front().message;
            const auto read = [&](const char* name) -> Id {
                const auto value = scripts.read_global(1, name); // a script error may have ended the instance
                const auto* handle = value && value.value() ? std::get_if<auth::Handle>(&value.value()->data) : nullptr;
                return handle ? handle->id : 0;
            };
            out.answer = read("Answer"); out.again = read("Again");
            expect(dropped.value_or(0) == out.answer, "a repeated service attempt answers the same fleet");
            for (const auto& command : report.commands) {
                expect(command.verb == foc::ai::verb_ai && command.arguments.size() == 3, "the call tells the AI engine of merged fleets only");
                for (const auto& fleet : std::get<std::vector<auth::Value>>(command.arguments.at(2).data))
                    out.merged.push_back(std::get<auth::Handle>(fleet.data).id);
            }
            take(barrier->begin_tail());
            take(barrier->discard());
        }
        outbox.end_batch();
        expect(world.canonical_state_bytes() == out.before, "nothing reaches the world before the slice applies");
        for (const Id id : {20, 24, 51}) if (const auto* row = actions.qualified_freestore().facts(id)) out.parent[id] = row->parent;
        ga::IntentCommitOptions options; options.refuse_stale_identities = true;
        options.identity_floor = outbox.lane_floor(); options.invasion_floor = outbox.lane_invasion_floor();
        // A save and load right after the call: the waiting orders come back from the saved form.
        auto due = plan.reloaded ? take(ga::decode_outbox_state(take(ga::encode_outbox_state(outbox, 0)))).slices : outbox.take_due(1000);
        for (auto& slice : due) {
            out.intents += slice.intents.size();
            take(ga::commit_ordered_intents(world, std::move(slice.intents), executor, options));
        }
        for (std::size_t at = journaled; at < world.native_effects().size(); ++at) out.journal.push_back(world.native_effects()[at].kind);
        for (const Id id : {20, 21, 24, 25, 51}) out.fleet[id] = fleet_of(world, id);
        out.gone = !exists(world, 12);
        out.state = world.canonical_state_bytes();
        auto replay = take(gc::GalacticSession::from_replay(world.record()));
        const auto replayed = replay.replay_native_barrier(executor);
        expect(replayed && replay.canonical_state_bytes() == out.state,
            "the journal replays the assembly" + (replayed ? std::string{} : ": " + replayed.error().message));
        return out;
    };
    using Kind = gc::NativeEffectKind;
    const eawr::sim::InlineExecutor serial;
    // Two fleets over one planet, named by a unit and by the fleet itself.
    const auto merged = run({.units = {20, 24}}, serial);
    expect(merged.error.empty() && merged.answer == 10 && merged.again == 10, "WST-98 the first unit's fleet is the answer, twice: " + merged.error);
    expect(merged.intents == 1 && merged.journal == std::vector<Kind>{Kind::fleet} && merged.merged == std::vector<Id>{12},
        "two calls over the same units merge once, and the engine hears of the merged fleet once");
    expect(merged.fleet.at(24) == 10 && merged.fleet.at(21) == 10 && merged.gone, "the world holds one fleet with the units of both");
    expect(merged.parent.at(24) == 10 && merged.parent.at(20) == 10, "the free store holds the merged unit in its new fleet");
    // The units survive the merge, but the source fleet does not. Reusing its handle aborts the whole service.
    const auto fleets = run({.units = {10, 12}, .once = true}, serial);
    expect(fleets.error.empty() && fleets.answer == 10 && fleets.intents == 1 && fleets.journal == merged.journal
        && fleets.merged == merged.merged && fleets.state == merged.state, "the fleets themselves assemble like their units");
    const auto stale = run({.units = {10, 12}}, serial);
    expect(stale.answer == 10 && !stale.again && stale.error.find("dead object") != std::string::npos
        && !stale.intents && stale.journal.empty() && stale.merged.empty() && stale.state == stale.before,
        "a second call naming the merged-away fleet rolls back the first merge");
    expect(run({.units = {20, 24}, .reloaded = true}, serial).state == merged.state, "a save and load right after the call lands on the same world");
    // Units of one fleet need no order.
    const auto same = run({.units = {20, 21}}, serial);
    expect(same.error.empty() && same.answer == 10 && !same.intents && same.journal.empty() && same.state == same.before, "units of one fleet change nothing");
    // A unit on the surface joins the fleet in play, or gets a new one.
    const auto joined = run({.units = {20, 51}}, serial);
    expect(joined.error.empty() && joined.answer == 10 && joined.fleet.at(51) == 10 && joined.parent.at(51) == 10
        && joined.intents == 1 && joined.journal == std::vector<Kind>{Kind::launch} && joined.merged.empty(),
        "a landed unit is lifted into the fleet in play: " + joined.error);
    // Creating a fleet rewinds the identity counter to the lane's ID for the launch, then restores it before the merge.
    const auto lifted = run({.units = {51, 24}}, serial);
    expect(lifted.error.empty() && lifted.answer == lifted.first_new && lifted.fleet.at(51) == lifted.answer && lifted.fleet.at(24) == lifted.answer
        && lifted.intents == 2 && lifted.merged == std::vector<Id>{12}
        && lifted.journal == std::vector<Kind>{Kind::identity_reservation, Kind::launch, Kind::identity_reservation, Kind::fleet},
        "a landed unit named first gets a new fleet, under the identity the script has, and the next fleet merges into it: " + lifted.error);
    expect(run({.units = {51, 24}, .reloaded = true}, serial).state == lifted.state, "a new fleet keeps its identity over a save and load");
    // A script error takes the earlier merge back.
    const auto apart = run({.units = {20, 24, 25}}, serial);
    expect(apart.error.find("same planet") != std::string::npos && !apart.answer && !apart.intents && apart.merged.empty() && apart.state == apart.before,
        "WST-98 fleets at two planets are a script error, and nothing of the call stays: " + apart.error);
    const auto moving = run({.units = {20, 25}, .moving = true}, serial);
    expect(moving.error.find("in transit") != std::string::npos && !moving.intents && moving.state == moving.before,
        "WST-98 a unit of a fleet in transit is a script error: " + moving.error);
    const auto skipped = run({.units = {13, 20}, .moving = true}, serial);
    expect(skipped.error.empty() && skipped.answer == 10 && !skipped.intents, "WST-98 a fleet in transit itself is passed over: " + skipped.error);
    expect(run({}, serial).error.find("is empty") != std::string::npos, "WST-98 an empty table is a script error");
    for (const auto workers : lane_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(run({.units = {20, 24}}, executor) == merged && run({.units = {51, 24}}, executor) == lifted
            && run({.units = {10, 12}, .once = true}, executor) == fleets && run({.units = {10, 12}}, executor) == stale
            && run({.units = {20, 21}}, executor) == same && run({.units = {20, 51}}, executor) == joined,
            "assembly results, orders, journal and world agree at " + std::to_string(workers) + " workers");
    }
}

// The lane's stage delivers what it decided; the readmission is told not to deliver it again, but a LOSS the world causes while it
// readmits (a landing consumes its fleet) was never in the stage and must still reach the retained owner.
void readmit_keeps_losses() {
    auto world = take(gc::GalacticSession::create(commit_fixture()));
    std::vector<gc::GalacticSession::NativeActorChange> seen;
    world.set_native_actor_changes_handler([&seen](const auto&, auto changes) {
        seen.insert(seen.end(), changes.begin(), changes.end());
        return eawr::core::Result<void>::success();
    });
    {
        gc::GalacticSession::PreparedNotifications prepared(world);
        const std::array<eawr::sim::EntityId, 1> destroyed{22};
        take(world.apply_battle_losses(destroyed));
    }
    std::size_t lost{}, other{};
    for (const auto& change : seen) { if (change.kind == gc::GalacticSession::NativeActorChange::Kind::lost) ++lost; else ++other; }
    expect(lost >= 1 && other == 0, "a loss caused during the readmission reaches the owner, and nothing else is delivered twice");
    expect(std::any_of(seen.begin(), seen.end(), [](const auto& change) { return change.actor == 22 && change.kind == gc::GalacticSession::NativeActorChange::Kind::lost; }),
        "the lost actor is the destroyed one");
    seen.clear();
    const std::array<eawr::sim::EntityId, 1> later{20};
    take(world.apply_battle_losses(later));
    expect(std::any_of(seen.begin(), seen.end(), [](const auto& change) { return change.actor == 20; }),
        "the owner's own handler is back once the readmission scope ends");
}

}
// The lane projects a launch (a new fleet) that the world then refuses: the owner of the actor changes, which the stage already
// told about that fleet, has to hear that it was never made, and where the unit it moved really is.
void refused_creation_is_reported() {
    const eawr::sim::InlineExecutor serial;
    auto capture_world = take(gc::GalacticSession::create(commit_fixture()));
    const auto streams = capture(capture_world, serial);
    const auto launch = std::find_if(streams.at(1).begin(), streams.at(1).end(),
        [](const auto& record) { return std::holds_alternative<Shadow::ControlRequest>(record.request); });
    expect(launch != streams.at(1).end() && launch->next_id > launch->first_id, "refused creation: the launch creates a fleet");
    auto world = take(gc::GalacticSession::create(commit_fixture()));
    earlier_work(world);
    std::vector<gc::GalacticSession::NativeActorChange> seen;
    world.set_native_actor_changes_handler([&seen](const auto&, auto changes) {
        seen.insert(seen.end(), changes.begin(), changes.end());
        return eawr::core::Result<void>::success();
    });
    const std::array<gc::PlayerId, 2> players{1, 2};
    ga::IntentLedger ledger(players);
    for (const auto player : players) ledger.bind_hooks(player, [](const auto&, std::size_t) { return ga::IntentHooks{}; });
    ledger.submit(1, *launch);
    {
        gc::GalacticSession::PreparedNotifications prepared(world);
        const auto report = take(ga::commit_ordered_intents(world, ledger, serial));
        expect(report.refused == 1, "refused creation: the world refuses the second launch");
    }
    using Kind = gc::GalacticSession::NativeActorChange::Kind;
    const auto has = [&seen](const Kind kind, const eawr::sim::EntityId id) {
        return std::any_of(seen.begin(), seen.end(), [&](const auto& change) { return change.kind == kind && change.actor == id; });
    };
    for (auto id = launch->first_id; id < launch->next_id; ++id)
        expect(has(Kind::lost, id), "refused creation: the fleet the world never made is reported lost");
    expect(has(Kind::changed, 51), "refused creation: the unit the launch named is reported as the world holds it");
}

// The orders that create nothing: the stage told the owner where they left the units and fleets, so when the world refuses
// one the owner hears them as the world holds them. A wrong projected object makes the world refuse each of these.
void refused_moves_are_reported() {
    const eawr::sim::InlineExecutor serial;
    auto capture_world = take(gc::GalacticSession::create(commit_fixture()));
    const auto first = capture(capture_world, serial).at(1).front();
    using Control = Shadow::ControlRequest;
    const gc::GalacticSession::NativeFleetReceipt wrong{true, 999, gc::GalacticRejectReason::none};
    struct Case { const char* name; Shadow::Intent request; std::vector<eawr::sim::EntityId> expected; };
    const std::vector<Case> cases{
        {"launch into a fleet", Control{Control::Kind::launch, 1, 51, 10, false, {}, wrong, false}, {51, 10}},
        {"fleet landing", Control{Control::Kind::fleet_land, 1, 10, 0, false, {}, wrong, false}, {10, 21, 31}},
        {"actor landing", Control{Control::Kind::actor_land, 1, 51, 1, false, {}, wrong, false}, {51}},
        {"member removal", Shadow::FleetRequest{1, gc::RemoveFleetMembers{10, {31}}, false, wrong}, {10, 31}},
        {"fleet merge", Shadow::FleetRequest{1, gc::MergeFleets{10, 11}, false, wrong}, {10, 11, 21, 22, 31}},
        {"fleet move", Shadow::FleetRequest{1, gc::MoveFleet{10, {2, 1}, {}}, false, wrong}, {10, 21, 31}}};
    // As starting forces do, the fleets have their own actor records.
    auto config = commit_fixture();
    for (const auto& existing : config.fleets) {
        gc::CensusObject fleet; fleet.id = existing.id; fleet.original_type = fleet.current_type = 1; fleet.owner = existing.owner;
        fleet.planet = fleet.container = existing.orbit; fleet.combat_role = gc::ActorCombatRole::ordinary;
        auto& objects = config.census->objects;
        objects.insert(std::lower_bound(objects.begin(), objects.end(), fleet.id,
            [](const auto& row, auto id) { return row.id < id; }), fleet);
    }
    for (const auto& test : cases) {
        auto world = take(gc::GalacticSession::create(config));
        // The AI's pool as the stage left it for the source fleet: held, then told as gone (the stage emptied it).
        ga::QualifiedFreestore pool;
        ga::FreestoreFacts held;
        held.object.id = 10; held.object.type = held.current_type = 1; held.object.owner = 1;
        held.object.planet = held.parent = 2; held.object.directly_parented_to_planet = held.parent_is_planet = true;
        held = ga::ordinary_freestore_birth(held);
        take(pool.update(held)); take(pool.initialize(1, {})); take(pool.offer(1, 10));
        pool.lost(10);
        std::vector<gc::GalacticSession::NativeActorChange> seen;
        world.set_native_actor_changes_handler([&](const auto&, auto changes) {
            seen.insert(seen.end(), changes.begin(), changes.end());
            std::vector<gc::GalacticSession::NativeActorChange> source;
            for (const auto& change : changes) if (change.actor == 10) source.push_back(change);
            return eawr::campaign::apply_galactic_ai_actor_changes(pool, source,
                [&held](auto) { return eawr::core::Result<ga::FreestoreFacts>::success(held); }, serial);
        });
        const std::array<gc::PlayerId, 1> players{1};
        ga::IntentLedger ledger(players);
        ledger.bind_hooks(1, [](const auto&, std::size_t) { return ga::IntentHooks{}; });
        ledger.submit(1, forged(first, test.request));
        gc::GalacticSession::PreparedNotifications prepared(world);
        const auto report = take(ga::commit_ordered_intents(world, ledger, serial));
        expect(report.refused == 1, std::string("refused move: the world refuses the ") + test.name);
        for (const auto id : test.expected)
            expect(std::any_of(seen.begin(), seen.end(), [id](const auto& change) {
                return change.actor == id && change.kind == gc::GalacticSession::NativeActorChange::Kind::changed; }),
                std::string("refused move: ") + test.name + " reports " + std::to_string(id) + " as the world holds it");
        expect(std::none_of(seen.begin(), seen.end(), [](const auto& change) {
            return change.kind == gc::GalacticSession::NativeActorChange::Kind::lost; }),
            std::string("refused move: ") + test.name + " loses nothing");
        const bool names_source = std::find(test.expected.begin(), test.expected.end(), 10) != test.expected.end();
        expect(names_source ? pool.contains(1, 10) && !pool.was_lost(10) : pool.was_lost(10),
            std::string("refused move: after the ") + test.name + " the pool holds the source fleet unless the order never named it");
    }
}

int case_galactic_ai_intent_commit_tests() {
    try {
        ordered_commit_matrix();
        barrier_commit();
        refusal_consequences();
        refusal_after_completion();
        restore_of_a_cancel_waiting_in_the_outbox();
        bill_overrun_is_refused();
        bill_slices_never_pass_the_price();
        adopted_price_bills_to_completion();
        unbilled_entry_under_a_time_reduction();
        cancelled_row_still_names_its_entry();
        restore_of_a_waiting_cancel_through_the_runtime();
        outbox_slices();
        identity_block_exhaustion();
        invasion_block();
        stood_down_player();
        stood_down_shared_phase_orders();
        ordering_players();
        stood_down_commands();
        outbox_state();
        deferred_lane();
        rewind_closes_at_counter();
        native_force_payload_order();
        lane_creation_replays();
        magic_cancels_named_return();
        leader_creation_with_cash_replays();
        legacy_plan_creation_replays();
        overlay_stale_fleet();
        overlay_projection_equals_applied();
        lane_isolation();
        native_actions_lane_isolation();
        lane_immediate_effects();
        lane_published_batch_leaves_once();
        lane_script_replaces_a_unit();
        lane_replacement_plan_runs_to_its_end();
        lane_script_assembles_fleets();
        readmit_keeps_losses();
        refused_creation_is_reported();
        refused_moves_are_reported();
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::failures == 0 ? 0 : 1;
}
