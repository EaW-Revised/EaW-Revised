// Insert before the anonymous namespace; this is fixture setup only.

#include "../support/env.hpp"
#include "eawr/script/script_text.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "galactic_ai_execution.hpp"
#include "galactic_ai_execution_state.hpp"
#include "galactic_ai_actions.hpp"
#include "galactic_ai_state.hpp"
#include "tactical_ai_internal.hpp"
#include "ai_script_evaluators.hpp"
#include "galactic_ai_world.hpp"
#include "galactic_ai_selection_content.hpp"
#include "galactic_ai_execution_work.hpp"
#include "../../src/campaign/galactic_ai_runtime.hpp"
#include "eawr/core/gc_ai_stats.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/campaign/starting_forces.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/galactic_bridge.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eawr::script::foc::ai {
struct EngineContractAccess {
    static void magic_fixture(Engine& engine, tactical::PlayerId player, std::uint64_t instance,
        sim::EntityId planet, tactical::TypeId type) {
        PlayerAi owner; owner.player = player; engine.players_.push_back(std::move(owner));
        Plan plan; plan.id = plan.goal = 7; plan.instance = instance; plan.player = player;
        plan.definition = 0; plan.taskforces = {1}; plan.target_object = planet;
        engine.players_.back().running.emplace(plan.id, plan); engine.players_.back().plan_of_instance[instance] = plan.id;
        TaskForce force; force.id = 1; force.plan = plan.id; force.name = "MainForce"; force.types = {type};
        force.sources = {0}; force.producers = {0};
        engine.players_.back().taskforces.emplace(force.id, std::move(force));
        Target target; target.id = 1; target.object = planet; engine.targets_.emplace(target.id, std::move(target));

        engine.rebuild_runtime_index();
    }
    static void complete_native(Engine& engine) { engine.service_execution(engine.players_.front()); }
    static void activation_members(Engine& engine, std::vector<sim::EntityId> members) {
        engine.players_.front().taskforces.at(1).units = std::move(members);
    }
    static PlayerAi& execution_fixture(Engine& engine, std::size_t tasks) {
        PlayerAi owner; owner.player = 1; owner.galactic = true;
        owner.functions.push_back({&engine.data_.goals.at("GOAL"), "GOAL", nullptr, {}});
        Goal goal; goal.id = goal.plan = 7; goal.target = 1; goal.active = true; owner.active.push_back(goal);
        Plan plan; plan.id = plan.goal = 7; plan.player = 1; plan.definition = 0; plan.taskforces = {1};
        owner.running.emplace(plan.id, plan);
        TaskForce force; force.id = 1; force.plan = 7; force.name = "Main";
        owner.taskforces.emplace(force.id, force);
        Block block; block.id = 1; block.taskforce = 1; block.kind = Block::Kind::produce;
        owner.blocks.emplace(block.id, block);
        BuildTask task; task.taskforce = task.block = 1; task.type = 100; task.source = 0;
        owner.tasks.assign(tasks, task);
        engine.players_.clear(); engine.players_.push_back(std::move(owner));
        Target target; target.id = 1; target.object = 20; engine.targets_[1] = target;
        engine.rebuild_runtime_index();
        return engine.players_.front();
    }
    static void execution(Engine& engine) { engine.service_galactic_execution(engine.players_.front()); }
    static void frame(Engine& engine, std::int64_t frame) { engine.frame_ = frame; }
    static void target_object(Engine& engine, sim::EntityId object) { engine.targets_.at(1).object = object; }
    // The plan of execution_fixture runs as this script instance; its events wait in the engine.
    static void plan_script(Engine& engine, authoritative::ScriptScheduler& scripts, std::uint64_t instance) {
        engine.scripts_ = &scripts; engine.players_.front().running.at(7).instance = instance;
    }
    static const std::vector<authoritative::ScriptEvent>& events(const Engine& engine) { return engine.events_; }
    static bool culled(const Engine& engine, const PlayerAi& player, std::size_t function, std::uint64_t target) {
        return engine.galactic_culled(player, function, engine.target(target));
    }
    static void reindex(Engine& engine) { engine.rebuild_runtime_index(); }
    // Three proposable functions over target 1 (planet 20): GOAL, GOAL_B (Is_Like GOAL) and the global GOAL_G (no target).
    static PlayerAi& propose_fixture(Engine& engine, bool planet_goal_active) {
        PlayerAi owner; owner.player = 1; owner.galactic = true; owner.per_frame = 1; owner.targets = {1};
        for (const char* name : {"GOAL", "GOAL_B", "GOAL_G"}) {
            owner.functions.push_back({&engine.data_.goals.at(name), name, nullptr, {}});
            owner.proposal_counts[name] = 1;
        }
        if (planet_goal_active) { Goal goal; goal.id = 7; goal.function = 0; goal.target = 1; goal.active = true; owner.active.push_back(goal); }
        Goal global; global.id = 9; global.function = 2; global.target = 0; global.active = true; owner.active.push_back(global);
        engine.players_.clear(); engine.players_.push_back(std::move(owner));
        Target target; target.id = 1; target.object = 20; engine.targets_[1] = target;
        engine.rebuild_runtime_index();
        return engine.players_.front();
    }
    static void propose(Engine& engine, PlayerAi& player) { engine.propose(player); }
    static void aim(Engine& engine, std::uint64_t planet) { engine.targets_.at(1).object = planet; }
    static bool start_unrevealed(const Engine& engine, const PlayerAi& player) { return engine.start_unrevealed(player); }
    static void decision_players(Engine& engine) {
        engine.players_.clear();
        for (const tactical::PlayerId id : {1U, 2U}) {
            PlayerAi owner; owner.player = id; owner.galactic = true;
            owner.type = &engine.data_.players.begin()->second; // the registry's commit refuses writes of a player without one
            engine.players_.push_back(std::move(owner));
        }
        engine.rebuild_runtime_index(); engine.freeze_galactic_decision_reads();
    }
    static core::Result<void> commit(Engine& engine, authoritative::ScriptScheduler& scripts) {
        auto committed = engine.commit_effects(scripts); engine.finish_galactic_decision_reads(); return committed;
    }
};
}


namespace {
namespace ga = eawr::script::foc::galactic_ai;
namespace ai = eawr::script::foc::ai;
namespace foc = eawr::script::foc;
namespace gc = eawr::sim::galactic;
namespace auth = eawr::script::authoritative;
namespace cp = eawr::campaign;
using galactic_test::expect;
using ga::Number;
using eawr::sim::math::Fixed;
Fixed whole(std::int64_t value) { return Fixed::from_integer(value).value(); }
using eawr::testing::result_diagnostic::take;

void unnamed_ground_activation() {
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto setup = gc::synthetic_galaxy({});
        setup.seats.push_back({{3}, 1, gc::SeatKind::ai, 0, false, 0});
        setup.seats.push_back({{4}, 2, gc::SeatKind::ai, 0, false, 0});
        setup.seat_control = gc::SeatControlSetup{{{1, {1}, false}, {2, {2}, false}},
            {{1, gc::FactionControl::human, gc::FactionControl::ai, {}, {}},
                {2, gc::FactionControl::human, gc::FactionControl::ai, {}, {}}}};
        const auto player = setup.seats.front().player;
        const auto actor = setup.fleets.front().members.front().id;
        const auto planet = setup.fleets.front().orbit;
        auto session = take(gc::GalacticSession::create(setup));
        auto world = std::make_shared<ai::GalacticWorld>(ai::GalacticPerceptionSetup{});
        take(world->bind(session.snapshot(), {}, executor, 0, session.next_entity_id()));
        auto host = std::make_shared<foc::detail::Host>(); host->ai_world = world; host->view = world->view();
        ai::Engine engine(host, {}, {}); host->engine = &engine;
        ai::EngineContractAccess::magic_fixture(engine, player, 1, planet, 1);
        ai::EngineContractAccess::activation_members(engine, {actor, 999999}); // absent member has no planet
        auth::ModuleManifest manifest;
        take(manifest.add("Ground.lua", "function Check(tf) assert(tf.Activate_Ability() == nil) end"));
        auth::SessionConfig config; config.tick_duration = {1, 30}; config.galactic_clock = true;
        auto scripts = take(auth::ScriptScheduler::create(config, std::move(manifest)));
        std::vector<eawr::core::Diagnostic> errors;
        foc::detail::register_plan_bindings(scripts, host, errors);
        expect(errors.empty(), "WGCH-167 taskforce activation registers");
        take(scripts.create_instance(1, "Ground.lua"));
        auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, 1, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
        event.arguments = {auth::Value{auth::Handle{ai::handle_taskforce, 1}}};
        take(scripts.submit_event(std::move(event)));
        auto story = take(auth::ScriptScheduler::create(config, {}));
        auto bridge = take(auth::ScriptedGalacticSession::create(std::move(session), std::move(scripts), std::move(story)));
        take(bridge.bind_ground_abilities());
        const gc::GameCommand dropout{{0, setup.seats.front().seat_id, 1}, gc::SeatLeave{}};
        auto tick = take(bridge.step(executor, std::span(&dropout, 1)));
        expect(tick.ai && tick.ai->diagnostics.empty() && bridge.pending_script_commands() == 1,
            "WGCH-167 unnamed activation stages one request for the present member, without calling the world");
        tick = take(bridge.step(executor));
        expect(tick.script_input.size() == 1 && tick.script_input.front().accepted
            && tick.script_input.front().accepted->key.seat == gc::SeatId{3},
            "WGCH-167 deferred activation routes through the actor owner's newly active dropout AI seat");
        if (!tick.script_input.empty() && tick.script_input.front().accepted) {
            const auto* payload = std::get_if<gc::DeployGroundAbility>(&tick.script_input.front().accepted->payload);
            expect(payload && payload->actor == actor && payload->planet == planet,
                "WGCH-167 canonical command preserves member identity and its actual planet");
        }
    }
}

void execution_work_contracts() {
    ai::AiData data; ai::GoalType goal; goal.name = "GOAL"; goal.reachability = "ANY";
    data.goals.emplace(goal.name, goal);
    ai::PlanDef plan; plan.name = "FIXTURE"; plan.allow_free_store = true;
    plan.taskforces.resize(2);
    {
        gc::SyntheticGalaxyOptions options; options.players = 1; options.planets = 2;
        options.fleets_per_player = options.members_per_fleet = 1;
        auto session = take(gc::GalacticSession::create(gc::synthetic_galaxy(options)));
        auto host = std::make_shared<foc::detail::Host>();
        host->galactic_execution = std::make_shared<ga::NativeActions>(session, std::make_shared<ai::GalacticFunding>(),
            ga::NativeActions::Placement{}, std::map<gc::PlayerId, Fixed>{});
        ai::Engine engine(host, data, {plan});
        auto& player = ai::EngineContractAccess::execution_fixture(engine, 0);
        player.blocks.clear();
        // Interleave two tasks per block in reverse block order. Reduction must
        // visit each indexed row once, including retained finished tasks.
        for (unsigned pass = 0; pass != 2; ++pass) for (std::uint64_t id = 64; id != 0; --id) {
            ai::Block block; block.id = id; player.blocks.emplace(id, block);
            ai::BuildTask task; task.block = id; task.finished = true;
            task.failed = pass == 1 && id % 2 == 0;
            if (task.failed) task.galactic_assembly = ai::BuildTask::GalacticAssembly::failed;
            player.tasks.push_back(task);
        }
        ai::EngineContractAccess::reindex(engine); ai::EngineContractAccess::execution(engine);
        auto work = ai::galactic_execution_work();
        expect(work.indexed_tasks == 128 && work.reduced_tasks == 128,
            "execution block reduction is linear in retained tasks");
        for (const auto& [id, block] : player.blocks)
            expect(block.finished && block.result, "interleaved blocks all return true once their tasks end");
        ai::EngineContractAccess::execution(engine); work = ai::galactic_execution_work();
        expect(work.reduced_tasks == 128, "a repeated reduction reads each retained task once again");
    }
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        gc::GalacticSetup configured; configured.players = {{1, 1, 0}};
        configured.planets = {{10, {}, 1}, {20, {whole(3), whole(4), {}}, 1}};
        configured.player_economy = gc::PlayerEconomySetup{{{1, whole(200), whole(1000), 2, 5}}};
        configured.fiscal = gc::FiscalSetup{whole(2500), {{1, true, whole(1)}}, {{10, {}}, {20, {}}}};
        configured.rules.fiscal_cycle_frames = 10000;
        configured.rules.maximum_fleet_movement_distance = Fixed{};
        configured.fleets = {{30, 1, 10, {{31, 100}, {32, 100}}}};
        configured.fleet_control = gc::FleetControlSetup{{}, {{100, false, true, false}}, {}};
        configured.production = gc::ProductionSetup{5, {{1, false, true, true, whole(50), {}, {}, {}, {}, {}}}, {}};
        gc::PlanetProduction producer; producer.planet = 10; producer.target_owner = producer.starbase_owner = producer.ground_occupier = 1;
        producer.enabled = producer.surface_accessible = true; producer.ground_slots = producer.space_slots = 3;
        producer.maximum_ground_forces = 10;
        gc::ProductionOffer offer; offer.type = 100; offer.price = whole(100); offer.seconds = whole(1);
        offer.tech = 2; offer.affiliated = offer.direct_build_allowed = true; producer.offers = {offer};
        gc::PlanetProduction destination; destination.planet = 20;
        configured.production->planets = {producer, destination};
        auto session = take(gc::GalacticSession::create(configured));
        ai::GalacticPerceptionSetup perception; perception.seed = 42;
        perception.players = {{1, 1, "Empire", "Normal", false, true, false, 10}};
        perception.planets = {{10, "ALPHA", 1000, {}, {}, {}, {}, {}}, {20, "BETA", 1000, {}, {}, {}, {}, {}}};
        foc::AiType type; type.type_id = 100; type.name = "UNIT"; type.tech_level = 2; perception.types = {type};
        auto world = std::make_shared<ai::GalacticWorld>(perception);
        ai::GalacticConnectivity paths; paths.revision = 1; paths.execution_available = true;
        paths.execution_routes = {{1, 10, 20, false, ai::real(7), {}, {}}};
        paths.goal_reach = {{1, 20, "ANY", {10}}};
        take(world->bind(session.snapshot(), paths, executor, 0, session.next_entity_id()));
        auto host = std::make_shared<foc::detail::Host>(); host->ai_world = world; host->view = world->view();
        auto engine = std::make_shared<ai::Engine>(host, data, std::vector{plan});
        auto& player = ai::EngineContractAccess::execution_fixture(*engine, 3);
        auto funding = std::make_shared<ai::GalacticFunding>();
        auto actions = std::make_shared<ga::NativeActions>(session, funding, ga::NativeActions::Placement{},
            std::map<gc::PlayerId, Fixed>{{1, whole(1)}}, ga::NativeActions::GoalResolver{}, &executor,
            [](auto) { return eawr::core::Result<Fixed>::success(whole(100)); });
        host->galactic_execution = actions;
        // The third look finds no unit and goes on to buy one: its price comes from the goal, its planet from the queues.
        ai::EvaluatedFundingTemplate policy; policy.equations = {{1, whole(1)}};
        expect(static_cast<bool>(funding->initialize(1, std::span(&policy, 1), whole(400))), "execution fixture initializes its ledger");
        expect(static_cast<bool>(funding->reserve(1, {7, 1, whole(400), {}, {}, {}})), "execution fixture reserves its goal");
        player.galactic_funding = funding;
        engine->set_galactic_build_sites([](auto, auto, auto, bool, auto, auto) {
            return eawr::core::Result<ai::GalacticBuildSites>::success(ai::GalacticBuildSites{}); });
        for (const auto id : {31ULL, 32ULL}) {
            ga::FreestoreFacts actor; actor.object = {id, 100, 1, 10, ga::FreestoreKind::unit, false, false, false, {}};
            actor.current_type = 100; actor.parent = 30; actor.ai_usable = actor.qualified = true;
            take(actions->qualified_freestore().update(actor));
        }
        auto catalog = std::make_shared<ai::galactic_goals::MaterializedPlanCatalog>();
        catalog->constraints["FIXTURE"].forces = {{}, {false, false, true, false, {}}};
        engine->set_galactic_stage_catalog(catalog);
        bool usable = true, garrison = true, skip = false;
        std::uint64_t garrison_reads{}, usability_reads{};
        engine->set_galactic_stage_garrison([&](auto, const auto&, auto) { ++garrison_reads; return eawr::core::Result<bool>::success(garrison); });
        engine->set_galactic_stage_combat_skip([&](auto, const auto&, auto) { return eawr::core::Result<bool>::success(skip); });
        engine->set_galactic_stage_usability([&](auto, const auto&, auto) { ++usability_reads; return eawr::core::Result<bool>::success(usable); });
        std::size_t calls{};
        const auto read = [&] { return take(engine->galactic_freestore_selection_facts(1, 20, 31, engine->plans().front())); };
        const auto uncached = read();
        expect(uncached.first == ai::real(37) && uncached.second, "execution fixture has the real two-force stage cost");
        engine->set_galactic_selection([&](auto, auto, const auto&, const auto&) {
            ++calls;
            expect(read() == uncached && read() == uncached, "memoized immutable stages preserve the original soft-float result");
            usable = false; garrison = false;
            const auto refused = read();
            expect(refused.first == ai::galactic_goals::rejected_estimate() && !refused.second,
                "stage reuse still reads live actor usability and garrison predicates");
            skip = true; expect(read().first == ai::Real{}, "live combat-skip predicate precedes stage reuse");
            skip = false; usable = garrison = true;
            if (calls == 2) {
                paths.revision = 2; paths.goal_reach.front().production_sites.clear();
                const auto old_input = world->copy_input();
                take(world->bind(session.snapshot(), paths, executor, 1, session.next_entity_id()));
                host->view = world->view();
                expect(world->copy_input() != old_input && read().first == ai::real(74),
                    "changed immutable world input invalidates stages within the same execution turn");
                paths.revision = 3; paths.goal_reach.front().production_sites = {10};
                take(world->bind(session.snapshot(), paths, executor, 2, session.next_entity_id())); host->view = world->view();
            }
            if (calls == 3) {
                const auto old_snapshot = session.snapshot();
                take(session.add_credits(1, whole(1), whole(1)));
                expect(session.snapshot() != old_snapshot && read() == uncached,
                    "changed completed snapshot invalidates stages without changing immutable geometry");
            }
            auto input = std::make_shared<ai::GalacticSelectionInput>(); input->complete = true;
            input->freestore = {{31, ai::real(37), false, 100, false}, {32, ai::real(37), false, 100, false}};
            return eawr::core::Result<std::shared_ptr<const ai::GalacticSelectionInput>>::success(input);
        });
        ai::EngineContractAccess::execution(*engine);
        const auto work = ai::galactic_execution_work();
        expect(calls == 3 && player.tasks[0].object == 31 && player.tasks[1].object == 32
            && player.tasks[2].source == 2 && !player.tasks[2].object && !player.tasks[2].finished,
            "selection inputs retain serial first-available assignment and live assigned membership");
        expect(work.stage_preparations == 4 && work.stage_reuses == 7 && work.production_sites == 3,
            "stage preparation scales with distinct immutable publications, not actor reads");
        expect(garrison_reads == 15 && usability_reads == 12, "cached stage rows never suppress live actor predicates");
        {
            // One batch over several actors answers exactly what an independent read of each actor answers,
            // also while the live per-actor predicates differ between the actors and between the reads.
            engine->set_galactic_stage_garrison([&](auto, const auto&, auto actor) { return eawr::core::Result<bool>::success(actor == 31 ? garrison : !garrison); });
            engine->set_galactic_stage_combat_skip([&](auto, const auto&, auto actor) { return eawr::core::Result<bool>::success(actor == 32 && skip); });
            engine->set_galactic_stage_usability([&](auto, const auto&, auto) { return eawr::core::Result<bool>::success(usable); });
            for (const bool flip : {false, true}) {
                garrison = true; skip = flip; usable = !flip;
                const auto batch = engine->galactic_freestore_selection_batch(1, 20, engine->plans().front());
                for (const auto actor : {31ULL, 32ULL, 31ULL}) {
                    const auto alone = engine->galactic_freestore_selection_facts(1, 20, actor, engine->plans().front());
                    const auto batched = batch(actor);
                    expect(alone && batched && alone.value() == batched.value(), "batch reader equals the independent single-actor read over a multi-actor fixture");
                }
            }
            garrison = true; skip = false; usable = true;
        }
        const auto trace = session.state_sha256() + std::to_string(work.stage_preparations) + std::to_string(work.stage_reuses);
        if (baseline.empty()) baseline = trace; else expect(trace == baseline, "execution work and ordered assignment agree on 1/2/4/8 workers");
    }
}

