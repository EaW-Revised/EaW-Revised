#include "../support/self_test.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../support/env.hpp"
#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "galactic_ai_actions.hpp"
#include "galactic_ai_movement_runtime.hpp"
#include "galactic_ai_world.hpp"
#include "eawr/sim/galactic/raid.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/campaign/auto_resolve_live.hpp"
#include "eawr/campaign/conflict_policy.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/galactic/control.hpp"
#include "eawr/campaign/invasion_offer.hpp"
#include "eawr/campaign/tactical_return.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <set>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eawr::script::foc::ai {
struct EngineContractAccess {
    static void movement_fixture(Engine& engine, const GoalType& definition, std::vector<sim::EntityId> units = {20, 21, 22}) {
        PlayerAi player; player.player = 1; player.galactic = true;
        Goal goal; goal.id = 7; goal.function = 0; player.active.push_back(goal);
        GoalFunctionEntry function; function.goal = &definition; player.functions.push_back(function);
        engine.players_.push_back(std::move(player));
        Plan plan; plan.goal = 7; plan.id = galactic_id_base(0) | 7; plan.player = 1; plan.instance = galactic_instance_base(0); plan.taskforces = {galactic_id_base(0) | 8};
        engine.players_.back().running.emplace(plan.id, plan); engine.players_.back().plan_of_instance.emplace(plan.instance, plan.id);
        TaskForce force; force.id = galactic_id_base(0) | 8; force.plan = plan.id; force.units = std::move(units); force.galactic_fleet = 10;
        engine.players_.back().taskforces.emplace(force.id, std::move(force));
        auto& retained = engine.players_.back(); retained.slot = 0; retained.next_plan_local = 8; retained.next_taskforce_local = 9; retained.next_instance_local = 1;

        engine.rebuild_runtime_index();
    }
    static void blocks(Engine& engine) { engine.service_blocks(); }
};
}

