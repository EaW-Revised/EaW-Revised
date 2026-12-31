// The foc-tactical-ai.md rules no other contract names (#789): the service cadence (GS-01), Produce_Force and its
// build tasks (EX-10, EX-11), the Unit_Damaged signal (EX-44), FindDeadlyEnemy (DT-03), Is_Good_Against (FH-30) and
// Project_By_Unit_Range (FT-10). With them, the index behind the target of an object (GS-10).

#include "foc_ai_contract_fixtures.hpp"
#include "tactical_ai_internal.hpp"
#include "eawr/platform/sim_workers.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace foc_contract {

namespace {

namespace m = eawr::sim::math;

m::Fixed q(const std::int64_t value) { return m::Fixed::from_integer(value).value(); }

auth::Value object_handle(const sim::EntityId id) { return auth::Value{auth::Handle{foc::handle_game_object, id}}; }
auth::Value force_handle(const std::uint64_t id) { return auth::Value{auth::Handle{ai::handle_taskforce, id}}; }

std::uint64_t handle_of(const auth::Value& value, const std::uint32_t kind) {
    const auto* handle = std::get_if<auth::Handle>(&value.data);
    return handle != nullptr && handle->kind == kind ? handle->id : 0;
}

struct Answer {
    std::vector<auth::Value> results; // what the script passed to Record, in order
    auth::ServiceReport report;
};

// One call of `Run` in `module` with the production plan and object bindings.
std::optional<Answer> run_script(const std::shared_ptr<ai::Host>& host, const std::string& module,
    std::vector<auth::Value> arguments) {
    auth::ModuleManifest manifest;
    expect(manifest.add("RULE.LUA", module).has_value(), "rule fixture module loads");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
    if (!scripts) { expect(false, "rule fixture scheduler starts"); return std::nullopt; }
    Answer answer;
    expect(scripts.value().register_binding("Record", [&](auth::BindingContext&, const auth::ValueList& values) {
        answer.results.push_back(values.empty() ? auth::Value{} : values.front());
        return eawr::core::Result<auth::ValueList>::success({});
    }).has_value(), "rule fixture recorder registers");
    std::vector<eawr::core::Diagnostic> errors;
    foc::detail::register_plan_bindings(scripts.value(), host, errors);
    foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
    expect(errors.empty() && scripts.value().create_instance(1, "RULE.LUA").has_value(), "rule fixture bindings register");
    auth::ScriptEvent event;
    event.key = {1, auth::first_simulation_producer, 1, 0};
    event.target = 1;
    event.kind = auth::ScriptEvent::Kind::call;
    event.name = "Run";
    event.arguments = std::move(arguments);
    expect(scripts.value().submit_event(std::move(event)).has_value(), "rule fixture call queues");
    auto report = scripts.value().service(sim::InlineExecutor{});
    if (!report) { expect(false, "rule fixture services"); return std::nullopt; }
    answer.report = std::move(report).value();
    return answer;
}

} // namespace