// WGA-521..524: the estimate of a plan may name one planet for all of its purchases. The purchases still spread: a planet queue
// with work left does not bid for a request its goal can pay, so another planet builds it. Without the site reader the
// service buys at the estimate's planet (the behaviour before these rules), which is the control of this test. The last arm keeps
// every built unit waiting for its group (a long departure countdown, which needs no routes or speeds): a planet is free again
// when its build ends (WGA-350), so the fourth purchase is placed at the same planet as without the wait. In the structures arm every purchase belongs to the goal's
// target: they wait in that planet's queue and enter production one at a time, also while the other planets are free.
// In the arms lost, barred and kept that planet can no longer build them. WGA-351: each one fails with its own Production_Failed, at once,
// and nothing is built elsewhere. Four equal entries run out on failure three, even with one structure retained:
// lost = the first structure is in production by then, barred = none was started, kept = one was finished before.
// placeless: a structure of a goal without a planet waits for any planet, so it is built like a unit of the spread arm (WGA-342).
// refused, dropped: the galaxy refuses an accepted purchase, the first one or every one. It is told at once, while others go on.
void build_queue_contracts() {
    ai::TaskForce alternating, adjacent;
    alternating.types = {100, 101, 100};
    adjacent.types = {100, 100, 101};
    alternating.fail_type(100);
    adjacent.fail_type(100);
    expect(alternating.types == std::vector<std::uint64_t>{0, 101, 0}
        && adjacent.types == std::vector<std::uint64_t>{0, 100, 101}, "one failure skips the shifted entry only");
    adjacent.fail_type(101);
    expect(adjacent.has_types(), "one adjacent type still counts");
    alternating.fail_type(101);
    expect(!alternating.has_types(), "both separated entries were removed");
    ai::AiData data; ai::GoalType goal; goal.name = "GOAL"; goal.reachability = "ANY";
    data.goals.emplace(goal.name, goal); data.constants.build_reservation_seconds = ai::real(15);
    ai::PlanDef plan; plan.name = "FIXTURE"; plan.taskforces.resize(1);
    enum class Arm : std::size_t { control, spread, grouped, structures, placeless, lost, barred, kept, refused, dropped };
    std::array<std::string, 5> baselines;
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const auto arm : {Arm::control, Arm::spread, Arm::grouped, Arm::structures, Arm::placeless,
        Arm::lost, Arm::barred, Arm::kept, Arm::refused, Arm::dropped}) {
        const bool queues = arm != Arm::control, grouped = arm == Arm::grouped, refusing = arm == Arm::refused || arm == Arm::dropped;
        const bool failing = arm >= Arm::lost, structures = arm == Arm::structures || (failing && !refusing);
        eawr::platform::ThreadWorkerAdapter executor(workers);
        gc::SyntheticGalaxyOptions options; options.players = 1; options.planets = 4;
        options.fleets_per_player = options.members_per_fleet = 1;
        auto setup = gc::synthetic_galaxy(options);
        for (auto& seat : setup.seats) { seat.kind = gc::SeatKind::ai; seat.human_side_id = 0; }
        setup.seat_control.reset(); setup.rules.fiscal_cycle_frames = 10000;
        setup.rules.maximum_fleet_movement_distance = Fixed{};
        setup.fleet_control = gc::FleetControlSetup{{}, {{1000, false, true, false}}, {}};
        setup.player_economy = gc::PlayerEconomySetup{{{1, whole(400), whole(10000), 2, 5}}};
        setup.fiscal = gc::FiscalSetup{whole(2500), {{1, true, whole(1)}}, {}};
        setup.production = gc::ProductionSetup{5, {{1, false, true, true, whole(50), {}, {}, {}, {}, {}}}, {}};
        // The planets build at different speeds; the last one cannot build the type.
        const std::array<std::int64_t, 3> seconds{12, 8, 10};
        std::vector<gc::PlanetId> planets;
        for (const auto& planet : setup.planets) {
            setup.fiscal->planets.push_back({planet.id, {}});
            gc::PlanetProduction producer;
            producer.planet = planet.id; producer.target_owner = producer.starbase_owner = producer.ground_occupier = 1;
            producer.space_level = 1; producer.maximum_space_level = 5;
            producer.ground_slots = producer.space_slots = 3; producer.maximum_ground_forces = 10;
            producer.enabled = producer.surface_accessible = true;
            if (planets.size() < seconds.size()) {
                gc::ProductionOffer type; type.type = 1000; type.price = whole(100); type.seconds = whole(seconds[planets.size()]); type.tech = 2;
                type.population = whole(1); type.affiliated = type.direct_build_allowed = true;
                producer.offers.push_back(type); planets.push_back(planet.id);
            }
            setup.production->planets.push_back(producer);
        }
        auto session = take(gc::GalacticSession::create(setup));
        auto funding = std::make_shared<ai::GalacticFunding>();
        ai::EvaluatedFundingTemplate policy; policy.equations = {{1, whole(1)}};
        expect(static_cast<bool>(funding->initialize(1, std::span(&policy, 1), whole(400))), "build queue fixture initializes its ledger");
        expect(static_cast<bool>(funding->reserve(1, {7, 1, whole(400), {}, {}, {}})), "build queue fixture reserves its goal");
        auto host = std::make_shared<foc::detail::Host>();
        auto actions = std::make_shared<ga::NativeActions>(session, funding, ga::NativeActions::Placement{},
            std::map<gc::PlayerId, Fixed>{{1, whole(1)}}, [](auto, auto) { return std::optional<std::uint64_t>{7}; }, &executor,
            [](auto) { return eawr::core::Result<Fixed>::success(whole(100)); });
        actions->bind_handlers(); host->galactic_execution = actions;
        auth::ModuleManifest modules;
        take(modules.add("FIXTURE.LUA", "function Main_Production_Failed(tf, type) end\nfunction Default_No_Units_Remaining(tf) end\n"));
        auto scripts = take(auth::ScriptScheduler::create({}, std::move(modules)));
        ai::Engine engine(host, data, {plan});
        auto& player = ai::EngineContractAccess::execution_fixture(engine, 4);
        player.galactic_funding = funding;
        for (auto& task : player.tasks) { task.type = 1000; task.source = 2; task.producer = planets.front(); task.allocated = true; } // the goal holds their price
        if (structures) ai::EngineContractAccess::target_object(engine, planets.front());
        if (arm == Arm::placeless) ai::EngineContractAccess::target_object(engine, 0);
        if (failing) { take(scripts.create_instance(101, "FIXTURE.LUA")); ai::EngineContractAccess::plan_script(engine, scripts, 101); }
        if (arm == Arm::kept) player.tasks.front().finished = true;
        // A build takes 360 frames, so at frame 200 the first structure is in production and the other three are held.
        bool site_lost = arm == Arm::barred || arm == Arm::kept;
        std::size_t failures_while_building{};
        engine.set_galactic_build_observer([&](auto owner, auto build) { return actions->build_status(owner, build); });
        std::size_t reads{};
        if (queues) engine.set_galactic_build_sites([&](auto, auto, auto, bool, auto, auto asked) {
            ai::GalacticBuildSites out; out.forced = structures || arm == Arm::placeless;
            if (!site_lost) for (const auto id : asked) if (!structures || id == planets.front()) for (std::size_t at = 0; at < planets.size(); ++at) if (planets[at] == id) {
                ai::GalacticBuildSite site; site.planet = id; site.build_seconds = ai::real(seconds[at]);
                site.level_factor = ai::real(1); site.price = whole(100); out.sites.push_back(site);
                ++reads;
            }
            return eawr::core::Result<ai::GalacticBuildSites>::success(std::move(out));
        });
        std::map<std::uint64_t, gc::PlanetId> placed;
        std::vector<gc::PlanetId> order;
        std::size_t deepest{}, refusals{};
        for (std::int64_t frame = 1; frame <= (arm == Arm::structures ? 1800 : 900); ++frame) {
            if (arm == Arm::lost && frame == 200) site_lost = true;
            if (frame == 270) failures_while_building = ai::EngineContractAccess::events(engine).size();
            if (frame % 3 == 0) {
                ai::EngineContractAccess::frame(engine, frame); ai::EngineContractAccess::execution(engine);
                if (grouped) {
                    const bool wait = std::any_of(player.tasks.begin(), player.tasks.end(), [](const auto& task) { return !task.object; });
                    for (auto& task : player.tasks) if (task.object) {
                        task.finished = !wait;
                        task.galactic_assembly = wait ? ai::BuildTask::GalacticAssembly::countdown : ai::BuildTask::GalacticAssembly::none;
                        task.galactic_stage_remaining = wait ? ai::real(1000) : ai::Real{};
                    }
                }
                for (const auto& task : player.tasks) if (task.completion && placed.emplace(task.completion, task.associated_producer).second)
                    order.push_back(task.associated_producer);
                if (refusing) for (const auto& task : player.tasks) if (task.completion && !task.finished && (arm == Arm::dropped || !refusals)) {
                    const auto told = ai::EngineContractAccess::events(engine).size();
                    expect(take(actions->refuse_purchase(1, task.completion)), "the galaxy refuses an accepted purchase");
                    ++refusals;
                    ai::EngineContractAccess::execution(engine);
                    expect(task.finished && task.failed && ai::EngineContractAccess::events(engine).size() == told + (refusals >= 3 ? 2U : 1U),
                        "WGA-351: the refused purchase is told in the next service, whatever the others do");
                }
            }
            static_cast<void>(take(session.step(executor)));
            for (const auto& row : session.snapshot()->production()->planets) deepest = std::max(deepest, row.queues[0].size());
        }
        const bool all = std::all_of(player.tasks.begin(), player.tasks.end(), [](const auto& task) { return task.finished && !task.failed && task.object; });
        if (!queues) {
            expect(order == std::vector<gc::PlanetId>(4, planets.front()) && deepest == 4,
                "control: without the planet queues all four purchases wait in the estimate's one planet");
            continue;
        }
        if (failing) {
            const auto& events = ai::EngineContractAccess::events(engine);
            const std::size_t failed = arm == Arm::barred || arm == Arm::dropped ? 4 : arm == Arm::refused ? 1 : 3;
            const auto empty_signals = failed > 2 ? failed - 2 : 0;
            const auto signalled = static_cast<std::size_t>(std::count_if(events.begin(), events.end(), [](const auto& event) {
                return event.name == "Main_Production_Failed" && event.target == 101 && event.arguments.size() == 2
                    && std::get<auth::Handle>(event.arguments[0].data) == auth::Handle{ai::handle_taskforce, 1}
                    && std::get<auth::Handle>(event.arguments[1].data) == auth::Handle{foc::handle_type, 1000};
            }));
            expect(signalled == failed && std::count_if(player.tasks.begin(), player.tasks.end(), [](const auto& task) { return task.failed; })
                == static_cast<std::ptrdiff_t>(failed), "WGA-351: every failed purchase signals Production_Failed once, with its type");
            expect(events.size() == failed + empty_signals && (!empty_signals || events.back().name == "Default_No_Units_Remaining")
                && (failed < 4 || (events[3].name == "Default_No_Units_Remaining" && events[4].name == "Main_Production_Failed")),
                "WGA-351: four equal requests leave two, one and none, then signal again");
            if (arm == Arm::lost) expect(failures_while_building == 4, "WGA-351: the third failure empties the list while one structure is still being built");
            if (refusing) expect(order.size() == 4 && refusals == failed, "every purchase is placed, also after one was refused");
            else expect(order == std::vector<gc::PlanetId>(arm == Arm::lost ? 1U : 0U, planets.front()), "WGA-521: no other planet builds a structure that lost its own");
            const auto& block = player.blocks.at(1);
            expect(block.finished && block.result, "failed purchases signal separately from block completion");
            continue;
        }
        expect(all && order.size() == 4 && deepest == 1, "WGA-521: the planet queues build every purchase and never hold two of them at once");
        if (structures) {
            expect(order == std::vector<gc::PlanetId>(4, planets.front()), "WGA-521: a structure is built at its goal's target, one after another");
            const auto trace = session.state_sha256() + take(actions->state_hash());
            auto& baseline = baselines[static_cast<std::size_t>(arm)];
            if (baseline.empty()) baseline = trace; else expect(trace == baseline, "waiting structures agree on 1/2/4/8 workers");
            continue;
        }
        expect(order.size() == 4 && order[0] == planets[1] && order[1] == planets[2] && order[2] == planets[0],
            "WGA-523: the fastest free planet builds first, then the next fastest, whatever planet the estimate named");
        expect(order.size() == 4 && order[3] == planets[1], "WGA-521: the fourth purchase waits for the first queue that is free again");
        expect(reads > 0 && std::none_of(player.tasks.begin(), player.tasks.end(), [](const auto& task) {
            return task.request_planet || task.request_until || task.request_order; }), "a placed purchase keeps no request state");
        const auto trace = session.state_sha256() + take(actions->state_hash()) + std::to_string(order.front()) + std::to_string(reads);
        auto& baseline = baselines[static_cast<std::size_t>(arm)];
        if (baseline.empty()) baseline = trace; else expect(trace == baseline, "planet build queues agree on 1/2/4/8 workers");
    }
}

