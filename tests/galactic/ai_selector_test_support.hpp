#pragma once

// Qualified synthetic provider proof. Installed content/stock Lua integration
// remains a separate acceptance test; these facts do not stand in for retail.

#include "../support/result.hpp"
#include "../support/check.hpp"
#include "galactic_support.hpp"
#include "galactic_ai_world.hpp"
#include "galactic_ai_actions.hpp"
#include "galactic_ai_execution.hpp"
#include "galactic_ai_goal_state.hpp"
#include "galactic_ai_movement_runtime.hpp"
#include "galactic_ai_selection_content.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/platform/sim_workers.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ai = eawr::script::foc::ai;
namespace foc = eawr::script::foc;
namespace ga = foc::galactic_ai;
namespace gc = eawr::sim::galactic;
namespace auth = eawr::script::authoritative;
using eawr::sim::math::Fixed;
namespace selector_test {
inline void expect(bool value, std::string_view message) {
    if (!value) eawr::testing::require(value, message);
}
using eawr::testing::must;

inline Fixed f(std::int64_t n) { return must(Fixed::from_integer(n)); }
inline void record_digest_contract(const ga::StateContributor& owner, std::string_view message) {
    const auto warm = must(owner.record_sync_hash());
    expect(!warm.empty() && warm == must(owner.record_sync_hash(true)), message);
}
inline gc::GalacticSetup setup() {
    gc::GalacticSetup out;
    out.players = {{1, 1, 0}}; out.planets = {{10, {}, 1}};
    out.player_economy = gc::PlayerEconomySetup{{{1, f(200), f(1000), 2, 5}}};
    out.fiscal = gc::FiscalSetup{f(2500), {{1, true, f(1)}}, {{10, {}}}};
    out.rules.fiscal_cycle_frames = 10000;
    out.rules.maximum_fleet_movement_distance = Fixed{};
    out.fleet_control = gc::FleetControlSetup{{}, {{100, false, true, false}}, {}};
    out.production = gc::ProductionSetup{5, {{1, false, true, true, f(50), {}, {}, {}, {}, {}}}, {}};
    gc::PlanetProduction p; p.planet = 10; p.target_owner = p.starbase_owner = p.ground_occupier = 1;
    p.ground_slots = p.space_slots = 3; p.maximum_ground_forces = 10;
    p.enabled = p.surface_accessible = true;
    gc::ProductionOffer offer; offer.type = 100; offer.price = f(100); offer.seconds = f(1);
    offer.tech = 2; offer.affiliated = offer.direct_build_allowed = true;
    p.offers = {offer}; out.production->planets = {p};
    return out;
}
inline ai::AiData data() {
    ai::AiData out;
    out.equations = must(ai::EquationSet::parse({{"fixture.xml", "<Equations><Positive>1</Positive></Equations>"}}, {}));
    ai::GoalType goal; goal.name = "GOAL"; goal.mode = "GALACTIC"; goal.category = "OFFENSIVE";
    goal.reachability = "ANY";
    goal.application = {"FRIENDLY"}; goal.global_exclusions = {"EXCLUDED"};
    out.goals["GOAL"] = goal; out.goal_categories["OFFENSIVE"] = 1;
    out.function_sets["FUNCTIONS"] = {{"GOAL", "Positive"}};
    ai::PlayerType player; player.name = "FIXTURE"; player.function_sets = {"FUNCTIONS"}; player.difficulty["NORMAL"] = "NORMAL";
    out.players["FIXTURE"] = player; out.difficulties["NORMAL"] = {};
    return out;
}
inline ai::PlanDef definition() {
    ai::PlanDef plan; plan.name = "FIXTURE"; plan.module = "fixture.lua"; plan.goals = {"GOAL"};
    plan.ignore_target = true; plan.allow_free_store = false;
    plan.taskforces = {{"Main", {{1, 1, 0, false, {100}}}, false, true, {}, 1}};
    return plan;
}
struct Owner {
    std::shared_ptr<foc::detail::Host> host = std::make_shared<foc::detail::Host>();
    std::shared_ptr<ai::GalacticWorld> world;
    std::shared_ptr<ai::Engine> engine;
    std::shared_ptr<ai::GalacticFunding> funding = std::make_shared<ai::GalacticFunding>();
    std::shared_ptr<ai::GalacticSelectionInput> facts = std::make_shared<ai::GalacticSelectionInput>();
    auth::ScriptScheduler scripts;
    std::unique_ptr<ga::NativeActions> actions;
    std::uint64_t sequence{};
    Owner(gc::GalacticSession& session, const eawr::sim::PartitionExecutor& executor, bool ordinary_enemy = false,
        ai::AiData ai_data = data()) : scripts(must(auth::ScriptScheduler::create({}, {}))) {
        ai::GalacticPerceptionSetup perception; perception.seed = 42;
        perception.players = {{1, 1, "Empire", "Normal", false, true, false, 10}};
        perception.planets = {{10, "ALPHA", 1000, {}, {}, {}, {}, {}}};
        for (const auto& planet : session.setup().planets) if (planet.id != 10)
            perception.planets.push_back({planet.id, "PLANET" + std::to_string(planet.id), 1000, {}, {}, {}, {}, {}});
        foc::AiType type; type.type_id = 100; type.name = "UNIT"; type.tech_level = 2;
        perception.types = {type};
        if (ordinary_enemy) {
            auto enemy = type; enemy.type_id = 101; enemy.name = "ENEMY_SHIP"; enemy.combat_power = ai::real(10);
            perception.types.push_back(enemy);
        }
        host->setup.content.types = perception.types; host->setup.seed = 42;
        host->setup.players = {{1, "Empire", false, true, "FIXTURE", false}};
        host->players.emplace(1, &host->setup.players.front());
        for (const auto& row : host->setup.content.types) host->types.emplace(row.type_id, &row);
        world = std::make_shared<ai::GalacticWorld>(perception); host->ai_world = world;
        engine = std::make_shared<ai::Engine>(host, std::move(ai_data), std::vector{definition()}); host->engine = engine.get();
        auth::ModuleManifest modules;
        must(modules.add("fixture.lua", "function Base_Definitions() end\nfunction Main_Thread() end\n"));
        scripts = must(auth::ScriptScheduler::create({}, std::move(modules)));
        must(world->bind(session.snapshot(), {}, executor, 0, session.next_entity_id()));
        const std::array selected{ga::PlayerSelection{1, "FIXTURE", "NORMAL", {}, {}}};
        must(engine->begin_galactic_barrier(*world, {}, scripts, sequence, selected, &executor));
        must(funding->initialize(1, std::array{ai::EvaluatedFundingTemplate{1, {{1, f(1)}}, {}}}, f(200)));
        engine->set_galactic_funding(funding);
        ga::TemplatePolicy policy; policy.goal_types["GOAL"] = {true, 1}; policy.plan_names["FIXTURE"] = {true, 1};
        policy.equations["OFFENSIVE"] = {"Positive", 1}; must(engine->apply_galactic_policy(1, policy));
        facts->complete = facts->reachable = true; facts->player_tech = 2;
        ai::GalacticSelectionType info; info.cost = ai::real(100); info.build_seconds = ai::real(1); info.tech = 2;
        info.terrain_allowed = true; info.instance_allowed = true; facts->types.emplace(100, info);
        ga::ProducerInput producer; producer.producer = producer.planet = 10; producer.player = 1; producer.type = 100;
        producer.admission = gc::ProductionAdmission::allowed; producer.reachable = true;
        producer.cost = f(100); producer.build_seconds = f(1); facts->producers = {producer};
        engine->set_galactic_selection([source = facts](auto, auto, const auto&, const auto&) {
            return eawr::core::Result<std::shared_ptr<const ai::GalacticSelectionInput>>::success(source);
        });
        actions = std::make_unique<ga::NativeActions>(session, funding, ga::NativeActions::Placement{}, std::map<gc::PlayerId, Fixed>{{1, f(1)}},
            [manager = engine](auto player, auto plan) { return manager->galactic_goal_for_plan(player, plan); }, &executor,
            [](auto) { return eawr::core::Result<Fixed>::success(f(100)); });
        actions->bind_handlers(); host->galactic_execution = std::shared_ptr<ga::Actions>(actions.get(), [](auto*) {});
        engine->set_galactic_build_observer([this](auto player, auto build) { return actions->build_status(player, build); });
    }
    // The plan's script hears of failed productions and lost units. Before any plan starts.
    void listen() {
        auth::ModuleManifest modules;
        must(modules.add("fixture.lua", "function Base_Definitions() end\nfunction Main_Thread() end\nfunction Main_Production_Failed(tf, type) end\n"
            "function Main_Unit_Destroyed(tf) end\nfunction Main_No_Units_Remaining(tf) end\nfunction Main_Fleet_Destroyed(tf) end\n"));
        scripts = must(auth::ScriptScheduler::create({}, std::move(modules)));
    }
};
} // namespace selector_test
using namespace selector_test;
namespace eawr::script::foc::ai {
struct EngineContractAccess {
    static bool service_owners_match(const Engine& e, const auth::ScriptScheduler* scripts,
        const eawr::sim::PartitionExecutor* executor) {
        return e.scripts_ == scripts && e.perception_executor_ == executor;
    }
    static const void* build_cache(const Engine& e) { return e.galactic_build_cache_.get(); }
    static PlayerAi& player(Engine& e) { return e.players_.front(); }
    static const std::vector<auth::ScriptEvent>& events(const Engine& e) { return e.events_; }
    static gc::funding::GoalRequest funding_request(Engine& e, bool running = false) {
        auto& p = player(e);
        return e.galactic_funding_request(p, running ? p.active.front() : p.proposed.front());
    }
    static bool selected_reservation(Engine& e) {
        auto& p = player(e); auto& g = p.proposed.front();
        if (!e.select_units(p, g, *g.potential) || !e.production_time_allowed(p, g) || !e.galactic_fundable(p, g, false)) return false;
        e.reserve(p, g); return true;
    }
    static PotentialPlan indexed_selection(Engine& e, bool initial = false) {
        auto& p = player(e); auto& g = p.proposed.front();
        auto& definition = e.plans_.front(); definition.allow_free_store = true;
        definition.taskforces.front().teams.front().min_count = 4;
        definition.taskforces.front().teams.front().max_count = 4;
        definition.taskforces.front().minimum_size = 4;
        p.reserved[23] = 999; p.assigned[24] = 999;
        if (!e.select_units(p, g, *g.potential, initial)) throw std::runtime_error("typed pool selection failed");
        return *g.potential;
    }
    // One team that takes either of two types; 999 is another goal that holds unit 23.
    static PotentialPlan held_type_choice(Engine& e) {
        auto& p = player(e); auto& g = p.proposed.front();
        auto& definition = e.plans_.front(); definition.allow_free_store = true;
        definition.taskforces.front().teams.front().types = {100, 101};
        p.reserved[23] = 999;
        if (!e.select_units(p, g, *g.potential, true)) throw std::runtime_error("held type selection failed");
        return *g.potential;
    }
    static void add_tasks(Engine& e) {
        const auto write = e.native_record_scope();
        auto& p = player(e); const auto& plan = player(e).running.at(p.active.front().plan);
        const auto tf = plan.taskforces.front(); const auto block = block_id(plan.instance, 17);
        e.native_records_changed(p.player, {4}); e.native_record_changed(p.player, 23, block);
        e.mark_native_state_changed();
        Block b; b.id = block; b.instance = plan.instance; b.taskforce = tf; b.kind = Block::Kind::produce; player(e).blocks[block] = b;
        BuildTask task; task.taskforce = tf; task.block = block; task.type = 100; task.source = 2; task.producer = 10;
        task.allocated = true; // WGA-345: the reservation gave out the price of the plan's own purchase, as Produce_Force records it
        p.tasks = {task};
        e.rebuild_runtime_index();
    }
    // WGA-527: two units of one goal.
    static void two_unit_roster(Engine& e) {
        auto& force = e.plans_.front().taskforces.front();
        force.teams.front().min_count = force.teams.front().max_count = 2; force.minimum_size = 2;
    }
    static void add_production_tasks(Engine& e, std::size_t count) {
        add_tasks(e);
        auto& p = player(e); const auto task = p.tasks.front();
        p.tasks.assign(count, task);
        e.rebuild_runtime_index();
    }
    // 0 removable, 1 removable, 2 protected, 3 removable with a tolerance far above any wait, 4 exited; proposed 1000 s ago.
    static std::vector<Goal> production_time_maintenance(Engine& e, unsigned scenario) {
        const auto write = e.native_record_scope();
        auto& p = player(e);
        e.native_records_changed(p.player, {2, 3, 22}); e.mark_native_state_changed();
        auto& running = p.running.at(p.active.front().plan);
        running.removable = scenario != 2 && scenario != 4;
        running.exited = scenario == 4;
        e.frame_ = std::max<std::int64_t>(e.frame_, 30 * 1000);
        p.active.front().proposal_frame = static_cast<std::uint64_t>(e.frame_ - 30 * 1000);
        if (scenario == 3) e.data_.goals.at("GOAL").build_time_delay_tolerance = real(10000);
        p.proposed.clear();
        e.begin_galactic_maintenance(p);
        std::vector<Goal> kept; e.maintain_category(p, "OFFENSIVE", kept);
        p.active = kept;
        return kept;
    }
    static Real goal_production_seconds(Engine& e) { auto& p = player(e); return e.goal_production_seconds(p, p.active.front()); }
    static void release_twice(Engine& e) { auto& p = player(e); e.release(p, p.active.front()); e.release(p, p.active.front()); }
    static void structure_fixture(Engine& e) { e.plans_.front().taskforces.front().teams.front().max_count = 2; }
    static void base_fixture(Engine& e, bool two_teams) {
        auto& force = e.plans_.front().taskforces.front();
        if (two_teams) { auto team = force.teams.front(); team.types = {101}; force.teams.push_back(team); }
        auto type = e.host_->setup.content.types.front(); type.type_id = 200; type.name = "RESOLVED_BASE"; type.star_base = true;
        e.host_->setup.content.types.push_back(type);
        e.host_->types.clear();
        for (const auto& row : e.host_->setup.content.types) e.host_->types.emplace(row.type_id, &row);
    }
    static void weigh_target(Engine& e, bool free_store) { e.plans_.front().ignore_target = false; e.plans_.front().allow_free_store = free_store; }
    // #13232: the selection the player remembers as stopped, if any.
    static std::shared_ptr<const GalacticStoppedSelection> stopped_selection(Engine& e) {
        const auto& rows = player(e).stopped_selections;
        return rows.empty() ? nullptr : rows.front().second;
    }
    static void two_equal_teams(Engine& e) { auto& teams = e.plans_.front().taskforces.front().teams; teams.push_back(TeamDef(teams.front())); }
    // Copies of the plan under other indices: each is a plan of its own for the memory of stopped selections.
    static void plan_copies(Engine& e, std::size_t count) { e.plans_.assign(count, PlanDef(e.plans_.front())); }
    // One selection of the proposed goal with the plan of this index, from a given place in the player's random stream.
    static PotentialPlan selection_of(Engine& e, std::size_t plan, std::uint32_t seed) {
        player(e).sync.set_seed(seed); player(e).proposed.front().potential->plan = plan;
        return selection(e);
    }
    static void carrier_fixture(Engine& e) { add_type(e, 102, "CARRIER"); }
    static void add_type(Engine& e, gc::TypeId id, std::string name) {
        auto type = e.host_->setup.content.types.front(); type.type_id = id; type.name = std::move(name);
        e.host_->setup.content.types.push_back(type);
        e.host_->types.clear();
        for (const auto& row : e.host_->setup.content.types) e.host_->types.emplace(row.type_id, &row);
    }
    // A second team that names another type with the same carrier; `minimum` is the number of units it insists on.
    static void second_carried_team(Engine& e, std::int32_t minimum) {
        auto& force = e.plans_.front().taskforces.front();
        auto team = force.teams.front(); team.types = {101}; team.min_count = minimum; force.teams.push_back(team);
    }
    // WGA-443: a fleet plan. Two to four of type 100 (category 2, required) and at most one capital ship, type 102 (category 1).
    static void fleet_fixture(Engine& e, std::int32_t minimum_size) {
        carrier_fixture(e);
        auto& plan = e.plans_.front(); auto& force = plan.taskforces.front();
        force.teams.front().min_count = 2; force.teams.front().max_count = 4; force.minimum_size = minimum_size;
        auto capital = force.teams.front(); capital.types = {102}; capital.min_count = 0; capital.max_count = 1;
        force.teams.push_back(capital);
        plan.required_categories = {2};
        for (auto& row : e.host_->setup.content.types) row.category_bits = row.type_id == 102 ? 1 : 2;
    }
    // WGA-60: up to four of type 100, up to four of 102 or 103, and one of 104.
    static void team_order_fixture(Engine& e) {
        carrier_fixture(e); add_type(e, 103, "SECOND_CARRIER"); add_type(e, 104, "SCOUT");
        auto& teams = e.plans_.front().taskforces.front().teams;
        teams = {{0, 4, 0, false, {100}}, {0, 4, 0, false, {102, 103}}, {0, 1, 0, false, {104}}};
    }
    // Half the money for type 100. The minimum size is out of reach, so the plan always wants another unit.
    static void percentage_fixture(Engine& e) {
        carrier_fixture(e);
        auto& force = e.plans_.front().taskforces.front();
        force.teams = {{0, 0, 50, true, {100}}}; force.minimum_size = 100;
    }
    static PlanDef& plan(Engine& e) { return e.plans_.front(); }
    // A plan that weighs its units against the target's strength: every type has power 10 and counts fully against category 1.
    static void strength_fixture(Engine& e) {
        auto& definition = e.plans_.front(); definition.ignore_target = false;
        definition.max_contrast = definition.min_contrast = real(1);
        for (auto& row : e.host_->setup.content.types) {
            row.combat_power = real(10);
            e.host_->contrast[1].push_back({0, row.type_id, real(1)});
        }
    }
    // One team of up to two units of type 100 in the main TaskForce, and one in an escort TaskForce.
    static void escort_fixture(Engine& e, std::int32_t main_minimum, std::int32_t escort_minimum) {
        strength_fixture(e);
        auto& forces = e.plans_.front().taskforces;
        forces.front().teams = {{main_minimum, 2, 0, false, {100}}}; forces.front().minimum_size = 0;
        auto escort = forces.front(); escort.name = "Escort"; escort.escort = true; escort.required = false;
        escort.teams.front().min_count = escort_minimum; forces.push_back(escort);
    }
    // Selects the proposed goal and attaches its plan: the recorded TaskForce of each unit, then each made TaskForce with its types.
    struct Attached {
        PotentialPlan selected;
        std::vector<std::pair<std::string, std::vector<gc::TypeId>>> forces;
        std::vector<std::size_t> stored; // taskforce_of_unit after the attachment
    };
    static Attached attached_selection(Engine& e, auth::ScriptScheduler& scripts, std::uint64_t& sequence) {
        const auto write = e.native_record_scope();
        auto& p = player(e);
        Attached out;
        out.selected = selection(e);
        e.native_records_changed(p.player, {2, 3}); e.mark_native_state_changed();
        p.active.push_back(std::move(p.proposed.front())); p.proposed.clear();
        auto& goal = p.active.back();
        goal.active = goal.potential->reserved = goal.potential->funded = true;
        must(e.attach_plan(p, goal, scripts, sequence));
        for (const auto id : p.running.at(goal.plan).taskforces) out.forces.emplace_back(p.taskforces.at(id).name, p.taskforces.at(id).types);
        out.stored = goal.potential->taskforce_of_unit;
        return out;
    }
    // Selects, reserves and pays for the proposed goal as maintenance does, and attaches its plan. Answers the plan.
    static const Plan* reserve_and_attach(Engine& e, auth::ScriptScheduler& scripts, std::uint64_t& sequence) {
        if (!selected_reservation(e)) return nullptr;
        const auto write = e.native_record_scope();
        auto& p = player(e);
        e.native_records_changed(p.player, {2, 3}); e.mark_native_state_changed();
        p.active.push_back(std::move(p.proposed.front())); p.proposed.clear();
        p.active.back().active = true;
        must(e.attach_plan(p, p.active.back(), scripts, sequence));
        return &p.running.at(p.active.back().plan);
    }
    // Attaches the plan of the goal that maintenance took up last.
    static const Plan* attach_newest(Engine& e, auth::ScriptScheduler& scripts, std::uint64_t& sequence) {
        const auto write = e.native_record_scope();
        auto& p = player(e);
        e.native_records_changed(p.player, {2, 3}); e.mark_native_state_changed();
        must(e.attach_plan(p, p.active.back(), scripts, sequence));
        const auto found = p.running.find(p.active.back().plan);
        return found == p.running.end() ? nullptr : &found->second;
    }
    static void hang_guard_limit(Engine& e, std::size_t picks) { e.endless_selections_.limit = picks; }
    // One selection of the proposed goal, whether or not its plan stands. Each call draws the team starts again.
    static PotentialPlan selection(Engine& e) {
        auto& p = player(e); auto& g = p.proposed.front();
        static_cast<void>(e.select_units(p, g, *g.potential));
        return *g.potential;
    }
    // Where the player's random stream stands: equal after equal draws.
    static std::uint32_t stream_state(Engine& e) { return player(e).sync.seed(); }
    static void base_preference_fixture(Engine& e) {
        base_fixture(e, false);
        e.plans_.front().taskforces.front().teams.front().types = {200, 100};
    }
    static void staging_fixture(Engine& e) { e.plans_.front().allow_free_store = true; }
    // What the TaskForces heard and the script did not take yet, in order. A type stands behind its notice.
    static std::string heard(const Engine& e) {
        std::string out;
        for (const auto& row : e.events_) if (!row.arguments.empty()) { // the start of a plan passes none
            out += row.name;
            if (row.arguments.size() > 1) out += "=" + std::to_string(std::get<auth::Handle>(row.arguments[1].data).id);
            out += ";";
        }
        return out;
    }
    static void assembly_fixture(Engine& e) {
        staging_fixture(e);
        auto& force = e.plans_.front().taskforces.front();
        force.teams.front().min_count = force.teams.front().max_count = 3;
        force.minimum_size = 3;
    }
    // EX-14: another goal with its own potential plan, which has claimed nothing yet.
    static std::uint64_t second_goal(Engine& e) {
        const auto write = e.native_record_scope();
        auto& p = player(e); const auto& first = p.active.front();
        Goal goal; goal.id = p.next_goal_id++; goal.function = first.function; goal.target = first.target;
        PotentialPlan potential; potential.id = first.potential->id + 1000; potential.plan = first.potential->plan;
        goal.potential = potential;
        e.native_record_changed(p.player, 2, goal.id); e.mark_native_state_changed();
        p.proposed.push_back(std::move(goal));
        return p.proposed.back().id;
    }
    static void previous_assembly_member(Engine& e) {
        auto& tf = force(e); tf.units.push_back(101); tf.had_units = true;
        auto& p = player(e); p.assigned[101] = tf.id;
        const auto instance = player(e).running.at(tf.plan).instance;
        Block block; block.id = block_id(instance, 16); block.instance = instance; block.taskforce = tf.id;
        block.kind = Block::Kind::produce; block.finished = true; player(e).blocks.emplace(block.id, block);
        BuildTask old; old.taskforce = tf.id; old.block = block.id; old.type = 100; old.object = 101;
        old.source = 0; old.finished = old.joined = true; old.staging = 10;
        old.galactic_assembly = BuildTask::GalacticAssembly::complete; p.tasks.push_back(old);
        e.rebuild_runtime_index();
    }
    static void pending_previous_assembly(Engine& e) {
        auto& task = player(e).tasks.back();
        task.finished = false; task.galactic_assembly = BuildTask::GalacticAssembly::staged;
        player(e).blocks.at(task.block).finished = false;
    }
    static void stage_reader_fixture(Engine& e) {
        staging_fixture(e); e.plans_.front().taskforces.push_back(e.plans_.front().taskforces.front());
    }
    static void finish(Engine& e, auth::ScriptScheduler& scripts) { auto& p = player(e); e.finish_plan(p, p.active.front().plan, scripts); }
    static void pending_reservation(Engine& e, std::uint64_t goal) { player(e).reserved[999999] = goal; }
    static bool fresh_estimate_refused(const Engine& e) {
        const auto& p = e.players_.front();
        try { (void)e.galactic_funding_request(p, p.proposed.front()); }
        catch (const std::runtime_error& error) {
            return std::string_view(error.what()) == "galactic funding production estimate unavailable";
        }
        return false;
    }
    static void running_maintenance(Engine& e, unsigned scenario) {
        auto& p = player(e);
        p.proposed.clear();
        if (scenario && scenario != 4) {
            auto proposed = p.active.front(); proposed.id = p.next_goal_id++;
            proposed.plan = 0; proposed.active = false; proposed.exclusions_registered = false;
            proposed.potential->valid = false; proposed.desire = real(scenario == 1 ? 0 : 2);
            if (scenario == 3) {
                proposed.target = e.target_of_object(20)->id; proposed.desire = real(1) / real(2);
                proposed.potential->id = *e.allocate_plan_id(p); proposed.potential->valid = true;
                proposed.potential->reserved = proposed.potential->funded = false;
            }
            p.proposed.push_back(std::move(proposed));
            if (scenario == 2) player(e).running.at(p.active.front().plan).removable = true;
        }
        e.begin_galactic_maintenance(p);
        std::vector<Goal> kept; e.maintain_category(p, "OFFENSIVE", kept);
        p.active = std::move(kept); p.proposed.clear();
    }
    // WGA-526: the goals a maintenance pass kept, the producer of each one's first unit, and the activation failures it recorded.
    struct HeldProductionOutcome { std::vector<std::uint64_t> active; std::vector<sim::EntityId> producers; std::int64_t failures{}; };
    static HeldProductionOutcome held_production_outcome(Engine& e) {
        auto& p = player(e);
        HeldProductionOutcome out;
        for (const auto& goal : p.active) {
            out.active.push_back(goal.id);
            out.producers.push_back(goal.potential && !goal.potential->producers.empty() ? goal.potential->producers.front() : 0);
        }
        for (const auto& [goal, history] : p.activations) out.failures += e.recent_failures(&history);
        return out;
    }
    // Every proposal's selection, time and funding checks, as its proposal makes them.
    static bool select_proposals(Engine& e) {
        auto& p = player(e);
        for (auto& g : p.proposed)
            if (!g.potential || !e.select_units(p, g, *g.potential, true) || !e.production_time_allowed(p, g)
                || !e.galactic_fundable(p, g, false)) return false;
        return true;
    }
    // The production estimate of the newest proposal after a fresh selection, or -1 when it selects nothing.
    static Real newest_proposal_estimate(Engine& e) {
        auto& p = player(e); auto& g = p.proposed.back();
        if (!g.potential || !e.select_units(p, g, *g.potential, true)) return real(-1);
        const auto estimate = e.galactic_estimate(p, g, *g.potential, false);
        return estimate.feasible ? estimate.seconds : real(-1);
    }
    struct WaitingOutcome { std::size_t kept{}; std::int64_t failures{}; bool waiting_kept{}; };
    // GS-31 / WGA-21: one waiting goal for planet 20, proposed at `quote`, beside the running goal, whose plan is protected so
    // that it takes its budget before any proposal. `blocked` puts a twin of the running goal before the waiting one, which ends
    // pass 1 at once. Answers how many goals are kept, the activation failures and whether the waiting goal went in.
    static WaitingOutcome waiting_goal_maintenance(Engine& e, bool blocked, Real quote) {
        const auto write = e.native_record_scope();
        auto& p = player(e);
        e.native_records_changed(p.player, {2, 3, 22}); e.mark_native_state_changed();
        p.running.at(p.active.front().plan).removable = false;
        p.proposed.clear();
        const auto propose = [&](std::uint64_t target, Real desire, Real cost) {
            auto proposed = p.active.front(); proposed.id = p.next_goal_id++; proposed.target = target;
            proposed.plan = 0; proposed.active = false; proposed.exclusions_registered = false; proposed.desire = desire;
            proposed.potential->id = *e.allocate_plan_id(p); proposed.potential->valid = true;
            proposed.potential->reserved = proposed.potential->funded = false; proposed.potential->cost = cost;
            p.proposed.push_back(std::move(proposed));
        };
        if (blocked) propose(p.active.front().target, real(3), real(100));
        propose(e.target_of_object(20)->id, real(2), quote);
        const auto waiting = p.proposed.back().id;
        e.begin_galactic_maintenance(p);
        std::vector<Goal> kept; e.maintain_category(p, "OFFENSIVE", kept);
        std::int64_t failures = 0;
        for (const auto& [goal, history] : p.activations) failures += e.recent_failures(&history);
        p.active = std::move(kept); p.proposed.clear();
        return {p.active.size(), failures,
            std::any_of(p.active.begin(), p.active.end(), [&](const Goal& goal) { return goal.id == waiting; })};
    }
    static void zero_desire_maintenance(Engine& e, bool competing, unsigned scenario) {
        const auto write = e.native_record_scope();
        auto& p = player(e);
        e.native_records_changed(p.player, {2, 3, 22}); e.mark_native_state_changed();
        e.data_.equations = must(EquationSet::parse({{"fixture.xml",
            "<Equations><Positive>1</Positive><Zero>0</Zero></Equations>"}}, {}));
        p.functions.front().equation = e.data_.equations.find("ZERO");
        auto& running = p.running.at(p.active.front().plan);
        running.removable = scenario == 1;
        running.exited = scenario == 2;
        if (scenario == 4) p.active.front().potential->valid = false;
        p.proposed.clear();
        if (competing) {
            auto proposed = p.active.front(); proposed.id = p.next_goal_id++;
            proposed.plan = 0; proposed.active = false; proposed.exclusions_registered = false;
            proposed.potential->valid = false; proposed.desire = real(2);
            p.proposed.push_back(std::move(proposed));
        }
        e.begin_galactic_maintenance(p);
        e.maintain(p); // Exercise refreshed desire as well as both category paths.
    }
    static TaskForce& force(Engine& e) { return player(e).taskforces.at(player(e).running.at(player(e).active.front().plan).taskforces.front()); }
    static void unsettled_member_removal(Engine& e, sim::EntityId actor) {
        const auto write = e.native_record_scope();
        auto& p = player(e); auto& tf = force(e);
        e.native_records_changed(p.player, {14}); e.native_record_changed(p.player, 21, tf.id);
        e.mark_native_state_changed();
        // Reproduce the old removal window independently of the corrected callback.
        tf.units.erase(std::remove(tf.units.begin(), tf.units.end(), actor), tf.units.end());
        p.assigned.erase(actor);
    }
    static Block& retained_block(Engine& e, std::uint64_t id) { return player(e).blocks.at(id); }
    // An invasion block of the running plan naming `request`, the shape a plan's invade step leaves behind.
    static std::uint64_t add_invasion_block(Engine& e, std::uint64_t plan, std::uint64_t request) {
        const auto write = e.native_record_scope();
        auto& p = player(e);
        const auto& running = p.running.at(plan);
        Block block; block.id = block_id(running.instance, 9000); block.instance = running.instance;
        block.taskforce = running.taskforces.empty() ? 0 : running.taskforces.front(); block.kind = Block::Kind::galactic_invade; block.galactic_request = request;
        const auto id = block.id;
        if (p.blocks.emplace(id, std::move(block)).second) Engine::index_runtime(e.runtime_index_.blocks, id, p.player);
        e.native_record_changed(Engine::native_all_players, 23, id); e.mark_native_state_changed();
        return id;
    }
    static void service_blocks(Engine& e) { e.service_blocks(); }
    // The calls of one handler that wait for the plan script `instance`.
    static std::ptrdiff_t waiting_calls(const Engine& e, std::uint64_t instance, std::string_view name) {
        return std::count_if(e.events_.begin(), e.events_.end(), [&](const auto& event) { return event.target == instance && event.name == name; });
    }
    static void finish_running_plan(Engine& e, std::uint64_t plan, authoritative::ScriptScheduler& scripts) {
        e.finish_plan(player(e), plan, scripts, true);
    }
    // The end of a plan as the engine's own turn leaves it: its goal is finished too.
    static void end_plan(Engine& e, std::uint64_t plan, authoritative::ScriptScheduler& scripts) {
        const auto write = e.native_record_scope();
        auto& p = player(e); const auto goal = p.running.at(plan).goal;
        finish_running_plan(e, plan, scripts);
        for (auto& row : p.active) if (row.id == goal) {
            e.native_record_changed(p.player, 3, goal); e.mark_native_state_changed(); row.finished = true;
        }
    }
    // Fixture writes use the same semantic record boundaries as native writers.
    static void drop_goal(Engine& e) {
        const auto write = e.native_record_scope();
        auto& p = player(e); auto& goal = p.active.front();
        e.native_record_changed(p.player, 3, goal.id); e.mark_native_state_changed();
        goal.finished = true;
    }
    static void assembly_request(Engine& e, BuildTask& task, std::uint64_t request) {
        const auto write = e.native_record_scope();
        e.native_records_changed(player(e).player, {4}); e.mark_native_state_changed();
        task.galactic_assembly_request = request;
    }
    static void force_fleet(Engine& e, TaskForce& force, sim::EntityId fleet) {
        const auto write = e.native_record_scope();
        e.native_record_changed(player(e).running.at(force.plan).player, 21, force.id); e.mark_native_state_changed();
        force.galactic_fleet = fleet;
    }
    static void block_actor(Engine& e, Block& block, sim::EntityId actor) {
        const auto write = e.native_record_scope();
        const auto& force = player(e).taskforces.at(block.taskforce);
        e.native_record_changed(player(e).running.at(force.plan).player, 23, block.id); e.mark_native_state_changed();
        block.galactic_actor = actor;
    }
    static void force_stage(Engine& e, gc::PlanetId stage) {
        const auto write = e.native_record_scope();
        auto& tf = force(e);
        e.native_record_changed(player(e).running.at(tf.plan).player, 21, tf.id); e.mark_native_state_changed();
        tf.galactic_stage = stage;
    }
    static void assembly_record_inventory(Engine& e, const GoalStateContributor& codec) {
        auto& tasks = player(e).tasks;
        expect(!tasks.empty(), "assembly record witness has actual native production tasks");
        auto& task = tasks.front();
        const auto phase = task.galactic_assembly;
        const auto request = task.galactic_assembly_request;
        const auto original = must(codec.record_sync_hash(true));
        task.galactic_assembly = phase == BuildTask::GalacticAssembly::staged
            ? BuildTask::GalacticAssembly::assigned : BuildTask::GalacticAssembly::staged;
        const auto changed_phase = must(codec.record_sync_hash(true));
        task.galactic_assembly = phase;
        task.galactic_assembly_request = request ^ 1ULL;
        const auto changed_request = must(codec.record_sync_hash(true));
        task.galactic_assembly_request = request;
        expect(original != changed_phase && original != changed_request,
            "galactic record inventory fingerprints assembly phase and request independently");
        record_digest_contract(codec, "temporary record inventory witnesses restore the original warm digest");
    }
    static void contrast_fixture(Engine& e, bool unclassified) {
        auto& definition = e.plans_.front(); definition.ignore_target = false;
        definition.max_contrast = definition.min_contrast = real(1);
        if (unclassified) { definition.taskforces.front().teams.front().min_count = 0; definition.taskforces.front().minimum_size = 0; }
        auto& types = e.host_->setup.content.types;
        types.front().combat_power = {};
        AiType spawned; spawned.type_id = 200; spawned.name = "GARRISON";
        spawned.combat_power = real(10); spawned.category_bits = 1; types.push_back(spawned);
        e.host_->types.clear(); for (const auto& type : types) e.host_->types.emplace(type.type_id, &type);
        e.host_->contrast[1] = {{0, 200, real(1)}};
    }
    // The parent type has a positive matrix weight against the category (so the domain counts as attempted) but zero power.
    static void attempted_zero_power_fixture(Engine& e) { e.host_->contrast[1] = {{0, 200, real(1)}, {0, 100, real(1)}}; }
    static void isolated_zero_escape(Engine& e, unsigned escape) {
        auto& plan = e.plans_.front();
        auto& force = plan.taskforces.front();
        auto& team = force.teams.front();
        team.min_count = 0; team.max_count = 1;
        force.minimum_size = 0; force.minimum_force = Real{};
        plan.required_categories.clear();
        e.host_->setup.content.types.front().category_bits = 1;
        if (escape == 1) plan.required_categories = {1};
        if (escape == 2) team.min_count = 1;
        if (escape == 3) force.minimum_force = real(1);
    }
    // Type 100 has power 1 and counts against the total force; with `classified` also against category 1.
    static void total_force_fixture(Engine& e, bool classified) {
        auto& definition = e.plans_.front();
        definition.ignore_target = false;
        definition.max_contrast = definition.min_contrast = real(1);
        definition.galactic_contrast_qualified = true;
        definition.galactic_contrast[0] = {{0, 100, real(1)}};
        if (classified) definition.galactic_contrast[1] = {{0, 100, real(1)}};
        e.host_->setup.content.types.front().combat_power = real(1);
    }
    static void plan_contrast_fixture(Engine& e) {
        auto& definition = e.plans_.front();
        definition.galactic_contrast_qualified = true; definition.galactic_contrast_order = {1};
        definition.max_contrast = definition.min_contrast = real(2);
        definition.galactic_contrast[1] = {{1, {}, real(7)}, {0, 200, real(1)}};
        e.host_->contrast[1] = {{0, 200, Real{}}};
    }
};
}