// GS-01/GS-01a: goals run every frame, planning and execution every third, learning every 300th; every AI player's
// services start on the first frame together and run in ascending player ID.
void service_cadence() {
    auto host = std::make_shared<ai::Host>();
    auto mode = std::make_shared<ModeWorld>();
    mode->mode = "SPACE";
    mode->frame = 0;
    host->ai_world = mode;
    host->view = std::make_shared<ai::WorldView>();
    host->setup.schedule.mode = foc::AiSchedule::Mode::faithful;
    host->setup.journal = std::make_shared<foc::AiJournal>();
    host->setup.players = {foc::AiPlayer{3, "REBEL", false, true, "MODE"}, foc::AiPlayer{2, "EMPIRE", false, true, "MODE"}};
    const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
    auto parsed = ai::EquationSet::parse({{"mode.xml", "<Root><Count>2</Count></Root>"}}, converters);
    expect(parsed.has_value(), "GS-01: cadence equation parses");
    if (!parsed) return;
    ai::AiData data;
    data.equations = std::move(parsed).value();
    ai::PlayerType type;
    type.function_sets = {"MODE"};
    data.players["MODE"] = type;
    ai::GoalType space;
    space.mode = "SPACE";
    data.goals["SPACE"] = space;
    data.function_sets["MODE"] = {{"SPACE", "Count"}};
    ai::Engine engine(host, std::move(data), {});
    auto scripts = auth::ScriptScheduler::create({}, {});
    if (!scripts) { expect(false, "GS-01: cadence scheduler starts"); return; }
    const sim::InlineExecutor executor;
    std::uint64_t sequence = 0;
    std::vector<std::int64_t> learned;
    std::int64_t next_learning = 0;
    std::int64_t first = -1;
    constexpr int frames = 303;
    for (int step = 0; step < frames; ++step) {
        const auto served = host->setup.journal->services.size();
        expect(engine.before_service(*mode, scripts.value(), sequence, &executor).has_value(), "GS-01: cadence frame services");
        const auto frame = engine.frame();
        if (first < 0) first = frame;
        const auto& rows = host->setup.journal->services;
        expect(rows.size() == served + 2, "GS-01: every AI player's goals run every frame");
        if (rows.size() != served + 2) return;
        const bool third = (frame - first) % 3 == 0;
        for (std::size_t index = 0; index < 2; ++index) {
            const auto& row = rows[served + index];
            expect(row.player == 2 + index, "GS-01: the players are serviced in ascending ID");
            expect(row.goals && row.planning == third && row.execution == third,
                "GS-01: planning and execution run on every third frame, for all players together");
        }
        const auto* player = ai::EngineContractAccess::player(engine, 2);
        if (player != nullptr && player->next_learning != next_learning) {
            learned.push_back(frame - first);
            next_learning = player->next_learning;
        }
        expect(scripts.value().service(executor).has_value(), "GS-01: cadence scripts service");
        ++mode->frame;
    }
    expect(learned == std::vector<std::int64_t>{0, 300}, "GS-01: learning runs every 10 s");
}