// WGA-351: a unit that waits for its group's departure and is destroyed, or a built one whose fleet retreats, is told as a failed
// production, at once also while another purchase of the TaskForce is still open. A free unit under way is no retreat, and a unit that
// had joined is no failed production: its TaskForce hears Unit_Destroyed instead.
void lost_before_joining_contracts() {
    using Phase = ai::BuildTask::GalacticAssembly;
    ai::AiData data; ai::GoalType goal; goal.name = "GOAL"; goal.reachability = "ANY"; data.goals.emplace(goal.name, goal);
    ai::PlanDef plan; plan.name = "FIXTURE"; plan.taskforces.resize(1);
    enum class Loss : std::uint8_t { destroyed, retreated, free_under_way, joined };
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const auto loss : {Loss::destroyed, Loss::retreated, Loss::free_under_way, Loss::joined})
        for (const bool more : {true, false}) {
            const bool moves = loss == Loss::retreated || loss == Loss::free_under_way;
            if (loss == Loss::free_under_way && !more) continue; // alone it would start its departure
            eawr::platform::ThreadWorkerAdapter executor(workers);
            gc::GalacticSetup setup;
            setup.players = {{1, 1, 0}}; setup.seats = {{gc::SeatId{1}, 1, gc::SeatKind::ai, 0, true, 0}};
            setup.planets = {{1, {}, 1}, {2, {whole(12), {}, {}}, 1}};
            setup.rules.maximum_fleet_movement_distance = whole(12); setup.rules.fiscal_cycle_frames = 100;
            setup.fleets = {{10, 1, 1, {{20, 100}}}};
            setup.fleet_control.emplace(); setup.fleet_control->types = {{100, false, true, false}};
            setup.movement.emplace(); auto& movement = *setup.movement;
            movement.mode_modifier = whole(1); movement.types = {{100, whole(1), whole(100), 0, true, false, false, false}};
            movement.players = {{1, whole(1), whole(1), false}}; movement.planets = {{1, whole(1), false}, {2, whole(1), false}};
            movement.access = {{1, 1, true, false}, {1, 2, true, false}};
            auto session = take(gc::GalacticSession::create(setup));
            auto host = std::make_shared<foc::detail::Host>();
            host->galactic_execution = std::make_shared<ga::NativeActions>(session, std::make_shared<ai::GalacticFunding>(),
                ga::NativeActions::Placement{}, std::map<gc::PlayerId, Fixed>{{1, whole(1)}}, ga::NativeActions::GoalResolver{}, &executor);
            auth::ModuleManifest modules;
            take(modules.add("FIXTURE.LUA", "function Main_Production_Failed(tf, type) end\nfunction Default_No_Units_Remaining(tf) end\n"));
            auto scripts = take(auth::ScriptScheduler::create({}, std::move(modules)));
            ai::Engine engine(host, data, {plan});
            auto& player = ai::EngineContractAccess::execution_fixture(engine, more ? 2 : 1);
            take(scripts.create_instance(101, "FIXTURE.LUA")); ai::EngineContractAccess::plan_script(engine, scripts, 101);
            engine.set_galactic_build_observer([](auto, auto) { return eawr::core::Result<ai::GalacticBuildStatus>::success(ai::GalacticBuildStatus{}); });
            auto& task = player.tasks.front();
            task.source = loss == Loss::free_under_way ? 0 : 2; task.completion = 900; task.staging = 2;
            task.object = moves ? 20 : 99; // nothing in the galaxy is 99
            task.synchronized_staging = true; task.galactic_assembly = Phase::waiting;
            if (more) { player.tasks.back().source = 2; player.tasks.back().completion = 901; } // still being built
            if (loss == Loss::joined) {
                task.galactic_assembly = Phase::assigned; task.joined = true;
                player.taskforces.at(1).units = {99}; player.assigned[99] = 1;
            }
            const auto& events = ai::EngineContractAccess::events(engine);
            if (moves && more) {
                ai::EngineContractAccess::frame(engine, 3); ai::EngineContractAccess::execution(engine);
                expect(events.empty() && !task.finished, "a unit in orbit waits for the rest of its group");
            }
            if (moves) expect(take(session.admit_native_fleet(1, gc::MoveFleet{10, {1, 2}, {}})).admitted, "the fleet leaves before its unit joined");
            ai::EngineContractAccess::frame(engine, 6); ai::EngineContractAccess::execution(engine);
            const bool told = loss == Loss::destroyed || loss == Loss::retreated;
            expect(task.finished == (loss != Loss::free_under_way) && task.failed == task.finished, "a unit that is lost ends its task as failed");
            expect(events.size() == (told ? more ? 1U : 2U : 0U) && (!told || (events.front().name == "Main_Production_Failed"
                && std::get<auth::Handle>(events.front().arguments.at(1).data) == auth::Handle{foc::handle_type, 100}))
                && (!told || more || events.back().name == "Default_No_Units_Remaining"),
                "WGA-351: a unit lost before it joined is told at once, and that nothing is left once nothing else is open");
            ai::EngineContractAccess::frame(engine, 9); ai::EngineContractAccess::execution(engine);
            expect(events.size() == (told ? more ? 1U : 2U : 0U), "a failure is told once");
        }
}

// WGA-525: an evaluator script remembers something between its calls with GlobalValue.Set (a mod's "when did my planet count
// last change"). The call answers, the player's next call of the same turn reads the new value, the registry gets it at the
// turn's commit in player order, and a call that decides for no player is still refused. The last part asks the way the
// lifecycle manager asks a template trigger: through GalacticQueries, outside any engine turn.
void evaluator_global_contracts() {
    const eawr::script::ScriptModules modules{
        {"Data/Scripts/Evaluators/Remember.lua",
            "function Evaluate(step) local key = \"SEEN_\" .. PlayerObject.Get_ID() local last = GlobalValue.Get(key)\n"
            "  if last == nil then last = 0 end GlobalValue.Set(key, last + step) GlobalValue.Set(\"SHARED\", PlayerObject.Get_ID())\n"
            "  return last end"},
        {"Data/Scripts/Evaluators/Forget.lua",
            "function Evaluate() GlobalValue.Set(\"SEEN_\" .. PlayerObject.Get_ID(), nil)\n"
            "  if GlobalValue.Get(\"SEEN_\" .. PlayerObject.Get_ID()) == nil then return 1 end return 0 end"},
        {"Data/Scripts/Evaluators/Peek.lua",
            "function Evaluate() local last = GlobalValue.Get(\"SEEN_\" .. PlayerObject.Get_ID())\n"
            "  if last == nil then return -1 end return last end"}};
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        gc::GalacticSetup configured; configured.players = {{1, 1, 0}, {2, 2, 0}}; configured.planets = {{10, {}, 1}, {20, {whole(3), whole(4), {}}, 2}};
        configured.player_economy = gc::PlayerEconomySetup{{{1, whole(200), whole(1000), 2, 5}, {2, whole(200), whole(1000), 2, 5}}};
        configured.rules.maximum_fleet_movement_distance = Fixed{};
        auto session = take(gc::GalacticSession::create(configured));
        ai::GalacticPerceptionSetup perception; perception.seed = 42;
        perception.players = {{1, 1, "Empire", "Normal", false, true, false, 10}, {2, 2, "Rebel", "Normal", false, true, false, 10}};
        perception.planets = {{10, "ALPHA", 1000, {}, {}, {}, {}, {}}, {20, "BETA", 1000, {}, {}, {}, {}, {}}};
        auto world = std::make_shared<ai::GalacticWorld>(perception);
        take(world->bind(session.snapshot(), {}, executor, 0, session.next_entity_id()));
        auto host = std::make_shared<foc::detail::Host>(); host->ai_world = world; host->view = world->view();
        host->setup.players = {{1, "Empire", false, true, "BASICEMPIRE", false}, {2, "Rebel", false, true, "BASICREBEL", false}};
        for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
        ai::AiData data; data.players["BASICEMPIRE"].name = "BASICEMPIRE";
        data.equations = take(ai::EquationSet::parse({{"triggers.xml", "<Equations><SWITCH>((450 > Game.Age) + "
            "(150 > (Game.Age - Script_Remember.Evaluate {Parameter_Script_Number=5}))) > 0</SWITCH></Equations>"}}, {}));
        ai::Engine engine(host, data, {}); host->engine = &engine;
        auto scripts = take(auth::ScriptScheduler::create({}, {}));
        using Evaluators = foc::tactical_ai_detail::ScriptEvaluators;
        const std::array chains{take(Evaluators::create(host, modules)), take(Evaluators::create(host, modules))};
        const auto step = [](std::int64_t by) { return std::vector<ai::Binding>{{"PARAMETER_SCRIPT_NUMBER", ai::real(by)}}; };
        expect(!chains[0]->evaluate("REMEMBER", 1, nullptr, step(9)).value && engine.globals().empty(),
            "WGA-525: outside a decision turn the write still refuses the call and nothing is kept");
        ai::EngineContractAccess::decision_players(engine);
        std::array<std::array<std::optional<ai::Real>, 5>, 2> seen;
        std::array<bool, 2> hidden{};
        take(executor.execute_phase("test-evaluator-globals", chains.size(), [&](std::size_t index) {
            const auto player = static_cast<gc::PlayerId>(index + 1);
            const auto scope = take(engine.galactic_decision_scope(player));
            seen[index][2] = chains[index]->evaluate("PEEK", player, nullptr, {}).value;
            seen[index][0] = chains[index]->evaluate("REMEMBER", player, nullptr, step(3)).value;
            seen[index][3] = chains[index]->evaluate("PEEK", player, nullptr, {}).value;
            seen[index][1] = chains[index]->evaluate("REMEMBER", player, nullptr, step(3)).value;
            seen[index][4] = chains[index]->evaluate("PEEK", player, nullptr, {}).value;
            hidden[index] = !engine.global_value("SEEN_" + std::to_string(player)); // a read that is no evaluator's
        }));
        for (const auto& row : seen) {
            expect(row[0] == ai::real(0) && row[1] == ai::real(3), "WGA-525: an evaluator that writes a plain value answers, and the same call again reads it back and writes again");
            expect(row[2] == ai::real(-1) && row[3] == ai::real(3) && row[4] == ai::real(6), "WGA-525: an evaluator that only reads the key follows each write of the turn");
        }
        expect(chains[0]->evaluate("PEEK", 1, nullptr, {}).value == ai::real(-1), "WGA-525: a caller outside the decision does not get the answer the decision read");
        expect(hidden[0] && hidden[1] && engine.globals().empty(), "WGA-525: the registry and every other reader see the write only after the commit");
        take(ai::EngineContractAccess::commit(engine, scripts));
        const auto number = [&](const char* key) {
            const auto value = engine.global_value(key); const auto* found = value ? std::get_if<ai::Real>(&value->data) : nullptr;
            return found ? std::optional{*found} : std::nullopt;
        };
        expect(number("SEEN_1") == ai::real(6) && number("SEEN_2") == ai::real(6), "WGA-525: the commit writes each player's last value");
        expect(number("SHARED") == ai::real(2), "WGA-525: a key two players write takes the higher player's value");
        std::string trace;
        for (const auto& [key, value] : engine.take_global_writes()) trace += key + (value ? "+" : "-");
        expect(trace == "SEEN_1+SHARED+SEEN_1+SHARED+SEEN_2+SHARED+SEEN_2+SHARED+", "WGA-525: the async window publishes the writes in player and call order");
        if (baseline.empty()) baseline = trace; else expect(trace == baseline, "evaluator writes agree on 1/2/4/8 workers");
        ai::EngineContractAccess::decision_players(engine);
        {
            const auto scope = take(engine.galactic_decision_scope(1));
            expect(chains[0]->evaluate("FORGET", 1, nullptr, {}).value == ai::real(1), "WGA-525: a value set to nil reads as missing in the same turn");
        }
        take(ai::EngineContractAccess::commit(engine, scripts));
        expect(!number("SEEN_1") && number("SEEN_2") == ai::real(6), "WGA-525: nil removes the player's key only");
        engine.attach_script_evaluators(chains[0]);
        expect(!world->evaluate(engine, "SWITCH", 2, nullptr) && number("SEEN_2") == ai::real(6),
            "WGA-525: a read that decides for no player has no value and writes nothing");
        const ai::GalacticQueries queries(engine, *world);
        const auto trigger = queries.equation("SWITCH", {2, 1, {}, {}, {}, ga::Mode::galactic});
        expect(trigger && ai::Real{} < trigger.value(), "WGA-525: a template trigger that asks a writing evaluator answers outside an engine turn, also after another caller's refusal on the same view");
        expect(number("SEEN_2") == ai::real(6), "WGA-525: the trigger's write waits for the barrier's commit");
        expect(!world->evaluate(engine, "SWITCH", 2, nullptr), "WGA-525: an ordinary caller is refused also after the decision's answer on the same view");
        // A phase that drops an answer of before it gives it back on rollback.
        expect(chains[0]->evaluate("PEEK", 2, nullptr, {}).value == ai::real(6), "WGA-525: outside the decision the committed value is read");
        engine.freeze_galactic_decision_reads();
        auto phase = take(chains[0]->begin_phase(executor));
        {
            const auto scope = take(engine.galactic_decision_scope(2));
            expect(chains[0]->evaluate("PEEK", 2, nullptr, {}).value == ai::real(11), "WGA-525: the deciding player reads its own waiting write");
        }
        take(phase->rollback());
        const auto hits = chains[0]->stats().memo_hits;
        expect(chains[0]->evaluate("PEEK", 2, nullptr, {}).value == ai::real(6) && chains[0]->stats().memo_hits == hits + 1, "WGA-525: a rolled back phase restores the answer it replaced");
        take(ai::EngineContractAccess::commit(engine, scripts));
        expect(number("SEEN_2") == ai::real(11) && !number("SEEN_1"), "WGA-525: the commit writes it for the player the trigger decides for");
    }
}

// GS-04 / WGA-18: the galactic goal cull. A pair is culled (free, uncounted) when an ACTIVE goal is alike it, or when its
// planet target has no stage location under the goal's Reachability; the proposed set never culls; an absent relation
// does not cull; SINGLE_HOP_DISCONNECTED stages at the target itself.
void goal_cull_contracts() {
    eawr::platform::ThreadWorkerAdapter executor(2);
    ai::AiData data; ai::GoalType goal; goal.name = "GOAL"; goal.reachability = "ANY"; goal.application = {"FRIENDLY"};
    data.goals.emplace(goal.name, goal);
    ai::GoalType alike = goal; alike.name = "GOAL_B"; alike.is_like = {"GOAL"};
    data.goals.emplace(alike.name, alike);
    ai::GoalType global; global.name = "GOAL_G"; global.reachability = "ANY"; global.application = {"GLOBAL"};
    data.goals.emplace(global.name, global);
    ai::PlanDef plan; plan.name = "FIXTURE"; plan.allow_free_store = true; plan.taskforces.resize(2);
    gc::GalacticSetup configured; configured.players = {{1, 1, 0}};
    configured.planets = {{10, {}, 1}, {20, {whole(3), whole(4), {}}, 1}};
    configured.player_economy = gc::PlayerEconomySetup{{{1, whole(200), whole(1000), 2, 5}}};
    configured.fiscal = gc::FiscalSetup{whole(2500), {{1, true, whole(1)}}, {{10, {}}, {20, {}}}};
    configured.rules.fiscal_cycle_frames = 10000;
    configured.rules.maximum_fleet_movement_distance = Fixed{};
    configured.fleets = {{30, 1, 10, {{31, 100}, {32, 100}}}};
    configured.fleet_control = gc::FleetControlSetup{{}, {{100, false, true, false}}, {}};
    configured.production = gc::ProductionSetup{5, {{1, false, true, true, whole(50), {}, {}, {}, {}, {}}}, {}};
    gc::PlanetProduction producer; producer.planet = 10; producer.target_owner = producer.starbase_owner = producer.ground_occupier = 1;
    producer.enabled = producer.surface_accessible = true; producer.ground_slots = producer.space_slots = 3;
    producer.maximum_ground_forces = 10;
    gc::PlanetProduction destination; destination.planet = 20;
    configured.production->planets = {producer, destination};
    auto session = take(gc::GalacticSession::create(configured));
    ai::GalacticPerceptionSetup perception; perception.seed = 42;
    perception.players = {{1, 1, "Empire", "Normal", false, true, false, 10}};
    perception.planets = {{10, "ALPHA", 1000, {}, {}, {}, {}, {}}, {20, "BETA", 1000, {}, {}, {}, {}, {}}};
    auto world = std::make_shared<ai::GalacticWorld>(perception);
    ai::GalacticConnectivity paths; paths.revision = 1; paths.execution_available = true;
    paths.goal_reach = {{1, 20, "ANY", {10}}};
    take(world->bind(session.snapshot(), paths, executor, 0, session.next_entity_id()));
    auto host = std::make_shared<foc::detail::Host>(); host->ai_world = world; host->view = world->view();
    auto engine = std::make_shared<ai::Engine>(host, data, std::vector{plan});
    auto& player = ai::EngineContractAccess::execution_fixture(*engine, 0); // active goal 7: function 0 on target 1 (planet 20)
    expect(ai::EngineContractAccess::culled(*engine, player, 0, 1), "an ACTIVE alike goal culls the pair");
    player.active.front().finished = true;
    expect(!ai::EngineContractAccess::culled(*engine, player, 0, 1), "a finished goal no longer culls; planet 20 is staged from 10");
    player.active.clear();
    ai::Goal proposed; proposed.id = 8; proposed.function = 0; proposed.target = 1; player.proposed.push_back(proposed);
    expect(!ai::EngineContractAccess::culled(*engine, player, 0, 1), "the proposed set never culls");
    expect(world->goal_target_staged(1, 20, " any ") == true && !world->goal_target_staged(1, 10, "ANY").has_value()
        && world->goal_target_staged(1, 20, "Single_Hop_Disconnected") == true && !world->goal_target_staged(1, 20, "NOT_A_POLICY").has_value(),
        "stage location: a production site reaches the target; no row is not a known refusal; single hop stages at the target");
    paths.revision = 2; paths.goal_reach.front().production_sites.clear();
    take(world->bind(session.snapshot(), paths, executor, 1, session.next_entity_id()));
    expect(world->goal_target_staged(1, 20, "ANY") == false, "an empty production-site set has no stage location");
    expect(ai::EngineContractAccess::culled(*engine, player, 0, 1), "an unreachable planet target culls the pair (WGA-18)");
    expect(world->goal_target_staged(1, 20, "SINGLE_HOP_DISCONNECTED") == true, "single hop disconnected is never unreachable by the site set");

    // Propose level: culled pairs are free. With a budget of 1 per frame, one proposal call walks every culled pair, counts
    // none as non-trivial, proposes nothing and reaches the end of the function list (maintenance due, cursor reset).
    const auto expect_free_pass = [&](ai::PlayerAi& proposer, const char* what) {
        ai::EngineContractAccess::propose(*engine, proposer);
        expect(proposer.maintenance_due && proposer.nontrivial == 0 && proposer.proposed.empty()
            && proposer.next_function == 0 && proposer.next_target == 0, what);
    };
    paths.revision = 3; paths.goal_reach.front().production_sites = {10};
    take(world->bind(session.snapshot(), paths, executor, 2, session.next_entity_id()));
    auto& alike_player = ai::EngineContractAccess::propose_fixture(*engine, true);
    expect(ai::EngineContractAccess::culled(*engine, alike_player, 1, 1), "an ACTIVE goal named in Is_Like culls the pair");
    expect(ai::EngineContractAccess::culled(*engine, alike_player, 2, 0), "a null (global) target is culled by an ACTIVE alike global goal");
    expect_free_pass(alike_player, "same goal, Is_Like and global pairs alike an ACTIVE goal are free: no count, no budget step, cursor past the end");
    alike_player.active.clear();
    expect(!ai::EngineContractAccess::culled(*engine, alike_player, 1, 1) && !ai::EngineContractAccess::culled(*engine, alike_player, 2, 0),
        "without an ACTIVE alike goal neither the Is_Like pair (staged) nor the null target (no reach relation) culls");
    paths.revision = 4; paths.goal_reach.front().production_sites.clear();
    take(world->bind(session.snapshot(), paths, executor, 3, session.next_entity_id()));
    auto& unreachable_player = ai::EngineContractAccess::propose_fixture(*engine, false);
    expect_free_pass(unreachable_player, "unreachable planet pairs (and the global pair alike an ACTIVE goal) are free in the proposal pass");
}