namespace {
namespace gc = eawr::sim::galactic;
namespace ga = eawr::script::foc::galactic_ai;
namespace ai = eawr::script::foc::ai;
namespace cp = eawr::campaign;
using galactic_test::expect;
using eawr::sim::math::Fixed;
Fixed f(std::int64_t value) { return Fixed::from_integer(value).value(); }
using eawr::testing::result_diagnostic::take;
void done(eawr::core::Result<void> result) {
    eawr::testing::result_diagnostic::must(std::move(result));
}
gc::GalacticSetup fixture(const bool fourth_planet = false) {
    gc::GalacticSetup s;
    s.players = {{1, 1, 0}, {2, 2, 0}, {3, 3, 0}};
    s.seats = {{gc::SeatId{1}, 1, gc::SeatKind::ai, 0, true, 0}, {gc::SeatId{2}, 2, gc::SeatKind::ai, 1, true, 0}};
    s.planets = {{1, {}, 1}, {2, {f(12), {}, {}}, 1}, {3, {f(24), {}, {}}, 1}};
    if (fourth_planet) s.planets.push_back({4, {f(36), {}, {}}, 1});
    s.rules.maximum_fleet_movement_distance = f(12); s.rules.fiscal_cycle_frames = 100;
    s.fleets = {{10, 1, 1, {{20, 1}, {21, 2}, {22, 2}}}, {11, 1, 1, {{23, 1}}}};
    s.fleet_control.emplace(); s.fleet_control->types = {{1, false, true, false}, {2, true, true, false}};
    s.movement.emplace(); auto& m = *s.movement;
    m.mode_modifier = f(1); m.types = {{1, f(1), f(100), 0, true, false, false, false}, {2, f(1), f(50), 0, true, false, false, false, true}};
    m.players = {{1, f(1), f(1), false}, {2, f(1), f(1), false}, {3, f(1), f(1), false}};
    m.planets = {{1, f(1), false}, {2, f(1), false}, {3, f(1), false}};
    if (fourth_planet) m.planets.push_back({4, f(1), false});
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
gc::GalacticSetup raid_fixture() {
    auto setup = fixture(); setup.planets.back().owner = 2;
    setup.fleets.front().members = {{21, 2}, {22, 2}};
    setup.movement->contents = {{21, {{40, 1}}}, {22, {{41, 1}}}};
    setup.movement->raid = gc::RaidSetup{{1, 1, 2, 1, 2}, {{1, 2, false, false}, {2, 0, false, false}}};
    setup.control->planets.back().ground_base = {2, 1}; setup.control->planets.back().starbase = {2, 3};
    return setup;
}
// Fixture/stock harness supplies ordinary-world inputs from live control. The
// qualified TaskForce AI-planet classifier remains a runtime adapter seam;
// the installed proof deliberately exercises the generic native command.
ga::NativeActions::MovementInput copied(gc::PlayerId player, const gc::GalacticSnapshot& snapshot) {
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
void bind(ga::NativeActions& actions, gc::GalacticSession& world, bool& pending, std::uint64_t& searches) {
    actions.bind_admission_gate([] { return false; });
    actions.bind_movement([&](gc::PlayerId player, const gc::GalacticSnapshot& snapshot) {
        ++searches; return eawr::core::Result<ga::NativeActions::MovementInput>::success(copied(player, snapshot));
    }, [&] { return pending; }, [&](auto player, auto actor) { return world.recheck_native_orbit(player, actor); });
}
void raid_script_and_movement() {
    namespace auth = eawr::script::authoritative;
    namespace foc = eawr::script::foc;
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = take(gc::GalacticSession::create(raid_fixture()));
        auto actions = std::make_shared<ga::NativeActions>(world, std::make_shared<ai::GalacticFunding>(), ga::NativeActions::Placement{}, std::map<gc::PlayerId, Fixed>{});
        bool pending{}; std::uint64_t searches{}; bind(*actions, world, pending, searches);
        ai::GalacticPerceptionSetup perception;
        perception.players = {{1, 1, "One", "Normal", false, true, false, 1}, {2, 2, "Two", "Normal", false, true, false, 3}, {3, 3, "Three", "Normal", true, false, false, 0}};
        perception.planets = {{1, "A", 101, {}, {}, {}, {}, {}}, {2, "B", 102, {}, {}, {}, {}, {}}, {3, "C", 103, {}, {}, {}, {}, {}}};
        for (const auto id : {1U, 2U}) { foc::AiType type; type.type_id = id; type.name = std::to_string(id); perception.types.push_back(type); }
        auto ai_world = std::make_shared<ai::GalacticWorld>(std::move(perception));
        done(ai_world->bind(world.snapshot(), {}, executor, 0, world.next_entity_id()));
        auto host = std::make_shared<foc::detail::Host>(); host->ai_world = ai_world; host->view = ai_world->view(); host->galactic_execution = actions;
        auto engine = std::make_shared<ai::Engine>(host, ai::AiData{}, std::vector<ai::PlanDef>{}); host->engine = engine.get();
        ai::GoalType definition; definition.reachability = "ANY"; ai::EngineContractAccess::movement_fixture(*engine, definition);
        auth::ModuleManifest manifest;
        done(manifest.add("RAID_CONTRACT.LUA", R"(
function Start(force, planet)
    Capable = force.Is_Raid_Capable()
    Low = WaitForStarbase(planet, 2.9); Equal = WaitForStarbase(planet, 3)
    High = WaitForStarbase(planet, 4); Zero = WaitForStarbase(planet, 0)
    RaidBlock = force.Raid(planet)
end
function PollBases()
    LowDone = Low.IsFinished(); EqualDone = Equal.IsFinished()
    HighDone = High.IsFinished(); ZeroDone = Zero.IsFinished()
end
function BadCount(planet) WaitForStarbase(planet) end
function BadObject(planet) WaitForStarbase(3, 2) end
function BadType(planet) WaitForStarbase(planet, "2") end
function BadLow(planet) WaitForStarbase(planet, -0.1) end
function BadHigh(planet) WaitForStarbase(planet, 5.1) end
function BadRaid(force) force.Raid(3) end
function BadRaidMissing(force) force.Raid() end
function Capability(force) Capable = force.Is_Raid_Capable() end
)"));
        auth::SessionConfig config; config.tick_duration = {1, 30}; config.galactic_clock = true;
        auto scripts = take(auth::ScriptScheduler::create(config, std::move(manifest)));
        std::vector<eawr::core::Diagnostic> errors; foc::detail::register_plan_bindings(scripts, host, errors);
        expect(errors.empty(), "raid and starbase bindings register");
        done(scripts.set_immediate_effect_host(actions->immediate_host({}, 32), 1));
        done(scripts.create_instance(ai::first_plan_instance, "RAID_CONTRACT.LUA"));
        const auto object = [](eawr::sim::EntityId id) { return auth::Value{auth::Handle{foc::handle_game_object, id}}; };
        const auth::Value force{auth::Handle{ai::handle_taskforce, ai::galactic_id_base(0) | 8}};
        std::uint64_t sequence{};
        const auto invoke = [&](std::string name, auth::ValueList args) {
            auth::ScriptEvent event; event.key = {scripts.completed_tick() + 1, auth::first_simulation_producer, 1, sequence++};
            event.target = ai::first_plan_instance; event.kind = auth::ScriptEvent::Kind::call; event.name = std::move(name); event.arguments = std::move(args);
            done(scripts.submit_event(std::move(event))); return take(scripts.service(executor));
        };
        const auth::Value missing_force{auth::Handle{ai::handle_taskforce, ai::galactic_id_base(0) | 99}};
        expect(invoke("Capability", {missing_force}).diagnostics.empty()
            && !std::get<bool>(take(scripts.read_global(ai::first_plan_instance, "Capable"))->data), "missing fleet answers false, never a block");
        for (const auto name : {"BadCount", "BadObject", "BadType", "BadLow", "BadHigh", "BadRaid", "BadRaidMissing"}) {
            const auto saved = take(scripts.save(executor));
            auto report = invoke(name, name == std::string_view("BadRaid") || name == std::string_view("BadRaidMissing") ? auth::ValueList{force} : auth::ValueList{object(3)});
            expect(report.diagnostics.size() == 1, std::string(name) + " reports a script argument error"); done(scripts.load(saved));
        }
        auto report = invoke("Start", {force, object(3)}); expect(report.diagnostics.empty(), "raid plan reaches capability and Raid without retiring");
        expect(std::get<bool>(take(scripts.read_global(ai::first_plan_instance, "Capable"))->data), "raid capability is an immediate boolean");
        done(engine->after_service(report));
        const auto raid_handle = std::get<auth::Handle>(take(scripts.read_global(ai::first_plan_instance, "RaidBlock"))->data);
        const auto* block = engine->block(raid_handle.id);
        expect(block && block->kind == ai::Block::Kind::move && block->galactic_request, "Raid returns the ordinary retained movement block");
        const auto request = block->galactic_request;
        expect(actions->movements().at(request).raid && world.snapshot()->fleets().front().raid_destination == 3
            && world.snapshot()->fleets().front().motion.transit->path == std::vector<gc::PlanetId>{1, 2},
            "fleet retains the final raid target while executing only the friendly first hop");
        report = invoke("PollBases", {}); expect(report.diagnostics.empty(), "starbase blocks poll real native levels");
        for (const auto name : {"LowDone", "EqualDone", "ZeroDone"}) expect(std::get<bool>(take(scripts.read_global(ai::first_plan_instance, name))->data), "starbase comparison includes equality, zero and truncated fractions");
        expect(!std::get<bool>(take(scripts.read_global(ai::first_plan_instance, "HighDone"))->data), "starbase wait remains pending below its level");
        ai::EngineContractAccess::blocks(*engine);
        const auto high = std::get<auth::Handle>(take(scripts.read_global(ai::first_plan_instance, "High"))->data);
        expect(!engine->block(high.id)->finished, "ordinary block service cannot finish a starbase wait");
        ga::bind_movement_references(*actions, engine);
        const auto saved = take(actions->capture()); done(actions->restore(saved));
        expect(take(actions->capture()).components == saved.components && actions->movements().at(request).raid, "mid-transit raid intent round-trips canonically");
        bool final_raid{};
        for (unsigned tick = 0; tick < 200 && !take(actions->poll_movement(request)).finished; ++tick) {
            (void)take(world.step(executor));
            for (const auto& fleet : world.snapshot()->fleets()) if (fleet.id == 10 && fleet.raid_destination == 3) final_raid = true;
        }
        expect(final_raid && searches >= 2 && take(actions->poll_movement(request)).finished, "raid routes across multiple ordinary hops with its final target retained");
        ga::ActionRequest ordinary; ordinary.kind = ga::ActionKind::move; ordinary.player = 1; ordinary.object = 10; ordinary.target = 2;
        ordinary.reach = ga::MovementReach::any;
        expect(take(actions->admit(ordinary)).admitted && !world.snapshot()->fleets().front().raid_destination,
            "ordinary accepted movement clears the preceding raid destination");
        const auto hash = world.cached_state_hash().get() + take(actions->state_hash());
        if (baseline.empty()) baseline = hash; else expect(hash == baseline, "raid Lua/native continuation agrees on 1/2/4/8 workers");
    }
}
// #7293: a plan may order Form_Units and Raid in one service. The capability query sees the fleet before the merge, and the
// merge can push it over the raid caps, so the ordered Raid is refused like any other state change: a finished block, no fault.
void raid_capability_lost_before_commit() {
    namespace auth = eawr::script::authoritative;
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = take(gc::GalacticSession::create(raid_fixture()));
        auto actions = std::make_shared<ga::NativeActions>(world, std::make_shared<ai::GalacticFunding>(), ga::NativeActions::Placement{}, std::map<gc::PlayerId, Fixed>{});
        bool pending{}; std::uint64_t searches{}; bind(*actions, world, pending, searches);
        auto host = std::make_shared<eawr::script::foc::detail::Host>();
        host->view = std::make_shared<eawr::script::foc::detail::WorldView>(); host->galactic_execution = actions;
        auto engine = std::make_shared<ai::Engine>(host, ai::AiData{}, std::vector<ai::PlanDef>{}); host->engine = engine.get();
        ai::GoalType definition; definition.reachability = "ANY";
        ai::EngineContractAccess::movement_fixture(*engine, definition, {21, 22, 23});
        const auto capable = [&] {
            const auto now = world.snapshot();
            return gc::fleet_raid_capable(now->fleets().front(), *now->movement(), 1, now->actor_records());
        };
        expect(capable(), "the script's capability check passes on the fleet before the service");
        auth::ServiceReport report;
        const auto order = [&](std::uint64_t sequence, std::string operation, bool target) {
            auth::ScriptCommand command; command.issuer = ai::first_plan_instance; command.sequence = sequence; command.verb = ai::verb_ai;
            command.arguments = {auth::Value{std::move(operation)}, auth::Value{auth::Handle{ai::handle_taskforce, ai::galactic_id_base(0) | 8}}};
            if (target) command.arguments.push_back(auth::Value{auth::Handle{eawr::script::foc::handle_game_object, 3}});
            report.commands.push_back(std::move(command));
        };
        order(1, "galactic_form", false); order(2, "galactic_raid", true);
        const auto served = engine->after_service(report);
        expect(bool(served), "an ordered Raid whose fleet lost its capability is no script fault");
        const auto fleet = world.snapshot()->fleets().front();
        expect(fleet.id == 10 && fleet.members.size() == 3 && !capable(), "the earlier Form_Units merged the fleets over the raid cap");
        const auto* block = engine->block(ai::block_id(ai::first_plan_instance, 2));
        expect(block && block->finished && !block->galactic_request, "the refused Raid leaves a finished block");
        expect(!fleet.raid_destination && !fleet.motion.transit && actions->movements().empty(), "the refused Raid moves nothing");
        ga::ActionRequest raid; raid.kind = ga::ActionKind::raid; raid.player = 1; raid.object = 10; raid.target = 3;
        raid.reach = ga::MovementReach::any;
        const auto refused = actions->admit(raid);
        expect(refused && !refused.value().admitted, "the native raid admission answers an ordinary refusal");
        raid.target = 99;
        expect(!actions->admit(raid), "an unknown raid destination stays an error");
        (void)take(world.step(executor));
        const auto hash = world.cached_state_hash().get() + take(actions->state_hash());
        if (baseline.empty()) baseline = hash; else expect(hash == baseline, "the refused raid agrees on 1/2/4/8 workers");
    }
}
void shared_movement_block() {
    auto world = take(gc::GalacticSession::create(fixture()));
    auto actions = std::make_shared<ga::NativeActions>(world, std::make_shared<ai::GalacticFunding>(), ga::NativeActions::Placement{}, std::map<gc::PlayerId, Fixed>{});
    bool pending{}; std::uint64_t searches{}; bind(*actions, world, pending, searches);
    auto host = std::make_shared<eawr::script::foc::detail::Host>();
    host->view = std::make_shared<eawr::script::foc::detail::WorldView>(); host->galactic_execution = actions;
    auto engine = std::make_shared<ai::Engine>(host, ai::AiData{}, std::vector<ai::PlanDef>{}); host->engine = engine.get();
    ai::GoalType definition; definition.reachability = "FRIENDLY_ONLY";
    ai::EngineContractAccess::movement_fixture(*engine, definition);
    namespace auth = eawr::script::authoritative;
    const auto issue = [&](std::uint64_t sequence, std::string operation, auth::Value argument) {
        auth::ServiceReport report; auth::ScriptCommand command;
        command.issuer = ai::first_plan_instance; command.sequence = sequence; command.verb = ai::verb_ai;
        command.arguments = {auth::Value{std::move(operation)}, auth::Value{auth::Handle{ai::handle_taskforce, ai::galactic_id_base(0) | 8}}, std::move(argument)};
        report.commands.push_back(std::move(command)); done(engine->after_service(report));
    };
    issue(1, "galactic_move", auth::Value{auth::Handle{eawr::script::foc::handle_game_object, 3}});
    const auto id = ai::block_id(ai::first_plan_instance, 1); const auto* block = engine->block(id);
    expect(block && block->galactic_request && !block->finished && block->galactic_actor == 10 && world.snapshot()->fleets().front().motion.transit,
        "real shared Engine block retains native request/actor and separates admission from movement completion");
    ga::bind_movement_references(*actions, engine);
    const auto saved = take(actions->capture()); done(actions->restore(saved));
    expect(ga::movement_subscribed(*actions, *engine, block->galactic_request), "restored native request binds exact retained shared block");
    auto missing = saved; auto& bytes = missing.components.at("galactic-production");
    // Codec 6's counter and empty qualified-freestore frame occupy 40 trailing bytes.
    bytes.erase(bytes.end() - 40 - 136, bytes.end() - 40);
    std::fill(bytes.end() - 40 - 8, bytes.end() - 40, std::uint8_t{});
    expect(!actions->restore(missing), "restore refuses a shared block with no saved native request");
    const auto before = searches; ai::EngineContractAccess::blocks(*engine);
    expect(searches == before && !engine->block(id)->finished, "shared block service observes actual native state without autonomous path advancement");
    done(actions->movement_conflict(block->galactic_request, 2, true));
    pending = true;
    ai::EngineContractAccess::blocks(*engine);
    expect(!engine->block(id)->finished, "battle begin clears completion independently of retained block observation");
}
// 0210 (Remake campaign, save at tick 1410): a plan is marked exited when its script instance is removed and stays retained, with its
// taskforce, block and registered movement, until its owner's next execution pass. A save made in that gap restores (the goal state
// accepts it too); the live users of the association still refuse an exited plan, so nothing is delivered to it.
void exited_plan_keeps_its_registered_movement() {
    auto world = take(gc::GalacticSession::create(fixture()));
    auto actions = std::make_shared<ga::NativeActions>(world, std::make_shared<ai::GalacticFunding>(), ga::NativeActions::Placement{}, std::map<gc::PlayerId, Fixed>{});
    bool pending{}; std::uint64_t searches{}; bind(*actions, world, pending, searches);
    auto host = std::make_shared<eawr::script::foc::detail::Host>();
    host->view = std::make_shared<eawr::script::foc::detail::WorldView>(); host->galactic_execution = actions;
    auto engine = std::make_shared<ai::Engine>(host, ai::AiData{}, std::vector<ai::PlanDef>{}); host->engine = engine.get();
    ai::GoalType definition; definition.reachability = "FRIENDLY_ONLY";
    ai::EngineContractAccess::movement_fixture(*engine, definition);
    namespace auth = eawr::script::authoritative;
    {
        auth::ServiceReport report; auth::ScriptCommand command;
        command.issuer = ai::first_plan_instance; command.sequence = 1; command.verb = ai::verb_ai;
        command.arguments = {auth::Value{std::string("galactic_move")}, auth::Value{auth::Handle{ai::handle_taskforce, ai::galactic_id_base(0) | 8}},
            auth::Value{auth::Handle{eawr::script::foc::handle_game_object, 3}}};
        report.commands.push_back(std::move(command)); done(engine->after_service(report));
    }
    const auto* block = engine->block(ai::block_id(ai::first_plan_instance, 1));
    expect(block && block->galactic_request, "the plan holds a native movement request");
    if (!block) return;
    const auto request = block->galactic_request;
    ga::bind_movement_references(*actions, engine);
    const auto row = actions->movements().find(request);
    expect(row != actions->movements().end() && row->second.registered, "the movement is registered");
    if (row == actions->movements().end()) return;
    const auto plan_id = row->second.plan_id;
    // The scheduler removes the plan's script instance; the plan stays retained until its owner's next pass.
    { auth::ServiceReport report; report.removed_instances = {ai::first_plan_instance}; done(engine->after_service(report)); }
    expect(engine->plan(plan_id) && engine->plan(plan_id)->exited, "the removed plan is retained and marked exited");
    expect(!ga::movement_subscribed(*actions, *engine, request), "an exited plan is not subscribed to its movement");
    const auto strict = engine->validate_galactic_movement(request, plan_id, row->second.taskforce_id, row->second.block_id, true);
    expect(!strict && strict.error().message.find("plan exited") != std::string::npos, "the live check still refuses an exited plan and names the clause");
    const auto saved = take(actions->capture());
    done(actions->restore(saved));
    expect(take(actions->capture()).components == saved.components, "a save made with an exited plan still holding its movement restores unchanged");
}
void movement_associations() {
    auto world = take(gc::GalacticSession::create(fixture()));
    auto funding = std::make_shared<ai::GalacticFunding>(); ga::NativeActions actions(world, funding, {}, {});
    bool pending{}; std::uint64_t searches{}; bind(actions, world, pending, searches);
    ga::ActionRequest request; request.kind = ga::ActionKind::move; request.player = 1; request.object = 10; request.target = 3;
    request.plan = 7; request.taskforce = 8; request.block = 9; request.members = {20, 21, 22};
    const auto revision = actions.state_revision(); const auto admitted = take(actions.admit(request));
    expect(actions.state_revision() != revision, "movement admission invalidates retained native digest revision");
    actions.bind_movement_references([&](std::uint64_t id, const ga::NativeActions::Movement& row) {
        if (id == admitted.request && row.plan_id == 7 && row.taskforce_id == 8 && row.block_id == 9)
            return eawr::core::Result<void>::success();
        eawr::core::Diagnostic error; error.code = "test-association"; error.message = "wrong reconstructed consumer";
        return eawr::core::Result<void>::failure(std::move(error));
    });
    const auto saved = take(actions.capture()); done(actions.restore(saved));
    const auto recaptured = take(actions.capture());
    expect(recaptured.version == saved.version && recaptured.components == saved.components, "associated movement exact recapture preserves consumer IDs and registration");
    auto malformed = saved; auto& bytes = malformed.components.at("galactic-production");
    bytes[bytes.size() - 40 - 136 + 88] ^= 1;
    expect(!actions.restore(malformed), "malformed restored movement association refuses");
    const auto unchanged = take(actions.capture());
    expect(unchanged.version == saved.version && unchanged.components == saved.components, "malformed restored movement association refuses before publication");
    done(actions.retire_movement(admitted.request));
    expect(!actions.movements().at(admitted.request).registered
        && !actions.movement_conflict(admitted.request, 2, true), "retired movement subscription cannot reopen on battle begin");
}
void taskforce_containment() {
    auto world = take(gc::GalacticSession::create(fixture()));
    auto funding = std::make_shared<ai::GalacticFunding>(); ga::NativeActions actions(world, funding, {}, {});
    actions.bind_admission_gate([] { return false; });
    ga::ActionRequest request; request.player = 1; request.taskforce = 4; request.kind = ga::ActionKind::regroup;
    request.members = {20, 23, 23};
    const auto formed = take(actions.admit(request));
    expect(formed.admitted && formed.request == 10 && world.snapshot()->fleets().size() == 1,
        "TaskForce formation retains first actual member fleet and merges each distinct other fleet once");
    expect(actions.containing_fleet(1, 23) == 10 && !actions.containing_fleet(2, 23), "formation lookup preserves actual owner and containment");
    request.kind = ga::ActionKind::land; request.object = 10; (void)take(actions.admit(request));
    request.kind = ga::ActionKind::launch; request.members = {20, 21, 22};
    const auto launched = take(actions.admit(request));
    const auto first = actions.containing_fleet(1, 21), second = actions.containing_fleet(1, 22);
    expect(launched.admitted && first && second && *first != 10 && *second != 10 && first != second
        && launched.request == *second && world.snapshot()->control()->planets.front().landed.empty(),
        "WGA-486 per-parent launches retain their own fleets and return the last actual fleet without reusing the retained fleet");
}
std::uint64_t section_size(const gc::GalacticSession& world, std::uint16_t wanted) {
    const auto bytes = world.canonical_state_bytes(); std::size_t offset = 12;
    const auto integer = [&](unsigned width) {
        std::uint64_t value{};
        for (unsigned index = 0; index < width; ++index) value |= std::uint64_t(bytes.at(offset++)) << (index * 8);
        return value;
    };
    const auto count = integer(4);
    for (std::uint64_t index = 0; index < count; ++index) {
        const auto id = integer(2); (void)integer(2); const auto size = integer(8);
        if (id == wanted) return size;
        if (size > bytes.size() - offset) throw std::runtime_error("invalid canonical state section framing");
        offset += static_cast<std::size_t>(size);
    }
    throw std::runtime_error("canonical state section absent");
}
cp::GameSession::NativeConflictService fixture_invasion_provider() {
    return [](const gc::GalacticSnapshot& snapshot, const gc::GalacticSession::NativeInvasion& request, eawr::sim::EntityId first_free)
        -> eawr::core::Result<std::optional<cp::RecordedAdmission>> {
        cp::ForceQualifier qualify = [&](const gc::FleetMember& member, gc::PlayerId owner, eawr::sim::EntityId parent)
            -> eawr::core::Result<cp::AdmissionForce> {
            cp::AdmissionForce row; row.force = {member.id, member.type, owner, parent};
            row.ground_capable = take(gc::has_ground_capability(*snapshot.control(), member, snapshot.movement()));
            row.transport = member.type == 2;
            row.deleted = std::binary_search(snapshot.control()->absent_forces.begin(), snapshot.control()->absent_forces.end(), member.id);
            return eawr::core::Result<cp::AdmissionForce>::success(row);
        };
        const gc::GalacticEvent event{snapshot.completed_tick(), gc::GalacticEventKind::land_conflict_requested, {}, request.fleet, request.request, request.planet};
        const auto presence = take(cp::collect_conflict_presence(snapshot, event, qualify, [&](const gc::Fleet& fleet) {
            cp::OuterFleetFacts facts; facts.fleet_behavior = true;
            for (const auto& member : fleet.members) facts.ground_capable |= take(qualify(member, fleet.owner, fleet.id)).ground_capable;
            return eawr::core::Result<cp::OuterFleetFacts>::success(facts);
        }, &request));
        if (!cp::admits_land_conflict(presence)) return eawr::core::Result<std::optional<cp::RecordedAdmission>>::success({});
        cp::ConflictRecord record; record.id = first_free; record.planet = request.planet; record.layer = cp::BattleLayer::land;
        record.invader = request.invader; record.defender = request.defender; record.forces = cp::live_conflict_force_manifest(record, presence);
        record.tactical.first_free_entity_id = first_free + 1;
        record.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
        return eawr::core::Result<std::optional<cp::RecordedAdmission>>::success(cp::RecordedAdmission{snapshot.completed_tick(), std::move(record), {cp::ConflictRoute::pending_tactical, false}});
    };
}
// GCMP-04: acceptance is the journaled InvasionAccept session command, decided by the step that executes it.
struct AcceptOutcome {
    std::string refusal;
    bool summary_closed{};
    [[nodiscard]] bool accepted() const noexcept { return refusal.empty(); }
};
AcceptOutcome accept_by_command(cp::GameSession& game, const eawr::sim::PartitionExecutor& executor,
    const gc::SeatId seat, const eawr::sim::EntityId conflict) {
    done(game.submit({{game.completed_tick(), seat, 1}, gc::InvasionAccept{conflict}}));
    const auto tick = take(game.step(executor));
    expect(tick.invasion_accept_responses.size() == 1, "one accept command yields exactly one executed response");
    if (tick.invasion_accept_responses.size() != 1) return {"missing response", false};
    return {tick.invasion_accept_responses.front().refusal, tick.invasion_accept_responses.front().summary_closed};
}
void invasion_queue_disk() {
    for (const bool defended : {false, true}) {
        std::string baseline;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto setup = fixture(); setup.planets.front().owner = 2;
            setup.control->planets.front().ground_base = defended ? gc::ControlBase{2, 1} : gc::ControlBase{};
            setup.control->ground_capability_types = {{1, f(1), false, false}, {2, {}, true, false}};
            setup.movement->contents = {{21, {{30, 1}}}, {22, {{31, 1}}}};
            auto session = take(cp::GameSession::create(setup)); gc::GalacticSession* world{};
            unsigned provider_calls{};
            const auto configure = [&](cp::GameSession& game) {
                game.set_conflict_service({}, [](const cp::ConflictRecord&) { return eawr::core::Result<eawr::sim::tactical::TacticalContent>::success({}); }, {}, eawr::campaign::ScriptRequirement::none);
                // A land request needs a registered land provider (the admission guard of #5685 refuses it by name otherwise).
                // The land layer is installed last and carries the native admission itself: installing a layer ends the
                // assembly phase, so a later set_native_conflict_service would latch a session failure.
                game.set_conflict_gate([](const auto&) { return false; });
                cp::GameSession::ConflictLayerServices land;
                land.content = [](const cp::ConflictRecord&) { return eawr::core::Result<eawr::sim::tactical::TacticalContent>::success({}); };
                land.script_requirement = cp::ScriptRequirement::none;
                land.native_admission = [&, source = fixture_invasion_provider()](const auto& snapshot, const auto& request, auto first_free) {
                    ++provider_calls; return source(snapshot, request, first_free);
                };
                if (auto installed = game.install_conflict_layer(cp::BattleLayer::land, std::move(land)); !installed) return installed;
                return game.configure_native_replay_owners([&](auto& owner) { world = &owner; return eawr::core::Result<void>::success(); });
            };
            done(configure(session)); world->set_hash_verification(true);
            const auto original = world->state_sha256();
            expect(!take(world->admit_native_invasion(2, 10)).admitted && world->state_sha256() == original, "invasion shares actual player ownership validation without mutation");
            const auto admitted = take(world->admit_native_invasion(1, 10));
            const auto* request = world->native_invasion(admitted.request);
            expect(admitted.admitted && admitted.queued && request && request->transports == std::vector<gc::FleetMember>{{21, 2}, {22, 2}}
                && request->state == gc::GalacticSession::NativeInvasion::State::pending, "invasion retains direct transports in fleet order before any completion");
            expect(take(world->admit_native_fleet(1, gc::MergeFleets{10, 11})).admitted,
                "queued invasion retains explicit transport identities after its original fleet is merged away");
            const auto build = eawr::checkpoint::game_identities(setup);
            const auto queued_bytes = take(eawr::checkpoint::save_game_checkpoint(session, build));
            eawr::checkpoint::GameLoadOptions load; load.script_requirement = eawr::campaign::ScriptRequirement::none; load.configure_session = configure;
            load.content = [](const cp::ConflictRecord&) { return eawr::core::Result<eawr::sim::tactical::TacticalContent>::success({}); };
            auto restored = take(eawr::checkpoint::load_game_checkpoint(queued_bytes, build, load, executor));
            expect(restored.session.state_sha256() == session.state_sha256(), "disk load restores an admitted native invasion before its first queue service");
            std::ostringstream trace;
            for (unsigned frame = 0; frame < 3; ++frame) {
                (void)take(session.step(executor)); (void)take(restored.session.step(executor));
                expect(session.state_sha256() == restored.session.state_sha256(), "native invasion queue continuation equals disk reconstruction");
                trace << session.state_sha256();
            }
            if (defended) {
                expect(session.pending_conflict() && session.pending_conflict()->layer == cp::BattleLayer::land,
                    "capable defended native invasion reaches the existing campaign conflict queue");
                expect(session.pending_conflict()->id < session.galaxy().next_entity_id()
                    && restored.session.pending_conflict()->id < restored.session.galaxy().next_entity_id(),
                    "live and continued queue dispatch use reserved conflicts below the real next entity id");
            } else {
                const auto& landed = session.galaxy().snapshot()->control()->planets.front().landed;
                expect(landed.size() == 2 && landed[0].id == 21 && landed[1].id == 22 && !session.pending_conflict(),
                    "undefended completion lands original transports in explicit order without a battle");
                const auto* completed = world->native_invasion(admitted.request);
                expect(completed && completed->state == gc::GalacticSession::NativeInvasion::State::completed && completed->success,
                    "matching undefended action completion is independent of tactical results");
            }
            const auto completed_bytes = take(eawr::checkpoint::save_game_checkpoint(session, build));
            const auto calls_before_replay = provider_calls;
            auto after = take(eawr::checkpoint::load_game_checkpoint(completed_bytes, build, load, executor));
            expect(after.session.state_sha256() == session.state_sha256(), "disk restore reproduces actual invasion dispatch/completion, including section18");
            expect(provider_calls == calls_before_replay, "recorded native dispatch reconstructs without running the capability/admission provider");
            if (defended) {
                const auto admissions = after.session.recording().admissions;
                expect(after.session.pending_conflict() && admissions.size() == 1
                    && admissions.front().conflict.id == after.session.pending_conflict()->id
                    && after.session.pending_conflict()->id < after.session.galaxy().next_entity_id(),
                    "replayed native dispatch references the real replayed campaign admission and its reserved allocator id");
            }
            if (baseline.empty()) baseline = trace.str(); else expect(baseline == trace.str(), "native invasion queue and real completion equality on 1/2/4/8");
        }
    }
}
// #9636 follow-up (WAR-18): a native land invasion whose conflict cannot be initiated returns to arbitration: its queue entry goes back
// to the pending state so the normal tail admits it again (or lands it undefended, WGA-236). Only the front invasion in that conflict
// reopens; it is a world-state change decided by the session's own tail (no recorded effect), equal on 1/2/4/8 workers.
void native_invasion_reopen() {
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto setup = fixture(); setup.planets.front().owner = 2;
        setup.control->planets.front().ground_base = gc::ControlBase{2, 1};
        setup.control->ground_capability_types = {{1, f(1), false, false}, {2, {}, true, false}};
        setup.movement->contents = {{21, {{30, 1}}}, {22, {{31, 1}}}};
        auto session = take(cp::GameSession::create(setup)); gc::GalacticSession* world{};
        session.set_conflict_service({}, [](const cp::ConflictRecord&) { return eawr::core::Result<eawr::sim::tactical::TacticalContent>::success({}); }, {}, eawr::campaign::ScriptRequirement::none);
        session.set_conflict_gate([](const auto&) { return false; });
        cp::GameSession::ConflictLayerServices land;
        land.content = [](const cp::ConflictRecord&) { return eawr::core::Result<eawr::sim::tactical::TacticalContent>::success({}); };
        land.script_requirement = cp::ScriptRequirement::none;
        land.native_admission = fixture_invasion_provider();
        done(session.install_conflict_layer(cp::BattleLayer::land, std::move(land)));
        done(session.configure_native_replay_owners([&](auto& owner) { world = &owner; return eawr::core::Result<void>::success(); }));
        const auto admitted = take(world->admit_native_invasion(1, 10));
        expect(admitted.admitted && admitted.queued, "the invasion is queued");
        for (unsigned frame = 0; frame < 3; ++frame) (void)take(session.step(executor));
        const auto* request = world->native_invasion(admitted.request);
        expect(session.pending_conflict() && request && request->state == gc::GalacticSession::NativeInvasion::State::conflict,
            "the capable defended invasion is in its conflict");
        if (!session.pending_conflict() || !request) continue;
        const auto conflict = session.pending_conflict()->id;
        expect(!take(world->reopen_native_invasion(conflict + 1)) && !take(world->reopen_native_invasion(0))
            && world->native_invasion(admitted.request)->state == gc::GalacticSession::NativeInvasion::State::conflict,
            "only the front invasion in that very conflict reopens");
        expect(take(world->reopen_native_invasion(conflict)), "the invasion in that conflict goes back to arbitration");
        expect(world->native_invasion(admitted.request)->state == gc::GalacticSession::NativeInvasion::State::pending
            && world->native_invasion(admitted.request)->conflict == 0 && world->pending_native_invasion() == world->native_invasion(admitted.request),
            "it is the pending front of the queue again, ready for the normal admission");
        expect(!take(world->reopen_native_invasion(conflict)), "a second reopen finds nothing in a conflict");
        if (baseline.empty()) baseline = world->state_sha256(); else expect(baseline == world->state_sha256(), "reopened invasion state equal on 1/2/4/8");
    }
}
void invasion_retention() {
    std::string summary_baseline;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto setup = fixture(); setup.seats.front().kind = gc::SeatKind::human; setup.seats.front().human_side_id = 1;
        setup.planets.front().owner = 2; setup.control->planets.front().ground_base = {};
        setup.fleets.back().members = {{23, 2}};
        setup.movement->contents = {{21, {{40, 1}}}, {22, {{41, 1}}}, {23, {{42, 1}}}};
        auto game = take(cp::GameSession::create(setup));
        gc::GalacticSession* owner{};
        // Every dispatch the native owner makes, with the request exactly as it was queued.
        std::vector<gc::GalacticSession::NativeInvasion> dispatched;
        const auto configure_summary = [&](cp::GameSession& current) {
            current.set_native_conflict_service([&dispatched, source = fixture_invasion_provider()](
                const gc::GalacticSnapshot& snapshot, const gc::GalacticSession::NativeInvasion& request, eawr::sim::EntityId first_free) {
                dispatched.push_back(request); return source(snapshot, request, first_free);
            });
            return current.configure_native_replay_owners([&](auto& world) { owner = &world; return eawr::core::Result<void>::success(); });
        };
        done(configure_summary(game));
        cp::ConflictRecord context; context.id = 90; context.planet = 1; context.invader = 1; context.defender = 2;
        context.tactical.first_free_entity_id = 100;
        context.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
        cp::BattleResult result; result.conflict = 90; result.winner = 1;
        result.invasion_offers = cp::tactical_invasion_offers(context, result, *owner->snapshot());
        expect(result.invasion_offers.size() == 2 && result.invasion_offers.front().transports == std::vector<eawr::sim::EntityId>{21, 22},
            "space return prepares live cargo transports in fleet traversal order");
        const auto observed = cp::observe_invasion_offer(result, context, *owner->snapshot(), 1, true);
        expect(observed.accept_permitted && !observed.visible_admitted && observed.candidates.size() == 2 && observed.cargo.size() == 3,
            "prepared native selection preserves the visible-offer qualification seam");
        expect(cp::observe_invasion_offer(result, context, *owner->snapshot(), 2, true).candidates.empty(),
            "opponent observer receives no winner cargo selection");
        result.invasion_offers.front().transports = {21, 999};
        done(game.restore_latest_tactical_result(context, result));
        expect(!accept_by_command(game, executor, gc::SeatId{2}, 90).accepted() && !accept_by_command(game, executor, gc::SeatId{1}, 91).accepted()
            && dispatched.empty() && !owner->pending_native_invasion(),
            "opponent and stale result accept commands do not mutate the queue");
        const auto journal_before = owner->native_effects().size();
        expect(accept_by_command(game, executor, gc::SeatId{1}, 90).accepted(), "the winner's accept command is admitted at execution");
        expect(dispatched.size() == 1 && dispatched.front().transports == std::vector<gc::FleetMember>{{21, 2}} && dispatched.front().reader_released,
            "accept skips missing retained IDs and excludes unselected transports");
        const auto* next = owner->pending_native_invasion();
        expect(next && next->fleet == 11 && next->transports == std::vector<gc::FleetMember>{{23, 2}} && next->reader_released,
            "accept queues transports from every prepared fleet rather than only the first fleet");
        expect(std::none_of(owner->native_effects().begin() + static_cast<std::ptrdiff_t>(journal_before), owner->native_effects().end(), [](const auto& effect) {
            return effect.phase == gc::NativeEffectPhase::barrier && effect.kind == gc::NativeEffectKind::invasion;
        }), "the accept command is its own journal entry: no native invasion effect is appended for its admission or release");
        expect(game.record().commands.back().payload == gc::CommandPayload{gc::InvasionAccept{90}}
            && game.record().commands.back().key.seat == gc::SeatId{1}, "the accepted command is journaled with its seat");
        expect(!accept_by_command(game, executor, gc::SeatId{1}, 90).accepted(), "accepted selection cannot enqueue twice");
        const auto build = eawr::checkpoint::game_identities(setup);
        eawr::checkpoint::GameLoadOptions load; load.script_requirement = eawr::campaign::ScriptRequirement::none; load.configure_session = configure_summary;
        auto restored = take(eawr::checkpoint::load_game_checkpoint(take(eawr::checkpoint::save_game_checkpoint(game, build)), build, load, executor));
        expect(restored.session.state_sha256() == game.state_sha256(), "retained admission journal survives disk reconstruction");
        (void)take(game.step(executor)); (void)take(restored.session.step(executor));
        expect(restored.session.state_sha256() == game.state_sha256(), "native owner completes the retained selection identically after restore");
        const auto trace = game.state_sha256();
        if (summary_baseline.empty()) summary_baseline = trace;
        else expect(summary_baseline == trace, "summary invasion equality on 1/2/4/8 workers");
        {
            auto modal_setup = setup; modal_setup.interactive_seat = {1};
            modal_setup.fleet_control->pause = gc::PausePolicy::admit_all();
            auto modal = take(cp::GameSession::create(modal_setup)); done(configure_summary(modal));
            cp::AutoResolveOutcomeApplication outcome; outcome.planet_type = "Fixture_Planet";
            outcome.planet = context.planet; outcome.invader = context.invader; outcome.defender = context.defender;
            outcome.result.conflict = context.id; outcome.result.winner = result.winner;
            done(modal.stage_auto_resolve_outcome(outcome)); (void)take(modal.step(executor));
            done(modal.restore_latest_tactical_result(context, result));
            expect(modal.battle_summary_hold() == 90 && modal.galaxy().clock().pause_depth == 1,
                "invasion fixture owns only its outcome summary hold");
            expect(!accept_by_command(modal, executor, gc::SeatId{1}, 91).accepted() && modal.battle_summary_hold() == 90,
                "stale invasion leaves matching summary hold intact");
            {   // WGM-07 deviation: the summary hold is on the pause counter without a pending conflict. The pause
                // policy admits fleet management during a PLAYER pause, never during this system hold.
                const auto slot_command = [&](cp::GameSession& session, std::uint64_t sequence) {
                    done(session.submit({{session.completed_tick(), {1}, sequence}, gc::SetFleetOrbitSlot{10, 1}}));
                    (void)take(session.step(executor));
                    for (const auto& event : session.galaxy().snapshot()->events())
                        if (event.kind == gc::GalacticEventKind::command_rejected && event.sequence == sequence) return event.reason;
                    return gc::GalacticRejectReason::none;
                };
                const auto slot_of = [](cp::GameSession& session) {
                    for (const auto& fleet : session.galaxy().snapshot()->fleets()) if (fleet.id == 10) return fleet.orbit_slot;
                    return std::uint8_t{255};
                };
                expect(slot_command(modal, 7) == gc::GalacticRejectReason::paused && slot_of(modal) == 0,
                    "an admitting pause policy still refuses fleet management during the battle-summary hold");
                auto* modal_owner = owner;
                const auto native = take(modal_owner->admit_native_fleet(1, gc::SetFleetOrbitSlot{10, 1}));
                expect(!native.admitted && native.reason == gc::GalacticRejectReason::paused,
                    "native human admission between ticks retains the summary hold");
                auto shadow = take(modal_owner->begin_native_actions(1, 8));
                const auto layered = take(shadow.admit_fleet(1, gc::SetFleetOrbitSlot{10, 1}, false));
                const auto same_receipt = [](const auto& a, const auto& b) {
                    return a.admitted == b.admitted && a.object == b.object && a.reason == b.reason;
                };
                expect(same_receipt(layered, native), "native player layer copies the same summary-hold input");
                auto next_player = take(shadow.for_player(2, 8));
                auto fork = take(shadow.fork_player(1, shadow.next_entity_id(), 8));
                expect(same_receipt(take(fork.admit_fleet(1, gc::SetFleetOrbitSlot{10, 1}, false)), native),
                    "independent player fork retains the summary hold");
                expect(!take(next_player.admit_fleet(2, gc::SetFleetOrbitSlot{10, 1}, false)).admitted,
                    "following player layer retains ordinary admission gates");
                const auto summary_build = eawr::checkpoint::game_identities(modal.record().setup);
                const auto saved = take(eawr::checkpoint::save_game_checkpoint(modal, summary_build));
                auto direct = take(eawr::checkpoint::load_game_checkpoint(saved, summary_build, load, executor));
                auto imported_shadow = take(owner->begin_native_actions(1, 8));
                expect(same_receipt(take(imported_shadow.admit_fleet(1, gc::SetFleetOrbitSlot{10, 1}, false)), native),
                    "direct import derives the hold before the first world step or native player layer");
                auto replayed = take(eawr::checkpoint::replay_game_checkpoint_for_testing(saved, summary_build, load, executor));
                expect(direct.session.state_sha256() == modal.state_sha256()
                    && replayed.session.state_sha256() == modal.state_sha256(),
                    "summary-held human commands restore equally through direct import and historical reconstruction");
                expect(direct.session.record().native_effects == modal.record().native_effects
                    && replayed.session.record().native_effects == modal.record().native_effects,
                    "summary-held native refusal receipts reconstruct exactly");
                expect(slot_command(direct.session, 8) == gc::GalacticRejectReason::paused
                    && slot_command(replayed.session, 8) == gc::GalacticRejectReason::paused,
                    "restored summary ownership continues to refuse an admitting human policy");
                owner = modal_owner;
                auto plain = take(cp::GameSession::create(modal_setup));
                done(plain.submit({{plain.completed_tick(), {1}, 1}, gc::PauseGalaxy{}})); (void)take(plain.step(executor));
                expect(plain.galaxy().clock().pause_depth == 1 && slot_command(plain, 2) == gc::GalacticRejectReason::none && slot_of(plain) == 1,
                    "the same command is admitted during a player pause alone");
            }
            done(modal.submit({{modal.completed_tick(), {1}, 1}, gc::PauseGalaxy{}})); (void)take(modal.step(executor));
            expect(!accept_by_command(modal, executor, gc::SeatId{1}, 90).accepted() && modal.galaxy().clock().pause_depth == 2
                && modal.battle_summary_hold() == 90, "player pause refuses invasion without consuming either hold");
            done(modal.submit({{modal.completed_tick(), {1}, 2}, gc::ResumeGalaxy{}})); (void)take(modal.step(executor));
            auto empty_offer = result; empty_offer.invasion_offers.clear();
            done(modal.restore_latest_tactical_result(context, empty_offer));
            expect(!accept_by_command(modal, executor, gc::SeatId{1}, 90).accepted() && modal.galaxy().clock().pause_depth == 1
                && modal.battle_summary_hold() == 90, "refused invasion keeps summary pause ownership");
            done(modal.restore_latest_tactical_result(context, result));
            const auto closed = accept_by_command(modal, executor, gc::SeatId{1}, 90);
            expect(closed.accepted() && closed.summary_closed && owner->pending_native_invasion()
                && modal.galaxy().clock().pause_depth == 0 && !modal.battle_summary_hold(),
                "the accept command admits native invasion through the summary-only exemption and releases exactly its own seat's summary hold");
            const auto modal_build = eawr::checkpoint::game_identities(modal.record().setup);
            auto continued = take(eawr::checkpoint::load_game_checkpoint(take(eawr::checkpoint::save_game_checkpoint(modal, modal_build)),
                modal_build, load, executor));
            expect(continued.session.state_sha256() == modal.state_sha256(), "accepted summary invasion and acknowledgement survive journal/checkpoint reconstruction");
        }
        auto own = setup; own.planets.front().owner = 1;
        // WGM-C04 reconstructs tick-zero ownership from live surface presence.
        own.control->planets.front().ground_base = {1, 1};
        auto own_game = take(cp::GameSession::create(own));
        expect(cp::observe_invasion_offer(result, context, *own_game.galaxy().snapshot(), 1, true).candidates.empty(),
            "current own planet suppresses the retained offer");
        auto blocked = setup; blocked.control->planets.front().surface_accessible = false;
        auto blocked_game = take(cp::GameSession::create(blocked));
        expect(cp::observe_invasion_offer(result, context, *blocked_game.galaxy().snapshot(), 1, true).candidates.empty(),
            "current inaccessible surface suppresses the retained offer");
        auto capped_setup = setup;
        capped_setup.fleets.front().members.clear(); capped_setup.movement->contents.clear();
        for (eawr::sim::EntityId i = 0; i < 130; ++i) {
            capped_setup.fleets.front().members.push_back({100 + i, 2});
            capped_setup.movement->contents.push_back({100 + i, {{1000 + i, 1}}});
        }
        // The other fleet still contains transport23; its empty payload is a
        // known input, distinct from an unavailable movement container row.
        capped_setup.movement->contents.insert(capped_setup.movement->contents.begin(), {23, {}});
        auto capped_game = take(cp::GameSession::create(capped_setup)); done(configure_summary(capped_game));
        cp::BattleResult capped; capped.conflict = 90; capped.winner = 1;
        capped.invasion_offers = cp::tactical_invasion_offers(context, capped, *owner->snapshot());
        expect(capped.invasion_offers.front().transports.size() == 130, "candidate preparation is not capped at the accepted-event limit");
        done(capped_game.restore_latest_tactical_result(context, capped));
        dispatched.clear();
        expect(accept_by_command(capped_game, executor, gc::SeatId{1}, 90).accepted() && dispatched.size() == 1
            && dispatched.front().transports.size() == 127,
            "WGP-136 caps accepted retained selection across fleets at 127");
        auto changed_owner = capped_setup;
        changed_owner.fleets.push_back({12, 2, 1, {}});
        changed_owner.fleets.back().members.assign(changed_owner.fleets.front().members.begin(),
            changed_owner.fleets.front().members.begin() + 127);
        changed_owner.fleets.front().members.erase(changed_owner.fleets.front().members.begin(),
            changed_owner.fleets.front().members.begin() + 127);
        auto changed_game = take(cp::GameSession::create(changed_owner)); done(configure_summary(changed_game));
        done(changed_game.restore_latest_tactical_result(context, capped));
        dispatched.clear();
        expect(!accept_by_command(changed_game, executor, gc::SeatId{1}, 90).accepted() && dispatched.empty() && !owner->pending_native_invasion(),
            "WGP-136 ownership filtering never backfills transports beyond the first 127 resolved IDs");
    }
    eawr::platform::ThreadWorkerAdapter executor(1);
    auto session = take(cp::GameSession::create(fixture())); gc::GalacticSession* world{};
    const auto configure = [&](cp::GameSession& game) {
        game.set_native_conflict_service(fixture_invasion_provider());
        return game.configure_native_replay_owners([&](auto& owner) { world = &owner; return eawr::core::Result<void>::success(); });
    };
    done(configure(session));
    for (unsigned cycle = 0; cycle < 1024; ++cycle) {
        const auto admitted = take(world->admit_native_invasion(1, 10));
        expect(admitted.admitted && !admitted.queued, "equal-owner invasion returns its retained reader without queuing a battle");
        done(world->retire_native_invasion(admitted.request));
        expect(!world->native_invasion(admitted.request), "reader release prunes a terminal unqueued result");
        expect(section_size(*world, 18) == 24, "section18 remains constant sized across a long sequence of released terminal invasions");
    }
    const auto build = eawr::checkpoint::game_identities(fixture());
    eawr::checkpoint::GameLoadOptions load; load.script_requirement = eawr::campaign::ScriptRequirement::none; load.configure_session = configure;
    auto restored = take(eawr::checkpoint::load_game_checkpoint(take(eawr::checkpoint::save_game_checkpoint(session, build)), build, load, executor));
    expect(restored.session.state_sha256() == session.state_sha256(), "reader release journal reconstructs pruning without remapping the monotonic request allocator");

    auto setup = fixture(); setup.planets.front().owner = 2; setup.control->planets.front().ground_base = {};
    auto pending = take(cp::GameSession::create(setup)); done(configure(pending));
    const auto admitted = take(world->admit_native_invasion(1, 10)); done(world->retire_native_invasion(admitted.request));
    expect(world->native_invasion(admitted.request) && world->native_invasion(admitted.request)->reader_released,
        "plan release retains an outstanding invasion until its actual completion");
    const auto pending_build = eawr::checkpoint::game_identities(setup);
    auto abandoned = take(eawr::checkpoint::load_game_checkpoint(take(eawr::checkpoint::save_game_checkpoint(pending, pending_build)), pending_build, load, executor));
    const auto readers = pending.native_conflict_readers(); auto moved = std::move(pending);
    expect(readers.global() && !readers.admission(), "borrowed move-stable readers distinguish queued invasion from ordinary pending admission");
    (void)take(moved.step(executor)); (void)take(abandoned.session.step(executor));
    expect(moved.state_sha256() == abandoned.session.state_sha256() && !world->native_invasion(admitted.request)
        && !readers.global() && !readers.admission(),
        "released pending invasion is pruned only by real completion with exact disk continuation");

    auto consumed = take(cp::GameSession::create(setup)); done(configure(consumed));
    auto actions = std::make_shared<ga::NativeActions>(*world, std::make_shared<ai::GalacticFunding>(), ga::NativeActions::Placement{}, std::map<gc::PlayerId, Fixed>{});
    actions->bind_admission_gate([] { return false; });
    auto host = std::make_shared<eawr::script::foc::detail::Host>();
    host->view = std::make_shared<eawr::script::foc::detail::WorldView>(); host->galactic_execution = actions;
    auto engine = std::make_shared<ai::Engine>(host, ai::AiData{}, std::vector<ai::PlanDef>{}); host->engine = engine.get();
    ai::GoalType definition; ai::EngineContractAccess::movement_fixture(*engine, definition);
    namespace auth = eawr::script::authoritative;
    auth::ServiceReport admit_report; auth::ScriptCommand command;
    command.issuer = ai::first_plan_instance; command.sequence = 1; command.verb = ai::verb_ai;
    command.arguments = {auth::Value{std::string("galactic_invade")}, auth::Value{auth::Handle{ai::handle_taskforce, ai::galactic_id_base(0) | 8}}};
    admit_report.commands.push_back(std::move(command)); done(engine->after_service(admit_report));
    const auto block_id = ai::block_id(ai::first_plan_instance, 1);
    const auto request = engine->block(block_id)->galactic_request;
    (void)take(consumed.step(executor)); ai::EngineContractAccess::blocks(*engine);
    expect(engine->block(block_id)->finished && engine->block(block_id)->result, "shared block observes actual successful completion before releasing its reader");
    auth::ServiceReport release_report; auth::ScriptCommand release;
    release.issuer = ai::first_plan_instance; release.sequence = 2; release.verb = ai::verb_ai;
    release.arguments = {auth::Value{std::string("galactic_retire_invasion")}, auth::Value{auth::Handle{ai::handle_block, block_id}}};
    release_report.commands.push_back(std::move(release)); done(engine->after_service(release_report));
    expect(!world->native_invasion(request) && !engine->block(block_id)->galactic_request
        && engine->block(block_id)->finished && engine->block(block_id)->result,
        "terminal reader barrier prunes world result while retaining the shared block's completion and true result");
}
void equal_owner_invasion_block() {
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto session = take(cp::GameSession::create(fixture())); gc::GalacticSession* world{};
        const auto configure = [&](cp::GameSession& game) {
            game.set_native_conflict_service(fixture_invasion_provider());
            return game.configure_native_replay_owners([&](auto& owner) { world = &owner; return eawr::core::Result<void>::success(); });
        };
        done(configure(session));
        auto actions = std::make_shared<ga::NativeActions>(*world, std::make_shared<ai::GalacticFunding>(), ga::NativeActions::Placement{}, std::map<gc::PlayerId, Fixed>{});
        actions->bind_admission_gate([] { return false; });
        auto host = std::make_shared<eawr::script::foc::detail::Host>();
        host->view = std::make_shared<eawr::script::foc::detail::WorldView>(); host->galactic_execution = actions;
        auto engine = std::make_shared<ai::Engine>(host, ai::AiData{}, std::vector<ai::PlanDef>{}); host->engine = engine.get();
        ai::GoalType definition; ai::EngineContractAccess::movement_fixture(*engine, definition);
        namespace auth = eawr::script::authoritative;
        auth::ServiceReport admission; auth::ScriptCommand command;
        command.issuer = ai::first_plan_instance; command.sequence = 1; command.verb = ai::verb_ai;
        command.arguments = {auth::Value{std::string("galactic_invade")}, auth::Value{auth::Handle{ai::handle_taskforce, ai::galactic_id_base(0) | 8}}};
        admission.commands.push_back(std::move(command)); done(engine->after_service(admission));
        const auto id = ai::block_id(ai::first_plan_instance, 1); const auto request = engine->block(id)->galactic_request;
        expect(world->native_invasion(request)->state == gc::GalacticSession::NativeInvasion::State::completed
            && !world->native_invasion(request)->success && !world->pending_native_invasion(),
            "equal-owner admission is terminal false without queueing a conflict");
        auth::ModuleManifest manifest;
        done(manifest.add("INVADE.LUA", "finished=false; result=true; function Check(block) finished=block.IsFinished(); result=block.Result() end"));
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = take(auth::ScriptScheduler::create(config, std::move(manifest)));
        std::vector<eawr::core::Diagnostic> errors;
        eawr::script::foc::detail::register_plan_bindings(scripts, host, errors);
        expect(errors.empty(), "actual shared block bindings register for equal-owner terminal polling");
        done(scripts.create_instance(ai::first_plan_instance, "INVADE.LUA"));
        const auto poll = [&](std::uint64_t sequence) {
            auth::ScriptEvent event; event.key = {scripts.completed_tick() + 1, auth::first_simulation_producer, 1, sequence};
            event.target = ai::first_plan_instance; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
            event.arguments = {auth::Value{auth::Handle{ai::handle_block, id}}}; done(scripts.submit_event(std::move(event)));
            auto report = take(scripts.service(executor)); expect(report.diagnostics.empty(), "equal-owner block Lua poll succeeds");
            expect(std::get<bool>(take(scripts.read_global(ai::first_plan_instance, "finished"))->data)
                && !std::get<bool>(take(scripts.read_global(ai::first_plan_instance, "result"))->data),
                "actual IsFinished returns true and Result returns false before and after reader retirement");
            done(engine->after_service(report));
        };
        poll(0); poll(1);
        expect(!world->native_invasion(request) && engine->block(id)->finished && !engine->block(id)->result,
            "equal-owner terminal poll retires its record while retaining a false block result");
        const auto build = eawr::checkpoint::game_identities(fixture()); eawr::checkpoint::GameLoadOptions load; load.script_requirement = eawr::campaign::ScriptRequirement::none; load.configure_session = configure;
        auto restored = take(eawr::checkpoint::load_game_checkpoint(take(eawr::checkpoint::save_game_checkpoint(session, build)), build, load, executor));
        expect(restored.session.state_sha256() == session.state_sha256()
            && restored.session.record().native_effects == session.record().native_effects,
            "equal-owner disk replay reconstructs the exact admitted nonqueued receipt and terminal retirement");
        if (baseline.empty()) baseline = session.state_sha256(); else expect(baseline == session.state_sha256(), "equal-owner block/retirement equality on1/2/4/8");
    }
}
void summary_hold_survives_undefended_resume() {
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto setup = fixture(); setup.interactive_seat = {1};
        setup.seats.front().kind = gc::SeatKind::human; setup.seats.front().human_side_id = 1;
        setup.fleet_control->pause = gc::PausePolicy::admit_all();
        setup.planets.front().owner = 2; setup.control->planets.front().ground_base = {};
        setup.control->ground_capability_types = {{1, f(1), false, false}, {2, {}, true, false}};
        setup.movement->contents = {{21, {{40, 1}}}, {22, {{41, 1}}}};
        auto game = take(cp::GameSession::create(setup)); gc::GalacticSession* world{};
        done(game.configure_native_replay_owners([&](auto& owner) {
            world = &owner; return eawr::core::Result<void>::success();
        }));
        // Keep dispatch explicit so the pending request can overlap a later summary hold.
        world->enable_native_invasions(true);
        const auto invasion = take(world->admit_native_invasion(1, 10));
        expect(invasion.admitted && invasion.queued, "undefended fixture retains its invasion before either pause owner");
        cp::AutoResolveOutcomeApplication outcome; outcome.planet_type = "Fixture_Planet";
        outcome.planet = 1; outcome.invader = 1; outcome.defender = 2;
        outcome.result.conflict = 90; outcome.result.winner = 1;
        done(game.stage_auto_resolve_outcome(outcome)); (void)take(game.step(executor));
        done(game.submit({{game.completed_tick(), {1}, 1}, gc::PauseGalaxy{}})); (void)take(game.step(executor));
        expect(game.battle_summary_hold() == 90 && world->clock().pause_depth == 2,
            "player pause and summary ownership overlap before undefended dispatch");
        done(world->dispatch_native_invasion(invasion.request, 0));
        expect(world->native_invasion(invasion.request)->state == gc::GalacticSession::NativeInvasion::State::completed
            && game.battle_summary_hold() == 90 && world->clock().pause_depth == 1,
            "undefended invasion resumes one level while summary ownership remains");
        auto after_dispatch = take(world->begin_native_actions(1, 8));
        const auto immediate = take(after_dispatch.admit_fleet(1, gc::SetFleetOrbitSlot{11, 1}, false));
        expect(!immediate.admitted && immediate.reason == gc::GalacticRejectReason::paused,
            "another owner's resume cannot clear the summary gate before the next world step");
        // Dispatch owns the world-service phase; journal the next direct action at a new frontier.
        (void)take(game.step(executor));
        const auto refused = take(world->admit_native_fleet(1, gc::SetFleetOrbitSlot{11, 1}));
        expect(!refused.admitted && refused.reason == gc::GalacticRejectReason::paused,
            "another owner's resume cannot clear the summary gate for a native human command");
        done(game.submit({{game.completed_tick(), {1}, 2}, gc::BattleSummaryAcknowledge{90}})); (void)take(game.step(executor));
        expect(!game.battle_summary_hold() && take(world->admit_native_fleet(1, gc::SetFleetOrbitSlot{11, 1})).admitted,
            "native human management is admitted again only after the summary releases");
        if (baseline.empty()) baseline = game.state_sha256();
        else expect(game.state_sha256() == baseline, "overlapping hold release equality on 1/2/4/8 workers");
    }
}
// #7826: a story's FORCE_CLICK_GUI on the pause control never unfreezes a galaxy held by an open battle summary (single player):
// a human resume is refused there until the acknowledgement, and the story toggle is refused the same way.
void summary_hold_refuses_a_story_pause_toggle() {
    eawr::platform::ThreadWorkerAdapter executor(1);
    auto setup = fixture(); setup.interactive_seat = {1};
    setup.seats.front().kind = gc::SeatKind::human; setup.seats.front().human_side_id = 1;
    setup.fleet_control->pause = gc::PausePolicy::admit_all();
    auto game = take(cp::GameSession::create(setup)); gc::GalacticSession* world{};
    done(game.configure_native_replay_owners([&](auto& owner) { world = &owner; return eawr::core::Result<void>::success(); }));
    eawr::sim::galactic::story::EventDef click;
    click.name = "PAUSE_TOGGLE"; click.type = "STORY_CLICK_GUI"; click.params[0] = {"b_go"}; click.perpetual = true;
    click.reward_type = "FORCE_CLICK_GUI"; click.reward_params[0] = {"b_play_pause"};
    eawr::sim::galactic::story::SubPlotDef plot; plot.name = "P.xml"; plot.owner = 1; plot.active = true; plot.events = {click};
    done(game.install_story({}, {{1, "p.xml"}}, {plot}));
    cp::AutoResolveOutcomeApplication outcome; outcome.planet_type = "Fixture_Planet";
    outcome.planet = 1; outcome.invader = 1; outcome.defender = 2;
    outcome.result.conflict = 90; outcome.result.winner = 1;
    done(game.stage_auto_resolve_outcome(outcome)); (void)take(game.step(executor));
    expect(game.battle_summary_hold() == 90 && world->clock().pause_depth == 1, "the open summary owns one pause level");
    std::uint64_t sequence = 0;
    const auto press = [&] {
        done(game.submit({{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{"b_go"}}));
        return take(game.step(executor));
    };
    for (int round = 0; round < 2; ++round) {
        const auto tick = press();
        expect(tick.story_triggers.size() == 1 && tick.story_triggers.front().outcome.rfind("refused: an open battle summary", 0) == 0
            && world->clock().pause_depth == 1 && game.battle_summary_hold() == 90,
            "a story toggle is refused at the summary's own pause level, like a human resume");
    }
    done(game.submit({{game.completed_tick(), {1}, ++sequence}, gc::BattleSummaryAcknowledge{90}})); (void)take(game.step(executor));
    expect(!game.battle_summary_hold() && world->clock().pause_depth == 0, "the acknowledgement releases the summary's level");
    const auto after = press();
    expect(after.story_triggers.size() == 1 && after.story_triggers.front().outcome == "applied" && world->clock().pause_depth == 1,
        "with no summary the story toggle pauses as usual");
}
void raid_native_disk() {
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto setup = raid_fixture();
        auto closed = setup;
        for (auto& access : closed.movement->access) if (access.player == 1 && access.planet == 3) access.accessible = false;
        auto blocked = take(gc::GalacticSession::create(closed));
        auto blocked_shadow = take(blocked.begin_native_actions(1, 8));
        const gc::MoveFleet command{10, {1, 2, 3}, {}, true};
        expect(take(blocked_shadow.admit_fleet(1, command, false)).admitted,
            "shadow defers final landing eligibility while travelling an ordinary intermediate hop");
        done(blocked.commit_native_actions(blocked_shadow));
        for (unsigned tick = 0; tick < 60; ++tick) (void)take(blocked.step(executor));
        expect(blocked.snapshot()->fleets().front().orbit == 2 && blocked.snapshot()->fleets().front().raid_destination == 3,
            "live publication preserves travel and the final raid target even while that target is inaccessible");
        expect(!take(blocked.admit_native_fleet(1, gc::MoveFleet{10, {2, 3}, {}, true})).admitted
            && !blocked.snapshot()->fleets().front().motion.transit,
            "final raid hop still enforces the target's landing eligibility");
        auto session = take(cp::GameSession::create(setup));
        gc::GalacticSession* owner{};
        done(session.configure_native_replay_owners([&](auto& world) {
            owner = &world; return eawr::core::Result<void>::success();
        }));
        auto shadow = take(owner->begin_native_actions(1, 8));
        expect(take(shadow.admit_fleet(1, command, false)).admitted, "shadow admits the complete raid destination through a friendly hop");
        const auto* predicted = shadow.fleet(10);
        expect(predicted && predicted->raid_destination == 3 && predicted->motion.transit
            && predicted->motion.transit->path == std::vector<gc::PlanetId>{1, 2}, "shadow retains the final target but schedules only the first hop");
        done(owner->commit_native_actions(shadow));
        const auto& actual = owner->snapshot()->fleets().front();
        expect(actual.raid_destination == predicted->raid_destination && actual.motion == predicted->motion,
            "ordered native publication agrees with the shadow raid admission");
        const auto build = eawr::checkpoint::game_identities(setup);
        for (const auto frontier : {0U, 4U}) {
            while (session.completed_tick() < frontier) (void)take(session.step(executor));
            const auto bytes = take(eawr::checkpoint::save_game_checkpoint(session, build));
            auto direct = take(eawr::checkpoint::load_game_checkpoint(bytes, build, {}, executor));
            auto replayed = take(eawr::checkpoint::replay_game_checkpoint_for_testing(bytes, build, {}, executor));
            expect(direct.session.state_sha256() == session.state_sha256()
                && replayed.session.state_sha256() == session.state_sha256(), "direct and historical native raid restore preserve target and one-hop transit");
            expect(replayed.session.record().native_effects == session.record().native_effects, "reconstructed raid journal retains the full destination request");
        }
        for (unsigned tick = 0; tick < 60; ++tick) (void)take(session.step(executor));
        const auto& arrived = owner->snapshot()->fleets().front();
        expect(arrived.orbit == 2 && !arrived.motion.transit && arrived.raid_destination == 3,
            "intermediate arrival retains the raid destination and waits for the next AI hop");
        expect(take(owner->admit_native_fleet(1, gc::MoveFleet{10, {2, 1}, {}})).admitted
            && !owner->snapshot()->fleets().front().raid_destination, "ordinary native movement clears the retained final raid target");
        const auto hash = session.state_sha256();
        if (baseline.empty()) baseline = hash; else expect(hash == baseline, "native raid shadow, publication and disk reconstruction agree on 1/2/4/8 workers");
    }
}
void native_journal_disk() {
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto session = take(cp::GameSession::create(fixture()));
        gc::GalacticSession* owner{};
        done(session.configure_native_replay_owners([&](auto& world) {
            owner = &world; return eawr::core::Result<void>::success();
        }));
        expect(take(owner->land_native_transports(1, 10)).admitted, "journal landing uses actual transports");
        expect(take(owner->launch_native_transport(1, 22, 10)).admitted, "journal launch retains actor");
        expect(take(owner->launch_native_transport(1, 21, 10)).admitted, "journal second launch retains actor");
        expect(take(owner->admit_native_fleet(1, gc::MergeFleets{11, 10})).admitted, "journal merge uses ordinary membership");
        expect(take(owner->admit_native_fleet(1, gc::MoveFleet{10, {1, 2}, {}})).admitted, "journal movement enters real transit");
        const auto build = eawr::checkpoint::game_identities(fixture());
        // Zero-frontier effects must reconstruct even when there are no ticks.
        const auto zero = take(eawr::checkpoint::save_game_checkpoint(session, build));
        auto restored_zero = take(eawr::checkpoint::load_game_checkpoint(zero, build, {}, executor));
        expect(restored_zero.session.state_sha256() == session.state_sha256(), "disk restore applies native effects at frontier zero");
        (void)take(session.step(executor)); (void)take(session.step(executor));
        const auto bytes = take(eawr::checkpoint::save_game_checkpoint(session, build));
        auto restored = take(eawr::checkpoint::load_game_checkpoint(bytes, build, {}, executor));
        expect(restored.session.state_sha256() == session.state_sha256(), "full disk reconstruction restores native transit");
        expect(restored.session.record().native_effects == session.record().native_effects, "native journal history retained exactly on disk restore");
        std::ostringstream trace;
        for (unsigned frame = 0; frame < 60; ++frame) {
            (void)take(session.step(executor)); (void)take(restored.session.step(executor));
            expect(restored.session.state_sha256() == session.state_sha256(), "uninterrupted and disk-restored native transit remain equal");
            trace << session.state_sha256();
        }
        if (baseline.empty()) baseline = trace.str(); else expect(baseline == trace.str(), "native disk continuation equality across 1/2/4/8 workers");
        auto replay = session.record();
        expect(take(gc::parse_replay(take(gc::write_replay(replay)))) == replay, "tag16 native journal canonical roundtrip");
        replay.native_effects.front().sequence = 0;
        expect(!gc::write_replay(replay), "native effect journal refuses noncanonical owner sequence");
    }
}
void window_reads() {
    auto world = take(gc::GalacticSession::create(fixture()));
    auto input_setup = fixture(); input_setup.fleets.clear(); input_setup.movement->contents.clear();
    auto input = take(gc::GalacticSession::create(std::move(input_setup)));
    struct Reader final : ga::NativeActions::WorldReader {
        const gc::GalacticSession& input;
        explicit Reader(const gc::GalacticSession& value) : input(value) {}
        std::shared_ptr<const gc::GalacticSnapshot> snapshot() const override { return input.snapshot(); }
        const gc::PlanetGraph* graph() const override { return nullptr; }
        const gc::GalacticSetup& setup() const override { return input.setup(); }
        std::uint64_t completed_tick() const override { return input.completed_tick(); }
        eawr::sim::EntityId next_entity_id() const override { return 123456; }
        std::uint64_t pause_depth() const override { return 1; }
    } reader(input);
    ga::NativeActions actions(world, std::make_shared<ai::GalacticFunding>(), {}, {});
    expect(actions.containing_fleet(1, 20) == 10, "unbound native reads see the live fleet");
    expect(actions.bind_world_reader(&reader) == nullptr, "window input is initially unbound");
    expect(actions.snapshot() == input.snapshot() && !actions.containing_fleet(1, 20),
        "native actor queries use the window snapshot even when the live world differs");
    expect(actions.next_entity_id() == 123456 && actions.identity_ceiling() == 123456,
        "native identity readers use the window frontier");
    const ga::QualifiedFreestore store;
    expect(take(actions.preflight_freestore_move(store, 1, 20, 2)) == ga::NativeActions::FreestoreMove::refused,
        "window pause input gates movement before an absent admission owner");
    expect(actions.bind_world_reader(nullptr) == &reader && actions.snapshot() == world.snapshot()
        && actions.containing_fleet(1, 20) == 10 && actions.next_entity_id() == world.next_entity_id(),
        "leaving the window restores live native reads");
}
void contracts() {
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = take(gc::GalacticSession::create(fixture())); world.set_hash_verification(true);
        auto funding = std::make_shared<ai::GalacticFunding>();
        auto actions = std::make_unique<ga::NativeActions>(world, funding, ga::NativeActions::Placement{}, std::map<gc::PlayerId, Fixed>{});
        bool pending{}; std::uint64_t searches{}; bind(*actions, world, pending, searches);
        const auto original = world.state_sha256();
        auto denied = take(world.admit_native_fleet(2, gc::MergeFleets{10, 11}));
        expect(!denied.admitted && denied.reason == gc::GalacticRejectReason::not_authorized && world.state_sha256() == original,
            "native regroup uses ordinary ownership validation without mutation");
        expect(!world.admit_native_fleet(1, gc::RemoveFleetMembers{10, {21, 21}}), "native fleet payload uses ordinary duplicate-member validation");
        auto landed = take(world.land_native_transports(1, 10));
        const auto& surface = world.snapshot()->control()->planets.front().landed;
        expect(landed.admitted && surface.size() == 2 && surface[0].id == 22 && surface[1].id == 21,
            "WGA-234 direct allied landing scans reverse fleet order with authored equality capacity");
        expect(take(world.land_native_transports(1, 10)).admitted && world.snapshot()->control()->planets.front().landed.size() == 2,
            "capacity equality returns an admitted empty landing operation");
        expect(take(world.launch_native_transport(1, 22, 10)).admitted && take(world.launch_native_transport(1, 21, 10)).admitted,
            "WGA-227 surface transports launch into retained fleet with real containment");
        expect(world.snapshot()->control()->planets.front().landed.empty(), "same-call readers see completed launch containment");
        auto merged = take(world.admit_native_fleet(1, gc::MergeFleets{11, 10}));
        expect(merged.admitted && world.snapshot()->fleets().size() == 1 && world.snapshot()->fleets().front().members.back().id == 23,
            "WGA-227 formation reuses accepted merge and original identities");
        (void)world.cached_state_hash();
        ga::ActionRequest request; request.kind = ga::ActionKind::move; request.player = 1; request.object = 10; request.target = 3;
        const auto admitted = take(actions->admit(request));
        expect(admitted.admitted && world.snapshot()->fleets().front().motion.transit->path == std::vector<gc::PlanetId>{1, 2},
            "first native reader observes departure and only ordinary path node one");
        bool restored{}, gated{}, resumed{}; std::uint64_t steps{};
        std::ostringstream trace;
        while (!take(actions->poll_movement(admitted.request)).finished && steps < 120) {
            (void)take(world.step(executor)); ++steps;
            if (!restored && steps == 2) {
                const auto state = take(actions->capture()); const auto hash = take(actions->state_hash());
                actions.reset(); actions = std::make_unique<ga::NativeActions>(world, funding, ga::NativeActions::Placement{}, std::map<gc::PlayerId, Fixed>{});
                bind(*actions, world, pending, searches); done(actions->restore(state));
                expect(take(actions->state_hash()) == hash, "exact retained request/actor/policy/event cursor restore mid-transit");
                auto corrupt = state; corrupt.components.begin()->second.push_back(0);
                expect(!actions->restore(corrupt) && take(actions->state_hash()) == hash, "failed movement restore leaves native state intact"); restored = true;
            }
            if (!gated && world.snapshot()->fleets().front().orbit == 2) {
                pending = true; const auto before = searches;
                const auto waiting = take(actions->poll_movement(admitted.request));
                expect(!waiting.finished && waiting.advance_requested && searches == before && world.snapshot()->fleets().front().orbit == 2,
                    "WGA-229 any global conflict defers next hop and retains advance request");
                done(actions->movement_conflict(admitted.request, 2, true));
                expect(!take(actions->poll_movement(admitted.request)).advance_requested, "WGA-231 begin clears movement flags");
                done(actions->movement_conflict(admitted.request, 2, false));
                pending = false; gated = true;
                const auto saved = take(actions->capture()); done(actions->restore(saved));
                resumed = true;
            }
            const auto state = take(actions->poll_movement(admitted.request));
            trace << world.cached_state_hash().get() << take(actions->state_hash()) << state.finished;
        }
        const auto final = take(actions->poll_movement(admitted.request));
        expect(final.finished && final.actor == 10 && world.snapshot()->fleets().front().orbit == 3 && searches == 2 && restored && gated && resumed,
            "two real hops complete with retained actor result and one world-path search per eligible hop");
        if (baseline.empty()) baseline = trace.str(); else expect(baseline == trace.str(), "movement hashes/state/event continuation equal on 1/2/4/8 workers");
    }
}
void changed_path() {
    eawr::sim::InlineExecutor executor;
    auto world = take(gc::GalacticSession::create(fixture()));
    auto funding = std::make_shared<ai::GalacticFunding>(); ga::NativeActions actions(world, funding, {}, {});
    bool deny_destination{}; std::uint64_t searches{};
    actions.bind_admission_gate([] { return false; });
    actions.bind_movement([&](auto player, const auto& snapshot) {
        ++searches; auto input = copied(player, snapshot);
        if (deny_destination) {
            input.access.back().relation = gc::PathRelation::hostile;
            input.access.back().ai_classification_succeeded = true;
            input.access.back().ai_relation = gc::PathRelation::hostile;
        }
        return eawr::core::Result<ga::NativeActions::MovementInput>::success(std::move(input));
    }, [] { return false; }, [&](auto player, auto actor) { return world.recheck_native_orbit(player, actor); });
    ga::ActionRequest request; request.kind = ga::ActionKind::move; request.player = 1; request.object = 10; request.target = 3;
    const auto accepted = take(actions.admit(request));
    std::uint64_t frames{};
    while (world.snapshot()->fleets().front().orbit != 2 && frames++ < 60) (void)take(world.step(executor));
    deny_destination = true;
    const auto result = take(actions.poll_movement(accepted.request));
    expect(result.finished && result.actor == 10 && world.snapshot()->fleets().front().orbit == 2 && searches == 2,
        "changed live path facts terminate at intermediate system rather than traverse cached predecessors or invent success");
}
// #5489: the population projection memo must be invisible: fleet-only movement ticks with hash verification on
// (which recomputes the projection on every memo hit and throws on a difference) match a run with the memo off.
// The fixture plus the economy/production/census services that make refresh_population run (it returns early without a census).
gc::GalacticSetup census_fixture() {
    auto s = fixture();
    s.player_economy.emplace(); s.fiscal.emplace(); s.production.emplace(); s.census.emplace();
    s.production->maximum_human_queue = 1;
    s.fleet_control->types.push_back({100}); s.census->types = {{1, f(1)}, {2, f(1)}, {100, {}}};
    for (const auto& player : s.players) {
        gc::GalacticPlayerEconomy economy; economy.player = player.player_id;
        s.player_economy->players.push_back(economy);
        s.fiscal->players.push_back({player.player_id, false, f(1)});
        s.production->players.push_back({player.player_id, false, true, false, {}, {}, {}, {}, {}, {}});
        // Player 1's units on planet 3 do not count: the fleet's arrival there changes the projection, so a key that
        // misses the fleet's orbit reuses a stale result and the verifier throws.
        s.census->players.push_back({player.player_id, 100, true, player.player_id == 1 ? std::vector<gc::PlanetId>{3} : std::vector<gc::PlanetId>{}});
    }
    const auto actor = [&](eawr::sim::EntityId id, gc::TypeId type, gc::PlayerId owner, gc::PlanetId planet, eawr::sim::EntityId parent, gc::ActorCombatRole role) {
        gc::CensusObject row{id, type, owner, planet, parent, false, false, type};
        row.combat_role = role; row.abilities.present = role == gc::ActorCombatRole::ordinary; row.garrison = false;
        s.census->objects.push_back(row);
    };
    for (const auto& planet : s.planets) {
        s.fiscal->planets.push_back({planet.id, {}});
        gc::PlanetProduction row; row.planet = planet.id; s.production->planets.push_back(row);
        actor(planet.id, 100, planet.owner, planet.id, 0, gc::ActorCombatRole::ordinary);
    }
    for (const auto& fleet : s.fleets) {
        // Container 0: a census container of the orbit planet would pin the fleet to that planet for the whole run.
        actor(fleet.id, 100, fleet.owner, fleet.orbit, 0, gc::ActorCombatRole::fleet);
        for (const auto& member : fleet.members) actor(member.id, member.type, fleet.owner, fleet.orbit, fleet.id, gc::ActorCombatRole::ordinary);
    }
    std::sort(s.census->objects.begin(), s.census->objects.end(), [](const auto& x, const auto& y) { return x.id < y.id; });
    return s;
}
void population_memo_equality() {
    eawr::sim::InlineExecutor executor;
    // Runs: 0 memo on, 1 memo off, 2 negative control (memo on with the fleet orbit dropped from its key, verifier off).
    std::array<std::string, 3> traces, population;
    std::array<std::set<std::int64_t>, 3> used;
    for (std::size_t run = 0; run < 3; ++run) {
        auto world = take(gc::GalacticSession::create(census_fixture()));
        world.set_hash_verification(run != 2); world.set_population_memo(run != 1); world.set_population_memo_drop_orbit(run == 2);
        auto funding = std::make_shared<ai::GalacticFunding>(); ga::NativeActions actions(world, funding, {}, {});
        bool pending{}; std::uint64_t searches{}; bind(actions, world, pending, searches);
        ga::ActionRequest request; request.kind = ga::ActionKind::move; request.player = 1; request.object = 10; request.target = 3;
        const auto accepted = take(actions.admit(request));
        std::ostringstream trace, values; std::uint64_t steps{};
        while (!take(actions.poll_movement(accepted.request)).finished && steps < 120) {
            (void)take(world.step(executor)); ++steps; trace << world.cached_state_hash().get();
            if (const auto& production = world.snapshot()->production()) for (const auto& player : production->players) if (player.player == 1) {
                values << player.population_used.raw() << ','; used[run].insert(player.population_used.raw());
            }
        }
        expect(steps > 2 && world.snapshot()->fleets().front().orbit == 3, "population memo case moves the fleet across ordinary hops");
        trace << world.state_sha256(); traces[run] = trace.str(); population[run] = values.str();
    }
    std::cout << "population memo case: distinct used values on=" << used[0].size() << " off=" << used[1].size() << " negative-control=" << used[2].size()
        << " series on=" << population[0] << " control=" << population[2] << std::endl;
    expect(used[1].size() > 1, "the fleet's arrival changes the projected population, so the memo key is exercised");
    expect(population[0] == population[1] && traces[0] == traces[1],
        "population projection memo on equals memo off per tick and state under hash verification");
    expect(population[2] != population[1],
        "negative control: a memo key without the fleet orbit reuses a stale projection and the comparison detects it");
}
// WGA-230 (#9976): a corruption-benefiting move passes occupied intermediate planets; the world bills the bribe through
// the path. The leg ends at the first planet that is free or the mover's own, or at the destination.
void bribed_traversal_without_owner() {
    const auto leg = [](const gc::PlayerId third) {
        auto world = take(gc::GalacticSession::create(fixture(true)));
        auto funding = std::make_shared<ai::GalacticFunding>(); ga::NativeActions actions(world, funding, {}, {});
        actions.bind_admission_gate([] { return false; });
        actions.bind_movement([&](auto player, const auto& snapshot) {
            auto input = copied(player, snapshot);
            input.benefits_from_corruption = true; input.orbital_occupants[2] = 2; input.orbital_occupants[3] = third;
            return eawr::core::Result<ga::NativeActions::MovementInput>::success(std::move(input));
        }, [] { return false; }, [&](auto player, auto actor) { return world.recheck_native_orbit(player, actor); });
        ga::ActionRequest request; request.kind = ga::ActionKind::move; request.player = 1; request.object = 10; request.target = 4;
        const auto accepted = take(actions.admit(request));
        const auto state = take(actions.poll_movement(accepted.request));
        const auto transit = world.snapshot()->fleets().front().motion.transit; // a copy: the span and snapshot are temporaries
        expect(!state.finished && transit, "an AI move past an occupied intermediate hop departs instead of ending before it");
        return transit ? std::vector<gc::PlanetId>(transit->path.begin(), transit->path.end()) : std::vector<gc::PlanetId>{};
    };
    expect(leg(0) == std::vector<gc::PlanetId>{1, 2, 3}, "the bribed leg ends at the first free planet");
    expect(leg(1) == std::vector<gc::PlanetId>{1, 2, 3}, "the bribed leg ends at the mover's own orbit");
    expect(leg(2) == std::vector<gc::PlanetId>{1, 2, 3, 4}, "a second occupied intermediate planet is bribed through, not fought");
}
void skipped_arrival_polls() {
    eawr::sim::InlineExecutor executor; auto world = take(gc::GalacticSession::create(fixture()));
    auto funding = std::make_shared<ai::GalacticFunding>(); ga::NativeActions actions(world, funding, {}, {});
    bool pending{}; std::uint64_t searches{}; bind(actions, world, pending, searches);
    ga::ActionRequest request; request.kind = ga::ActionKind::move; request.player = 1; request.object = 10; request.target = 3;
    const auto accepted = take(actions.admit(request));
    for (unsigned frame = 0; frame < 60; ++frame) (void)take(world.step(executor));
    expect(world.snapshot()->fleets().front().orbit == 2 && actions.movements().at(accepted.request).advance_requested,
        "arrival notification retained after its tick events disappear without a block poll");
    const auto saved = take(actions.capture()); done(actions.restore(saved));
    expect(!take(actions.poll_movement(accepted.request)).finished && world.snapshot()->fleets().front().motion.transit,
        "late poll consumes retained arrival after native restore and advances second hop");
    for (unsigned frame = 0; frame < 60; ++frame) (void)take(world.step(executor));
    expect(take(actions.poll_movement(accepted.request)).finished && world.snapshot()->fleets().front().orbit == 3 && searches == 2,
        "late final poll completes despite missing the final arrival tick too");
}
void arrival_then_conflict_before_poll() {
    eawr::sim::InlineExecutor executor;
    auto world = take(gc::GalacticSession::create(fixture()));
    auto funding = std::make_shared<ai::GalacticFunding>(); ga::NativeActions actions(world, funding, {}, {});
    bool pending{}; std::uint64_t searches{}; bind(actions, world, pending, searches);
    ga::ActionRequest request; request.kind = ga::ActionKind::move; request.player = 1; request.object = 10; request.target = 3;
    const auto accepted = take(actions.admit(request));
    for (unsigned frame = 0; frame < 120 && world.snapshot()->fleets().front().orbit != 2; ++frame)
        (void)take(world.step(executor));
    expect(world.snapshot()->fleets().front().orbit == 2 && actions.movements().at(accepted.request).advance_requested,
        "ordered arrival listener consumes event before any block poll");
    pending = true; done(actions.movement_conflict(accepted.request, 2, true));
    const auto orbit_entry = world.snapshot()->fleets().front().motion.orbit_entry;
    const auto state = take(actions.poll_movement(accepted.request));
    expect(!state.finished && !state.advance_requested && searches == 1
        && world.snapshot()->fleets().front().motion.orbit_entry == orbit_entry,
        "poll cannot replay consumed arrival after conflict begin clears both flags");
    pending = false; done(actions.movement_conflict(accepted.request, 2, false));
    (void)take(actions.poll_movement(accepted.request));
    expect(searches == 2 && world.snapshot()->fleets().front().motion.transit.has_value(),
        "matching conflict end resumes the next ordinary hop");
}
void packed_remnant_hash() {
    auto setup = fixture(); setup.fleet_control->types = {{1, false, true, false}, {2, false, true, true}, {3, false, true, true}};
    setup.movement->types[0].squadron_capacity = 1;
    setup.movement->types[1] = {2, {}, f(50), 0, false, true, false, false};
    setup.movement->types.push_back({3, {}, f(60), 0, false, true, false, false});
    // WGM-118/151 classifies each squadron by its first fighter. Keep the
    // carrier hyperspace-capable while both fighters enter the slow bucket.
    setup.movement->types.push_back({4, {}, {}, 0, false, false, false, false});
    setup.fleet_control->types.push_back({4, false, true, false});
    setup.fleets[0].members.back().type = 3;
    setup.movement->contents = {{21, {{31, 4}}}, {22, {{32, 4}}}};
    setup.control->types.push_back({3, 0, false, false});
    setup.control->types.push_back({4, 1, false, false});
    auto world = take(gc::GalacticSession::create(setup)); world.set_hash_verification(true);
    eawr::sim::InlineExecutor executor; (void)take(world.step(executor));
    const auto frontier = world.next_entity_id(); (void)world.cached_state_hash();
    const auto admitted = take(world.admit_native_fleet(1, gc::MoveFleet{10, {1, 2}, {}}));
    expect(admitted.admitted && world.next_entity_id() == frontier + 1 && world.snapshot()->fleets().size() == 3,
        "native packed departure allocates a real remnant with persistent identities");
    expect(world.cached_state_hash().get() == world.state_sha256(), "remnant allocation invalidates cached session/allocator section");
}
void native_management_gate() {
    auto setup = fixture(); setup.seats.front().kind = gc::SeatKind::human; setup.seats.front().human_side_id = 1;
    setup.fleet_control->gates.queued_campaign_conflict = true;
    setup.control->planets.front().landed.push_back({24, 2, 1});
    setup.movement->contents.push_back({24, {}});
    auto world = take(gc::GalacticSession::create(setup));
    auto funding = std::make_shared<ai::GalacticFunding>(); ga::NativeActions actions(world, funding, {}, {});
    actions.bind_admission_gate([] { return true; });
    const auto original = world.state_sha256();
    ga::ActionRequest request; request.player = 1; request.kind = ga::ActionKind::regroup; request.object = 11; request.target = 10;
    expect(!take(actions.admit(request)).admitted, "native regroup receives actual pending-local-conflict management gate");
    request.kind = ga::ActionKind::land; request.object = 10;
    expect(!take(actions.admit(request)).admitted, "native landing preserves the ordinary pending-local-conflict landing gate");
    request.kind = ga::ActionKind::launch; request.object = 24;
    expect(!take(actions.admit(request)).admitted && world.snapshot()->control()->planets.front().landed.front().id == 24,
        "native launch preserves gate and surface containment on rejected fleet admission");
    expect(world.state_sha256() == original, "all gated native management operations retain the original world hash");
}
void installed() {
    std::string root = eawr::testing::game_root().value_or("");
    if (root.empty()) throw std::runtime_error("installed movement requires EAWR_EAW_GAME_ROOT");
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(take(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(root) / folder / "Data")).mount);
    const auto files = take(eawr::vfs::Vfs::mount(mounts));
    const auto catalog = take(eawr::data::load_catalog(files, eawr::data::Profile::foc));
    const auto data = take(eawr::data::galactic::load_galactic_data(files, catalog.catalog));
    const auto types = eawr::units::galactic_type_table(catalog.catalog);
    constexpr std::string_view campaign = "Sandbox_Equal_Footing_Rebel";
    const auto* source = data.campaign(campaign); if (!source) throw std::runtime_error("stock campaign absent");
    cp::CampaignSetupOptions options; options.seed = 42; gc::PlayerId empire{};
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        options.players.push_back({{id, id, 0}, faction.name, true});
        const bool human = faction.name == source->starting_active_player;
        if (human) options.solo_reference_human = id;
        if (faction.name == "Empire") empire = id;
        if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id,
            human ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, human ? id : 0});
    }
    std::vector<std::string> names; for (const auto& type : types.types) names.push_back(type.name);
    std::sort(names.begin(), names.end()); for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
    const auto plan = take(cp::plan_live_campaign_setup(files, data, types, campaign, options, "Normal_Default"));
    const auto services = take(cp::prepare_live_campaign_services(files, catalog.catalog, data, types, plan, "Normal_Default"));
    auto root_campaign = take(cp::CampaignRoot::create(plan, services));
    const auto setup = root_campaign.game()->galaxy().setup();
    if (!empire || empire == options.solo_reference_human) throw std::runtime_error("stock Normal Empire AI absent");
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = take(gc::GalacticSession::create(setup)); world.set_hash_verification(true);
        bool pending{}; std::uint64_t searches{};
        auto funding = std::make_shared<ai::GalacticFunding>();
        ga::NativeActions actions(world, funding, {}, {}); bind(actions, world, pending, searches);
        ga::ActionRequest request; request.kind = ga::ActionKind::move; request.player = empire;
        // A real owned fleet and a friendly two-hop route: no debug relocation,
        // type-only force fabrication or execution threat-matrix predecessor.
        const auto facts = copied(empire, *world.snapshot());
        gc::PathOptions policy; policy.ai_player = true; policy.ai_restrictions = false; policy.allow_bad_if_no_force = false;
        for (const auto& fleet : world.snapshot()->fleets()) {
            if (fleet.owner != empire || !fleet.orbit || fleet.members.empty()) continue;
            for (const auto& destination : setup.planets) {
                if (destination.owner != empire || destination.id == fleet.orbit) continue;
                const auto path = take(gc::find_planet_path(*world.graph(), fleet.orbit, destination.id, facts.access, policy));
                if (path.planets.size() >= 3) { request.object = fleet.id; request.target = destination.id; break; }
            }
            if (request.object) break;
        }
        if (!request.object) throw std::runtime_error("stock Normal Empire has no two-hop friendly route");
        const auto accepted = take(actions.admit(request)); if (!accepted.admitted) throw std::runtime_error("stock fleet cannot depart");
        bool restored{}; std::uint64_t steps{}; std::ostringstream trace;
        while (!take(actions.poll_movement(accepted.request)).finished && steps < 12000) {
            (void)take(world.step(executor)); ++steps;
            if (!restored && steps == 2) {
                const auto saved = take(actions.capture()); done(actions.restore(saved)); restored = true;
            }
            trace << world.cached_state_hash().get() << take(actions.state_hash());
        }
        const auto final = take(actions.poll_movement(accepted.request));
        expect(final.finished && final.actor == request.object && searches >= 2 && restored,
            "installed Normal Empire native movement traverses two ordinary hops and restores mid-transit");
        const auto at = std::find_if(world.snapshot()->fleets().begin(), world.snapshot()->fleets().end(), [&](const auto& fleet) { return fleet.id == request.object; });
        expect(at != world.snapshot()->fleets().end() && at->orbit == request.target, "installed real fleet reaches retained destination");
        if (baseline.empty()) baseline = trace.str(); else expect(baseline == trace.str(), "installed ordinary movement equality on 1/2/4/8 workers");
        std::cout << "stock movement workers=" << workers << " fleet=" << request.object << " destination=" << request.target
            << " hops=" << searches << " frames=" << steps << '\n';
    }
}
}
int case_galactic_ai_movement_tests(int argc, char** argv) {
    if (!eawr::testing::support_contract_self_test()) {
        std::cerr << "FAIL: shared check/require self-test\n";
        return 1;
    }
    try {
        window_reads();
        if (argc == 2 && std::string_view(argv[1]) == "--installed") installed();
        else { raid_script_and_movement(); raid_capability_lost_before_commit(); raid_native_disk(); shared_movement_block(); exited_plan_keeps_its_registered_movement(); movement_associations(); taskforce_containment(); invasion_queue_disk(); native_invasion_reopen(); invasion_retention(); equal_owner_invasion_block(); summary_hold_survives_undefended_resume(); summary_hold_refuses_a_story_pause_toggle(); native_journal_disk(); contracts(); changed_path(); bribed_traversal_without_owner(); skipped_arrival_polls(); arrival_then_conflict_before_poll(); packed_remnant_hash(); native_management_gate(); population_memo_equality(); }
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