// EX-10: Produce_Force stages one build task per unit its TaskForce selected and returns their block. EX-11: each task
// takes a free store object of its type, the one its goal reserved first, else any free one; without one it fails, and
// a TaskForce that got nothing signals No_Units_Remaining. The block ends with every task, true even if none joined.
void produce_force_tasks() {
    struct Case {
        const char* name;
        std::vector<sim::EntityId> free_objects;
        std::vector<sim::EntityId> joined;
        bool result;
    };
    // The fixture reserves 16 for this plan's goal (1) and 15 for another goal, and assigns 14 to another TaskForce.
    const std::array<Case, 3> cases{{
        {"the reserved object first, then a free one", {10, 11, 14, 15, 16}, {16, 10}, true},
        {"fewer objects than tasks", {14, 15, 16}, {16}, true},
        {"nothing free", {14, 15}, {}, false},
    }};
    for (const auto& test : cases) {
        const std::string label = std::string(": ") + test.name;
        World world;
        const auto ship = world.view->units.front();
        world.view->units.clear();
        for (const auto id : test.free_objects) {
            auto unit = ship;
            unit.id = id;
            world.view->units.push_back(unit);
        }
        ai::Engine engine(world.host, {}, {ai::PlanDef{}});
        world.host->engine = &engine;
        auto& player = ai::EngineContractAccess::collect_fixture(engine);
        auto& force = player.taskforces.at(1);
        force.types = {1, 1};
        force.sources = {0, 0};
        force.producers = {0, 0};
        force.pool_tokens = {0, 0};
        auto answer = run_script(world.host, "function Run(tf) Record(tf.Produce_Force()) end\n", {force_handle(1)});
        if (!answer || answer->results.size() != 1) { expect(false, "EX-10: Produce_Force answers" + label); return; }
        expect(answer->report.diagnostics.empty(), "EX-10: Produce_Force runs cleanly" + label);
        const auto id = handle_of(answer->results.front(), ai::handle_block);
        expect(id != 0 && player.tasks.empty(), "EX-10: Produce_Force returns its block and stages the tasks" + label);
        expect(engine.after_service(answer->report).has_value(), "EX-10: the staged production applies" + label);
        expect(player.tasks.size() == 2 && player.tasks[0].block == id && player.tasks[1].block == id
            && player.tasks[0].type == 1 && player.tasks[1].type == 1, "EX-10: one build task per selected unit" + label);
        const auto* block = engine.block(id);
        expect(block != nullptr && !block->finished, "EX-11: the block waits for its tasks" + label);

        auth::ModuleManifest manifest;
        expect(manifest.add("PLAN.LUA", "function Default_No_Units_Remaining(tf) end\n").has_value(), "EX-11: plan module loads");
        auto scripts = auth::ScriptScheduler::create({}, std::move(manifest));
        if (!scripts) { expect(false, "EX-11: plan scheduler starts"); return; }
        expect(scripts.value().create_instance(1, "PLAN.LUA").has_value(), "EX-11: plan instance starts");
        std::uint64_t sequence = 0;
        ai::EngineContractAccess::bind_scripts(engine, scripts.value(), sequence);
        ai::EngineContractAccess::service(engine, player, 3);
        expect(force.units == test.joined, "EX-11: the goal's own reservation goes first, held objects stay out" + label);
        block = engine.block(id);
        expect(player.tasks.empty() && block != nullptr && block->finished && block->result,
            "EX-11: the block returns true when all tasks end" + label);
        const auto& events = ai::EngineContractAccess::attachment_events(engine);
        expect(events.size() == (test.result ? 0U : 1U)
            && (events.empty() || events.front().name == "Default_No_Units_Remaining"),
            "EX-11: only a TaskForce that got nothing signals No_Units_Remaining" + label);
    }
}