// #8457: the live goal dump describes the campaign only. The AI counters hold wall-clock times and have their own lines in the run
// summary, so two dumps of one state are the same text whatever the counters measured in between.
void goal_dump_has_no_wall_clock() {
    ai::AiData data; ai::PlanDef plan; plan.name = "FIXTURE";
    auto host = std::make_shared<foc::detail::Host>();
    const auto engine = std::make_shared<ai::Engine>(host, data, std::vector{plan});
    eawr::campaign::GalacticAiRuntimeView view; view.engine = engine;
    const eawr::campaign::GalacticAiRuntimeSetup setup;
    const auto first = eawr::campaign::describe_galactic_ai_goals(view, setup);
    eawr::gc_profile::AiStats::instance().engine_created(1000000, 2000000, 4, 100, 8192, 4096);
    const auto second = eawr::campaign::describe_galactic_ai_goals(view, setup);
    expect(!first.empty() && first == second, "a goal dump does not change with the AI's wall-clock counters");
    expect(std::none_of(second.begin(), second.end(), [](const auto& line) { return line.starts_with("ai-engine") || line.find(" ms") != std::string::npos; }),
        "a goal dump holds no engine timing line");
}

// WGA-515: a planet fits an application by its perceived owner (the player itself FRIENDLY, a neutral faction NEUTRAL, any other
// player that is not an ally ENEMY, an ally none), and only while the player's AI may use it (WGA-256).
void planet_filter_contracts() {
    eawr::platform::ThreadWorkerAdapter executor(2);
    ai::AiData data;
    for (const char* name : {"GOAL", "GOAL_B", "GOAL_G"}) {
        ai::GoalType goal; goal.name = name; goal.reachability = "ANY"; goal.application = {"FRIENDLY", "ENEMY", "NEUTRAL"};
        if (goal.name == "GOAL_G") goal.application = {"GLOBAL"};
        data.goals.emplace(goal.name, goal);
    }
    gc::GalacticSetup configured; configured.players = {{1, 1, 0}, {2, 1, 0}, {3, 2, 0}, {4, 3, 0}};
    configured.planets = {{10, {}, 1}, {20, {whole(3), whole(4), {}}, 2}, {30, {whole(6), {}, {}}, 3}, {40, {whole(9), {}, {}}, 4}};
    auto& observer = configured.observer.emplace(); observer.human_observers = {3}; observer.solo_reference_human = 3;
    for (const gc::PlayerId id : {1U, 2U, 3U, 4U}) observer.players.push_back({id, id < 3, false, 0, 0, {}});
    observer.players[0].allies = {2}; observer.players[1].allies = {1};
    for (const auto& planet : configured.planets) {
        gc::ObserverPlanet row; row.planet = planet.id;
        row.allegiance = row.target_owner = row.current_owner = row.current_controller = row.space_owner = row.ground_owner = planet.owner;
        observer.planets.push_back(row);
    }
    for (const gc::PlayerId id : {1U, 2U, 3U, 4U}) for (const auto& planet : configured.planets)
        observer.records.push_back({id, planet.id, true, 0, 0, 0, {}});
    ai::GalacticPerceptionSetup perception; perception.seed = 42;
    perception.players = {{1, 1, "Empire", "Normal", false, true, false, 10}, {2, 1, "Hutts", "Normal", false, true, false, 20},
        {3, 2, "Underworld", "Normal", false, false, true, 30}, {4, 3, "Neutral", "Normal", true, false, false, 0}};
    for (const auto& planet : configured.planets) perception.planets.push_back({planet.id, "P" + std::to_string(planet.id), 1000, {}, {}, {}, {}, {}});

    const auto answers = [](const auto& matches, std::uint64_t planet) {
        ai::Target target; target.object = planet;
        std::string out;
        for (const char* flag : {"FRIENDLY", "ENEMY", "NEUTRAL"}) if (matches(std::set<std::string>{flag}, &target)) out += std::string(flag) + " ";
        return out;
    };
    for (const bool fog : {false, true}) {
        perception.uses_fog = fog;
        auto setup = configured;
        auto session = take(gc::GalacticSession::create(setup));
        auto world = std::make_shared<ai::GalacticWorld>(perception);
        take(world->bind(session.snapshot(), {}, executor, 1, session.next_entity_id()));
        const auto owner_of = [&](const auto& flags, const auto* target) { return world->target_matches(1, flags, target); };
        expect(answers(owner_of, 10) == "FRIENDLY " && answers(owner_of, 30) == "ENEMY " && answers(owner_of, 40) == "NEUTRAL ",
            "WGA-515 the own planet is friendly, a hostile one enemy, a neutral one neutral");
        expect(answers(owner_of, 20).empty(), "WGA-515 an ally's planet fits no application");
        expect(answers(owner_of, 99).empty(), "WGA-515 an unknown planet fits no application");
        setup.observer->planets[2].target_owner = 1;
        auto turning = take(gc::GalacticSession::create(setup));
        auto converted = std::make_shared<ai::GalacticWorld>(perception);
        take(converted->bind(turning.snapshot(), {}, executor, 1, turning.next_entity_id()));
        expect(answers([&](const auto& flags, const auto* target) { return converted->target_matches(1, flags, target); }, 30) == "FRIENDLY ",
            "WGA-515 a planet turning to the player counts as the player's");
    }

    perception.uses_fog = false;
    auto session = take(gc::GalacticSession::create(configured));
    auto world = std::make_shared<ai::GalacticWorld>(perception);
    ai::GalacticConnectivity paths; paths.revision = 1; paths.execution_available = true; paths.goal_reach = {{1, 20, "ANY", {10}}};
    take(world->bind(session.snapshot(), paths, executor, 1, session.next_entity_id()));
    auto host = std::make_shared<foc::detail::Host>(); host->ai_world = world; host->view = world->view();
    ai::PlanDef plan; plan.name = "FIXTURE";
    ai::Engine engine(host, data, std::vector{plan}); host->engine = &engine;
    std::set<std::uint64_t> usable{10, 20, 30, 40}; bool available = true;
    engine.set_galactic_stage_usability([&](auto player, const auto&, auto planet) {
        using Answer = eawr::core::Result<bool>;
        expect(player == 1, "WGA-256 usability is asked for the player whose goal it is");
        return available ? Answer::success(usable.contains(planet)) : Answer::failure(eawr::core::Diagnostic{});
    });
    const auto filter = [&](const auto& flags, const auto* target) { return engine.target_matches(1, flags, target); };
    expect(answers(filter, 10) == "FRIENDLY " && answers(filter, 20).empty() && answers(filter, 30) == "ENEMY " && answers(filter, 40) == "NEUTRAL ",
        "WGA-515 usable planets keep their owner's application");
    usable = {10};
    expect(answers(filter, 10) == "FRIENDLY " && answers(filter, 30).empty() && answers(filter, 40).empty(),
        "WGA-515 a planet the AI may not use fits no application");
    available = false;
    expect(answers(filter, 10).empty(), "WGA-515 a planet without planetary data fits no application");
    available = true; usable.clear();
    auto& player = ai::EngineContractAccess::propose_fixture(engine, false);
    ai::EngineContractAccess::propose(engine, player);
    expect(player.maintenance_due && player.nontrivial == 0 && player.proposed.empty(),
        "WGA-515 pairs the filter drops are free in the proposal pass and propose nothing");

    // DEV-8: the player's only planet (10) is not revealed yet. The first window's pass takes the free pairs, then waits.
    auto& waiting = ai::EngineContractAccess::propose_fixture(engine, false);
    waiting.active.clear();
    ai::EngineContractAccess::aim(engine, 10);
    const auto unrevealed = [&](std::int64_t frame) {
        ai::EngineContractAccess::frame(engine, frame);
        return ai::EngineContractAccess::start_unrevealed(engine, waiting);
    };
    usable = {30};
    expect(unrevealed(1) && unrevealed(15), "the first window waits while the player may use none of its planets");
    ai::EngineContractAccess::propose(engine, waiting);
    expect(!waiting.maintenance_due && waiting.nontrivial == 0 && waiting.proposed.empty() && waiting.next_function == 2,
        "the pass stops before the first pair that costs budget and keeps its place");
    expect(!unrevealed(16), "a campaign that never reveals them goes on after the first window");
    usable = {10};
    expect(!unrevealed(1), "a usable own planet starts the pass");
    usable = {20};
    ai::EngineContractAccess::aim(engine, 30);
    expect(!unrevealed(1), "a player without a planet does not wait");
}

// L-51: a cash drop plan that asks Is_Campaign_Game() before it pays (a third outside a campaign) pays its full amount in the
// galactic mode, with the bindings the galactic AI runtime registers.
void campaign_cash_drop_contracts() {
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        gc::SyntheticGalaxyOptions options; options.players = 1; options.planets = 4;
        options.fleets_per_player = options.members_per_fleet = 1;
        auto setup = gc::synthetic_galaxy(options);
        setup.player_economy = gc::PlayerEconomySetup{{{1, whole(100), whole(1000), 2, 5}}};
        auto world = take(gc::GalacticSession::create(setup));
        auto funding = std::make_shared<ai::GalacticFunding>();
        ai::EvaluatedFundingTemplate policy; policy.equations = {{1, whole(1)}};
        expect(static_cast<bool>(funding->initialize(1, std::span(&policy, 1), whole(100))), "cash drop funding initializes");
        ga::NativeActions actions(world, funding, {}, {{1, whole(1)}}, {}, &executor);
        actions.bind_handlers();
        auth::ModuleManifest manifest;
        expect(static_cast<bool>(manifest.add("Drop.lua", R"(
Player = SelfPlayer()
function Drop()
    local money = 300
    if not Is_Campaign_Game() then money = money / 3 end
    Player.Give_Money(money)
    Paid = true
end
)")), "cash drop script mounts");
        auth::SessionConfig config; config.tick_duration = {1, 30}; config.galactic_clock = true;
        auto scripts = take(auth::ScriptScheduler::create(config, std::move(manifest)));
        auto host = std::make_shared<foc::detail::Host>();
        host->ai_world = std::make_shared<ai::GalacticWorld>(ai::GalacticPerceptionSetup{});
        host->view = std::make_shared<foc::detail::WorldView>();
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts, host, errors, true, false); // as the galactic AI runtime does
        foc::tactical_ai_detail::register_methods(scripts, host, errors);
        expect(errors.empty(), "cash drop bindings register");
        expect(static_cast<bool>(scripts.register_binding("SelfPlayer", [](auth::BindingContext&, const auth::ValueList&) {
            return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{foc::handle_player, 1}}});
        })), "cash drop fixture supplies its player");
        expect(static_cast<bool>(scripts.set_immediate_effect_host(actions.immediate_host({}, 16), 1)), "cash drop effects install");
        expect(static_cast<bool>(scripts.create_instance(1, "Drop.lua")), "cash drop instance loads");
        auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, 1, 0}; event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call; event.name = "Drop";
        expect(static_cast<bool>(scripts.submit_event(event)), "cash drop event submits");
        const auto report = take(scripts.service(executor));
        for (const auto& diagnostic : report.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.message << '\n';
        const auto paid = take(scripts.read_global(1, "Paid"));
        expect(report.diagnostics.empty() && paid && std::get_if<bool>(&paid->data) && std::get<bool>(paid->data),
            "L-51 a galactic cash drop plan runs past Is_Campaign_Game");
        expect(world.snapshot()->player_economy()->players.front().credits == whole(400),
            "L-51 a galactic cash drop pays the campaign amount, not a third of it");
        const auto trace = world.state_sha256() + take(actions.state_hash()) + scripts.state_digest();
        if (baseline.empty()) baseline = trace; else expect(trace == baseline, "cash drop equality on 1/2/4/8 workers");
    }
}

void immediate_cash_contracts() {
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        gc::SyntheticGalaxyOptions options; options.players = 1; options.planets = 4;
        options.fleets_per_player = options.members_per_fleet = 1;
        auto setup = gc::synthetic_galaxy(options);
        setup.player_economy = gc::PlayerEconomySetup{{{1, whole(100), whole(1000), 2, 5}}};
        auto world = take(gc::GalacticSession::create(setup));
        auto funding = std::make_shared<ai::GalacticFunding>();
        ai::EvaluatedFundingTemplate policy; policy.equations = {{1, whole(1)}};
        expect(static_cast<bool>(funding->initialize(1, std::span(&policy, 1), whole(100))), "immediate cash funding initializes");
        ga::NativeActions actions(world, funding, {}, {{1, whole(2)}}, {}, &executor);
        actions.bind_handlers();
        auto effects = actions.immediate_host({}, 16);
        const auto before_world = world.state_sha256();
        const auto before_funding = funding->state();
        const auto before_id = world.next_entity_id();
        auth::ModuleManifest manifest;
        expect(static_cast<bool>(manifest.add("Contract.lua", R"(
Player = SelfPlayer()
function Good()
    Before = Player.Get_Credits()
    Player.Give_Money(5)
    After = Player.Get_Credits()
    assert(After == Before + 10)
end
function Failed()
    Player.Give_Money(500)
    error('discard cash and windfall')
end
function Negative()
    BeforeNegative = Player.Get_Credits()
    Player.Give_Money(-3)
    AfterNegative = Player.Get_Credits()
    assert(AfterNegative == BeforeNegative - 3)
end
function Caught()
    BeforeCaught = Player.Get_Credits()
    local ok = pcall(function() Player.Give_Money(9) end)
    AfterCaught = Player.Get_Credits()
    assert(not ok and AfterCaught == BeforeCaught)
end
)")), "immediate cash manifest mounts");
        expect(static_cast<bool>(manifest.add("FailedRoot.lua", "Player = SelfPlayer() Player.Give_Money(9) error('root rollback')")), "failed native root mounts");
        auth::SessionConfig config; config.tick_duration = {1, 30}; config.galactic_clock = true;
        auto scripts = take(auth::ScriptScheduler::create(config, std::move(manifest)));
        auto host = std::make_shared<foc::detail::Host>();
        host->ai_world = std::make_shared<ai::GalacticWorld>(ai::GalacticPerceptionSetup{});
        host->view = std::make_shared<foc::detail::WorldView>();
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts, host, errors);
        foc::tactical_ai_detail::register_methods(scripts, host, errors);
        expect(errors.empty(), "real immediate player methods register");
        expect(static_cast<bool>(scripts.register_binding("SelfPlayer", [](auth::BindingContext&, const auth::ValueList&) {
            return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{foc::handle_player, 1}}});
        })), "immediate fixture supplies native player");
        expect(static_cast<bool>(scripts.set_immediate_effect_host(effects, 3)), "bounded GC native provider installs");
        expect(!scripts.create_instance(9, "FailedRoot.lua") && world.state_sha256() == before_world && funding->state() == before_funding
            && world.next_entity_id() == before_id, "root failure discards real account, funding and frontier");
        for (const auto id : {3ULL, 2ULL, 1ULL}) expect(static_cast<bool>(scripts.create_instance(id, "Contract.lua")), "cash instances load in reverse order");
        for (const auto& [id, name] : {std::pair{1ULL, "Good"}, std::pair{2ULL, "Failed"}, std::pair{3ULL, "Negative"}}) {
            auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, id, 0}; event.target = id;
            event.kind = auth::ScriptEvent::Kind::call; event.name = name;
            expect(static_cast<bool>(scripts.submit_event(event)), "cash observer event submits");
        }
        const auto report = take(scripts.service(executor));
        expect(report.diagnostics.size() == 1 && world.snapshot()->player_economy()->players.front().credits == whole(107),
            "accepted native cash commits in instance order, failed handler contributes no cash");
        expect(std::get<Number>(take(scripts.read_global(1, "After"))->data) == Number(110)
            && std::get<Number>(take(scripts.read_global(3, "BeforeNegative"))->data) == Number(110)
            && std::get<Number>(take(scripts.read_global(3, "AfterNegative"))->data) == Number(107), "immediate reads share successful canonical writes");
        expect(funding->ledger(1)->categories.at(1).cash == whole(107) && funding->ledger(1)->categories.at(1).available_cash == whole(100)
            && world.next_entity_id() == before_id,
            "one accepted windfall per actual delta and no identity allocation for cash");
        const auto trace = world.state_sha256() + take(actions.state_hash()) + scripts.state_digest();
        if (baseline.empty()) baseline = trace; else expect(trace == baseline, "real immediate cash world/funding/script equality on 1/2/4/8");
        expect(actions.immediate_work().copied_scene_objects == 0 && actions.immediate_work().requests == 2,
            "cash copies only the two accepted account writes, never the scene");
        auto stale = take(effects->capture());
        (void)take(stale->apply("galactic.give_money", {auth::Value{auth::Handle{foc::handle_player, 1}}, auth::Value::number(Number(1))}));
        (void)take(world.add_credits(1, whole(1), whole(1)));
        const auto live = world.state_sha256(); const auto ledger = funding->state();
        expect(!effects->publish(std::move(stale)) && world.state_sha256() == live && funding->state() == ledger,
            "stale native publication refuses before changing live world or funding");
        auto overflow = funding->state();
        overflow.at(1).categories.at(1).cash = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
        take(funding->restore(std::move(overflow)));
        const auto refusal = funding->state();
        auth::ScriptEvent caught; caught.key = {2, auth::first_simulation_producer, 1, 0}; caught.target = 1;
        caught.kind = auth::ScriptEvent::Kind::call; caught.name = "Caught";
        expect(static_cast<bool>(scripts.submit_event(caught)), "caught native funding refusal submits");
        const auto caught_report = take(scripts.service(executor));
        expect(caught_report.diagnostics.empty() && world.state_sha256() == live && funding->state() == refusal
            && std::get<Number>(take(scripts.read_global(1, "AfterCaught"))->data) == Number(108),
            "pcall catches a funding refusal after private cash calculation without leaking the native action");
    }
}