void loss_signals() {
    World world;
    foc::AiType special;
    special.type_id = 2;
    world.host->types[2] = &special;
    ai::Engine engine(world.host, {}, {ai::PlanDef{}});
    auth::ModuleManifest manifest;
    expect(manifest.add("LOSS.LUA", "function MainForce_Unit_Destroyed(tf) end\n"
        "function MainForce_No_Units_Remaining(tf) end\n").has_value(), "loss handlers load");
    auto scripts = auth::ScriptScheduler::create({}, std::move(manifest));
    if (!scripts || !scripts.value().create_instance(1, "LOSS.LUA")) { expect(false, "loss instance starts"); return; }
    ai::EngineContractAccess::event_force(engine, scripts.value(), {});
    auto& force = ai::EngineContractAccess::checked_player(engine, 1).taskforces.at(1);
    const auto heard = [&] {
        std::string result;
        for (const auto& event : ai::EngineContractAccess::run_events(engine))
            result += event.name == "MainForce_Unit_Destroyed" ? "D" : event.name == "MainForce_No_Units_Remaining" ? "N" : "?";
        return result;
    };
    ai::ViewUnit survivor; survivor.id = 11; survivor.owner = 1; survivor.type = 1;
    world.view->units = {survivor};
    for (const auto flag : {&foc::AiType::named_hero, &foc::AiType::generic_hero,
            &foc::AiType::special_weapon_in_space, &foc::AiType::lobbing_superweapon}) {
        special.*flag = true;
        force.units = {10, 11}; force.types = {1, 2};
        expect(heard() == "DN", "the requested type, even with an ordinary member, cannot sustain the force");
        special.*flag = false;
    }
    special.hero = special.space_special_weapon = true;
    force.units = {10, 11}; force.types = {1, 2};
    expect(heard() == "D", "a member hero or planetary weapon attachment does not exclude the requested type");
    special.named_hero = true;
    world.host->setup.domain = tactical::BattleDomain::land;
    world.view->units.front().purchase_type = 1;
    world.view->units.front().type = 2;
    force.units = {10, 11}; force.types = {1, 1};
    expect(heard() == "DN", "the lone land vehicle is a hero even if its saved company is ordinary");
    world.view->units.front().purchase_type = 2;
    world.view->units.front().type = 1;
    force.units = {10, 11}; force.types = {1, 2};
    expect(heard() == "D", "an ordinary land vehicle counts even if its saved company is a hero");
    world.view->units.front().purchase_type = 0;
    world.host->setup.domain = tactical::BattleDomain::space;
    force.units = {10, 11, 12}; force.types = {1, 1, 2};
    expect(heard() == "DD", "another ordinary ship keeps the plan going");
    world.view->units.front().owner = 2;
    expect(heard() == "DN" && force.units.empty(), "the last ship changed owner");
    world.view->units.clear();
    force.units = {10, 11}; force.types = {1, 2};
    expect(heard() == "DNDN", "the ship and hero disappear together and the plan hears both losses");
    force.units = {10, 11}; force.types = {2, 2};
    expect(heard() == "DNDN", "two heroes trigger the message from the first loss");
    force.units = {10}; force.types = {2};
    expect(heard() == "DN", "a lone hero is lost");
    force.units = {10}; force.types = {1, 2}; force.sources = {0};
    expect(heard() == "D", "an ordinary order still to place counts");

    auto& player = ai::EngineContractAccess::checked_player(engine, 1);
    force.units = {10}; force.types = {1, 1}; force.sources = {1};
    expect(heard() == "DN", "a selected reinforcement has no entry before production");
    force.sources.clear();
    force.units = {10}; force.types = {1};
    ai::BuildTask pending; pending.taskforce = force.id; pending.source = 1; pending.type = 1;
    player.tasks.push_back(pending);
    expect(heard() == "DN", "a pending pool reservation does not count");
    player.tasks.clear();
    force.pooled = {{1, 71}, {1, 72}};
    force.units = {10}; force.types = {1};
    expect(heard() == "DN", "the last ordinary ship is lost with two ships in the pool");

    auto battle = std::make_shared<ModeWorld>();
    battle->mode = "LAND";
    battle->provide_account = true;
    battle->reservation_players.resize(1);
    battle->reservation_players.front().player_id = 1;
    world.host->ai_world = battle;
    world.host->setup.domain = tactical::BattleDomain::land;
    auto& order = player.blocks[1];
    order.id = 1; order.taskforce = force.id; order.kind = ai::Block::Kind::reinforce;
    ai::EngineContractAccess::reindex(engine);
    force.units = {10}; force.types = {1};
    expect(heard() == "DN", "waiting for a landing order does not count");
    ai::EngineContractAccess::reinforce_service(engine, player, 1);
    expect(order.reinforcing == 1 && order.pool_token == 71, "the first landing is ordered");
    force.units = {10}; force.types = {1};
    expect(heard() == "D", "the ordered land reinforcement counts while still in the pool");

    battle->mode = "SPACE";
    world.host->setup.domain = tactical::BattleDomain::space;
    force.units = {10}; force.types = {1};
    expect(heard() == "DN", "an incoming space reinforcement does not count");
    force.pooled.resize(1);
    survivor.id = order.entity_floor + 1;
    survivor.owner = 1; survivor.purchase_token = order.pool_token;
    world.view->units = {survivor};
    force.units = {10}; force.types = {1};
    ai::EngineContractAccess::reinforce_service(engine, player, 2);
    expect(order.finished && force.pooled.empty() && force.units.size() == 2, "the ship joined after arrival");
    expect(heard() == "DN" && force.units == std::vector<sim::EntityId>{survivor.id},
        "the arrived space reinforcement remains on the roster but cannot keep the plan alive");

    force.units = {survivor.id}; force.types.clear(); // an older save has no slot for this ordinary member
    survivor.purchase_token = 0;
    world.view->units = {survivor};
    force.join_tactical(10, 1);
    expect(heard() == "D", "a later join preserves the fallback for an older ordinary member");
}