void paid_contracts() {
    std::map<int, std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const auto mode : {0, 1, 2, 3, 4, 5, 6, 7, 8}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        gc::SyntheticGalaxyOptions options; options.players = mode == 1 ? 2U : 1U; options.planets = 4;
        options.fleets_per_player = options.members_per_fleet = 1;
        auto setup = gc::synthetic_galaxy(options);
        for (auto& seat : setup.seats) { seat.kind = gc::SeatKind::ai; seat.human_side_id = 0; }
        setup.seat_control.reset();
        setup.rules.fiscal_cycle_frames = 10000;
        setup.rules.maximum_fleet_movement_distance = Fixed{};
        setup.fleet_control = gc::FleetControlSetup{{}, {{1000, false, true, false}}, {}};
        setup.player_economy = gc::PlayerEconomySetup{{{1, whole(mode == 5 ? 0 : 250), whole(10000), 2, 5}}};
        setup.fiscal = gc::FiscalSetup{whole(2500), {{1, true, whole(1)}}, {}};
        setup.production = gc::ProductionSetup{5, {{1, false, true, true, whole(50), {}, {}, {}, {}, {}}}, {}};
        for (const auto& planet : setup.planets) {
            setup.fiscal->planets.push_back({planet.id, {}});
            gc::PlanetProduction producer;
            producer.planet = planet.id; producer.target_owner = producer.starbase_owner = producer.ground_occupier = 1;
            producer.space_level = 1; producer.maximum_space_level = 5;
            producer.ground_slots = producer.space_slots = 3; producer.maximum_ground_forces = 10;
            producer.enabled = producer.surface_accessible = true;
            gc::ProductionOffer type; type.type = 1000; type.price = whole(mode >= 6 ? 900 : 100); type.seconds = whole(1); type.tech = 2;
            type.population = whole(1); type.affiliated = type.direct_build_allowed = true;
            producer.offers.push_back(type); setup.production->planets.push_back(producer);
        }
        if (mode == 1) {
            setup.player_economy->players.push_back({2, whole(250), whole(10000), 2, 5});
            setup.fiscal->players.push_back({2, true, whole(1)});
            auto other = setup.production->players.front(); other.player = 2; setup.production->players.push_back(other);
            for (auto& producer : setup.production->planets) {
                producer.maximum_ground_forces = 0; producer.orbit_occupier = 2;
                producer.offers.front().seconds = Fixed{};
            }
        }
        auto world = take(gc::GalacticSession::create(setup));
        auto funding = std::make_shared<ai::GalacticFunding>();
        ai::EvaluatedFundingTemplate policy; policy.equations = {{1, whole(1)}};
        expect(static_cast<bool>(funding->initialize(1, std::span(&policy, 1), whole(250))), "native paid fixture initializes C ledger");
        expect(static_cast<bool>(funding->reserve(1, {7, 1, whole(mode == 6 ? 100 : mode >= 7 ? 25 : 200), {}, {}, {}})), "native paid fixture reserves C goal");
        if (mode >= 6) {
            auto state = funding->state(); state.at(1).goals.at(7).capital = whole(25);
            expect(static_cast<bool>(funding->restore(std::move(state))), "shortage fixture retains distinct completion cost and held contribution");
        }
        ga::NativeActions actions(world, funding, {}, {{1, whole(1)}}, {}, &executor, [mode](auto) { return eawr::core::Result<Fixed>::success(whole(mode == 8 ? (std::int64_t{1} << 24) : mode == 4 ? 80 : 100)); });
        const auto record = [&] {
            const auto bytes = take(ga::encode_funding_state(funding->state()));
            expect(take(ga::decode_funding_state(bytes)) == funding->state(), "funding v2 preserves aggregate dead budget exactly");
            const auto trace = world.state_sha256() + take(actions.state_hash()) + std::string(bytes.begin(), bytes.end());
            if (!baseline.contains(mode)) baseline.emplace(mode, trace);
            else expect(baseline.at(mode) == trace, "paid, blocked, refund and orphan world/ledger equality on 1/2/4/8");
        };
        ga::ActionRequest request; request.kind = ga::ActionKind::produce; request.player = 1; request.target = setup.planets.front().id; request.type = 1000;
        const auto initial = world.state_sha256();
        expect(!actions.admit_paid(request, 7) && world.state_sha256() == initial, "absent reconstructed producer handler refuses without mutation");
        actions.bind_handlers();
        expect(!actions.admit(request), "plan identity cannot silently stand in for goal identity");
        const auto first = take(actions.admit_paid(request, 7));
        if (mode == 0) for (const bool throws : {false, true}) for (const bool after_mutation : {false, true}) {
            // Native-owner unit: the separate fixture world is deliberately
            // discarded afterward. Whole-phase world rollback belongs to the
            // composed controller contract, not this adapter participant.
            auto fixture_world = take(gc::GalacticSession::create(setup));
            auto fixture_funding = std::make_shared<ai::GalacticFunding>();
            static_cast<void>(take(fixture_funding->initialize(1, std::span(&policy, 1), whole(250))));
            static_cast<void>(take(fixture_funding->reserve(1, {7, 1, whole(200), {}, {}, {}})));
            ga::NativeActions fixture(fixture_world, fixture_funding, {}, {{1, whole(1)}}, {}, &executor,
                [](auto) { return eawr::core::Result<Fixed>::success(whole(100)); });
            fixture.bind_handlers();
            const auto purchase = take(fixture.admit_paid(request, 7));
            const auto before = take(fixture.capture()); const auto before_hash = take(fixture.state_hash());
            const auto ledger = fixture_funding->state();
            auto fiscal = take(fixture_funding->begin_phase());
            auto phase = take(fixture.begin_phase());
            expect(phase->work().purchases == 0 && phase->work().movements == 0 && phase->work().created_players == 0,
                "native action begin retains no row scans, copies or archive");
            expect(!fixture.begin_phase(), "native action phase rejects nesting");
            bool caught{};
            try {
                const auto result = [&]() -> eawr::core::Result<void> {
                    if (after_mutation) {
                        for (unsigned frame = 0; frame < 3; ++frame) static_cast<void>(take(fixture_world.step(executor)));
                        expect(fixture.purchases().at(purchase.request).billed > Fixed{}, "actual producer callbacks bill retained purchase");
                        expect(phase->work().purchases == 1, "repeated native bills retain the first purchase once");
                        expect(take(fixture.admit_paid(request, 7)).admitted, "native phase creates a second retained purchase");
                        expect(phase->work().purchases == 2 && fixture.purchases().size() == 2,
                            "native phase retains absence for a newly created purchase");
                    }
                    if (throws) throw std::runtime_error("native action phase fixture");
                    eawr::core::Diagnostic diagnostic; diagnostic.code = "native-action-phase-fixture";
                    return eawr::core::Result<void>::failure(std::move(diagnostic));
                }();
                expect(!result && result.error().code == "native-action-phase-fixture", "native action Result diagnostic preserved");
            } catch (const std::runtime_error& exception) { caught = std::string_view(exception.what()) == "native action phase fixture"; }
            expect(caught == throws, "native action exception identity preserved");
            static_cast<void>(take(fiscal->rollback())); static_cast<void>(take(phase->rollback()));
            expect(fixture_funding->state() == ledger && take(fixture.capture()).components == before.components
                && take(fixture.state_hash()) == before_hash, "native action rollback restores old purchases and removes new mappings on 1/2/4/8");
            auto retry = take(fixture.begin_phase()); static_cast<void>(take(retry->commit()));
            expect(!retry->commit() && take(fixture.state_hash()) == before_hash, "native action phase settles exactly once");
        }
        expect(first.admitted && take(actions.build_status(1, first.request)).state == ai::GalacticBuildStatus::State::waiting,
            "accepted build identity waits for the authoritative producer outcome");
        expect(!actions.build_status(2, first.request) && !actions.build_status(1, first.request + 10000),
            "observer refuses foreign and unknown retained build identities");
        if (mode >= 6) {
            (void)take(world.step(executor));
            const auto categories = funding->ledger(1)->categories;
            (void)take(world.step(executor));
            const auto elapsed = take(eawr::sim::math::subtract(whole(1), take(Fixed::from_ratio(29, 30))));
            const auto due = take(eawr::sim::math::multiply(whole(900), elapsed));
            const auto shortage = mode >= 7 ? take(eawr::sim::math::subtract(due, whole(25))) : Fixed{};
            expect(actions.purchases().at(first.request).billed == Fixed{} && world.snapshot()->player_economy()->players.front().credits == whole(250)
                && funding->ledger(1)->categories == categories, "rejected bill stalls without category or account debit");
            expect(funding->ledger(1)->goals.at(7).marked == take(eawr::sim::math::add(whole(mode == 8 ? (std::int64_t{1} << 24) : 100), shortage)),
                "rejected bill marks computed cost shortage, not held-funds shortage");
            const auto& entry = world.snapshot()->production()->planets.front().queues[0].front();
            expect(entry.last_remaining == whole(1) && entry.start_frame == 1, "rejected bill restores previous serviced timer");
            expect(static_cast<bool>(actions.restore(take(actions.capture()))), "extra uncapped shortage mark survives native restore");
            record(); continue;
        }
        if (mode == 1) {
            (void)take(world.step(executor));
            expect(actions.purchases().at(first.request).billed == Fixed{}, "held zero-duration completion never bills");
            const auto blocked = take(actions.capture());
            expect(static_cast<bool>(actions.restore(blocked)), "held zero-duration state restores with its service cursor");
            (void)take(world.step(executor));
            expect(!world.snapshot()->production()->planets.front().queues[0].empty() && actions.purchases().at(first.request).billed == Fixed{}, "repeated held completion preserves queue and zero bill");
            record(); continue;
        }
        if (mode == 2 || mode == 3) {
            for (unsigned frame = 0; frame < 15; ++frame) (void)take(world.step(executor));
            const auto before_cancel = world.snapshot()->player_economy()->players.front().credits;
            const auto mark = funding->ledger(1)->goals.at(7).marked;
            expect(static_cast<bool>(actions.finish_task(first.request, mode == 3)), "finished current task applies sourced salvage/refund branch");
            expect(funding->ledger(1)->goals.at(7).marked == mark, "finished task never clears residual mark");
            if (mode == 2) {
                expect(world.snapshot()->production()->planets.front().queues[0].empty() && world.snapshot()->player_economy()->players.front().credits > before_cancel, "non-salvage task cancellation refunds stored paid fraction");
                expect(take(actions.build_status(1, first.request)).state == ai::GalacticBuildStatus::State::failed,
                    "manual cancellation commits a failed outcome after removing the queue entry");
                expect(static_cast<bool>(actions.restore(take(actions.capture()))), "cancelled obligation remains restorable");
            } else {
                expect(!world.snapshot()->production()->planets.front().queues[0].empty() && world.snapshot()->player_economy()->players.front().credits == before_cancel, "salvage retains queue without refund");
                expect(static_cast<bool>(funding->remove_goal(1, 7)), "salvage retains dead-goal obligation");
                const auto dead_before = funding->ledger(1);
                for (unsigned frame = 15; frame < 35; ++frame) (void)take(world.step(executor));
                expect(actions.purchases().at(first.request).billed > Fixed{} && funding->ledger(1)->dead_budget < dead_before->dead_budget
                    && funding->ledger(1)->categories == dead_before->categories && funding->ledger(1)->dead_goals == dead_before->dead_goals, "orphan bills aggregate only, leaving keyed rows and categories unchanged");
                expect(static_cast<bool>(actions.restore(take(actions.capture()))), "orphan obligation remains restorable");
            }
            record(); continue;
        }
        const auto second = take(actions.admit_paid(request, 7));
        expect(first.admitted && second.admitted && first.request != second.request, "real native queues retain distinct accepted build identities");
        expect(world.snapshot()->player_economy()->players.front().credits == whole(mode == 5 ? 0 : 250)
            && funding->ledger(1)->goals.at(7).marked == whole(mode == 4 ? 160 : 200), "native admission marks but never bills up front");
        for (unsigned frame = 0; frame < 15; ++frame) (void)take(world.step(executor));
        const auto saved = take(actions.capture());
        const auto before = take(actions.state_hash());
        const auto& bytes = saved.components.at("galactic-production");
        for (std::size_t prefix = 0; prefix < bytes.size(); ++prefix) {
            auto truncated = saved; truncated.components["galactic-production"].resize(prefix);
            expect(!actions.restore(truncated) && take(actions.state_hash()) == before, "truncated paid mapping restore is atomic");
        }
        expect(static_cast<bool>(actions.restore(saved)), "paid mapping rebind accepts same reconstructed queue/ledger boundary");
        actions.bind_handlers();
        for (unsigned frame = 15; frame < 65; ++frame) (void)take(world.step(executor));
        const auto billed = take(eawr::sim::math::add(actions.purchases().at(first.request).billed, actions.purchases().at(second.request).billed));
        expect(billed > Fixed{} && billed < whole(200), "completed fronts receive no terminal bill (WGEP-65)");
        expect(world.snapshot()->player_economy()->players.front().credits == std::max(Fixed{}, take(eawr::sim::math::subtract(whole(mode == 5 ? 0 : 250), billed))), "goal-funded installments ignore account affordability and clamp balance independently");
        expect(funding->ledger(1)->goals.at(7).marked == std::max(Fixed{}, take(eawr::sim::math::subtract(whole(mode == 4 ? 160 : 200), billed))), "completion preserves residual marks");
        expect(world.snapshot()->production()->planets.front().objects.size() == 2, "two ordinary real paid completions place actors");
        for (auto build : {first.request, second.request}) {
            const auto status = take(actions.build_status(1, build));
            expect(status.state == ai::GalacticBuildStatus::State::completed && status.object != 0 && status.object != build,
                "completed paid identity resolves its distinct actual actor");
            expect(std::any_of(world.snapshot()->production()->planets.front().objects.begin(), world.snapshot()->production()->planets.front().objects.end(),
                [&](const auto& object) { return object.id == status.object; }), "retained completion actor exists in authoritative production results");
        }
        record();
        expect(static_cast<bool>(actions.restore(take(actions.capture()))), "completed mapping preserves actual bills and aggregated residual marks");
    }
    std::string loss_baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        gc::SyntheticGalaxyOptions options; options.players = 2; options.planets = 4; options.fleets_per_player = 0;
        auto setup = gc::synthetic_galaxy(options); setup.seat_control.reset(); setup.rules.fiscal_cycle_frames = 10000;
        for (auto& seat : setup.seats) { seat.kind = gc::SeatKind::ai; seat.human_side_id = 0; }
        setup.rules.maximum_fleet_movement_distance = Fixed{};
        setup.fleet_control = gc::FleetControlSetup{{}, {{1000, false, true, false}}, {}};
        setup.player_economy = gc::PlayerEconomySetup{{{1, whole(200), whole(1000), 2, 5}, {2, whole(200), whole(1000), 2, 5}}};
        setup.fiscal = gc::FiscalSetup{whole(2500), {{1, true, whole(1)}, {2, true, whole(1)}}, {}};
        for (const auto& planet : setup.planets) setup.fiscal->planets.push_back({planet.id, {}});
        setup.production = gc::ProductionSetup{5, {{1, false, true, true, whole(50), {}, {}, {}, {}, {}}, {2, false, true, true, whole(50), {}, {}, {}, {}, {}}}, {}};
        setup.control.emplace();
        setup.routes.clear(); setup.control->change_seconds = whole(30); setup.control->max_ground_forces = 10;
        setup.control->players = {{1, false, true, 1}, {2, true, false, 2}};
        setup.control->relations = {{1, 1, true}, {1, 2, false}, {2, 1, false}, {2, 2, true}};
        setup.control->types = {{1000, 1, false, false}};
        for (const auto& site : setup.planets) {
            gc::ControlPlanet presence; presence.planet = site.id; presence.type = site.id;
            presence.surface_accessible = true; presence.ground_base = {1, 1}; presence.starbase = {1, 1};
            setup.control->planets.push_back(presence);
        }
        const auto planet = setup.planets.front().id;
        gc::PlanetProduction producer; producer.planet = planet; producer.target_owner = producer.ground_occupier = 1;
        producer.starbase_owner = 1; producer.space_level = 1; producer.maximum_space_level = 5;
        producer.ground_slots = producer.space_slots = 3; producer.maximum_ground_forces = 10; producer.enabled = producer.surface_accessible = true;
        gc::ProductionOffer offer; offer.type = 1000; offer.price = whole(100); offer.seconds = whole(1); offer.tech = 2;
        offer.domain = gc::ProductionDomain::space;
        offer.affiliated = offer.direct_build_allowed = true; producer.offers = {offer}; setup.production->planets = {producer};
        for (const auto& site : setup.planets) if (site.id != planet) {
            auto other = producer; other.planet = site.id; other.offers.clear();
            setup.production->planets.push_back(std::move(other));
        }
        auto world = take(gc::GalacticSession::create(setup));
        auto funding = std::make_shared<ai::GalacticFunding>(); ai::EvaluatedFundingTemplate policy; policy.equations = {{1, whole(1)}};
        expect(static_cast<bool>(funding->initialize(1, std::span(&policy, 1), whole(200))), "producer-loss ledger initializes");
        expect(static_cast<bool>(funding->reserve(1, {7, 1, whole(100), {}, {}, {}})), "producer-loss goal reserves");
        ga::NativeActions actions(world, funding, {}, {{1, whole(1)}, {2, whole(1)}}, {}, &executor,
            [](auto) { return eawr::core::Result<Fixed>::success(whole(100)); }); actions.bind_handlers();
        ga::ActionRequest request; request.kind = ga::ActionKind::produce; request.player = 1; request.target = planet; request.type = 1000;
        const auto admitted = take(actions.admit_paid(request, 7));
        for (unsigned frame = 0; frame < 15; ++frame) (void)take(world.step(executor));
        const auto credits = world.snapshot()->player_economy()->players.front().credits;
        expect(credits < whole(200), "producer-loss fixture has already paid installments");
        gc::ControlBattleReturn returned; returned.planet = planet; returned.invader = 2; returned.defender = 1; returned.winner = 2;
        expect(static_cast<bool>(world.apply_control_battle(returned)), "producer-loss space return removes the real starbase owner");
        (void)take(world.step(executor));
        expect(world.snapshot()->production()->planets.front().queues[1].empty()
            && take(actions.build_status(1, admitted.request)).state == ai::GalacticBuildStatus::State::failed,
            "automatic producer-loss cancellation publishes failed retained build outcome");
        expect(world.snapshot()->player_economy()->players.front().credits == credits, "WGEP-37: automatic starbase loss keeps the paid amount without direct refund");
        const auto hash = world.state_sha256() + take(actions.state_hash());
        if (loss_baseline.empty()) loss_baseline = hash; else expect(hash == loss_baseline, "automatic producer-loss cancellation equality at 1/2/4/8");
    }
}