// EX-44: a hit queues Unit_Damaged(tf, unit, attacker, deliberate) on the TaskForce's thread, one at most until the
// plan's next pump, however many members and hits there are.
void unit_damaged_signal() {
    loss_signals();
    World world;
    auto& view = *world.view;
    view.units.clear();
    const auto add = [&](const sim::EntityId id, const tactical::PlayerId owner, const sim::EntityId target) {
        ai::ViewUnit unit;
        unit.id = id; unit.type = 1; unit.owner = owner; unit.attack_target = target;
        view.units.push_back(unit);
    };
    add(10, 1, 0); add(11, 1, 0); add(12, 1, 0);
    add(20, 2, 11); add(21, 2, 0);
    ai::Engine engine(world.host, {}, {});
    auth::ModuleManifest manifest;
    expect(manifest.add("PLAN.LUA", "function MainForce_Unit_Damaged(tf, unit, attacker, deliberate) end\n").has_value(),
        "EX-44: plan module loads");
    auto scripts = auth::ScriptScheduler::create({}, std::move(manifest));
    if (!scripts) { expect(false, "EX-44: plan scheduler starts"); return; }
    expect(scripts.value().create_instance(1, "PLAN.LUA").has_value(), "EX-44: plan instance starts");
    ai::EngineContractAccess::event_force(engine, scripts.value(), {10, 11});
    auto& player = ai::EngineContractAccess::checked_player(engine, 1);
    auto& force = player.taskforces.at(1);
    force.thread = 0;
    ModeWorld world_events;
    const auto hit = [](const sim::EntityId shooter, const sim::EntityId victim) {
        tactical::CombatEvent event;
        event.kind = tactical::CombatEventKind::projectile_hit;
        event.shooter = shooter; event.target = victim;
        return event;
    };
    const auto signals = [&](const std::int64_t frame, std::vector<tactical::CombatEvent> events) {
        world_events.fixture_combat_events = std::move(events);
        ai::EngineContractAccess::track_damage(engine, world_events, frame);
        std::vector<auth::ScriptEvent> damaged;
        for (auto& event : ai::EngineContractAccess::run_events(engine))
            if (event.name == "MainForce_Unit_Damaged") damaged.push_back(std::move(event));
        return damaged;
    };
    expect(signals(1, {hit(20, 12)}).empty(), "EX-44: a hit on another unit is none of the TaskForce's");
    expect(signals(2, {hit(99, 10)}).empty(), "EX-44: a hit without a live attacker raises nothing");
    const auto matches = [](const std::vector<auth::ScriptEvent>& events, const sim::EntityId unit, const sim::EntityId attacker,
                             const bool deliberate) {
        if (events.size() != 1 || events.front().kind != auth::ScriptEvent::Kind::thread_signal || events.front().thread != 0
            || !events.front().parameter) return false;
        const auto* values = std::get_if<std::vector<auth::Value>>(&events.front().parameter->data);
        if (values == nullptr || values->size() != 4) return false;
        const auto* aimed = std::get_if<bool>(&(*values)[3].data);
        return handle_of((*values)[0], ai::handle_taskforce) == 1 && handle_of((*values)[1], foc::handle_game_object) == unit
            && handle_of((*values)[2], foc::handle_game_object) == attacker && aimed != nullptr && *aimed == deliberate;
    };
    expect(matches(signals(3, {hit(20, 11), hit(21, 10)}), 10, 21, false),
        "EX-44: two hits in one frame queue one signal, not deliberate for a unit that is not the attacker's target");
    expect(signals(4, {hit(20, 11)}).empty(), "EX-44: no second signal before the plan is pumped");
    ai::EngineContractAccess::pump_plans(engine, player, scripts.value());
    expect(matches(signals(5, {hit(20, 11)}), 11, 20, true),
        "EX-44: the pump allows the next signal, deliberate when the unit is the attacker's target");
}

// DT-03: the attacker with the most threat over the objects, a squadron's craft merged, the lowest ID among equals.
void deadly_enemy_choice() {
    World world;
    auto& view = *world.view;
    view.units.clear();
    const auto add = [&](const sim::EntityId id, const tactical::PlayerId owner) -> ai::ViewUnit& {
        ai::ViewUnit unit;
        unit.id = id; unit.type = 1; unit.owner = owner;
        view.units.push_back(unit);
        return view.units.back();
    };
    view.units.reserve(16);
    add(10, 2); add(11, 2);
    for (const sim::EntityId id : {12U, 13U}) { auto& craft = add(id, 2); craft.craft = true; craft.squadron = 14; }
    auto& squadron = add(14, 2); squadron.container = true; squadron.members = {12, 13};
    add(15, 2);
    add(20, 1); add(21, 1); add(22, 1);
    ai::Engine engine(world.host, {}, {});
    world.host->engine = &engine;
    auto& player = ai::EngineContractAccess::collect_fixture(engine);
    player.taskforces.at(1).units = {10, 11};
    ai::EngineContractAccess::target_fixture(engine, 1, 11);
    const auto threat = [&](const sim::EntityId victim, const sim::EntityId attacker, const std::int64_t amount) {
        ai::EngineContractAccess::threat(engine, victim, attacker, amount);
    };
    threat(10, 22, 50); threat(10, 21, 50); threat(10, 20, 30); threat(10, 99, 400); // 99 left the battle
    threat(11, 20, 25);
    threat(12, 20, 40); threat(12, 21, 30); threat(13, 21, 20);
    const auto answer = run_script(world.host,
        "function Run(unit, other, squadron, quiet, tf, target)\n"
        "  Record(FindDeadlyEnemy(unit)) Record(FindDeadlyEnemy(other)) Record(FindDeadlyEnemy(squadron))\n"
        "  Record(FindDeadlyEnemy(quiet)) Record(FindDeadlyEnemy(tf)) Record(FindDeadlyEnemy(target))\n"
        "end\n",
        {object_handle(10), object_handle(11), object_handle(14), object_handle(15), force_handle(1),
            auth::Value{auth::Handle{ai::handle_ai_target, 1}}});
    if (!answer || answer->results.size() != 6) { expect(false, "DT-03: every lookup answers"); return; }
    expect(answer->report.diagnostics.empty(), "DT-03: the lookups run cleanly");
    const auto enemy = [&](const std::size_t index) { return handle_of(answer->results[index], foc::handle_game_object); };
    expect(enemy(0) == 21, "DT-03: the lowest ID among equal threats, and never an attacker that left");
    expect(enemy(1) == 20, "DT-03: an object's only attacker");
    expect(enemy(2) == 21, "DT-03: a squadron merges the threats of its craft");
    expect(std::holds_alternative<std::monostate>(answer->results[3].data), "DT-03: no threat gives nil");
    expect(enemy(4) == 20, "DT-03: a TaskForce merges the threats of its units");
    expect(enemy(5) == 20, "DT-03: an AI target stands for its object");
}