void live_execution_restore() {
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        ga::ExecutionRetainedPlayer row; row.initialized = row.finder_present = true;
        row.next_refresh = 234; row.node_order = {20, 10}; row.maximum_distance = Number(50); row.reservations = {{100, 7}};
        ga::ExecutionStateContributor codec;
        expect(static_cast<bool>(codec.replace({{2, row}})), "live execution saved state stages");
        auto pool = std::make_shared<ga::FreestoreInput>(); pool->pool = std::make_shared<ga::FreestorePool>();
        ga::ExecutionRetainedState retained;
        std::map<gc::PlayerId, ga::ExecutionRoutes> routes;
        bool reject{};
        ga::LiveExecutionStateContributor live(retained, routes, pool, [&](auto player, const auto*) {
            if (reject) { eawr::core::Diagnostic error; error.code = "test.route"; return eawr::core::Result<ga::ExecutionRouteInput>::failure(error); }
            ga::ExecutionRouteInput input; input.player = player; input.maximum_distance = Number(0);
            input.planets = {{10, {}, {}, {}, {}, true}, {20, {whole(10), {}, {}}, {}, {}, {}, true}};
            return eawr::core::Result<ga::ExecutionRouteInput>::success(std::move(input));
        }, [](const auto&) { return eawr::core::Result<void>::success(); }, executor);
        expect(static_cast<bool>(live.restore(take(codec.capture()))), "live execution restores native identities then rebuilds derived matrices");
        expect(retained.at(2) == row && routes.at(2).next_refresh == 234 && routes.at(2).available
            && pool->pool->reservations == row.reservations, "saved node config/deadline/reservations reach real consumers before first service");
        expect(routes.at(2).rows.size() == 4 && !routes.at(2).rows[1].empty, "derived rebuild uses saved max distance rather than new default");
        expect(routes.at(2).paths && routes.at(2).paths->nodes == row.node_order
            && take(ga::cached_execution_path(routes.at(2), 2, 10, 20)).planets == std::vector<gc::PlanetId>({10, 20}),
            "WGA-139/389: derived restore publishes full predecessor matrix in saved node order before continuation");
        const auto old_paths = routes.at(2).paths;
        const auto old_pool = pool->pool;
        const auto before = take(live.state_hash());
        reject = true;
        expect(!live.restore(take(codec.capture())) && pool->pool == old_pool && routes.at(2).paths == old_paths && take(live.state_hash()) == before,
            "failed derived route rebuild publishes no partial reservation/config state");
        if (baseline.empty()) baseline = before; else expect(before == baseline, "live execution native restore equality on 1/2/4/8");
        live.enable_revision_tracking();
        const auto original = retained; const auto original_rows = routes.at(2).rows;
        const auto mutate = [&] {
            auto changed = retained; ++changed.at(2).next_refresh;
            static_cast<void>(take(live.replace_retained(std::move(changed))));
            auto next = routes.at(2); ++next.next_refresh; ++next.revision;
            next.rows.clear(); next.paths.reset(); next.memo.reset();
            live.replace_route(2, std::move(next));
            live.replace_route(3, {});
            auto copied = std::make_shared<ga::FreestorePool>(*pool->pool);
            copied->reservations.clear(); pool->pool = std::move(copied);
        };
        for (const bool throws : {false, true}) for (const bool after_mutation : {false, true}) {
            auto phase = take(live.begin_phase());
            expect(phase->work().retained_publications == 0 && phase->work().routes == 0,
                "execution begin moves no retained publications and copies no route/archive data");
            expect(!live.begin_phase() && !live.restore(take(codec.capture())), "execution phase refuses nesting and external restore");
            bool caught{};
            try {
                const auto result = [&]() -> eawr::core::Result<void> {
                    if (after_mutation) {
                        mutate(); mutate();
                        expect(phase->work().retained_publications == 1 && phase->work().routes == 2,
                            "execution retains the first moved publication/route once across repeated replacements");
                        expect(retained != original && !routes.at(2).paths && routes.contains(3) && pool->pool != old_pool,
                            "execution fault fixture mutates actual retained and derived publications");
                    }
                    if (throws) throw std::runtime_error("execution phase fixture");
                    eawr::core::Diagnostic diagnostic; diagnostic.code = "execution-phase-fixture";
                    return eawr::core::Result<void>::failure(std::move(diagnostic));
                }();
                expect(!result, "execution phase Result failure preserved");
            } catch (const std::runtime_error& exception) { caught = std::string_view(exception.what()) == "execution phase fixture"; }
            expect(caught == throws, "execution phase deterministic exception identity preserved");
            static_cast<void>(take(phase->rollback()));
            expect(retained == original && routes.size() == 1 && routes.at(2).paths == old_paths
                && routes.at(2).rows.size() == original_rows.size()
                && std::equal(routes.at(2).rows.begin(), routes.at(2).rows.end(), original_rows.begin(), [](const auto& a, const auto& b) {
                    return a.player == b.player && a.source == b.source && a.candidate == b.candidate && a.empty == b.empty
                        && a.distance.repr == b.distance.repr && a.threat.repr == b.threat.repr && a.prefix_threat.repr == b.prefix_threat.repr;
                }) && routes.at(2).next_refresh == original.at(2).next_refresh
                && pool->pool == old_pool && take(live.state_hash()) == before,
                "execution rollback restores native bytes, route rows/matrix pointers, deadlines and immutable pool publication");
        }
        auto retry = take(live.begin_phase()); mutate();
        const auto committed = take(live.state_hash()); static_cast<void>(take(retry->commit()));
        expect(take(live.state_hash()) == committed && !retry->commit(), "execution retry publishes exactly once");
        ga::ExecutionStateContributor oracle;
        static_cast<void>(take(oracle.replace(retained)));
        expect(take(oracle.capture()).components == take(live.capture()).components,
            "committed execution retry uses the unchanged checkpoint format on 1/2/4/8");
    }
}

void native_execution_state() {
    ga::ExecutionStateContributor source;
    ga::ExecutionRetainedPlayer row;
    row.initialized = row.finder_present = true;
    row.next_refresh = 234;
    row.node_order = {20, 10};
    row.maximum_distance = Number::from_repr(0x4025000000000000ULL);
    row.reservations = {{100, 7}, {101, 8}};
    expect(static_cast<bool>(source.replace({{2, row}})), "execution native state accepts retained config");
    const auto saved = source.capture().value();
    const auto original_hash = source.state_hash().value();
    expect(saved.components.size() == 1 && saved.components.contains("galactic-execution"), "execution contributes one versioned native component");
    ga::ExecutionStateContributor unavailable;
    expect(!unavailable.restore(saved), "execution restore requires reconstructed native identities");
    const auto reference_validator = [](const ga::ExecutionRetainedState& state) {
        for (const auto& [player, retained] : state) {
            bool valid = player == 2;
            for (const auto node : retained.node_order) valid = valid && (node == 10 || node == 20);
            for (const auto& [object, plan] : retained.reservations)
                valid = valid && ((object == 100 && plan == 7) || (object == 101 && plan == 8));
            if (!valid) {
                eawr::core::Diagnostic error; error.code = "test.reference"; error.message = "unresolved restored identity";
                return eawr::core::Result<void>::failure(std::move(error));
            }
        }
        return eawr::core::Result<void>::success();
    };
    ga::ExecutionStateContributor restored(reference_validator);
    auto envelope = saved;
    envelope.components["other-lane"] = {1, 2, 3};
    expect(static_cast<bool>(restored.restore(envelope)) && restored.state() == source.state(), "execution round trip preserves node query order, raw distance, deadline and reservation ownership");
    expect(restored.state_hash().value() == original_hash, "component hash excludes unrelated native components");
    auto bytes = saved.components.at("galactic-execution");
    for (std::size_t prefix = 0; prefix < bytes.size(); ++prefix) {
        auto truncated = saved;
        truncated.components["galactic-execution"].resize(prefix);
        expect(!restored.restore(truncated) && restored.state_hash().value() == original_hash,
            "truncated execution component restore is transactional");
    }
    auto invalid = saved; invalid.components["galactic-execution"].push_back(0);
    expect(!restored.restore(invalid), "execution component rejects trailing bytes");
    invalid = saved; invalid.components["galactic-execution"][4 + ga::ExecutionStateContributor::component.size()] = 2;
    expect(!restored.restore(invalid), "execution component refuses an unsupported version");
    invalid = saved; invalid.version = ga::native_state_version + 1;
    expect(!restored.restore(invalid), "execution component refuses an unsupported native envelope");
    invalid = saved; invalid.components.erase("galactic-execution");
    expect(!restored.restore(invalid), "execution component must be present");
    auto bad_row = row; bad_row.node_order = {10, 10};
    expect(!restored.replace({{2, bad_row}}), "execution node identities must be unique");
    bad_row = row; bad_row.maximum_distance = Number::from_repr(0x7ff0000000000000ULL);
    expect(!restored.replace({{2, bad_row}}), "execution retained distance must be finite");
    bad_row = row; bad_row.reservations.emplace(102, 0);
    expect(!restored.replace({{2, bad_row}}), "execution reservation requires potential-plan identity");
    expect(restored.state_hash().value() == original_hash, "failed validation preserves retained native state");
    bad_row = row; bad_row.reservations[101] = 9;
    expect(!restored.replace({{2, bad_row}}) && restored.state_hash().value() == original_hash,
        "unknown restored potential-plan identity rejects the complete publish");
    ga::ExecutionStateContributor validated([](const auto&) {
        eawr::core::Diagnostic error; error.code = "test.reference"; error.message = "missing reconstructed reference";
        return eawr::core::Result<void>::failure(std::move(error));
    });
    expect(!validated.restore(saved) && validated.state().empty(), "campaign reference fixup runs before execution state commit");
    row.next_refresh = 235;
    expect(static_cast<bool>(restored.replace({{2, row}})) && restored.state_hash().value() != original_hash,
        "route refresh deadline participates in whole-game state hash");
}