// FH-30: the factor of a type against a category averages the weights other than 1.0 of the entries that match it; the
// unit is good against a target when the largest factor over the target's categories exceeds 1.0.
void good_against() {
    World world;
    foc::AiType target_type;
    target_type.type_id = 2;
    target_type.category_bits = 4 | 8;
    world.host->types.emplace(2, &target_type);
    auto target = world.view->units.front();
    target.id = 11; target.type = 2; target.owner = 1;
    world.view->units.push_back(target);
    ai::Engine engine(world.host, {}, {});
    world.host->engine = &engine;
    const auto entry = [](const std::uint64_t category, const std::int64_t tenths, std::optional<tactical::TypeId> type = std::nullopt) {
        return foc::detail::ContrastEntry{category, type, ai::real(tenths) / ai::real(10)};
    };
    const auto& self = *world.host->type(1); // category bit 2
    struct Case {
        const char* name;
        std::vector<foc::detail::ContrastEntry> first, second; // against the target's categories 4 and 8
        std::int64_t factor_tenths;                            // the factor against category 4
        bool good;
    };
    const std::array<Case, 6> cases{{
        {"weights of 1.0 stay out of the average", {entry(2, 20), entry(2, 10), entry(2, 10), entry(2, 10)}, {}, 20, true},
        {"the other weights are averaged", {entry(2, 20), entry(2, 4)}, {}, 12, true},
        {"only weights of 1.0 give 1.0, which is not good", {entry(2, 10), entry(2, 10)}, {}, 10, false},
        {"no matching entry gives 0", {entry(1, 30)}, {}, 0, false},
        {"an exact type entry gives its own weight", {entry(2, 30), entry(0, 5, 1)}, {}, 5, false},
        {"the best category decides", {entry(2, 5)}, {entry(2, 15)}, 5, true},
    }};
    for (const auto& test : cases) {
        const std::string label = std::string("FH-30: ") + test.name;
        world.host->contrast.clear();
        world.host->contrast[4] = test.first;
        world.host->contrast[8] = test.second;
        expect(foc::detail::average_contrast(*world.host, self, 4) == ai::real(test.factor_tenths) / ai::real(10), label);
        const auto answer = run_script(world.host, "function Run(unit, target) Record(unit.Is_Good_Against(target)) end\n",
            {object_handle(10), object_handle(11)});
        if (!answer || answer->results.size() != 1) { expect(false, label + ": answers"); return; }
        const auto* good = std::get_if<bool>(&answer->results.front().data);
        expect(answer->report.diagnostics.empty() && good != nullptr && *good == test.good, label + ": Is_Good_Against");
    }
}

// FT-10: the position moved on, away from the object, by its reach: the longest of its attack distance and its live
// weapon hardpoints' ranges (a squadron's first craft), clamped to the map.
void project_by_unit_range() {
    World world;
    world.host->setup.bounds = foc::AiBounds{ai::real(-2000), ai::real(2000), ai::real(2000), ai::real(-2000)};
    foc::AiType gunship = world.host->setup.content.types.front(); // attack distance 500
    gunship.type_id = 2;
    foc::AiWeapon near, far;
    near.hardpoint = 0; near.range = ai::real(800); near.destroyable = true;
    far.hardpoint = 1; far.range = ai::real(1200); far.destroyable = true;
    gunship.weapons = {near, far};
    world.host->types.emplace(2, &gunship);
    world.view->units.reserve(8);
    const auto add = [&](const sim::EntityId id, const tactical::TypeId type) -> ai::ViewUnit& {
        auto unit = world.view->units.front();
        unit.id = id; unit.type = type;
        world.view->units.push_back(unit);
        return world.view->units.back();
    };
    add(11, 2);
    add(12, 2).hardpoint_destroyed = {false, true};
    auto& craft = add(13, 2); craft.craft = true; craft.squadron = 14;
    auto& squadron = add(14, 1); squadron.container = true; squadron.members = {13};
    ai::Engine engine(world.host, {}, {});
    world.host->engine = &engine;
    const auto project = [&](const sim::EntityId unit, const std::int64_t x, const std::int64_t y) {
        return run_script(world.host, "function Run(unit, position) Record(Project_By_Unit_Range(unit, position)) end\n",
            {object_handle(unit), foc::detail::position_value(m::Vec3{q(x), q(y), {}})});
    };
    struct Case { const char* name; sim::EntityId unit; std::int64_t x, y, to_x, to_y; };
    const std::array<Case, 7> cases{{
        {"the attack distance", 10, 100, 0, 600, 0},
        {"away from the object on any side", 10, 0, -100, 0, -600},
        {"along a slanted line", 10, 300, 400, 600, 800},
        {"the longest weapon", 11, 100, 0, 1300, 0},
        {"a destroyed hardpoint does not count", 12, 100, 0, 900, 0},
        {"a squadron's first craft", 14, 100, 0, 1300, 0},
        {"clamped to the map", 11, 1500, 0, 2000, 0},
    }};
    for (const auto& test : cases) {
        const std::string label = std::string("FT-10: ") + test.name;
        const auto answer = project(test.unit, test.x, test.y);
        if (!answer || answer->results.size() != 1) { expect(false, label + ": answers"); return; }
        const auto position = foc::detail::position_of(*world.host, answer->results.front());
        const auto close = [](const m::Fixed value, const std::int64_t expected) {
            const auto difference = value.raw() - q(expected).raw();
            return difference > -m::Fixed::scale / 100 && difference < m::Fixed::scale / 100;
        };
        expect(answer->report.diagnostics.empty() && position && close(position->x, test.to_x) && close(position->y, test.to_y)
            && close(position->z, 0), label);
    }
    const auto same = project(10, 0, 0);
    expect(same && same->results.size() == 1 && std::holds_alternative<std::monostate>(same->results.front().data)
        && !same->report.diagnostics.empty(), "FT-10: the object's own position cannot be projected and says so");
}

// The target of an object is what a walk over every target in ID order finds first, through every way a target is added
// and after the indexes are rebuilt (a restored session).
void target_index() {
    auto host = std::make_shared<ai::Host>();
    struct TargetWorld final : ModeWorld {
        std::vector<sim::EntityId> listed, fresh;
        std::vector<ai::Target> named(const std::vector<sim::EntityId>& objects) const {
            std::vector<ai::Target> rows;
            for (const auto object : objects) {
                ai::Target target;
                target.object = object;
                target.name = "TARGET_" + std::to_string(rows.size());
                rows.push_back(std::move(target));
            }
            return rows;
        }
        std::vector<ai::Target> new_targets(const ai::Engine&) const override { return named(fresh); }
        std::vector<ai::Target> targets(const ai::Engine&, const ai::PlayerAi&) const override { return named(listed); }
        bool target_alive(const ai::Target&) const override { return true; }
    };
    auto world = std::make_shared<TargetWorld>();
    host->ai_world = world;
    host->view = std::make_shared<ai::WorldView>();
    ai::Engine engine(host, {}, {});
    auto& player = ai::EngineContractAccess::add_player(engine, 1);
    const auto agrees = [&](const std::string& when) {
        for (const sim::EntityId object : {0U, 5U, 30U, 40U, 41U, 77U}) {
            const ai::Target* first = nullptr;
            for (std::uint64_t id = 1; id <= 16 && first == nullptr; ++id)
                if (const auto* row = engine.target(id); row != nullptr && row->object == object) first = row;
            expect(engine.target_of_object(object) == first, "GS-10: the target of object " + std::to_string(object) + " " + when);
        }
    };
    agrees("before any target");
    world->mode = "SPACE";
    world->listed = {40, 30, 0, 0};
    ai::EngineContractAccess::build_targets(engine, player);
    expect(engine.target_of_object(40) != nullptr && engine.target_of_object(0) != nullptr && engine.target_of_object(41) == nullptr,
        "GS-10: listed objects and regions have a target");
    agrees("after the lists are built");
    world->fresh = {41, 30};
    ai::EngineContractAccess::update_targets(engine);
    expect(engine.target_of_object(41) != nullptr, "GS-10: an object that appears later has a target");
    agrees("after one appears");
    ai::EngineContractAccess::target_fixture(engine, 12, 5);
    ai::EngineContractAccess::target_fixture(engine, 11, 5);
    agrees("whatever order the IDs come in");
    ai::EngineContractAccess::reindex(engine);
    agrees("after a rebuild");
}

} // namespace foc_contract