void routes() {
    ga::ExecutionRoutes state;
    std::uint64_t calls = 0;
    const ga::RouteProducer producer = [&](const auto&) {
        ++calls;
        return eawr::core::Result<std::optional<std::vector<ai::GalacticExecutionRoute>>>::success(
            std::vector<ai::GalacticExecutionRoute>{{2, 20, 10, false, Number(2), Number(7), Number(0)},
                {2, 10, 20, false, Number(2), Number(7), Number(0)}});
    };
    const eawr::sim::InlineExecutor executor;
    expect(!ga::refresh_execution_routes(state, 0, false, executor, producer).value() && !calls,
        "WGA-77: no refresh outside due execution");
    expect(ga::refresh_execution_routes(state, 0, true, executor, producer).value() && calls == 1 && state.next_refresh == 90,
        "WGA-77: zero deadline refresh rearms at mode frame plus ninety");
    expect(state.rows.front().source == 10 && ga::execution_connectivity(state).execution_available,
        "B route DTO committed in canonical player/source/candidate order");
    expect(!ga::refresh_execution_routes(state, 89, true, executor, producer).value(), "path deadline is independent of ordinary execution frequency");
    expect(!ga::refresh_execution_routes(state, 90, false, executor, producer).value(), "inclusive deadline still requires due execution");
    expect(ga::refresh_execution_routes(state, 90, true, executor, producer).value() && calls == 2,
        "WGA-77: inclusive deadline refreshes");
    const auto saved_revision = state.revision;
    const auto bad = [&](const auto&) {
        return eawr::core::Result<std::optional<std::vector<ai::GalacticExecutionRoute>>>::success(
            std::vector<ai::GalacticExecutionRoute>{{2, 10, 20}, {2, 10, 20}});
    };
    expect(!ga::refresh_execution_routes(state, 180, true, executor, bad) && state.revision == saved_revision
        && state.next_refresh == 180, "malformed route generation leaves prior publication and deadline intact");
    expect(ga::refresh_execution_routes(state, 180, true, executor, {}).value() && !state.available && state.rows.empty(),
        "unqualified route producer publishes unavailable rather than fabricated empty or safe routes");
}
void packed_routes() {
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto position = [](std::int64_t x) { return eawr::sim::math::Vec3{eawr::sim::math::Fixed::from_integer(x).value(), {}, {}}; };
        ga::ExecutionRouteInput input; input.player = 2; input.maximum_distance = Number(11);
        input.planets = {{10, position(0), {}, Number(900), {}, true}, {20, position(10), {}, Number(149), {}, true},
            {30, position(20), {}, Number(150), {}, true}, {40, position(200), {}, Number(0), {}, true}};
        auto built = ga::build_execution_routes(input, executor).value();
        const auto route = [](const auto& table, gc::PlanetId source, gc::PlanetId dest) -> const ai::GalacticExecutionRoute& {
            return *std::find_if(table.rows.begin(), table.rows.end(), [&](const auto& row) { return row.source == source && row.candidate == dest; });
        };
        const auto& path = route(built, 10, 30);
        expect(!path.empty && path.distance == Number(20) && path.threat == Number(200) && path.prefix_threat == Number(100),
            "WGA-126..140: source threat excluded, destination entered, prefix omits final entered planet");
        expect(route(built, 10, 10).distance == Number(0) && route(built, 10, 10).threat == Number(0), "execution same-planet decoded cost is zero");
        expect(route(built, 10, 40).empty && route(built, 10, 40).threat == Number(6553500), "disconnected path retains all-ones decoded fallback");
        expect(built.edges_tested == 16 && built.relaxations_tested == 64, "deterministic execution matrix work budget");
        std::ostringstream trace;
        for (const auto& row : built.rows) trace << row.source << ':' << row.candidate << ':' << row.empty << ':' << row.distance.repr << ':' << row.threat.repr << ':' << row.prefix_threat.repr << ';';
        if (baseline.empty()) baseline = trace.str(); else expect(trace.str() == baseline, "packed execution route equality on one/two/four/eight workers");
        gc::Route trade; trade.id = 100; trade.from = 10; trade.to = 40; trade.hs_speed_factor = eawr::sim::math::Fixed::from_integer(2).value();
        input.trade_routes = {trade}; built = ga::build_execution_routes(input, executor).value();
        expect(!route(built, 10, 40).empty && route(built, 10, 40).distance == Number(100), "trade-route distance scales by HS factor without proximity gate");
        input.planets[3].usable = false; built = ga::build_execution_routes(input, executor).value();
        expect(route(built, 10, 40).empty, "trade routes require both AI-usable endpoints");
        input.planets[0].layer_z_adjust = Number(10); built = ga::build_execution_routes(input, executor).value();
        expect(route(built, 10, 20).empty && !route(built, 20, 10).empty, "source layer adjustment produces directed proximity eligibility");
        ga::ExecutionRoutes retained;
        const ga::RouteProducer producer = [&](const auto& e) {
            auto result = ga::build_execution_routes(input, e);
            if (!result) return eawr::core::Result<std::optional<std::vector<ai::GalacticExecutionRoute>>>::failure(result.error());
            return eawr::core::Result<std::optional<std::vector<ai::GalacticExecutionRoute>>>::success(std::move(result.value().rows));
        };
        expect(static_cast<bool>(ga::initialize_execution_routes(retained, 7, 1, 0, executor, producer)) && retained.next_refresh == 97,
            "execution initialization computes immediately and lone nonhuman schedules plus ninety");
        expect(!ga::refresh_execution_routes(retained, 7, true, executor, producer).value(), "initialization avoids duplicate zero-deadline refresh");
        expect(static_cast<bool>(ga::initialize_execution_routes(retained, 7, 3, 5, executor, producer)) && retained.next_refresh == 157,
            "execution initialization uses actual player index, not dense nonhuman ordinal");
        retained.next_refresh = 234;
        const auto revision = retained.revision;
        expect(static_cast<bool>(ga::rebuild_execution_routes_after_load(retained, true, executor, producer)) && retained.revision == revision,
            "WGA-139: present finder does not recompute on load");
        expect(static_cast<bool>(ga::rebuild_execution_routes_after_load(retained, false, executor, producer)) && retained.next_refresh == 234
            && retained.revision == revision + 1, "WGA-139: absent finder rebuild preserves restored deadline");
    }
}
void admission() {
    ga::FreestoreObject row; row.id = 7; row.type = 11; row.owner = 2; row.planet = 10;
    expect(ga::freestore_eligible(row, 2), "whole owned unit enters freestore");
    expect(!ga::freestore_eligible(row, 1), "WGA-28: foreign-owned unit excluded");
    for (const auto kind : {ga::FreestoreKind::planet, ga::FreestoreKind::member,
        ga::FreestoreKind::ground_structure, ga::FreestoreKind::space_structure}) {
        row.kind = kind; expect(!ga::freestore_eligible(row, 2), "WGA-28/61: excluded semantic object kind");
    }
    row.kind = ga::FreestoreKind::fleet; row.directly_parented_to_planet = true;
    expect(!ga::freestore_eligible(row, 2), "WGA-28: planet-parented ordinary fleet excluded");
    row.kind = ga::FreestoreKind::unit; row.directly_parented_to_planet = false;
    ga::FreestorePool pool; pool.objects.push_back(row); pool.reservations[7] = 99;
    expect(ga::freestore_assignment(pool, 7, 2, 98) == ga::FreestoreAssignment::failed, "WGA-29: other potential-plan reservation fails");
    expect(ga::freestore_assignment(pool, 7, 2, 99) == ga::FreestoreAssignment::assigned, "WGA-29: reserving plan assigns stationary unit");
    pool.objects[0].transit = true;
    expect(ga::freestore_assignment(pool, 7, 2, 99) == ga::FreestoreAssignment::waiting, "WGA-29: transit waits even with a retained source planet");
    pool.objects[0].transit = false; pool.objects[0].planet = 0;
    expect(ga::freestore_assignment(pool, 7, 2, 99) == ga::FreestoreAssignment::waiting, "WGA-29: unlocated reserved unit waits");
    expect(ga::freestore_assignment(pool, 8, 2, 99) == ga::FreestoreAssignment::failed, "lost identity fails build assignment");
}
void safety() {
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        gc::PoliticalControlSetup control; control.max_ground_forces = 1;
        gc::ControlPlanet surface; surface.planet = 10; surface.surface_accessible = true;
        surface.landed = {{8, 11, 2}}; control.planets.push_back(surface);
        gc::Fleet fleet; fleet.id = 5; fleet.owner = 2; fleet.orbit = 10; fleet.members = {{7, 11}};
        const std::vector<ga::FreestoreType> traits{{11, ga::FreestoreKind::unit, true}};
        const auto copy = [&](gc::PoliticalControlSetup input, gc::Fleet presence) {
            gc::GalacticSnapshot snapshot(0, {}, {{2, 2, 0}}, {{10, {}, 2}}, {}, {presence}, {}, {}, {}, {}, {}, {}, {}, {}, input);
            return ga::copy_freestore(snapshot, traits, executor).value();
        };
        auto pool = copy(control, fleet);
        const auto transport = [&](const auto& p) -> const ga::FreestoreObject& {
            return *std::find_if(p.objects.begin(), p.objects.end(), [](const auto& r) { return r.id == 7; });
        };
        expect(transport(pool).safe == false, "WGA-30: full authored surface limit rejects orbiting transport safety");
        control.planets[0].landed.clear(); pool = copy(control, fleet);
        expect(transport(pool).safe == true, "WGA-30: allied accessible surface below limit is safe");
        control.planets[0].surface_accessible = false; pool = copy(control, fleet);
        expect(transport(pool).safe == false, "WGA-30: inaccessible surface is unsafe");
        fleet.motion.transit = gc::FleetTransit{}; pool = copy(control, fleet);
        expect(transport(pool).safe == true && !transport(pool).planet && transport(pool).transit,
            "WGA-30: transit safe overrides stationary surface gates and clears containing planet");
        const auto trace = std::to_string(pool.work.objects) + ':' + std::to_string(pool.work.safety_rows)
            + ':' + std::to_string(transport(pool).safe.value());
        if (baseline.empty()) baseline = trace; else expect(trace == baseline, "freestore safety/work equality on one/two/four/eight workers");
    }
}
void lua_callbacks() {
    auth::ModuleManifest manifest;
    expect(static_cast<bool>(manifest.add("Contract.lua", R"(
function Base_Definitions()
    FreeStore = nil
    PlayerObject = nil
    ServiceRate = 8
    UnitServiceRate = 2
    Trace = ""
end
function main()
    while true do Trace = Trace .. "main;" coroutine.yield(true) end
end
function On_Unit_Service(object) Trace = Trace .. "unit;" end
function ReadCounts() Count = FreeStore.Get_Object_Count() end
)")), "numeric-rate callback contract manifest mounts");
    auth::SessionConfig config; config.galactic_clock = true;
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest)).value();
    auto input = std::make_shared<ga::FreestoreInput>();
    auto pool = std::make_shared<ga::FreestorePool>();
    ga::FreestoreObject row; row.id = 7; row.owner = 2; row.type = 11; row.planet = 10;
    pool->objects.push_back(row); input->pool = pool;
    expect(static_cast<bool>(ga::register_freestore_bindings(scripts, input, true)), "callback bindings install");
    expect(static_cast<bool>(scripts.create_instance(1002, "Contract.lua")), "callback fixture loads");
    const ga::FreestoreAttachment attachment{2, 1002};
    expect(static_cast<bool>(ga::attach_freestore(scripts, attachment, true)), "callback fixture attaches");
    auth::ServiceOptions pacing; pacing.host_paced = [](auto) { return true; };
    const eawr::sim::InlineExecutor executor;
    expect(scripts.service(executor, pacing).value().diagnostics.empty(), "definitions/thread creation service succeeds");
    expect(static_cast<bool>(ga::service_freestore(scripts, attachment, *pool, 60, nullptr, true)), "numeric unit equality boundary queues");
    expect(scripts.service(executor, pacing).value().diagnostics.empty(), "equality boundary succeeds");
    const auto trace = [&] { return std::get<std::string>(scripts.read_global(1002, "Trace").value()->data); };
    expect(trace().empty(), "numeric unit equality boundary does not invoke callback");
    expect(static_cast<bool>(ga::service_freestore(scripts, attachment, *pool, 61, nullptr, true)), "numeric unit callback queues after equality");
    expect(scripts.service(executor, pacing).value().diagnostics.empty() && trace() == "unit;", "unit rate is independent of main rate for an unreserved pool member");
    expect(static_cast<bool>(ga::service_freestore(scripts, attachment, *pool, 241, nullptr, true)), "both due callbacks queue");
    expect(scripts.service(executor, pacing).value().diagnostics.empty() && trace() == "unit;main;unit;", "main pump precedes same-service numeric unit callback");
    pool->reservations[7] = 99;
    expect(static_cast<bool>(ga::service_freestore(scripts, attachment, *pool, 302, nullptr, true)), "reserved unit callback period queues");
    expect(scripts.service(executor, pacing).value().diagnostics.empty() && trace() == "unit;main;unit;",
        "periodic unit service skips reserved members while retaining pool membership");
    auth::ScriptEvent read; read.key = {scripts.completed_tick() + 1, auth::first_simulation_producer, 1002, 0};
    read.target = 1002; read.kind = auth::ScriptEvent::Kind::call; read.name = "ReadCounts";
    expect(static_cast<bool>(scripts.submit_event(read)), "count observer queues");
    expect(scripts.service(executor, pacing).value().diagnostics.empty()
        && std::get<Number>(scripts.read_global(1002, "Count").value()->data) == Number(1), "potential reservation remains separate from pool membership/count");
    auto updated = std::make_shared<ga::FreestorePool>(*pool); updated->objects[0].owner = 1; input->pool = updated;
    read.key.tick = scripts.completed_tick() + 1;
    expect(static_cast<bool>(scripts.submit_event(read)), "updated pool count observer queues");
    expect(scripts.service(executor, pacing).value().diagnostics.empty()
        && std::get<Number>(scripts.read_global(1002, "Count").value()->data) == Number(0), "ordered snapshot replacement reaches existing Lua binding without re-registration");
    const auto before = trace();
    expect(static_cast<bool>(ga::attach_freestore(scripts, attachment, false)), "load route reattaches mappings");
    expect(scripts.service(executor, pacing).value().diagnostics.empty() && trace() == before, "load attachment retains restored thread and avoids fresh definitions");
}
std::optional<std::string> game_root() {
    return eawr::testing::game_root();
}
std::string installed_immediate(const cp::CampaignSetupServices& live, const gc::GalacticSetup& setup,
    gc::PlayerId player, gc::PlanetId planet, gc::TypeId type, const eawr::sim::PartitionExecutor& executor) {
    auto world = take(gc::GalacticSession::create(setup));
    auto funding = std::make_shared<ai::GalacticFunding>();
    const auto credits = [&] {
        for (const auto& row : world.snapshot()->player_economy()->players) if (row.player == player) return row.credits;
        throw std::runtime_error("installed immediate account missing");
    };
    ai::EvaluatedFundingTemplate policy; policy.equations = {{1, whole(1)}};
    const auto initial_credits = credits();
    expect(static_cast<bool>(funding->initialize(player, std::span(&policy, 1), initial_credits)), "installed immediate native ledger initializes");
    std::map<gc::PlayerId, Fixed> multipliers;
    for (const auto& row : setup.fiscal->players) multipliers.emplace(row.player, row.positive_credit_multiplier);
    ga::NativeActions actions(world, funding, {}, multipliers, {}, &executor);
    actions.bind_handlers();
    // Retail-qualified Normal assistance is exercised from zero cash; the
    // selected installed account, cap, multiplier and original types are real.
    (void)take(world.add_credits(player, whole(-1000000), whole(1)));
    auth::ModuleManifest manifest;
    expect(static_cast<bool>(manifest.add("Immediate.lua", R"(
Player = SelfPlayer()
Force = SelfForce()
Stage = SelfStage()
function Failed()
    Player.Give_Money(6000)
    Force.Produce_Force(Stage)
    assert(Force.Get_Force_Count() == 1)
    error('discard native cash, placement, taskforce and identities')
end
function Success()
    Before = Player.Get_Credits()
    Player.Give_Money(6000)
    After = Player.Get_Credits()
    Block = Force.Produce_Force(Stage)
    Count = Force.Get_Force_Count()
    Unit = Force.Get_Unit_Table()[1]
    assert(Count == 1 and Force.Is_Valid() and Unit.Is_Valid())
    Type = Unit.Get_Type()
    Owner = Unit.Get_Owner()
    Position = Unit.Get_Position()
    Finished = Block.IsFinished()
    assert(Finished and Block.Result())
    Repeat = Force.Build_All(Stage)
    assert(Repeat.IsFinished() and Repeat.Result() and Force.Get_Force_Count() == 1)
end
function ObserveCompletion()
    Completed = Block.IsFinished()
    Result = Block.Result()
end
)")), "installed immediate Lua stock-amount observer mounts");
    auth::SessionConfig config; config.tick_duration = {1, 30}; config.galactic_clock = true;
    auto scripts = take(auth::ScriptScheduler::create(config, std::move(manifest)));
    auto host = std::make_shared<foc::detail::Host>();
    auto completed_world = std::make_shared<ai::GalacticWorld>(ai::GalacticPerceptionSetup{});
    take(completed_world->bind(world.snapshot(), {}, executor, world.completed_tick(), world.next_entity_id()));
    host->ai_world = std::move(completed_world); // explicit Produce_Force staging reads the actual completed world
    host->view = std::make_shared<foc::detail::WorldView>();
    ai::PlanDef definition; definition.name = "ImmediateMagicFixture"; definition.magic = true;
    ai::Engine engine(host, {}, {definition}); host->engine = &engine;
    const auto instance = ai::first_plan_instance;
    ai::EngineContractAccess::magic_fixture(engine, player, instance, planet, type);
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_globals(scripts, host, errors);
    foc::tactical_ai_detail::register_methods(scripts, host, errors);
    expect(errors.empty(), "installed actual player, taskforce and object methods register");
    const auto bind_handle = [&](std::string name, auth::Handle handle) {
        expect(static_cast<bool>(scripts.register_binding(name, [handle](auth::BindingContext&, const auth::ValueList&) {
            return eawr::core::Result<auth::ValueList>::success({auth::Value{handle}});
        })), "installed fixture identity binding registers");
    };
    bind_handle("SelfPlayer", {foc::handle_player, player});
    bind_handle("SelfForce", {ai::handle_taskforce, 1});
    bind_handle("SelfStage", {ai::handle_ai_target, 1});
    expect(static_cast<bool>(scripts.set_immediate_effect_host(actions.immediate_host(
        [source = live.stock_starting_forces](const auto& request, const auto& view, auto frontier) {
            return cp::stock_native_force_shadow_builder(source, {request.player, request.target, request.type, {}})(view, frontier);
        }, 8), 1)), "installed bounded native shadow provider registers");
    expect(static_cast<bool>(scripts.create_instance(instance, "Immediate.lua")), "installed immediate observer loads");
    const auto deliver = [&](std::string name) {
        auth::ScriptEvent event; event.key = {scripts.completed_tick() + 1, auth::first_simulation_producer, instance, 0};
        event.target = instance; event.kind = auth::ScriptEvent::Kind::call; event.name = std::move(name);
        expect(static_cast<bool>(scripts.submit_event(event)), "installed native observer submits");
        return take(scripts.service(executor));
    };
    const auto original = world.state_sha256(); const auto ledgers = funding->state(); const auto frontier = world.next_entity_id();
    const auto healthy = take(scripts.save(executor));
    auto rejected = deliver("Failed");
    expect(scripts.retired_instances() == std::vector<std::uint64_t>{instance}, "installed failed handler retires its GC identity");
    expect(rejected.diagnostics.size() == 1 && rejected.commands.empty() && world.state_sha256() == original
        && funding->state() == ledgers && world.next_entity_id() == frontier && engine.taskforce(1)->types == std::vector<gc::TypeId>{type},
        "installed failed handler discards real cash, windfall, placement, taskforce bookkeeping and frontier");
    // Success is an independent timeline from the healthy checkpoint; the
    // retired provider above cannot be called again in its failed timeline.
    expect(static_cast<bool>(scripts.load(healthy)), "installed healthy observer checkpoint restores");
    (void)take(scripts.service(executor));
    auto accepted = deliver("Success");
    expect(accepted.diagnostics.empty(), "installed immediate success has no unsupported/missing diagnostics");
    const auto lua = [&](std::string_view name) { return *take(scripts.read_global(instance, name)); };
    const auto actual = credits();
    expect(std::get<Number>(lua("Before").data) == Number(0) && std::get<Number>(lua("After").data) == Number(6000)
        && actual == whole(6000),
        "installed Lua Give_Money returns before the very next Get_Credits observes real stock credits");
    const auto actor = std::get<auth::Handle>(lua("Unit").data).id;
    expect(actor >= frontier && std::get<auth::Handle>(lua("Type").data) == auth::Handle{foc::handle_type, type}
        && std::get<auth::Handle>(lua("Owner").data) == auth::Handle{foc::handle_player, player},
        "installed same-call magic handle resolves real original type and requested owner");
    expect(world.next_entity_id() == frontier + 2 && std::get<bool>(lua("Finished").data),
        "same-call magic production finishes immediately and repeating it does not allocate twice");
    auto reference = take(gc::GalacticSession::create(setup));
    auto reference_funding = std::make_shared<ai::GalacticFunding>();
    expect(static_cast<bool>(reference_funding->initialize(player, std::span(&policy, 1), initial_credits)), "direct native reference ledger initializes");
    ga::NativeActions direct(reference, reference_funding,
        [source = live.stock_starting_forces](const auto& request, const auto& snapshot, auto next) {
            return cp::stock_native_force_builder(source, {request.player, request.target, request.type, {}})(snapshot, next);
        }, multipliers, {}, &executor);
    direct.bind_handlers();
    (void)take(reference.add_credits(player, whole(-1000000), whole(1)));
    ga::ActionRequest request; request.player = player; request.kind = ga::ActionKind::give_money; request.amount = Number(6000);
    expect(take(direct.admit(request)).admitted, "direct reference applies the same stock cash");
    request.kind = ga::ActionKind::magic; request.target = planet; request.type = type;
    expect(take(direct.admit(request)).admitted && reference.state_sha256() == world.state_sha256()
        && reference_funding->state() == funding->state() && take(direct.state_hash()) == take(actions.state_hash()),
        "sparse local placement and grouped native publication equal direct E world/funding semantics");
    expect(static_cast<bool>(engine.after_service(accepted)) && accepted.commands.empty()
        && engine.taskforce(1)->units == std::vector<eawr::sim::EntityId>{actor}, "committed native actors enter the existing task owner without a second spawn");
    ai::EngineContractAccess::complete_native(engine);
    auto completed = deliver("ObserveCompletion");
    expect(completed.diagnostics.empty() && std::get<bool>(lua("Completed").data) && std::get<bool>(lua("Result").data),
        "the immediate production block keeps its result after the engine adopts the actors");
    expect(actions.immediate_work().requests == 2 && actions.immediate_work().copied_scene_objects == 0,
        "installed shadow uses one cash write and one local placement, with no scene clone");
    const auto& work = actions.immediate_work();
    std::ostringstream trace;
    trace << world.state_sha256() << take(actions.state_hash()) << scripts.state_digest()
        << work.requests << ':' << work.copied_accounts << ':' << work.copied_planets << ':'
        << work.copied_orbital_objects << ':' << work.prepared_objects << ':' << work.copied_scene_objects;
    return trace.str();
}

std::string installed_actions(const cp::CampaignSetupPlan& plan, const cp::CampaignSetupServices& live,
    const gc::GalacticSetup& setup, gc::PlayerId player, const eawr::sim::PartitionExecutor& executor) {
    // This is real stock native admission/placement, with a harness-owned C
    // reservation. D's natural activation and immediate Lua routing remain
    // composition seams; the retail-qualified Normal location is not a forced
    // positive equation binding (WGA-142).
    auto world = take(gc::GalacticSession::create(setup));
    auto funding = std::make_shared<ai::GalacticFunding>();
    const auto credits = [&] {
        for (const auto& row : world.snapshot()->player_economy()->players) if (row.player == player) return row.credits;
        throw std::runtime_error("installed action account missing");
    };
    ai::EvaluatedFundingTemplate policy; policy.equations = {{1, whole(1)}};
    expect(static_cast<bool>(funding->initialize(player, std::span(&policy, 1), credits())), "installed paid admission initializes real C ledger from stock account");
    expect(static_cast<bool>(funding->reserve(player, {7, 1, credits(), {}, {}, {}})), "installed harness allocates C reservation, not a tactical wallet");
    std::map<gc::PlayerId, Fixed> multipliers;
    for (const auto& row : setup.fiscal->players) multipliers.emplace(row.player, row.positive_credit_multiplier);
    ga::NativeActions actions(world, funding, [source = live.stock_starting_forces](const auto& request, const auto& snapshot, auto frontier) {
        return cp::stock_native_force_builder(source, {request.player, request.target, request.type, {}})(snapshot, frontier);
    }, multipliers, {}, &executor, [source = live.stock_starting_forces](auto id) {
        for (const auto& binding : source->bindings) if (binding.id == id) {
            const auto* type = source->types.find(binding.original_type);
            if (type && type->build_cost_credits) return eawr::core::Result<Fixed>::success(whole(type->build_cost_credits->trunc_to_integer()));
        }
        eawr::core::Diagnostic error; error.code = "test.original-cost"; return eawr::core::Result<Fixed>::failure(error);
    });
    actions.bind_handlers();
    ga::ActionReceipt accepted; ga::ActionRequest request;
    request.kind = ga::ActionKind::produce; request.player = player; request.plan = 42;
    const auto initial_credits = credits();
    for (const auto& producer : setup.production->planets) {
        if (producer.target_owner != player) continue;
        for (const auto& offer : producer.offers) {
            if (offer.kind != gc::ProductionKind::unit || !offer.direct_build_allowed) continue;
            auto adjusted = gc::prepared_production_offer(offer, world.snapshot()->income() ? &world.snapshot()->income()->inputs : nullptr,
                world.snapshot()->planets(), producer.planet, player);
            if (!adjusted || adjusted.value().price > initial_credits || adjusted.value().seconds > whole(120)) continue;
            request.target = producer.planet; request.type = offer.type;
            auto receipt = actions.admit_paid(request, 7);
            if (receipt && receipt.value().admitted) { accepted = receipt.value(); break; }
        }
        if (accepted.admitted) break;
    }
    expect(accepted.admitted, "installed actual AI paid producer admits a stock unit");
    if (!accepted.admitted) throw std::runtime_error("no stock native paid candidate");
    const auto price = actions.purchases().at(accepted.request).price;
    const auto paid_type = request.type;
    expect(credits() == initial_credits && funding->ledger(player)->goals.at(7).marked == actions.purchases().at(accepted.request).marked,
        "installed producer marks once and preserves balance at admission");
    auto same_type_magic = request; same_type_magic.kind = ga::ActionKind::magic;
    const auto mark_before_magic = funding->ledger(player)->goals.at(7).marked;
    expect(take(actions.admit(same_type_magic)).admitted, "direct stock magic placement accepts a type also being paid-produced");
    bool queued{};
    for (const auto& producer : world.snapshot()->production()->planets) for (const auto& queue : producer.queues)
        for (const auto& entry : queue) queued |= entry.build_id == accepted.request;
    expect(queued && credits() == initial_credits && funding->ledger(player)->goals.at(7).marked == mark_before_magic,
        "magic scheduled removal does not cancel paid entries, refund cash or change marks");
    std::uint64_t frames{};
    bool complete{};
    while (!complete && frames < 4000) {
        auto tick = take(world.step(executor)); ++frames;
        for (const auto& event : tick.snapshot->events()) if (event.kind == gc::GalacticEventKind::production_completed && event.sequence == accepted.request) complete = true;
        if (frames == 2) {
            const auto saved = take(actions.capture());
            expect(static_cast<bool>(actions.restore(saved)), "installed paid mapping restores against current real queue/ledger");
            actions.bind_handlers();
        }
    }
    const auto billed = actions.purchases().at(accepted.request).billed;
    expect(complete && billed < price, "installed real paid production completes without a final catch-up bill");
    expect(funding->ledger(player)->goals.at(7).marked == std::max(Fixed{}, take(eawr::sim::math::subtract(actions.purchases().at(accepted.request).marked, billed))), "installed paid completion retains residual C mark");
    request.kind = ga::ActionKind::give_money; request.amount = Number(-1000000);
    expect(take(actions.admit(request)).admitted && credits() == Fixed{}, "native negative Give_Money accepts and clamps to zero");
    const auto before_magic = world.next_entity_id();
    request.kind = ga::ActionKind::magic;
    request.target = 0; request.type = 0;
    for (const auto& location : plan.locations()) if (location.original_type == "Kamino" && location.planet) request.target = location.planet->id;
    for (const auto& binding : plan.type_bindings()) if (const auto* type = plan.original_type(binding.id); type && type->name == "Victory_Destroyer") request.type = binding.id;
    if (!request.target || !request.type) throw std::runtime_error("retail-qualified Normal native magic bindings absent");
    auto magic = take(actions.admit(request));
    expect(magic.admitted && actions.created(player).size() == 1 && magic.request >= before_magic && credits() == Fixed{},
        "retail-qualified Normal location directly creates one real stock ship at zero cash without paid queues");
    bool owner{};
    for (const auto& fleet : world.snapshot()->fleets()) for (const auto& member : fleet.members) if (member.id == magic.request)
        owner = fleet.owner == player && fleet.orbit == request.target && member.type == request.type;
    expect(owner, "magic placement retains requesting plan player and actual staging planet");
    const auto immediate = installed_immediate(live, setup, player, request.target, request.type, executor);
    const auto no_mutation = world.state_sha256();
    request.type = std::numeric_limits<gc::TypeId>::max();
    expect(!actions.admit(request) && world.state_sha256() == no_mutation, "invalid native original type creates no partial placement");
    request.kind = ga::ActionKind::give_money; request.amount = Number(6000);
    expect(take(actions.admit(request)).admitted && credits() == whole(6000), "stock Normal native cash assistance applies selected multiplier");
    request.amount = Number(-100);
    expect(take(actions.admit(request)).admitted && credits() == whole(5900), "negative native cash bypasses positive multiplier");
    request.amount = Number(1000000000);
    // WGEP-17: max(1, owned planets) * authored Credit_Cap_Per_Planet.
    // WGA-144's 80000 is its two-planet retail fixture, not this full stock campaign.
    const auto owned = std::count_if(world.snapshot()->planets().begin(), world.snapshot()->planets().end(),
        [player](const auto& planet) { return planet.owner == player; });
    const auto cap = take(eawr::sim::math::multiply(whole(std::max<std::int64_t>(1, owned)), setup.fiscal->credit_cap_per_planet));
    expect(take(actions.admit(request)).admitted && credits() == cap, "stock Empire native cash clamps at ownership-derived galactic cap");
    const gc::GalacticReplay replay{world.setup(), world.snapshot()->completed_tick(), {},
        std::vector<gc::NativeEffect>(world.native_effects().begin(), world.native_effects().end())};
    const auto encoded = take(gc::write_replay(replay));
    auto reconstructed = take(gc::GalacticSession::from_replay(take(gc::parse_replay(encoded))));
    ga::NativeActions::bind_economic_replay_owners(reconstructed,
        [source = live.stock_starting_forces](const auto& effect, const auto& snapshot, auto frontier) {
            return cp::stock_native_force_builder(source, {effect.player, effect.target, effect.type, {}})(snapshot, frontier);
        });
    for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) (void)take(reconstructed.step(executor));
    take(reconstructed.replay_native_barrier(executor)); take(reconstructed.finish_native_replay());
    expect(reconstructed.state_sha256() == world.state_sha256(),
        "installed paid, authored magic and cash journal rebuilds exact parent without native AI initialization");
    std::cout << "stock native actions frames=" << frames << " paid_type=" << paid_type << " price=" << price.trunc_to_integer() << " magic_actor=" << magic.request << " owned_planets=" << owned << " cash_cap=" << cap.trunc_to_integer() << '\n';
    return world.state_sha256() + take(actions.state_hash()) + immediate;
}
void installed() {
    const auto root = game_root(); if (!root) throw std::runtime_error("installed freestore requires EAWR_EAW_GAME_ROOT");
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data").value().mount);
    const auto filesystem = eawr::vfs::Vfs::mount(mounts).value();
    const auto catalog = eawr::data::load_catalog(filesystem, eawr::data::Profile::foc).value();
    const auto data = eawr::data::galactic::load_galactic_data(filesystem, catalog.catalog).value();
    const auto types = eawr::units::galactic_type_table(catalog.catalog);
    constexpr std::string_view campaign_name = "Sandbox_Equal_Footing_Rebel";
    const auto* source = data.campaign(campaign_name); if (!source) throw std::runtime_error("stock campaign absent");
    cp::CampaignSetupOptions options; options.seed = 42;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        options.players.push_back({{id, id, 0}, faction.name, true});
        const bool human = faction.name == source->starting_active_player;
        if (human) options.solo_reference_human = id;
        if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id,
            human ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, human ? id : 0});
    }
    std::vector<std::string> names; for (const auto& type : types.types) names.push_back(type.name);
    std::sort(names.begin(), names.end()); for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
    const auto plan = cp::plan_live_campaign_setup(filesystem, data, types, campaign_name, options, "Normal_Default").value();
    const auto live = cp::prepare_live_campaign_services(filesystem, catalog.catalog, data, types, plan, "Normal_Default").value();
    auto campaign = cp::CampaignRoot::create(plan, live).value();
    auto host = std::make_shared<foc::detail::Host>();
    std::vector<ga::FreestoreType> traits;
    gc::TypeId orbital_type{};
    auto input = std::make_shared<ga::FreestoreInput>();
    for (const auto& binding : plan.type_bindings()) {
        const auto* type = plan.original_type(binding.id); if (!type) continue;
        const auto behaves = [&](std::string_view behavior) { return std::find(type->behavior.begin(), type->behavior.end(), behavior) != type->behavior.end(); };
        ga::FreestoreType row; row.type = binding.id; row.transport = behaves("TRANSPORT");
        if (behaves("FLEET")) row.kind = ga::FreestoreKind::fleet;
        else if (behaves("DUMMY_GROUND_STRUCTURE") || behaves("DUMMY_GROUND_BASE")) row.kind = ga::FreestoreKind::ground_structure;
        else if (behaves("DUMMY_ORBITAL_STRUCTURE") || behaves("DUMMY_STAR_BASE")) row.kind = ga::FreestoreKind::space_structure;
        if (behaves("DUMMY_ORBITAL_STRUCTURE")) orbital_type = binding.id;
        traits.push_back(row); input->types_by_name.emplace(foc::detail::upper(type->name), binding.id);
    }
    gc::PlayerId player{};
    for (const auto& binding : plan.player_bindings()) {
        host->setup.players.push_back({binding.player.player_id, foc::detail::upper(binding.faction), false, true, {}, false});
        if (binding.faction == "Empire") player = binding.player.player_id;
    }
    if (!player || options.solo_reference_human == player) throw std::runtime_error("stock Empire AI player missing");
    for (const auto& row : host->setup.players) host->players.emplace(row.player, &row);
    std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        // RGC-04: exercise a real stock orbital trait in a nonempty copied pool.
        expect(orbital_type != 0, "installed freestore regression has an authored orbital type");
        auto orbital_setup = gc::synthetic_galaxy({42, 2, 2, 1, 1, true, false});
        auto& orbital_member = orbital_setup.fleets.front().members.front();
        orbital_member.type = orbital_type;
        const auto orbital_actor = orbital_member.id;
        auto orbital_world = take(gc::GalacticSession::create(orbital_setup));
        const auto orbital_pool = take(ga::copy_freestore(*orbital_world.snapshot(), traits, executor));
        const auto orbital = std::find_if(orbital_pool.objects.begin(), orbital_pool.objects.end(),
            [&](const auto& row) { return row.id == orbital_actor; });
        expect(orbital != orbital_pool.objects.end() && orbital->kind == ga::FreestoreKind::space_structure
            && !ga::freestore_eligible(*orbital, orbital->owner),
            "copied stock orbital structures cannot be counted as mobile freestore units");
        input->pool = std::make_shared<ga::FreestorePool>(ga::copy_freestore(*campaign.game()->galaxy().snapshot(), traits, executor).value());
        std::int64_t ships = 0, ground = 0;
        for (const auto& row : input->pool->objects) if (ga::freestore_eligible(row, player)) { if (row.transport) ++ground; else ++ships; }
        expect(ships > 0 && ground > 0, "installed campaign provides real whole space and ground freestore units");
        auth::ModuleManifest manifest;
        for (const auto path : {"data/scripts/freestore/galacticfreestore.lua", "data/scripts/freestore/galacticherofreestore.lua",
            "data/scripts/library/pgcommands.lua", "data/scripts/library/pgbasedefinitions.lua", "data/scripts/library/pgbase.lua",
            "data/scripts/library/pgdebug.lua", "data/scripts/library/pgaicommands.lua"})
            expect(static_cast<bool>(manifest.add(path, eawr::script::read_script(filesystem, path).value())), "unmodified installed stock freestore closure mounts");
        auth::SessionConfig config; config.seed = 42; config.galactic_clock = true;
        config.script_directories = {"data/scripts/library/", "data/scripts/freestore/"};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest)).value();
        std::vector<eawr::core::Diagnostic> errors;
        // The galactic freestore registers its own Find_First_Object: the tactical one is left out, as the galactic runtime does.
        foc::tactical_ai_detail::register_globals(scripts, host, errors, true, false);
        foc::tactical_ai_detail::register_methods(scripts, host, errors);
        expect(errors.empty(), "production FoC library bindings install");
        expect(static_cast<bool>(ga::register_freestore_bindings(scripts, input, true)), "real freestore pool bindings install");
        expect(static_cast<bool>(scripts.create_instance(1002, "data/scripts/freestore/galacticfreestore.lua")), "actual stock freestore instance loads");
        const ga::FreestoreAttachment attachment{player, 1002};
        expect(static_cast<bool>(ga::attach_freestore(scripts, attachment, true)), "production fresh freestore attachment");
        auth::ServiceOptions pacing; pacing.host_paced = [](auto) { return true; };
        const auto run = [&] {
            const auto result = scripts.service(executor, pacing).value();
            for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.message << '\n';
            expect(result.diagnostics.empty() && result.commands.empty(), "stock freestore service has no missing APIs/stand-ins/queued actions");
        };
        run();
        const auto number = [&](std::string_view name) -> std::optional<Number> {
            const auto value = scripts.read_global(1002, name).value();
            if (value) if (const auto* n = std::get_if<Number>(&value->data)) return *n;
            return {};
        };
        expect(number("ServiceRate") == Number(8) && !number("UnitServiceRate"), "stock authored rate typo remains a nonnumeric Lua callback skip");
        expect(static_cast<bool>(ga::service_freestore(scripts, attachment, *input->pool, 240, nullptr, true)), "freestore equality boundary queues"); run();
        expect(!number("object_count"), "strict elapsed equality does not pump stock main");
        expect(static_cast<bool>(ga::service_freestore(scripts, attachment, *input->pool, 241, nullptr, true)), "first stock main deadline queues"); run();
        expect(number("object_count") == Number(ships + ground) && number("scnt") == Number(ships) && number("gcnt") == Number(ground),
            "actual stock FreeStoreService consumes production whole-unit domain counts");
        expect(number("LastUnitService") == Number(0), "misspelled authored unit rate leaves independent unit stamp unchanged");
        std::ostringstream trace; trace << ships << ':' << ground << ':' << scripts.state_digest()
            << installed_actions(plan, live, campaign.game()->galaxy().setup(), player, executor);
        if (baseline.empty()) baseline = trace.str(); else expect(trace.str() == baseline, "installed stock Lua/pool equality on one/two/four/eight workers");
        std::cout << "stock freestore workers=" << workers << " space=" << ships << " ground=" << ground << '\n';
    }
}
}
int case_galactic_ai_execution_tests(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--installed") installed();
        else { unnamed_ground_activation(); execution_work_contracts(); build_queue_contracts(); lost_before_joining_contracts(); evaluator_global_contracts(); goal_cull_contracts(); goal_dump_has_no_wall_clock(); planet_filter_contracts(); campaign_cash_drop_contracts(); immediate_cash_contracts(); native_execution_state(); live_execution_restore(); paid_contracts(); routes(); packed_routes(); admission(); safety(); lua_callbacks(); }
    } catch (const std::exception& exception) { std::cerr << exception.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
