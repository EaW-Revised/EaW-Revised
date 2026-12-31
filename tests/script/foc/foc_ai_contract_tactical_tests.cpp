#include "foc_ai_contract_fixtures.hpp"
#include "eawr/sim/tactical/fighters.hpp"
#include "tactical_ai_world.hpp"
#include "tactical_ai_internal.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/abilities.hpp"
#include "eawr/sim/tactical/space.hpp"
#include "eawr/sim/math/geometry.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <random>
#include <vector>

namespace foc_contract {


// GS-22/31: running allocations are revalidated at the existing maintenance branch.
void running_target_contrast() {
    for (const bool removable : {false, true}) for (const bool proposals : {false, true})
        for (const bool competing : {false, true}) for (int change = 0; change != 13; ++change) {
            World world;
            world.view->units.front().health = ai::real(1);
            auto enemy = world.view->units.front(); enemy.id = 11; enemy.owner = 1;
            world.view->units.push_back(enemy);
            if (change == 12) {
                auto stronger = world.host->setup.content.types.front(); stronger.type_id = 2;
                stronger.name = "STRONGER"; stronger.combat_power = ai::real(2000);
                world.host->setup.content.types.push_back(stronger);
                world.host->types.clear(); world.host->types_by_name.clear();
                for (const auto& type : world.host->setup.content.types) {
                    world.host->types.emplace(type.type_id, &type);
                    world.host->types_by_name.emplace(type.name, &type);
                }
                world.view->units.back().type = 2;
            }
            const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
            auto equations = ai::EquationSet::parse({{"contrast.xml", "<Root><Desire>50</Desire><Positive>1</Positive></Root>"}}, converters);
            expect(static_cast<bool>(equations), "GS-22: maintenance equations load");
            if (!equations) return;
            ai::AiData data; data.equations = std::move(equations).value();
            ai::PlanDef definition; definition.name = "HELD";
            definition.min_contrast = definition.max_contrast = ai::real(1);
            definition.ignore_target = change == 4;
            definition.magic = change == 8;
            ai::Engine engine(world.host, std::move(data), {definition});
            ai::EngineContractAccess::target_fixture(engine, 1, 11);
            ai::GoalType goal; goal.application = {"ENEMY_UNIT"}; goal.category = "HIGH";
            ai::GoalType competitor; competitor.application = {"GLOBAL"}; competitor.category = "HIGH";
            auto& player = ai::EngineContractAccess::active_desire_fixture(engine, goal, competitor, removable, proposals);
            player.difficulty.space_contrast_multiplier = ai::real(1);
            ai::EngineContractAccess::contrast_fixture(engine, player);
            if (proposals && competing) {
                player.proposed.front().desire = ai::real(200);
                for (std::size_t index = 2; index <= 3; ++index) {
                    auto function = player.functions[1]; function.goal_name += std::to_string(index);
                    player.functions.push_back(std::move(function));
                    ai::Goal candidate; candidate.id = index + 1; candidate.function = index;
                    candidate.desire = ai::real(202 - static_cast<std::int64_t>(index));
                    player.proposed.push_back(candidate);
                }
            }
            auto& selected = *player.active.front().potential;
            selected.target_contrast = {{0, ai::real(1000)}};
            selected.current_contrast = {{0, ai::real(0)}};
            if (change == 1 || change == 4 || change == 5 || change == 6 || change == 8)
                world.view->units.front().health = (ai::real(1) / ai::real(4));
            if (change == 2) player.difficulty.space_contrast_multiplier = ai::real(2);
            if (change == 3) player.reserved[10] = 99;
            if (change == 5) selected.target_contrast_disabled = true;
            if (change == 6) {
                auto spare = world.view->units.front(); spare.id = 12; spare.health = ai::real(1);
                world.view->units.push_back(spare);
            }
            if (change == 7) world.view->units.erase(world.view->units.begin());
            // PL-30: the difficulty multiplier scales the category entries, not the total, so change 2 tests it on one.
            if (change == 2 || change == 9 || change == 10) {
                world.host->contrast_order = {2};
                world.host->contrast[2] = {{2, {}, (ai::real(1) / ai::real(change == 9 ? 1 : 2))}};
                selected.contrast_indices = {1};
            }
            if (change == 11) world.view->units.pop_back();
            auth::ModuleManifest modules;
            expect(modules.add("HELD.LUA", "function Hold() Sleep(120) end\n").has_value(), "GS-22: held module loads");
            auto scripts = auth::ScriptScheduler::create({}, std::move(modules));
            if (!scripts) { expect(false, "GS-22: scheduler starts"); return; }
            expect(scripts.value().create_instance(1, "HELD.LUA").has_value(), "GS-22: held instance starts");
            std::uint64_t sequence = 0;
            ai::EngineContractAccess::bind_scripts(engine, scripts.value(), sequence);
            ai::EngineContractAccess::set_selection_seed(engine, 2, 12345);
            const bool valid = change == 0 || change == 4 || change == 5 || change == 7 || change == 8 || change == 9;
            if (change != 8) {
                expect(ai::EngineContractAccess::contrast(engine, player) == valid,
                    "GS-22: live health, difficulty and reservations revalidate the retained allocation");
                expect(selected.units == std::vector<tactical::TypeId>{1}
                    && selected.freestore == std::vector<eawr::sim::EntityId>{10}
                    && ai::EngineContractAccess::selection_seed(engine, 2) == 12345,
                    "GS-22: recheck neither borrows a spare unit nor draws random numbers");
                // A direct failed test is sticky; reset only to exercise the pass's call.
                selected.valid = true;
            }
            ai::EngineContractAccess::maintain(engine, player);
            const bool replaced = proposals && competing && removable && valid && change != 8;
            const bool tested_magic = proposals && competing && removable && change == 8;
            const bool retained = valid && !replaced && !tested_magic;
            expect((engine.plan(1) != nullptr) == retained && (engine.taskforce(1) != nullptr) == retained,
                "GS-22/31: failed contrast removes a running force even when protected or without proposals");
            expect(static_cast<bool>(scripts.value().thread_slots(1)) == retained,
                "GS-22: abandonment removes the associated script");
            if (!retained) {
                const auto& records = engine.records();
                expect(std::any_of(records.begin(), records.end(), [&](const auto& row) {
                    return row.plan == "HELD" && row.event == "maintenance_end"
                        && row.detail == (replaced ? "replacement" : "target_contrast");
                }), "GS-22/31: cullable failure and replacement have distinct end reasons");
                expect(std::any_of(records.begin(), records.end(), [](const auto& row) {
                    return row.plan == "HELD" && row.event == "abandoned";
                }), "GS-22: maintenance drops report abandonment");
            }
            if (!retained) expect(!player.assigned.contains(10) && (!player.reserved.contains(10) || player.reserved.at(10) == 99),
                "GS-22: abandoned goal releases its units and reservations");
        }
}


// #10602: a human who takes the faction back from its AI leaves nothing of the AI's running; a faction the AI still has keeps it.
void taken_controller_release() {
    namespace t = eawr::sim::tactical;
    for (const bool returned : {false, true}) {
        t::TacticalSetup setup;
        setup.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 2, t::player_flag_commandable}};
        t::EconomyRules economy;
        economy.campaign = true;
        for (const auto owner : {1U, 2U}) {
            t::EconomyPlayer account;
            account.player = owner; account.credit_cap = eawr::sim::math::Fixed{}; account.population_cap = 20;
            account.ai = owner == 2;
            economy.players.push_back(account);
        }
        setup.first_free_entity_id = 12;
        setup.campaign.emplace(); setup.campaign->players = economy.players;
        // Seat 2 dropped out of faction 2, whose AI seat 3 took over; or it is back.
        setup.controllers.emplace();
        setup.controllers->factions = {{1, t::FactionController::humans},
            {2, returned ? t::FactionController::humans : t::FactionController::ai}};
        setup.controllers->seats = {{{1}, 1, eawr::sim::SeatKind::human, true}, {{2}, 2, eawr::sim::SeatKind::human, returned},
            {{3}, 2, eawr::sim::SeatKind::ai, !returned}};
        auto made = t::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, {}, economy);
        expect(made.has_value(), "#10602: a session with a controller policy creates");
        if (!made) { std::cerr << made.error().message << '\n'; return; }
        World world;
        world.host->snapshot = made.value().snapshot();
        ai::PlanDef definition; definition.name = "HELD";
        ai::Engine engine(world.host, ai::AiData{}, {definition});
        ai::EngineContractAccess::target_fixture(engine, 1, 11);
        ai::GoalType goal; goal.application = {"ENEMY_UNIT"}; goal.category = "HIGH";
        ai::GoalType competitor; competitor.application = {"GLOBAL"}; competitor.category = "HIGH";
        auto& player = ai::EngineContractAccess::active_desire_fixture(engine, goal, competitor, false, true);
        ai::EngineContractAccess::contrast_fixture(engine, player);
        auth::ModuleManifest modules;
        expect(modules.add("HELD.LUA", "function Hold() Sleep(120) end\n").has_value(), "#10602: held module loads");
        auto scripts = auth::ScriptScheduler::create({}, std::move(modules));
        if (!scripts) { expect(false, "#10602: scheduler starts"); return; }
        expect(scripts.value().create_instance(1, "HELD.LUA").has_value(), "#10602: held instance starts");
        std::uint64_t sequence = 0;
        ai::EngineContractAccess::bind_scripts(engine, scripts.value(), sequence);
        ai::EngineContractAccess::release_taken_controller(engine, player, scripts.value());
        const bool kept = engine.plan(1) != nullptr && engine.taskforce(1) != nullptr
            && static_cast<bool>(scripts.value().thread_slots(1)) && player.assigned.contains(10)
            && !player.active.empty() && !player.proposed.empty();
        const bool released = engine.plan(1) == nullptr && engine.taskforce(1) == nullptr
            && !scripts.value().thread_slots(1) && !player.assigned.contains(10)
            && player.active.empty() && player.proposed.empty();
        expect(returned ? released : kept, returned ? "#10602: a returned player's AI plans are released"
            : "#10602: the AI keeps its plans while it has the faction");
    }
}

void running_reservation_contrast() {
    for (const bool pooled : {false, true}) for (int ownership = 0; ownership != 3; ++ownership) {
        World world; world.view->units.front().health = ai::real(1);
        auto mode = std::make_shared<ModeWorld>(); mode->mode = "SPACE";
        mode->provide_account = true; mode->reservation_account.pool_tokens = {77};
        mode->reservation_pads.emplace(88, tactical::PadState{});
        world.host->ai_world = mode;
        ai::PlanDef definition; definition.name = "HELD"; definition.ignore_target = true;
        ai::Engine engine(world.host, {}, {definition});
        ai::GoalType goal; goal.category = "HIGH";
        auto& player = ai::EngineContractAccess::active_desire_fixture(engine, goal, goal, true, false);
        ai::EngineContractAccess::contrast_fixture(engine, player);
        auto& allocation = *player.active.front().potential;
        allocation.freestore = {0}; allocation.sources = {static_cast<std::uint8_t>(pooled ? 1 : 2)};
        allocation.pool_tokens = {77}; allocation.producers = {88};
        if (pooled) {
            if (ownership != 0) player.reserved_pool_tokens[77] = ownership == 1 ? 1 : 99;
        } else {
            ai::EngineContractAccess::retain_pad(engine, 88);
            if (ownership != 0) ai::EngineContractAccess::reserve_pad(engine, 88, ownership == 1 ? 2 : 1, 1);
        }
        expect(ai::EngineContractAccess::contrast(engine, player) == (ownership == 1),
            "GS-22: live pool and pad allocations require their own reservation even with ignored contrast");
        allocation.valid = true;
        if (pooled) mode->reservation_account.pool_tokens.clear();
        else ai::EngineContractAccess::release_retained_pad(engine);
        expect(ai::EngineContractAccess::contrast(engine, player),
            "GS-22: consumed pool tokens and released pad allocations are no longer tested");
    }
}


// Selection reserves reinforcements before Lua necessarily calls Produce_Force.
// Every retirement stage must leave the pool usable and native state restorable.
void retiring_pool_reservations() {
    std::map<std::pair<unsigned, bool>, std::vector<std::uint8_t>> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) for (unsigned stage = 0; stage < 6; ++stage)
        for (const bool abandoned : {false, true}) {
            std::cout << "POOL-RETIREMENT workers=" << workers << " stage=" << stage << " abandoned=" << abandoned << '\n';
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto host = std::make_shared<ai::Host>();
            auto mode = std::make_shared<ModeWorld>(); mode->mode = "SPACE"; mode->frame = 1;
            mode->provide_account = true;
            mode->reservation_account.pool = {1, 1, 1}; mode->reservation_account.pool_tokens = {77, 78, 88};
            tactical::Player account_owner; account_owner.player_id = 2;
            mode->reservation_players.push_back(account_owner);
            host->ai_world = mode; host->view = mode->view();
            host->setup.players = {{2, "SYNTHETIC", false, true, "POOL"}};
            host->players.emplace(2, &host->setup.players.front());
            foc::AiType unit; unit.type_id = 1; unit.name = "POOL_UNIT";
            auto production = unit; production.type_id = 2; production.name = "PRODUCTION_UNIT";
            host->setup.content.types = {unit, production};
            for (const auto& type : host->setup.content.types) host->types.emplace(type.type_id, &type);
            const auto make_engine = [&]() {
                ai::AiData data;
                const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
                auto equations = ai::EquationSet::parse({{"pool.xml", "<Root><Zero>0</Zero></Root>"}}, converters);
                if (!equations) throw std::runtime_error("pool retirement fixture equations failed");
                data.equations = std::move(equations).value();
                ai::GoalType goal; goal.name = "POOL"; goal.mode = "SPACE"; goal.application = {"GLOBAL"};
                data.goals.emplace(goal.name, goal); data.function_sets["POOL"] = {{"POOL", "Zero"}};
                ai::PlayerType type; type.name = "POOL"; type.function_sets = {"POOL"}; data.players.emplace(type.name, type);
                ai::PlanDef plan; plan.name = "POOL"; plan.module = "POOL.LUA"; plan.goals = {"POOL"};
                plan.taskforces.push_back({"Main", {{1, 3, 0, false, {1, 2}}}, false, true, {}, 1});
                return std::make_unique<ai::Engine>(host, std::move(data), std::vector<ai::PlanDef>{plan});
            };
            auth::ModuleManifest modules;
            expect(modules.add("POOL.LUA", stage == 3 ? "function Base_Definitions() end"
                : "function Base_Definitions() end function Main_Thread() coroutine.yield(true) end").has_value(),
                "pool retirement fixture module loads");
            auto scripts = auth::ScriptScheduler::create({}, std::move(modules));
            auto engine = make_engine(); std::uint64_t sequence{};
            expect(scripts && engine->before_service(*mode, scripts.value(), sequence, &executor), "pool retirement owner initializes");
            if (!scripts) return;
            auto& player = ai::EngineContractAccess::checked_player(*engine, 2);
            const auto tokens = stage == 5 ? std::vector<std::uint64_t>{77} : std::vector<std::uint64_t>{77, 78};
            auto& goal = ai::EngineContractAccess::pool_goal(*engine, player, tokens, true, stage == 4);
            const auto attached = ai::EngineContractAccess::attach(*engine, player, goal, scripts.value(), sequence);
            expect(attached.has_value(), "selected pool goal attaches through production");
            if (!attached) return;
            const auto* plan = engine->plan(goal.plan);
            expect(plan && plan->taskforces.size() == (stage == 3 ? 0U : 1U), "missing thread drops its selected TaskForce");
            const auto other_goal = ai::EngineContractAccess::pool_goal(*engine, player, {88}, false).id;
            player.reserved_pool[2] = 9;
            if (stage == 4) player.reserved_pool_tokens.at(77) = other_goal;
            if (stage == 1 || stage == 2 || stage == 5) {
                auth::ServiceReport report; report.tick = 1;
                auth::ScriptCommand command; command.issuer = plan->instance; command.sequence = 7;
                command.verb = std::string(ai::verb_ai);
                command.arguments = {auth::Value::text("produce"), auth::Value{auth::Handle{ai::handle_taskforce, plan->taskforces.front()}}};
                report.commands.push_back(std::move(command));
                expect(engine->after_service(report).has_value() && player.tasks.size() == tokens.size(),
                    "Produce_Force transfers selected tokens to pending build tasks");
                if (stage != 1) {
                    ai::EngineContractAccess::service(*engine, player, 1);
                    expect(engine->taskforce(plan->taskforces.front())->pooled.size() == tokens.size(),
                        "execution transfers pending tokens to the TaskForce pool");
                }
            }
            if (stage == 5) {
                auto view = std::make_shared<ai::WorldView>();
                ai::ViewUnit arrived; arrived.id = 10; arrived.type = 1; arrived.owner = 2;
                arrived.purchase_token = 77; arrived.purchase_type = 1; view->units.push_back(arrived);
                mode->world_view = view; host->view = view;
                mode->reservation_account.pool = {1}; mode->reservation_account.pool_tokens = {88};
                ai::EngineContractAccess::await_pool_arrival(*engine, player, goal.plan);
                ai::EngineContractAccess::reinforce_service(*engine, player, 1);
                expect(!player.reserved_pool_tokens.contains(77) && player.reserved_pool.at(1) == 1
                    && engine->taskforce(plan->taskforces.front())->units == std::vector<eawr::sim::EntityId>{10},
                    "reinforcement arrival consumes and releases its token before retirement");
            }
            for (auto event : ai::EngineContractAccess::take_attachment_events(*engine))
                expect(scripts.value().submit_event(std::move(event)).has_value(), "pool retirement attachment events publish");
            auto barrier = scripts.value().service(executor);
            expect(barrier.has_value(), "pool retirement reaches a completed script barrier");
            if (barrier) expect(engine->after_service(barrier.value()).has_value(), "pool retirement script results commit");
            const std::string identity(64, 'a');
            // WTA-24: locked units are saved and restored with the engine. One lock still waits for its order, one is bound to it.
            player.order_locks.emplace(10, ai::OrderLock{0, false, 0});
            player.order_locks.emplace(11, ai::OrderLock{0, true, 1});
            player.order_locks.emplace(9999, ai::OrderLock{});
            expect(!engine->save_tactical_native(identity, scripts.value()).has_value(),
                "WTA-24: a lock on a unit the world has not created is refused at save");
            player.order_locks.erase(9999);
            const auto reserved = engine->save_tactical_native(identity, scripts.value());
            expect(reserved.has_value(), "reserved live goal has valid native state");
            if (!reserved) { std::cerr << reserved.error().message << '\n'; continue; }
            auto resumed = make_engine();
            const auto loaded = resumed->restore_tactical_native(reserved.value(), identity, scripts.value());
            expect(loaded.has_value(), "reserved goal restores before retirement");
            if (!loaded) { std::cerr << loaded.error().message << '\n'; continue; }
            {
                const auto& restored_locks = ai::EngineContractAccess::checked_player(*resumed, 2).order_locks;
                expect(restored_locks.size() == 2 && restored_locks.count(10) == 1 && restored_locks.count(11) == 1
                    && !restored_locks.at(10).bound && restored_locks.at(11).bound && restored_locks.at(11).issued == 1,
                    "WTA-24: the locks survive a save and restore");
            }
            const auto checkpoint = resumed->save_tactical_native(identity, scripts.value());
            expect(checkpoint && checkpoint.value() == reserved.value(), "reserved goal round-trips before retirement");
            auto& retiring = ai::EngineContractAccess::checked_player(*resumed, 2);
            ai::EngineContractAccess::retire_pool_goal(*resumed, retiring, scripts.value(), abandoned);
            const bool transferred = stage == 4;
            expect(retiring.reserved_pool_tokens.size() == (transferred ? 2U : 1U)
                && retiring.reserved_pool_tokens.at(88) == other_goal && retiring.reserved_pool.at(1) == (transferred ? 2U : 1U)
                && (!transferred || retiring.reserved_pool_tokens.at(77) == other_goal),
                "retirement releases every owned token once and preserves a reassigned token's new owner");
            expect(retiring.reserved_pool.at(2) == 9, "new production does not release a pool reservation of its type");
            expect(retiring.tasks.empty(), "retirement removes pending and completed build tasks");
            const auto saved = resumed->save_tactical_native(identity, scripts.value());
            expect(saved.has_value(), "retired goal leaves no orphan pool reservation in native state");
            if (!saved) { std::cerr << saved.error().message << '\n'; continue; }
            auto restored = make_engine();
            expect(restored->restore_tactical_native(saved.value(), identity, scripts.value()).has_value(), "pool retirement state restores");
            const auto roundtrip = restored->save_tactical_native(identity, scripts.value());
            expect(roundtrip && roundtrip.value() == saved.value(), "pool retirement native bytes round-trip canonically");
            auto& baseline = reference[{stage, abandoned}];
            if (baseline.empty()) baseline = saved.value();
            else expect(baseline == saved.value(), "pool retirement native bytes agree on 1/2/4/8 workers");
        }
}


void active_tactical_desire() {
    for (const bool positive : {false, true}) for (const bool removable : {false, true})
        for (const bool proposals : {false, true}) {
            World world;
            world.view->units.front().health = ai::real(positive ? 1 : 0);
            const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> {
                return std::nullopt;
            };
            auto equations = ai::EquationSet::parse({{"maintenance.xml", "<Root>"
                "<Desire>50 * (Variable_Target.Health > 0.5)</Desire><Positive>1</Positive></Root>"}}, converters);
            expect(static_cast<bool>(equations), "GS-30: active desire equations load");
            if (!equations) return;
            ai::AiData data; data.equations = std::move(equations).value();
            ai::PlanDef definition; definition.name = "HELD";
            ai::Engine engine(world.host, std::move(data), {definition});
            ai::EngineContractAccess::target_fixture(engine, 1, 10);
            ai::GoalType goal; goal.application = {"FRIENDLY_UNIT"}; goal.category = "HIGH";
            ai::GoalType competitor; competitor.application = {"GLOBAL"}; competitor.category = "HIGH";
            auto& player = ai::EngineContractAccess::active_desire_fixture(engine, goal, competitor, removable, proposals);
            auth::ModuleManifest modules;
            expect(modules.add("HELD.LUA", "function Hold() Sleep(120) end\n").has_value(), "GS-31: held module loads");
            auto scripts = auth::ScriptScheduler::create({}, std::move(modules));
            expect(static_cast<bool>(scripts), "GS-31: held scheduler starts");
            if (!scripts) return;
            expect(scripts.value().create_instance(1, "HELD.LUA").has_value(), "GS-31: held instance starts");
            std::uint64_t sequence = 0;
            ai::EngineContractAccess::bind_scripts(engine, scripts.value(), sequence);
            ai::EngineContractAccess::maintain(engine, player);
            const auto found = std::find_if(player.active.begin(), player.active.end(), [](const auto& entry) { return entry.id == 1; });
            const bool retained = positive || !removable;
            expect((found != player.active.end()) == retained && (engine.plan(1) != nullptr) == retained,
                "GS-31: zero-desire trimming honors removability with and without proposals");
            if (found != player.active.end()) expect(found->desire == ai::real(positive ? 50 : 0) && !found->finished,
                "GS-30: tactical active desire uses current target state without finishing a protected plan");
            expect(static_cast<bool>(scripts.value().thread_slots(1)) == retained,
                "GS-31: abandonment removes the plan script while protected plans keep their instance");
        }
}


void active_tactical_preference() {
    for (const std::string raw : {"0.01", "0.02", "10", "40"}) {
        World world;
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> {
            return std::nullopt;
        };
        auto equations = ai::EquationSet::parse({{"preference.xml", "<Root><Desire>" + raw
            + "</Desire><Positive>1</Positive></Root>"}}, converters);
        expect(static_cast<bool>(equations), "GS-31: preference equations load");
        if (!equations) return;
        ai::AiData data; data.equations = std::move(equations).value();
        ai::PlanDef definition; definition.name = "HELD";
        ai::Engine engine(world.host, std::move(data), {definition});
        ai::EngineContractAccess::target_fixture(engine, 1, 10);
        ai::GoalType goal; goal.application = {"FRIENDLY_UNIT"}; goal.category = "HIGH";
        ai::GoalType competitor; competitor.application = {"FRIENDLY_UNIT"}; competitor.category = "HIGH";
        competitor.is_like = {"RETAINED"};
        auto& player = ai::EngineContractAccess::active_desire_fixture(engine, goal, competitor, true, true);
        goal.per_failure_desire_adjust = goal.per_activation_failure_desire_adjust = ai::real(-50);
        player.goal_outcomes[{"RETAINED", 1}].entries.emplace_back(false, 10000);
        player.activations[{"RETAINED", 1}].entries.emplace_back(false, 10000);
        player.proposed.front().target = 1;
        player.proposed.front().desire = raw == "40" ? ai::real(41) : raw == "10" ? ai::real(11) : ai::real(1) / ai::real(2);
        auth::ModuleManifest modules;
        expect(modules.add("HELD.LUA", "function Hold() Sleep(120) end\n").has_value(), "GS-31: preference module loads");
        auto scripts = auth::ScriptScheduler::create({}, std::move(modules));
        expect(static_cast<bool>(scripts), "GS-31: preference scheduler starts");
        if (!scripts) return;
        expect(scripts.value().create_instance(1, "HELD.LUA").has_value(), "GS-31: preference instance starts");
        std::uint64_t sequence = 0;
        ai::EngineContractAccess::bind_scripts(engine, scripts.value(), sequence);
        ai::EngineContractAccess::maintain(engine, player);
        const bool retained = raw == "0.02" || raw == "10";
        expect(player.active.size() == 1 && player.active.front().id == (retained ? 1U : 2U)
            && (engine.plan(1) != nullptr) == retained,
            "GS-31: active preference prevents nearby like-goal replacement only inside its open bounds");
        if (retained) expect(player.active.front().desire == ai::to_single(ai::real(raw == "10" ? 10 : 2) / ai::real(raw == "10" ? 1 : 100)),
            "GS-30: tactical active reevaluation does not reapply proposal failure adjustments");
    }
}


// PL-21/GS-31: a unit another goal holds stays in the free store, only marked. A goal's proposal is selected with it; its
// activation check sees it only once the maintenance pass has released the holder, and the holder then fails its own check.
void released_reservations() {
    for (const bool running : {false, true}) {
        World world;
        ai::TeamDef team; team.types = {1}; team.min_count = 1; team.max_count = 1;
        ai::TaskForceDef force; force.teams = {team};
        ai::PlanDef plan; plan.ignore_target = true; plan.taskforces.push_back(std::move(force));
        ai::Engine engine(world.host, {}, {plan});
        auto& player = ai::EngineContractAccess::add_player(engine, 2);
        if (running) {
            ai::TaskForce held; held.id = 5; held.plan = 9; held.units = {10};
            player.taskforces.emplace(5, held);
            ai::Plan other; other.id = 9; other.goal = 99; other.player = 2;
            player.running.emplace(9, other);
            player.assigned[10] = 5;
        } else {
            player.reserved[10] = 99;
        }
        ai::PotentialPlan activation, proposal;
        expect(!ai::EngineContractAccess::selection(engine, player, activation, 7),
            "PL-21: an activation check leaves out a unit another goal holds");
        expect(ai::EngineContractAccess::proposal_selection(engine, player, proposal, 7)
                && proposal.freestore == std::vector<eawr::sim::EntityId>{10},
            "PL-21: a proposal is selected with a unit another goal reserves or runs");
    }
    for (const bool holder_kept : {false, true}) {
        World world;
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> {
            return std::nullopt;
        };
        auto equations = ai::EquationSet::parse({{"release.xml", std::string("<Root><Desire>")
            + (holder_kept ? "50" : "0.001") + "</Desire><Positive>1</Positive></Root>"}}, converters);
        expect(static_cast<bool>(equations), "GS-31: release equations load");
        if (!equations) return;
        ai::AiData data; data.equations = std::move(equations).value();
        ai::PlanDef held; held.name = "HELD";
        ai::TeamDef team; team.types = {1}; team.min_count = 1; team.max_count = 1;
        ai::TaskForceDef force; force.teams = {team};
        ai::PlanDef claim; claim.name = "CLAIM"; claim.ignore_target = true; claim.taskforces.push_back(std::move(force));
        ai::Engine engine(world.host, std::move(data), {held, claim});
        ai::EngineContractAccess::target_fixture(engine, 1, 10);
        ai::GoalType goal; goal.application = {"FRIENDLY_UNIT"}; goal.category = "HIGH";
        ai::GoalType competitor; competitor.application = {"GLOBAL"}; competitor.category = "HIGH";
        goal.activation_tracking_duration = competitor.activation_tracking_duration = ai::real(60);
        auto& player = ai::EngineContractAccess::active_desire_fixture(engine, goal, competitor, true, true);
        player.difficulty.space_contrast_multiplier = ai::real(1);
        ai::EngineContractAccess::contrast_fixture(engine, player);
        auto& retained = *player.active.front().potential;
        retained.target_contrast = {{0, ai::real(1000)}};
        retained.current_contrast = {{0, ai::real(0)}};
        // The candidate needs the one SHIP the running goal holds.
        ai::PotentialPlan wanted; wanted.plan = 1; wanted.valid = true;
        player.proposed.front().potential = wanted;
        auth::ModuleManifest modules;
        expect(modules.add("HELD.LUA", "function Hold() Sleep(120) end\n").has_value(), "GS-31: release module loads");
        auto scripts = auth::ScriptScheduler::create({}, std::move(modules));
        if (!scripts) { expect(false, "GS-31: release scheduler starts"); return; }
        expect(scripts.value().create_instance(1, "HELD.LUA").has_value(), "GS-31: release instance starts");
        std::uint64_t sequence = 0;
        ai::EngineContractAccess::bind_scripts(engine, scripts.value(), sequence);
        ai::EngineContractAccess::maintain(engine, player);
        const auto active = [&](std::uint64_t id) {
            return std::any_of(player.active.begin(), player.active.end(), [&](const auto& entry) { return entry.id == id; });
        };
        const auto failures = [&](const std::string& name, std::uint64_t target) {
            const auto found = player.activations.find({name, target});
            return found == player.activations.end() ? 0 : std::count_if(found->second.entries.begin(), found->second.entries.end(),
                [](const auto& entry) { return !entry.first; });
        };
        if (holder_kept) {
            expect(active(1) && engine.plan(1) != nullptr && player.assigned.contains(10) && player.reserved.at(10) == 1,
                "GS-31: a goal kept above the candidates takes its units back first");
            expect(!active(2) && failures("COMPETITOR", 0) == 2,
                "GS-31: the candidate then fails its activation check on the kept goal's unit, in pass 1 and in pass 2");
        } else {
            expect(active(2) && player.reserved.at(10) == 2,
                "GS-31: a higher candidate's activation claims a unit of a released, lower goal");
            expect(!active(1) && engine.plan(1) == nullptr && !player.assigned.contains(10),
                "GS-31: the released goal that lost its unit ends and frees its TaskForce");
            expect(failures("RETAINED", 1) == 2,
                "GS-31: losing the unit is an activation failure in pass 1 and again in pass 2");
        }
    }
}

void initial_goal_budget() {
    World world;
    ai::Engine engine(world.host, ai::AiData{}, {});
    ai::GoalType global;
    global.application = {"GLOBAL"};
    ai::PlayerAi player;
    player.functions.resize(151);
    for (auto& function : player.functions) function.goal = &global;
    ai::EngineContractAccess::initialize_goals(engine, player);
    expect(player.per_frame == 2 && player.nontrivial == 151,
        "GS-05: an empty target list estimates one target, rounds 151 evaluations up and starts the pass's count there");
    ai::EngineContractAccess::goals(engine, player);
    expect(player.next_function == 2 && player.nontrivial == 153
        && ai::EngineContractAccess::maintenances(engine) == 0,
        "GS-05: the first proposal service consumes the initialized budget and counts on from the estimate");
    for (int frame = 1; frame < 76; ++frame) ai::EngineContractAccess::goals(engine, player);
    expect(ai::EngineContractAccess::maintenances(engine) == 1 && player.nontrivial == 0 && player.per_frame == 3,
        "GS-05: the first maintenance budgets the estimate plus the pass (302) and resets its accumulator");
    for (int frame = 0; frame < 51; ++frame) ai::EngineContractAccess::goals(engine, player);
    expect(ai::EngineContractAccess::maintenances(engine) == 2 && player.nontrivial == 0 && player.per_frame == 2,
        "GS-05: the second pass takes 51 services at 3 and its maintenance budgets its own 151 evaluations");

    ai::PlayerAi sparse;
    sparse.targets.resize(151);
    sparse.functions.resize(1);
    sparse.functions.front().goal = &global;
    ai::EngineContractAccess::initialize_goals(engine, sparse);
    expect(sparse.per_frame == 2, "GS-05: initialization estimates targets times functions before applicability");
    ai::EngineContractAccess::goals(engine, sparse);
    expect(sparse.per_frame == 2 && ai::EngineContractAccess::maintenances(engine) == 3,
        "GS-05: the first maintenance counts the estimate with the one global evaluation (152)");
    ai::EngineContractAccess::goals(engine, sparse);
    expect(sparse.per_frame == 1 && ai::EngineContractAccess::maintenances(engine) == 4,
        "GS-05: later budgets use the actual one global evaluation, not the initial estimate");
    sparse.targets.resize(150);
    ai::EngineContractAccess::initialize_goals(engine, sparse);
    expect(sparse.per_frame == 1, "GS-05: an exact five-second evaluation budget does not round up");
    sparse.functions.clear();
    ai::EngineContractAccess::initialize_goals(engine, sparse);
    expect(sparse.per_frame == 1, "GS-05: no goal functions still leaves a positive service budget");

    world.host->setup.players.resize(8);
    world.host->setup.players.front() = foc::AiPlayer{1, "REBEL", false, false, "", true};
    for (std::size_t index = 1; index < 8; ++index) {
        world.host->setup.players[index] = foc::AiPlayer{static_cast<eawr::sim::tactical::PlayerId>(index + 1),
            index == 2 ? "UNDERWORLD" : "EMPIRE", index == 7, index <= 2, ""};
    }
    sparse.targets.resize(2000);
    sparse.functions.resize(1);
    ai::EngineContractAccess::initialize_goals(engine, sparse);
    expect(sparse.per_frame == 3,
        "GS-05: two AI and five non-playable faction players cap at rounded 20/7 with one human");
    world.host->setup.players.resize(5);
    ai::EngineContractAccess::initialize_goals(engine, sparse);
    expect(sparse.per_frame == 5,
        "GS-05: three-faction FFA with Empire/Underworld AI and two faction players counts only the human");
}


// PE-06: a human seat with an AI player type gets the same choice at the same service, without an engine player. It outlives a
// later alliance, the enemy's losses and a load into the changed battle; only a battle with such a seat saves anything for it.
void seat_enemy_chosen_once() {
    auto world = std::make_shared<ModeWorld>(); world->mode = "SPACE";
    const auto host_of = [&](const bool profile) {
        auto made = std::make_shared<ai::Host>();
        made->ai_world = world;
        made->setup.journal = std::make_shared<foc::AiJournal>();
        made->setup.players = {{1, "FIRST", false, false, ""}, {2, "SECOND", false, false, ""}, {3, "THIRD", false, false, ""}};
        made->setup.players[1].human = true;
        made->setup.players[1].profile = profile;
        for (const auto& entry : made->setup.players) made->players.emplace(entry.player, &entry);
        return made;
    };
    const auto show = [&](const std::uint64_t frame, const tactical::TeamId first_team, const tactical::PlayerId owner) {
        world->frame = frame;
        auto view = std::make_shared<ai::WorldView>(); view->tick = frame;
        view->players = {foc::detail::ViewPlayer{1, first_team, 0}, foc::detail::ViewPlayer{2, 2, 1}, foc::detail::ViewPlayer{3, 3, 2}};
        for (const auto& [id, holder] : {std::pair{20U, owner}, {21U, tactical::PlayerId{2}}}) {
            ai::ViewUnit unit; unit.id = id; unit.type = 1; unit.owner = holder; view->units.push_back(unit);
        }
        world->world_view = std::move(view);
    };
    const std::string identity(64, 'a');
    const eawr::sim::InlineExecutor executor;
    std::vector<std::uint8_t> with, without;
    for (const bool profile : {true, false}) {
        auto host = host_of(profile);
        ai::Engine served(host, ai::AiData{}, std::vector<ai::PlanDef>{});
        auto scripts = auth::ScriptScheduler::create({}, {});
        std::uint64_t sequence{};
        expect(served.kept_enemy(2) == nullptr, "PE-06: no choice before the first service");
        for (std::uint64_t frame = 1; frame <= 2; ++frame) {
            show(frame, frame == 1 ? 1 : 2, frame == 1 ? 1 : 3); // then player 1 is an ally without objects, and player 3 owns one
            host->ai_suspended = frame == 1;
            expect(served.before_service(*world, scripts.value(), sequence).has_value() && scripts.value().service(executor).has_value(),
                "PE-06: the battle services");
            const auto* kept = served.kept_enemy(2);
            expect(profile ? kept && *kept == 1U : kept == nullptr, "PE-06: the seat's first choice stands; a human without a type has none");
        }
        expect(!served.has_ai_player(2) && !host->ai(2) && served.kept_enemy(1) == nullptr, "PE-06: the seat is no computer player");
        const auto state = served.save_tactical_native(identity, scripts.value());
        expect(state.has_value(), "PE-06: the battle saves");
        if (!state) return;
        (profile ? with : without) = state.value();
        if (profile) {
            auto rebuilt = host_of(true);
            rebuilt->view = world->world_view;
            ai::Engine loaded(rebuilt, ai::AiData{}, std::vector<ai::PlanDef>{});
            expect(loaded.restore_tactical_native(with, identity, scripts.value()).has_value(), "PE-06: the seat's choice loads");
            const auto* kept = loaded.kept_enemy(2);
            expect(kept && *kept == 1U, "PE-06: the loaded choice is the one of the battle's start");
            const auto again = loaded.save_tactical_native(identity, scripts.value());
            expect(again && again.value() == with, "PE-06: the loaded battle saves the same bytes");
        } else {
            auto rebuilt = host_of(true);
            rebuilt->view = world->world_view;
            ai::Engine loaded(rebuilt, ai::AiData{}, std::vector<ai::PlanDef>{});
            const auto refused = loaded.restore_tactical_native(without, identity, scripts.value());
            expect(!refused && refused.error().message.find("the campaign now assigns") != std::string::npos,
                "PE-06: a save from before the campaign assigned the human a type is refused by its cause");
        }
    }
    expect(with.size() > without.size() && std::equal(without.begin(), without.end(), with.begin()),
        "PE-06: a battle without such a seat saves none of the added bytes");
}

// PE-06: the enemy is chosen once, by player ID, among hostile non-neutral players that own an object; the campaign
// conflict's attacker or defender replaces the first choice; later alliance changes and losses keep it.
void enemy_chosen_once() {
    World world;
    auto& setup = world.host->setup;
    setup.players = {{1, "REBEL", false, true, ""}, {2, "EMPIRE", false, false, ""},
        {3, "UNDERWORLD", false, false, ""}, {4, "NEUTRAL", true, false, ""}};
    world.host->players.clear();
    for (const auto& player : setup.players) world.host->players.emplace(player.player, &player);
    world.view->players = {foc::detail::ViewPlayer{1, 1, 0}, foc::detail::ViewPlayer{2, 2, 1},
        foc::detail::ViewPlayer{3, 3, 2}, foc::detail::ViewPlayer{4, 4, 3}};
    for (const auto& [id, owner] : {std::pair{11U, 3U}, {12U, 4U}}) {
        ai::ViewUnit unit = world.view->units.front(); unit.id = id; unit.owner = owner;
        world.view->units.push_back(unit);
    }
    ai::Engine engine(world.host, ai::AiData{}, {});
    auto& rebel = ai::EngineContractAccess::add_player(engine, 1);
    const auto human = [&] { return ai::EngineContractAccess::context_of(engine, rebel).human; };
    setup.perception.campaign_game = false;
    expect(human() == 2U, "PE-06: skirmish uses the first non-neutral player without AI");
    setup.perception.campaign_game = true;
    expect(!human(), "PE-06: a campaign battle without a human skips all background factions");
    setup.players[2].human = true;
    expect(human() == 3U, "PE-06: the human seat follows a background faction in ID order");
    setup.players[2].human = false;
    const auto enemy = [&] { return ai::EngineContractAccess::context_of(engine, rebel).enemy; };
    const auto chosen = [&] { ai::EngineContractAccess::choose_enemy(engine, rebel); return enemy(); };
    expect(chosen() == 2U, "PE-06: the first hostile, non-neutral player by ID that owns an object is the enemy");
    world.view->players[1].team = 1;
    expect(enemy() == 2U, "PE-06: an alliance made after the choice keeps the chosen enemy");
    world.view->units.erase(world.view->units.begin());
    expect(enemy() == 2U, "PE-06: an enemy that loses every object stays the enemy");
    expect(chosen() == 3U, "PE-06: an allied player and a player without objects are not chosen");
    world.view->players[1].team = 2;
    world.view->units.insert(world.view->units.begin(), world.view->units.front());
    world.view->units.front().id = 10; world.view->units.front().owner = 2;
    setup.perception.campaign_attacker = 3;
    expect(chosen() == 3U, "PE-06: the conflict's attacker replaces the first choice");
    setup.perception.campaign_attacker.reset();
    setup.perception.campaign_defender = 3;
    expect(chosen() == 3U, "PE-06: the conflict's defender replaces the first choice");
    setup.perception.campaign_defender = 1;
    expect(chosen() == 2U, "PE-06: the AI's own conflict role does not replace the first choice");
    setup.perception.campaign_defender.reset();
    world.view->units.erase(world.view->units.begin(), world.view->units.begin() + 2);
    expect(!chosen().has_value(), "PE-06: a neutral player's objects never make it the enemy");
    {
        ai::ViewUnit unit = world.view->units.front(); unit.id = 13; unit.owner = 2;
        world.view->units.push_back(unit);
    }
    expect(!enemy().has_value(), "PE-06: a hostile object created after an empty choice does not make an enemy");

    const auto opening_host = [](const std::shared_ptr<ModeWorld>& world) {
        auto made = std::make_shared<ai::Host>();
        made->ai_world = world;
        made->setup.journal = std::make_shared<foc::AiJournal>();
        made->setup.players = {{1, "SYNTHETIC", false, true, "OPENING"}, {2, "SYNTHETIC", false, false, ""},
            {3, "SYNTHETIC", false, false, ""}};
        for (const auto& entry : made->setup.players) made->players.emplace(entry.player, &entry);
        return made;
    };
    const auto opening_data = [] {
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
        ai::AiData data;
        data.equations = std::move(ai::EquationSet::parse({{"Opening.xml", "<Root><Positive>2</Positive></Root>"}}, converters)).value();
        ai::PlayerType type; type.name = "OPENING"; type.function_sets = {"OPENING"}; data.players["OPENING"] = type;
        ai::GoalType goal; goal.mode = "SPACE"; goal.application = {"GLOBAL"};
        data.goals["OPENING"] = goal; data.function_sets["OPENING"] = {{"OPENING", "Positive"}};
        return data;
    };
    auto mode = std::make_shared<ModeWorld>(); mode->mode = "SPACE";
    auto host = opening_host(mode);
    ai::Engine served(host, opening_data(), std::vector<ai::PlanDef>{});
    auto scripts = auth::ScriptScheduler::create({}, {});
    std::uint64_t sequence{};
    const eawr::sim::InlineExecutor executor;
    for (mode->frame = 1; mode->frame <= 3; ++mode->frame) {
        auto view = std::make_shared<ai::WorldView>(); view->tick = mode->frame;
        view->players = {foc::detail::ViewPlayer{1, 1, 0}, foc::detail::ViewPlayer{2, static_cast<tactical::TeamId>(mode->frame == 1 ? 2 : 1), 1},
            foc::detail::ViewPlayer{3, 3, 2}};
        for (const auto& [id, owner] : {std::pair{20U, 2U}, {21U, 3U}}) {
            ai::ViewUnit unit; unit.id = id; unit.type = 1; unit.owner = owner; view->units.push_back(unit);
        }
        mode->world_view = std::move(view);
        host->ai_suspended = mode->frame == 1;
        expect(served.before_service(*mode, scripts.value(), sequence).has_value(), "PE-06: the AI services");
        expect(scripts.value().service(executor).has_value(), "PE-06: the scheduler advances with the AI");
        const auto* player = ai::EngineContractAccess::player(served, 1);
        expect(player && player->enemy_chosen && player->enemy == 2U,
            "PE-06: the first service chooses the enemy even while the AI is held, and a later alliance keeps it");
    }
    const std::string identity(64, 'a');
    auto state = served.save_tactical_native(identity, scripts.value());
    expect(static_cast<bool>(state), "PE-06: the AI state saves");
    auto& held = ai::EngineContractAccess::fixture_owner(served, 1);
    ai::EngineContractAccess::choose_enemy(served, held);
    expect(held.enemy == 3U, "PE-06: a choice made now skips the allied player");
    expect(state && served.restore_tactical_native(state.value(), identity, scripts.value()), "PE-06: the AI state restores");
    expect(ai::EngineContractAccess::player(served, 1)->enemy == 2U && ai::EngineContractAccess::player(served, 1)->enemy_chosen,
        "PE-06: the chosen enemy survives a save and restore");
    if (state) {
        auto older = state.value();
        constexpr std::string_view tag = "eawr-tactical-ai-v16";
        const auto at = std::search(older.begin(), older.end(), tag.begin(), tag.end());
        expect(at != older.end(), "PE-06: the AI record carries the v16 tag");
        if (at != older.end()) {
            *(at + static_cast<std::ptrdiff_t>(tag.size()) - 1) = '5';
            expect(!served.restore_tactical_native(older, identity, scripts.value()), "PE-06: a v15 tactical AI record is refused");
        }
    }

    auto bare = std::make_shared<ModeWorld>(); bare->mode = "SPACE";
    auto bare_host = opening_host(bare);
    ai::Engine late(bare_host, opening_data(), std::vector<ai::PlanDef>{});
    auto late_scripts = auth::ScriptScheduler::create({}, {});
    std::uint64_t late_sequence{};
    for (bare->frame = 1; bare->frame <= 3; ++bare->frame) {
        auto view = std::make_shared<ai::WorldView>(); view->tick = bare->frame;
        view->players = {foc::detail::ViewPlayer{1, 1, 0}, foc::detail::ViewPlayer{2, 2, 1}, foc::detail::ViewPlayer{3, 3, 2}};
        if (bare->frame > 1) {
            ai::ViewUnit unit; unit.id = 30; unit.type = 1; unit.owner = 2; view->units.push_back(unit);
        }
        bare->world_view = std::move(view);
        expect(late.before_service(*bare, late_scripts.value(), late_sequence).has_value(), "PE-06: the AI services without objects");
        expect(late_scripts.value().service(executor).has_value(), "PE-06: the scheduler advances with the AI");
        const auto* player = ai::EngineContractAccess::player(late, 1);
        expect(player && player->enemy_chosen && !player->enemy,
            "PE-06: with no hostile object at the first service there is no enemy, and objects created later do not add one");
    }
}


void selection_team_starts() {
    World world;
    auto second = world.host->setup.content.types.front();
    second.type_id = 2;
    second.name = "OTHER_SHIP";
    world.host->setup.content.types.push_back(second);
    world.host->types.clear();
    world.host->types_by_name.clear();
    for (const auto& type : world.host->setup.content.types) {
        world.host->types.emplace(type.type_id, &type);
        world.host->types_by_name.emplace(type.name, &type);
    }
    auto unit = world.view->units.front();
    unit.id = 11;
    unit.type = 2;
    world.view->units.push_back(unit);
    const auto force = [](eawr::sim::tactical::TypeId type) {
        ai::TaskForceDef result;
        ai::TeamDef team;
        team.max_count = 1;
        team.types = {type};
        result.teams.push_back(team);
        return result;
    };
    ai::PlayerAi player;
    player.player = 2;
    ai::PotentialPlan potential;
    ai::PlanDef plan;
    plan.taskforces = {force(1), force(2)};
    ai::Engine singleton(world.host, {}, {plan});
    expect(ai::EngineContractAccess::selection(singleton, player, potential, 12345),
        "PL-22: types with a single eligible team select both available objects");
    expect(potential.taskforce_of_unit == std::vector<std::size_t>{0, 1}
        && player.sync.seed() == 12345,
        "PL-22: distinct single-team types consume no synchronized draw");
    world.view->units.clear();
    ai::Engine empty(world.host, {}, {plan});
    expect(!ai::EngineContractAccess::selection(empty, player, potential, 12345)
        && player.sync.seed() == 12345,
        "PL-22: a multi-team plan without proposals consumes no synchronized draw");
    world.view->units = {unit};
    world.view->units.front().id = 10;
    world.view->units.front().type = 1;
    world.view->units.push_back(unit);
    plan.taskforces = {force(1), force(2), force(1), force(2)};
    ai::Engine independent(world.host, {}, {plan});
    expect(ai::EngineContractAccess::selection(independent, player, potential, 12345),
        "PL-22: types with multiple eligible teams select both available objects");
    expect(potential.taskforce_of_unit == std::vector<std::size_t>{0, 3}
        && player.sync.seed() == 0xa4451d33U && ai::EngineContractAccess::engine_seed(independent) == 0,
        "PL-22: each type draws independently among its own teams before allocation");
    plan.taskforces = {force(1), force(2)};
    plan.ignore_target = true;
    potential = {};
    ai::Engine untargeted(world.host, {}, {plan});
    expect(ai::EngineContractAccess::selection(untargeted, player, potential, 12345)
        && player.sync.seed() != 12345 && ai::EngineContractAccess::engine_seed(untargeted) == 0,
        "GFS-A24: ignore-target contrast weights advance only the selecting player's stream");
}

// #9407, PL-26 (debug build contrast marshaller): with the target contrast met, a type with no contrast value is still
// wanted only when its own need is open. An optional escort team (minimum 0) of a Frigate does not become wanted because
// ANOTHER team (the fighters) still lacks its minimum; a Frigate team with a minimum of 1 is wanted.
void selection_escort_team_needs() {
    World world;
    const auto add_type = [&](eawr::sim::tactical::TypeId id, const char* name, std::uint64_t bits, double power) {
        auto type = world.host->setup.content.types.front();
        type.type_id = id;
        type.name = name;
        type.category_bits = bits;
        type.combat_power = ai::real(power);
        // A Frigate's tech level outweighs a squadron's, so without the per-type need it is picked first.
        type.tech_level = bits == 4 ? 3 : 0;
        world.host->setup.content.types.push_back(type);
    };
    add_type(2, "FIGHTER_SQUADRON", 1, 245);
    add_type(3, "FRIGATE_SHIP", 4, 900);
    add_type(4, "PAD_TARGET", 8, 0);
    world.host->setup.content.categories.emplace("FRIGATE", 4);
    world.host->types.clear();
    world.host->types_by_name.clear();
    for (const auto& type : world.host->setup.content.types) {
        world.host->types.emplace(type.type_id, &type);
        world.host->types_by_name.emplace(type.name, &type);
    }
    const auto make_unit = [&](eawr::sim::EntityId id, eawr::sim::tactical::TypeId type, eawr::sim::tactical::PlayerId owner) {
        auto unit = world.view->units.front();
        unit.id = id;
        unit.type = type;
        unit.owner = owner;
        return unit;
    };
    world.view->units = {make_unit(11, 2, 2), make_unit(12, 3, 2), make_unit(13, 4, 1)};
    const auto force = [](eawr::sim::tactical::TypeId type, std::int32_t minimum, std::int32_t maximum) {
        ai::TaskForceDef result;
        ai::TeamDef team;
        team.min_count = minimum;
        team.max_count = maximum;
        team.types = {type};
        result.teams.push_back(team);
        return result;
    };
    ai::PlayerAi player;
    player.player = 2;
    ai::PlanDef plan;
    plan.max_contrast = ai::real(1);
    plan.min_contrast = ai::real(1);
    plan.taskforces = {force(2, 1, 2), force(3, 0, 1)};
    ai::PotentialPlan optional;
    ai::Engine escort_optional(world.host, {}, {plan});
    expect(ai::EngineContractAccess::selection_on_object(escort_optional, player, optional, 12345, 13),
        "PL-26: a plan whose fighter minimum is met by the free store is valid against an empty target");
    expect(optional.units == std::vector<eawr::sim::tactical::TypeId>{2},
        "PL-26: an optional Frigate team (minimum 0) is not claimed while another team still lacks its minimum");
    plan.taskforces = {force(2, 1, 2), force(3, 1, 1)};
    ai::PotentialPlan required;
    ai::Engine escort_required(world.host, {}, {plan});
    expect(ai::EngineContractAccess::selection_on_object(escort_required, player, required, 12345, 13)
            && required.units.size() == 2,
        "PL-26: a Frigate team with a minimum of 1 is wanted and selected");
}

// PL-26/PL-30/PL-32/PL-33 (debug build contrast marshaller; retail M09 trace): a unit that still covers left category force
// keeps its score after the contrast is met, so a goal on a frigate takes a second frigate while the first leaves force
// uncovered. The total entry is the target's own power (only the category entries carry the scale), so a unit that covers
// a whole category ends the selection, and a damaged free-store unit counts at its health share.
void selection_contrast_cover() {
    World world;
    const auto add_type = [&](eawr::sim::tactical::TypeId id, const char* name, std::uint64_t bits, double power) {
        auto type = world.host->setup.content.types.front();
        type.type_id = id;
        type.name = name;
        type.category_bits = bits;
        type.combat_power = ai::real(power);
        type.tech_level = 0;
        world.host->setup.content.types.push_back(type);
    };
    constexpr std::uint64_t frigate = 4;
    constexpr std::uint64_t capital = 16;
    constexpr std::uint64_t anti_frigate = 32;
    add_type(2, "FRIGATE_ESCORT", frigate, 3800);
    add_type(3, "ANTI_FRIGATE_CAPITAL", capital | anti_frigate, 4000);
    add_type(4, "FRIGATE_TARGET", frigate, 2200);
    world.host->types.clear();
    world.host->types_by_name.clear();
    for (const auto& type : world.host->setup.content.types) {
        world.host->types.emplace(type.type_id, &type);
        world.host->types_by_name.emplace(type.name, &type);
    }
    // FH-30: against a frigate, an anti-frigate unit weighs 3, a frigate or capital 1.
    world.host->contrast_order = {frigate};
    world.host->contrast[frigate] = {{anti_frigate, {}, ai::real(3)}, {frigate, {}, ai::real(1)}, {capital, {}, ai::real(1)}};
    const auto make_unit = [&](eawr::sim::EntityId id, eawr::sim::tactical::TypeId type, eawr::sim::tactical::PlayerId owner,
                               Real health) {
        auto unit = world.view->units.front();
        unit.id = id;
        unit.type = type;
        unit.owner = owner;
        unit.health = health;
        return unit;
    };
    const Real whole = ai::real(1);
    const Real half = ai::real(1) / ai::real(2);
    ai::TaskForceDef taskforce;
    ai::TeamDef team;
    team.min_count = 1;
    team.max_count = 20;
    team.types = {2, 3};
    taskforce.teams.push_back(team);
    ai::PlanDef plan;
    plan.min_contrast = ai::real(11) / ai::real(10);
    plan.max_contrast = ai::real(3);
    plan.taskforces = {taskforce};
    ai::PlayerAi player;
    player.player = 2;
    const auto select = [&](std::vector<ai::ViewUnit> units, ai::PotentialPlan& potential) {
        world.view->units = std::move(units);
        ai::Engine engine(world.host, {}, {plan});
        return ai::EngineContractAccess::selection_on_object(engine, player, potential, 12345, 13);
    };
    ai::PotentialPlan two;
    expect(select({make_unit(11, 2, 2, whole), make_unit(12, 2, 2, whole), make_unit(13, 4, 1, whole)}, two)
            && two.units == std::vector<eawr::sim::tactical::TypeId>{2, 2},
        "PL-26: a second frigate joins while the first leaves frigate force uncovered");
    expect(two.target_contrast.size() == 2 && two.target_contrast[0].force == ai::real(2200)
            && two.target_contrast[1].force == ai::real(6600),
        "PL-30: the total entry is the target's power, the category entry its power times the maximum scale");
    expect(two.current_contrast.size() == 2 && two.current_contrast[1].force == ai::real(-1000),
        "PL-32: each frigate takes its power off the frigate entry");
    ai::PotentialPlan one;
    expect(select({make_unit(11, 3, 2, whole), make_unit(12, 2, 2, whole), make_unit(13, 4, 1, whole)}, one)
            && one.units == std::vector<eawr::sim::tactical::TypeId>{3},
        "PL-26: once no category force is left and the total is covered, nothing else is wanted");
    ai::PotentialPlan damaged;
    expect(select({make_unit(11, 2, 2, half), make_unit(12, 2, 2, half), make_unit(13, 4, 1, whole)}, damaged)
            && damaged.units.size() == 2 && damaged.current_contrast.size() == 2
            && damaged.current_contrast[1].force == ai::real(2800),
        "PL-30/PL-32: a free-store unit at half health covers half its power");
}

namespace {

// A build pad (no power, no reach) at the centre of a 5 x 5 grid, enemy ships whose threat area covers its cell with 160
// each, and the AI's free fighters (100) and frigates (400). Each of them counts 1 against a frigate.
struct PadWorld {
    static constexpr eawr::sim::EntityId pad = 13;
    static constexpr tactical::TypeId fighter = 2;
    static constexpr tactical::TypeId frigate = 3;
    static constexpr tactical::TypeId pad_type = 4;
    static constexpr tactical::TypeId enemy_ship = 5;
    static constexpr tactical::TypeId enemy_station = 6;
    static constexpr tactical::TypeId armed_target = 7;
    World world;

    explicit PadWorld(const tactical::TypeId target = pad_type) {
        add_type(fighter, "PAD_FIGHTER", 1, 100, 0);
        add_type(frigate, "PAD_FRIGATE", 4, 400, 0);
        add_type(pad_type, "PAD_TARGET", 8, 0, 0);
        add_type(enemy_ship, "PAD_ENEMY_SHIP", 4, 1000, 500);
        add_type(enemy_station, "PAD_ENEMY_STATION", 8, 1000, 500);
        add_type(armed_target, "PAD_ARMED_TARGET", 4, 100, 0);
        auto& host = *world.host;
        host.types.clear();
        host.types_by_name.clear();
        for (const auto& type : host.setup.content.types) {
            host.types.emplace(type.type_id, &type);
            host.types_by_name.emplace(type.name, &type);
        }
        host.contrast_order = {4, 8};
        host.contrast[4] = {{4, {}, ai::real(1)}, {1, {}, ai::real(1)}};
        host.contrast[8] = {};
        auto target_unit = world.view->units.front();
        target_unit.id = pad;
        target_unit.health = ai::real(1);
        target_unit.type = target;
        target_unit.owner = 1;
        world.view->units = {target_unit};
    }
    void add_type(tactical::TypeId id, const char* name, std::uint64_t bits, std::int64_t power, std::int64_t reach) {
        auto type = world.host->setup.content.types.front();
        type.type_id = id;
        type.name = name;
        type.category_bits = bits;
        type.combat_power = ai::real(power);
        type.max_attack_distance = ai::real(reach);
        world.host->setup.content.types.push_back(type);
    }
    void add(eawr::sim::EntityId first, tactical::TypeId type, tactical::PlayerId owner, unsigned count) {
        for (unsigned index = 0; index < count; ++index) {
            auto added = world.view->units.front();
            added.id = first + index;
            added.type = type;
            added.owner = owner;
            world.view->units.push_back(added);
        }
        std::sort(world.view->units.begin(), world.view->units.end(),
            [](const ai::ViewUnit& left, const ai::ViewUnit& right) { return left.id < right.id; });
    }
    [[nodiscard]] ai::ViewUnit& unit(eawr::sim::EntityId id) {
        return *std::find_if(world.view->units.begin(), world.view->units.end(), [id](const ai::ViewUnit& entry) { return entry.id == id; });
    }
    void service(ai::Engine& engine) const {
        auto& grid = ai::EngineContractAccess::grid(engine);
        grid.partition({ai::real(-1000), ai::real(1000), ai::real(1000), ai::real(-1000)}, 5, 5, ai::Constants{});
        grid.service(*world.view, *world.host, 0);
    }
};

ai::TaskForceDef pad_group(const char* name, bool escort, std::vector<tactical::TypeId> types, std::int32_t minimum, std::int32_t maximum) {
    ai::TaskForceDef result;
    result.name = name;
    result.escort = escort;
    ai::TeamDef team;
    team.min_count = minimum;
    team.max_count = maximum;
    team.types = std::move(types);
    result.teams.push_back(team);
    return result;
}

ai::PlanDef pad_plan(const bool keyword) {
    ai::PlanDef plan;
    plan.name = "HELD";
    plan.min_contrast = ai::real(11) / ai::real(10);
    plan.max_contrast = ai::real(3) / ai::real(2);
    plan.taskforces = {pad_group("MainForce", false, {PadWorld::fighter}, 1, 1),
        pad_group("EscortForce", keyword, {PadWorld::fighter, PadWorld::frigate}, 0, 4)};
    return plan;
}

struct PadResult {
    bool valid{};
    ai::PotentialPlan plan;
    [[nodiscard]] std::size_t in_group(std::size_t group) const {
        return static_cast<std::size_t>(std::count(plan.taskforce_of_unit.begin(), plan.taskforce_of_unit.end(), group));
    }
    [[nodiscard]] bool takes(tactical::TypeId type) const {
        return std::find(plan.units.begin(), plan.units.end(), type) != plan.units.end();
    }
};

std::vector<PadResult> pad_results(const PadWorld& pad, const ai::PlanDef& plan, const unsigned workers = 0) {
    std::vector<PadResult> results;
    for (std::uint32_t seed = 1; seed <= 32; ++seed) {
        ai::Engine engine(pad.world.host, {}, {plan});
        pad.service(engine);
        ai::PlayerAi player;
        player.player = 2;
        player.difficulty.space_contrast_multiplier = ai::real(1);
        PadResult result;
        const auto select = [&] {
            result.valid = ai::EngineContractAccess::selection_on_object(engine, player, result.plan, seed, PadWorld::pad);
        };
        if (workers == 0) {
            select();
        } else {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto& grid = ai::EngineContractAccess::grid(engine);
            {
                const auto preparation = grid.prepare(&executor, *pad.world.host, *pad.world.view);
                select();
            }
            const auto preparation = grid.prepare(&executor, *pad.world.host, *pad.world.view);
            select();
        }
        results.push_back(std::move(result));
    }
    return results;
}

bool same_choice(const PadResult& left, const PadResult& right) {
    return left.valid == right.valid && left.plan.units == right.plan.units && left.plan.freestore == right.plan.freestore
        && left.plan.taskforce_of_unit == right.plan.taskforce_of_unit && left.plan.contrast_indices == right.plan.contrast_indices;
}

} // namespace

// PL-34 (debug build): a plan with an escort group also has to match the enemy force around its target.
void selection_escort_contrast() {
    const auto all = [](const std::vector<PadResult>& results, const auto& test) { return std::all_of(results.begin(), results.end(), test); };
    PadWorld empty;
    empty.add(20, PadWorld::fighter, 2, 5);
    empty.add(30, PadWorld::frigate, 2, 1);
    const auto alone = pad_results(empty, pad_plan(true));
    expect(all(alone, [](const PadResult& row) { return row.valid && row.in_group(0) == 1 && !row.takes(PadWorld::frigate); }),
        "PL-34: a pad without enemies around it needs no strength and takes no frigate");

    PadWorld guarded;
    guarded.add(20, PadWorld::fighter, 2, 5);
    guarded.add(30, PadWorld::frigate, 2, 1);
    guarded.add(50, PadWorld::enemy_ship, 1, 1);
    const auto escorted = pad_results(guarded, pad_plan(true));
    expect(all(escorted, [](const PadResult& row) {
        return row.valid && row.in_group(0) == 1 && row.plan.units.front() == PadWorld::frigate && row.plan.taskforce_of_unit.front() == 1;
    }), "PL-34: a pad beside an enemy ship first gets the escort that covers it, then its main unit");
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const auto parallel = pad_results(guarded, pad_plan(true), workers);
        expect(std::equal(parallel.begin(), parallel.end(), escorted.begin(), escorted.end(), same_choice),
            "PL-34: the choice is the same for every worker count");
    }

    const auto without_keyword = pad_results(guarded, pad_plan(false));
    const auto without_enemy = pad_results(empty, pad_plan(false));
    expect(std::equal(without_keyword.begin(), without_keyword.end(), without_enemy.begin(), without_enemy.end(), same_choice),
        "PL-34: a group that is only named EscortForce gives the plan no second requirement");

    PadWorld weak;
    weak.add(20, PadWorld::fighter, 2, 2);
    weak.add(50, PadWorld::enemy_ship, 1, 1);
    expect(all(pad_results(weak, pad_plan(true)), [](const PadResult& row) { return !row.valid; }),
        "PL-34: two fighters cannot fill the main group and cover the enemy ship as well");

    PadWorld enough;
    enough.add(20, PadWorld::fighter, 2, 3);
    enough.add(50, PadWorld::enemy_ship, 1, 1);
    const auto drawn = pad_results(enough, pad_plan(true));
    const auto accepted = std::count_if(drawn.begin(), drawn.end(), [](const PadResult& row) { return row.valid; });
    expect(accepted > 0 && accepted < 32 && all(drawn, [](const PadResult& row) {
        return row.valid ? row.plan.taskforce_of_unit == std::vector<std::size_t>{1, 1, 0}
                         : row.plan.taskforce_of_unit == std::vector<std::size_t>{1, 1, 1};
    }), "PL-34: escorts come first until they suffice, then the drawn start decides and can leave the main group empty");

    const auto main_only = [] {
        auto plan = pad_plan(true);
        plan.taskforces = {pad_group("MainForce", false, {PadWorld::fighter}, 1, 6), pad_group("Guards", true, {PadWorld::frigate}, 0, 1)};
        return plan;
    }();
    for (const bool strong : {false, true}) {
        PadWorld armed(PadWorld::armed_target);
        armed.add(20, PadWorld::fighter, 2, strong ? 5 : 3);
        armed.add(50, PadWorld::enemy_ship, 1, 1);
        expect(all(pad_results(armed, main_only), [strong](const PadResult& row) { return row.valid == strong && row.in_group(1) == 0; }),
            "PL-34: once the target itself is matched, further main units count against the force around it");
    }

    PadWorld uncounted;
    uncounted.add(20, PadWorld::fighter, 2, 5);
    uncounted.add(50, PadWorld::enemy_station, 1, 1);
    expect(all(pad_results(uncounted, pad_plan(true)), [](const PadResult& row) { return row.valid; }),
        "PL-34: without a type that can count against the force around the target no strength is tested");
    PadWorld absent;
    absent.add(20, PadWorld::fighter, 2, 5);
    absent.add(50, PadWorld::enemy_ship, 1, 1);
    auto frigates_only = pad_plan(true);
    frigates_only.taskforces[1].teams.front().types = {PadWorld::frigate};
    expect(all(pad_results(absent, frigates_only), [](const PadResult& row) { return !row.valid; }),
        "PL-34: a type that can count decides that strength is tested even when none of it is there");
}

// PL-34/SAE-13 (debug build): a pooled reserve of a campaign battle counts with the full power of its type.
void reserve_escort_contrast() {
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    const auto results = [&](const unsigned reserves, const unsigned enemies) {
        PadWorld pad;
        pad.add(20, PadWorld::fighter, 2, 1);
        pad.add(50, PadWorld::enemy_ship, 1, enemies);
        tactical::TacticalSetup start;
        start.players = {{1, 1, 100, tactical::player_flag_commandable}, {2, 2, 101, tactical::player_flag_commandable}};
        start.units = {{1, PadWorld::pad_type, 1}};
        start.first_free_entity_id = 200;
        start.campaign.emplace();
        tactical::EconomyRules rules;
        rules.campaign = true;
        rules.players = {{1, q(1000), 20}, {2, q(1000), 20}};
        for (auto& player : rules.players) player.credit_cap = q(10000);
        rules.campaign_population = {{PadWorld::frigate, 1}};
        start.campaign->players = rules.players;
        for (unsigned index = 0; index < reserves; ++index) {
            tactical::CampaignReserve reserve;
            reserve.id = 100 + index;
            reserve.type = PadWorld::frigate;
            reserve.owner = 2;
            start.campaign->reserves.push_back(reserve);
        }
        auto battle = tactical::TacticalSession::create(start, {}, {}, {}, {}, {}, {}, {}, rules);
        expect(static_cast<bool>(battle), "PL-34: the campaign battle with reserves starts");
        if (!battle) return std::vector<PadResult>{};
        pad.world.host->setup.perception.campaign_game = true;
        pad.world.host->snapshot = battle.value().snapshot();
        auto plan = pad_plan(true);
        plan.taskforces[1].teams.front().types = {PadWorld::frigate};
        return pad_results(pad, plan);
    };
    const auto pooled = [](const PadResult& row) { return std::count(row.plan.sources.begin(), row.plan.sources.end(), std::uint8_t{1}); };
    const auto covered = results(1, 1);
    expect(!covered.empty() && std::all_of(covered.begin(), covered.end(), [&](const PadResult& row) {
        return row.valid && pooled(row) == 1 && row.plan.units.front() == PadWorld::frigate && row.plan.taskforce_of_unit.front() == 1;
    }), "PL-34: one pooled frigate covers the enemy ship beside the pad");
    const auto none = results(0, 1);
    expect(!none.empty() && std::all_of(none.begin(), none.end(), [](const PadResult& row) { return !row.valid; }),
        "PL-34: without the reserve the plan lacks strength");
    const auto outnumbered = results(1, 5);
    expect(!outnumbered.empty() && std::all_of(outnumbered.begin(), outnumbered.end(),
        [&](const PadResult& row) { return !row.valid && pooled(row) == 1; }), "PL-34: one pooled frigate does not cover five enemy ships");
}

// PL-34/GS-22 (debug build): the running check of a plan with an escort group.
void running_escort_contrast() {
    enum class Change { none, more_enemies, damaged_escort, no_enemies, fighter_escort };
    const auto check = [](const bool tested, const Change change) {
        PadWorld pad;
        pad.add(10, PadWorld::fighter, 2, 1);
        pad.add(12, PadWorld::frigate, 2, 1);
        if (change == Change::damaged_escort) pad.unit(12).health = ai::real(1) / ai::real(4);
        if (change != Change::no_enemies) pad.add(50, PadWorld::enemy_ship, 1, change == Change::more_enemies ? 5 : 1);
        ai::Engine engine(pad.world.host, {}, {pad_plan(true)});
        pad.service(engine);
        ai::EngineContractAccess::target_fixture(engine, 1, PadWorld::pad);
        const ai::GoalType goal;
        auto& player = ai::EngineContractAccess::active_desire_fixture(engine, goal, goal, false, false);
        player.difficulty.space_contrast_multiplier = ai::real(1);
        ai::EngineContractAccess::contrast_fixture(engine, player);
        auto& selected = *player.active.front().potential;
        selected.units = {PadWorld::fighter, PadWorld::frigate};
        selected.freestore = {10, 12};
        selected.sources = {0, 0};
        selected.producers = {0, 0};
        selected.pool_tokens = {0, 0};
        selected.taskforce_of_unit = {0, 1};
        selected.team_of_unit = {0, 0};
        selected.contrast_indices = {0, tested ? std::size_t{1} : std::size_t{0}};
        if (change == Change::fighter_escort) {
            pad.unit(12).type = PadWorld::fighter;
            selected.units = {PadWorld::fighter, PadWorld::fighter};
            selected.contrast_indices = {1, 1};
        }
        return ai::EngineContractAccess::contrast(engine, player);
    };
    expect(check(true, Change::none) && check(true, Change::no_enemies),
        "PL-34: a running plan stays while its escorts cover the force around the target");
    expect(!check(true, Change::more_enemies) && !check(true, Change::damaged_escort),
        "PL-34: a plan started against some force is dropped once it is outgrown");
    expect(!check(true, Change::fighter_escort),
        "PL-34: the main unit that meets the main requirement does not count against the force around the target");
    expect(check(false, Change::none) && check(false, Change::more_enemies),
        "PL-34: a plan started without any force around its target is not dropped when a fleet arrives");
}

void threat_grid() {
    World world;
    ai::ThreatGrid grid;
    const foc::AiBounds bounds{ai::real(-1000), ai::real(1000), ai::real(1000), ai::real(-1000)};
    grid.partition(bounds, 5, 5, ai::Constants{});
    grid.service(*world.view, *world.host, 0);
    const ai::Rect all{ai::real(-1000), ai::real(-1000), ai::real(2000), ai::real(2000)};
    // PG-02: radius 500, cell 400 x 400: each of the 3 x 3 covered cells holds 1000 * 160000 / 1000000.
    const Real enemy = grid.force(*world.host, *world.view, all, ~std::uint64_t{0}, 1, false, Real{}, 0);
    expect(enemy == ai::real(1440), "PG-05: the enemy threat over the map is 9 cells of 160");
    expect(grid.force(*world.host, *world.view, all, ~std::uint64_t{0}, 1, true, Real{}, 0) == Real{},
        "PG-05: an enemy unit is no friendly threat");
    expect(grid.force(*world.host, *world.view, all, 1, 1, false, Real{}, 0) == Real{}, "PG-05: the category filters");
    expect(grid.total_force(*world.host, *world.view, ~std::uint64_t{0}, 1, false, Real{}) == ai::real(1000),
        "PG-06: the total enemy force is the unit's power");
    expect(grid.force_visibility(*world.host, *world.view, ~std::uint64_t{0}, 1) == ai::real(1),
        "PG-07: an AI player sees every enemy object");
    const Real none = grid.force_visibility(*world.host, *world.view, 1, 1);
    expect(none == none && none == ai::real(1), "PG-07: no object of the category is fully visible, not NaN");
    const ai::Rect corner{ai::real(-1000), ai::real(-1000), ai::real(100), ai::real(100)};
    expect(grid.force(*world.host, *world.view, corner, ~std::uint64_t{0}, 1, false, Real{}, 0) == Real{},
        "PG-02: a zone covers only the cells within its radius");

    World neutral;
    neutral.host->setup.players.back().neutral = true;
    ai::ThreatGrid neutral_grid;
    neutral_grid.partition(bounds, 5, 5, ai::Constants{});
    neutral_grid.service(*neutral.view, *neutral.host, 0);
    expect(neutral_grid.total_force(*neutral.host, *neutral.view, ~std::uint64_t{0}, 1, false, Real{}) == ai::real(1000),
        "PG-06: the unfriendly total includes the neutral owner's combat power");
    expect(neutral_grid.force(*neutral.host, *neutral.view, all, ~std::uint64_t{0}, 1, false, Real{}, 0) == Real{},
        "PG-05: rectangle threat still skips that neutral owner");
}

// WTA-39: Get_Most_Defended_Position answers the centre, at height 0, of the cell with the most force of the player's own
// side in the evaluator region (a square of 2000 here) around the position; an equal cell replaces it on the coin.
void most_defended_position() {
    const auto q = [](int value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    World world;
    foc::AiType fighter, station;
    fighter.type_id = 2; fighter.unit_ai = true; fighter.category_bits = 1;
    fighter.combat_power = ai::real(10); fighter.max_attack_distance = ai::real(300);
    station.type_id = 3; station.unit_ai = true; station.category_bits = 4;
    station.combat_power = ai::real(20000); station.max_attack_distance = ai::real(1000);
    world.host->types.emplace(2, &fighter);
    world.host->types.emplace(3, &station);
    const auto frigate = world.view->units.front(); // unit 10 of player 2 at the origin
    const auto add = [&](eawr::sim::EntityId id, tactical::TypeId type, tactical::PlayerId owner, int x) {
        auto unit = frigate;
        unit.id = id; unit.type = type; unit.owner = owner; unit.position = {q(x), q(0), q(50)};
        world.view->units.push_back(unit);
    };
    add(11, 2, 2, -300);  // the nearest friendly
    add(12, 3, 2, 1500);  // the own station: its zone starts at x 500
    add(13, 3, 1, -1500); // an equal enemy station on the other side
    ai::Engine engine(world.host, {}, {});
    world.host->engine = &engine;
    auto& grid = ai::EngineContractAccess::grid(engine);
    grid.partition(foc::AiBounds{ai::real(-2000), ai::real(2000), ai::real(2000), ai::real(-2000)}, 10, 10, ai::Constants{});
    grid.service(*world.view, *world.host, 0);

    // Cells of 400: column 6 (centre 600) holds the frigate's zone and the station's, in rows 3 to 6 (centres 600 to -600).
    const ai::Rect region{ai::real(-1000), ai::real(-1000), ai::real(2000), ai::real(2000)};
    int coins = 0;
    const auto first = grid.most_defended(*world.host, *world.view, region, 2, [&] { ++coins; return false; });
    expect(first && first->x == ai::real(600) && first->y == ai::real(600), "WTA-39: the first of equal cells stays without the coin");
    expect(coins >= 3, "WTA-39: every equal cell asks the coin");
    const auto last = grid.most_defended(*world.host, *world.view, region, 2, [] { return true; });
    expect(last && last->x == ai::real(600) && last->y == ai::real(-600), "WTA-39: an equal cell replaces the best on the coin");
    const auto enemy = grid.most_defended(*world.host, *world.view, region, 1, [] { return false; });
    expect(enemy && enemy->x < Real{}, "WTA-39: only the player's own side counts");
    expect(!grid.most_defended(*world.host, *world.view, ai::Rect{ai::real(5000), ai::real(5000), ai::real(100), ai::real(100)}, 2,
        [] { return true; }), "WTA-39: a region that touches no cell has no answer");

    std::optional<std::vector<auth::Value>> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auth::ModuleManifest manifest;
        expect(manifest.add("KITE.LUA", "function Run(unit, player, attacker)\n"
            "  local point = Get_Most_Defended_Position(unit, player)\n"
            "  Record(point) Record(Project_By_Unit_Range(attacker, point))\n"
            "end\n"
            "function Land(unit, player) Record(Get_Most_Defended_Position(unit, player) == nil) end\n"
            "function Few(unit) Record(Get_Most_Defended_Position(unit)) end\n"
            "function Swapped(unit, player) Record(Get_Most_Defended_Position(player, unit)) end\n").has_value(), "WTA-39: kite module loads");
        auth::SessionConfig config;
        config.seed = 7340;
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) { expect(false, "WTA-39: kite scheduler starts"); return; }
        std::vector<auth::Value> results;
        expect(scripts.value().register_binding("Record", [&](auth::BindingContext&, const auth::ValueList& values) {
            results.push_back(values.empty() ? auth::Value{} : values.front());
            return eawr::core::Result<auth::ValueList>::success({});
        }).has_value(), "WTA-39: recorder registers");
        std::vector<eawr::core::Diagnostic> errors;
        foc::detail::register_plan_bindings(scripts.value(), world.host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "KITE.LUA").has_value()
            && scripts.value().create_instance(2, "KITE.LUA").has_value(), "WTA-39: plan bindings register");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (const std::string name : {"Run", "Land", "Few", "Swapped"}) {
            results.clear();
            auth::ScriptEvent event;
            // L-61: a script error ends its script, so the last case runs in an instance of its own.
            const std::uint64_t instance = name == "Swapped" ? 2 : 1;
            event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, instance, 0};
            event.target = instance; event.kind = auth::ScriptEvent::Kind::call; event.name = name;
            event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 10}}, auth::Value{auth::Handle{foc::handle_player, 2}},
                auth::Value{auth::Handle{foc::handle_game_object, 13}}};
            expect(scripts.value().submit_event(std::move(event)).has_value(), "WTA-39: kite call queues");
            world.host->setup.domain = name == "Land" ? tactical::BattleDomain::land : tactical::BattleDomain::space;
            const auto report = scripts.value().service(executor);
            if (!report) { expect(false, "WTA-39: kite service runs"); return; }
            if (name == "Land") {
                const auto* absent = results.size() == 1 ? std::get_if<bool>(&results[0].data) : nullptr;
                expect(report.value().diagnostics.empty() && absent && *absent, "WTA-39: a land battle keeps the nil answer");
                continue;
            }
            if (name != "Run") { expect(!report.value().diagnostics.empty(), "WTA-39: wrong arguments are a script error: " + name); continue; }
            expect(report.value().diagnostics.empty() && results.size() == 2, "WTA-39: the kite point answers");
            if (results.size() != 2) return;
            const auto point = foc::detail::position_of(*world.host, results[0]);
            const auto kite = foc::detail::position_of(*world.host, results[1]);
            expect(point && point->x == q(600) && point->z == q(0), "WTA-39: the point is the own station's best cell at height 0");
            expect(kite && kite->x > q(600), "WTA-38: the attacker's reach carries on past it, away from the nearest friendly");
            if (!baseline) baseline = results;
            else expect(results.size() == baseline->size() && point == foc::detail::position_of(*world.host, baseline->front()),
                "WTA-39: the coin agrees across worker counts");
        }
    }
}

// PG-02/PG-03: a destroyable hardpoint's zone centres on the hardpoint, turned with the unit; a turn alone rebuilds the
// zones at the next service.
void threat_hardpoint_centre() {
    const auto q = [](int value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    const ai::Rect left_column{ai::real(-550), ai::real(-1000), ai::real(100), ai::real(2000)};
    const ai::Rect right_column{ai::real(650), ai::real(-1000), ai::real(100), ai::real(2000)};
    const ai::Rect top_row{ai::real(-1000), ai::real(700), ai::real(2000), ai::real(100)};
    for (const bool destroyable : {true, false}) {
        World world;
        auto& type = world.host->setup.content.types.front();
        type.weapons = {{0, ai::real(1000), ai::real(500), true, destroyable, eawr::sim::math::Vec3{q(350), q(0), q(0)}}};
        ai::ThreatGrid grid;
        grid.partition(foc::AiBounds{ai::real(-1000), ai::real(1000), ai::real(1000), ai::real(-1000)}, 5, 5, ai::Constants{});
        grid.service(*world.view, *world.host, 0);
        const auto column = [&](const ai::Rect& rect) {
            return grid.force(*world.host, *world.view, rect, ~std::uint64_t{0}, 1, false, Real{}, 0);
        };
        // Radius 500 over cells of 400 x 400: each covered cell holds 160, three rows and columns of them.
        // No zone edge falls on a cell edge, so rounding in the turn cannot move one.
        if (!destroyable) {
            expect(column(left_column) == ai::real(480) && column(right_column) == Real{},
                "PG-02: a hardpoint that cannot be destroyed keeps its zone on the object");
            continue;
        }
        expect(column(left_column) == Real{} && column(right_column) == ai::real(480) && column(top_row) == Real{},
            "PG-02: a destroyable hardpoint's zone centres 350 ahead of the object");
        // A quarter turn about Z puts the hardpoint 350 north: columns 1 to 3, rows 0 to 2.
        auto& unit = world.view->units.front();
        using eawr::sim::math::Fixed;
        const auto turned = eawr::sim::math::normalize(
            {Fixed{}, Fixed{}, Fixed::from_raw(Fixed::scale * 7071 / 10000), Fixed::from_raw(Fixed::scale * 7071 / 10000)});
        expect(static_cast<bool>(turned), "PG-02: the quarter turn is a unit quaternion");
        if (!turned) continue;
        unit.rotation = turned.value();
        ++world.view->tick;
        grid.service(*world.view, *world.host, 1);
        expect(column(right_column) == ai::real(480) && column(top_row) == Real{},
            "PG-03: the zones keep their place until the next service");
        ++world.view->tick;
        grid.service(*world.view, *world.host, 300);
        expect(column(top_row) == ai::real(480) && column(right_column) == Real{},
            "PG-03: a turn alone rebuilds the zones at the next service, the hardpoint turned with the unit");
    }
}

void unit_ai_grid_admission() {
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        World world;
        auto& types = world.host->setup.content.types;
        types.clear();
        const auto type = [](unsigned id, const char* name, unsigned power, bool tracking) {
            foc::AiType result; result.type_id = id; result.name = name;
            result.category_bits = 1; result.combat_power = ai::real(power); result.unit_ai = tracking;
            return result;
        };
        types.push_back(type(1, "SCOUT_GROUP", 420, false));
        types.push_back(type(2, "SCOUT_MEMBER", 140, true));
        types.push_back(type(3, "FIGHTER_GROUP", 300, false));
        types.push_back(type(4, "FIGHTER_MEMBER", 60, true));
        types.push_back(type(5, "TRACKED_SCOUT_GROUP", 420, true));
        const auto identity = foc::tactical_ai_detail::native_configuration(world.host->setup);
        auto changed = world.host->setup;
        changed.content.types.front().unit_ai = true;
        const auto other_identity = foc::tactical_ai_detail::native_configuration(changed);
        expect(identity && other_identity && identity.value() != other_identity.value(),
            "PG-03: UnitAI admission participates in the native configuration identity");
        world.host->types.clear();
        world.host->types_by_name.clear();
        for (const auto& entry : types) world.host->types.emplace(entry.type_id, &entry);
        world.view->units.clear();
        for (const auto root : {10U, 20U, 30U, 40U}) {
            const bool scout = root < 30;
            const auto add = [&](unsigned id, unsigned kind) {
                ai::ViewUnit unit; unit.id = id; unit.type = kind; unit.owner = scout ? 2 : 1;
                world.view->units.push_back(unit);
            };
            add(root, scout ? 1 : 3);
            for (unsigned member = 1; member <= (scout ? 3U : 5U); ++member) add(root + member, scout ? 2 : 4);
        }
        ai::ThreatGrid grid;
        grid.partition({ai::real(-1000), ai::real(1000), ai::real(1000), ai::real(-1000)}, 5, 5, ai::Constants{});
        eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto verify = [&](std::int64_t frame, unsigned scout_power, std::size_t objects) {
            grid.service(*world.view, *world.host, frame);
            const auto preparation = grid.prepare(&executor, *world.host, *world.view);
            expect(grid.objects().size() == objects
                && grid.total_force(*world.host, *world.view, 1, 2, true, Real{}) == ai::real(scout_power)
                && grid.total_force(*world.host, *world.view, 1, 1, true, Real{}) == ai::real(600),
                "PG-03/06: authored UnitAI admission counts craft once across worker counts");
        };
        verify(0, 840, 16);
        for (auto& unit : world.view->units) if (unit.id == 10 || unit.id == 20) unit.type = 5;
        verify(1, 1680, 18);
        for (auto& unit : world.view->units) if (unit.id == 10 || unit.id == 20) unit.type = 1;
        verify(2, 840, 16);
    }
}


struct QueryExecutor final : eawr::sim::PartitionExecutor {
    explicit QueryExecutor(std::size_t workers) : pool(workers) {}
    std::size_t worker_count() const noexcept override { return pool.worker_count(); }
    eawr::core::Result<void> execute(std::size_t partitions,
        const std::function<void(std::size_t)>& partition) const override {
        return pool.execute(partitions, partition);
    }
    eawr::core::Result<void> execute_phase(std::string_view phase, std::size_t partitions,
        const std::function<void(std::size_t)>& partition) const override {
        expect(partitions == eawr::sim::tick_partition_count, "threat preparation uses the fixed 64 partitions");
        expect(!queries_only, "shared inputs: a player query must never dispatch a worker phase");
        ++phases[std::string(phase)];
        if (fail || partial_failure) {
            if (partial_failure) partition(0);
            eawr::core::Diagnostic error;
            error.code = "EAWR-TEST";
            error.message = "query executor refused the phase";
            return eawr::core::Result<void>::failure(std::move(error));
        }
        if (reverse) {
            for (auto index = partitions; index > 0; --index) partition(index - 1);
            return eawr::core::Result<void>::success();
        }
        return pool.execute_phase(phase, partitions, partition);
    }
    eawr::platform::ThreadWorkerAdapter pool;
    mutable std::map<std::string, std::size_t> phases;
    bool fail{}, partial_failure{}, reverse{}, queries_only{};
};


void shared_view_prepass() {
    namespace t = eawr::sim::tactical;
    t::TacticalSetup start;
    start.players = {{1, 1, 100, 1}, {2, 2, 200, 1}};
    for (eawr::sim::EntityId index = 0; index < 70; ++index) {
        t::Squadron squadron;
        squadron.container = 1000 + index;
        start.units.push_back({squadron.container, 20, 1});
        for (const auto offset : {1U, 101U, 201U, 301U}) {
            const auto id = index + offset;
            squadron.members.push_back(id);
            start.units.push_back({id, 1, 1});
        }
        start.squadrons.push_back(squadron);
    }
    std::sort(start.units.begin(), start.units.end(), [](const auto& left, const auto& right) { return left.entity_id < right.entity_id; });
    for (std::size_t index = 0; index < start.units.size(); ++index) {
        start.units[index].position.x = eawr::sim::math::Fixed::from_integer(static_cast<std::int64_t>(index)).value();
        start.units[index].garrison_enabled = index % 2 != 0;
    }
    auto made = t::TacticalSession::create(start);
    expect(made.has_value(), "shared view: interleaved member identities across 70 containers create");
    if (!made) return;
    const auto original_units = made.value().units();
    expect(!made.value().unit_state(999999), "shared view: lightweight reader rejects absent identities");
    made.value().scramble_storage_for_testing();
    for (const auto& unit : original_units)
        expect(made.value().unit_state(unit.entity_id) == std::optional{unit},
            "shared view: lightweight reader equals the complete UnitState census after storage scrambling");
    const auto published = made.value().snapshot();
    std::vector<t::TacticalInstance> inputs(published->instances().begin(), published->instances().end());
    for (std::size_t index = 0; index < inputs.size(); ++index) inputs[index].visible_to = index % 3 + 1;
    const t::TacticalSnapshot snapshot(published->completed_tick(),
        std::vector<t::SnapshotPlayer>(published->players().begin(), published->players().end()), inputs, {});
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool reverse : {false, true}) {
        QueryExecutor executor(workers); executor.reverse = reverse;
        const auto view = foc::detail::build_view(made.value(), snapshot, &executor);
        expect(executor.phases["ai-world-view"] == 2 && view->units.size() == start.units.size(),
            "shared view: both map replacement and value preparation run on the fixed partitions");
        for (std::size_t index = 0; index < start.units.size(); ++index) {
            const auto& unit = view->units[index];
            expect(unit.id == start.units[index].entity_id && unit.owner == 1 && unit.team == inputs[index].team && unit.visible_to == inputs[index].visible_to,
                "shared view: ordered unit and snapshot joins preserve identity, teams and visibility");
            const auto owner = std::find_if(start.squadrons.begin(), start.squadrons.end(), [&](const auto& squadron) {
                return std::find(squadron.members.begin(), squadron.members.end(), unit.id) != squadron.members.end();
            });
            if (owner != start.squadrons.end()) expect(unit.craft && !unit.container && unit.squadron == owner->container,
                "shared view: ordered member merge joins interleaved craft to the original container");
            else {
                const auto container = std::find_if(start.squadrons.begin(), start.squadrons.end(),
                    [&](const auto& squadron) { return squadron.container == unit.id; });
                expect(container != start.squadrons.end() && unit.container && !unit.craft && unit.members == container->members,
                    "shared view: container membership keeps original member order");
            }
            expect(unit.health == ai::real(1) && unit.shield == Real{} && unit.formation_target == 0 && !unit.formation_moving,
                "shared view: missing durability and formation retain the original defaults");
            const auto& candidate = view->capture_candidates[index];
            expect(candidate.body.entity_id == unit.id && candidate.body.owner == unit.owner && candidate.type == unit.type,
                "shared view: capture inputs retain ascending unit identities");
        }
        auto sparse_inputs = inputs;
        sparse_inputs.erase(sparse_inputs.begin());
        const t::TacticalSnapshot sparse(published->completed_tick(),
            std::vector<t::SnapshotPlayer>(published->players().begin(), published->players().end()), sparse_inputs, {});
        const auto sparse_view = foc::detail::build_view(made.value(), sparse, &executor);
        expect(sparse_view->units.size() == original_units.size() && sparse_view->units.front().id == original_units.front().entity_id
            && sparse_view->units.front().visible_to == 0,
            "shared view: requested snapshot omission retains the current live unit with default snapshot fields");
        executor.fail = true;
        bool refused = false;
        try { static_cast<void>(foc::detail::build_view(made.value(), snapshot, &executor)); }
        catch (const std::runtime_error&) { refused = true; }
        expect(refused, "shared view: failed preparation cannot return a partially populated view");
    }
    // An evaluator memo may outlive both an object turn and a failed replacement.
    // Recycle only the released turn, then contract its hidden tail and omit a snapshot row.
    {
        foc::detail::TacticalViewBuffers buffers;
        QueryExecutor executor(4);
        const auto held = foc::detail::build_view(made.value(), snapshot, &executor, nullptr, &buffers);
        auto previous = *held;
        auto& hidden = previous.units.emplace_back();
        hidden.id = 9000;
        hidden.script_object_id = 4321;
        previous.script_objects = 1;
        previous.script_references.emplace_back(8000, 1);
        previous.passengers.emplace_back().id = 7000;
        std::vector<t::ObjectTurnRow> rows(inputs.size());
        for (std::size_t index = 0; index < rows.size(); ++index) {
            rows[index].state = original_units[index];
            rows[index].published = inputs[index];
        }
        rows.front().arriving = true;
        rows.front().container = true;
        rows.front().members = {11, 12};
        rows.front().formation_moving = true;
        rows.front().proximity_bounds.emplace();
        rows.front().attack_target = 17;
        rows.front().combat_cell = true;
        const std::array<t::ObjectTurnWallet, 1> wallets{{{1, {}, 2}}};
        const t::ObjectTurnView turn{99, rows, wallets};
        auto transient = foc::detail::build_turn_view(executor, turn, previous, &buffers);
        const auto* storage = transient->units.data();
        const auto* candidates = transient->capture_candidates.data();
        expect(storage != held->units.data() && transient->units.size() == inputs.size() + 1
            && transient->units.back().script_object_id == 4321 && transient->script_objects == 1
            && transient->script_references == previous.script_references
            && transient->players.front().turn_tech_level == 2 && transient->passengers.size() == 1
            && !transient->capture_candidates.front().eligible && transient->units.front().proximity_bounds
            && transient->units.front().combat_cell,
            "shared view: object turn inherits the hidden tail, references and passengers with its own turn values");
        const std::weak_ptr<const foc::detail::WorldView> retired = transient;
        transient.reset();
        expect(retired.expired(), "shared view: spare arrays never keep a retired publication alive");
        executor.partial_failure = true;
        bool refused = false;
        try { static_cast<void>(foc::detail::build_turn_view(executor, turn, previous, &buffers)); }
        catch (const std::runtime_error&) { refused = true; }
        executor.partial_failure = false;
        executor.reverse = true;
        const t::TacticalSnapshot sparse(published->completed_tick(),
            std::vector<t::SnapshotPlayer>(published->players().begin(), published->players().end()),
            std::vector<t::TacticalInstance>(inputs.begin() + 1, inputs.end()), {});
        const auto retry = foc::detail::build_view(made.value(), sparse, &executor, nullptr, &buffers);
        expect(refused && retry->units.data() == storage && retry->capture_candidates.data() == candidates
            && retry->units.size() == inputs.size() && retry->script_objects == 0 && !retry->find(9000)
            && retry->script_references.empty() && retry->passengers.empty() && !retry->players.front().turn_credits,
            "shared view: failed worker slots can be reused without retaining any turn metadata or script rows");
        const auto& first = retry->units.front();
        expect(first.id == inputs.front().entity_id && first.visible_to == 0 && first.craft && !first.container
            && first.members.empty() && !first.proximity_bounds && !first.formation_moving && !first.attack_target && !first.combat_cell
            && retry->capture_candidates.front().eligible && held->units.front().visible_to == inputs.front().visible_to
            && held->capture_candidates.front().eligible && held->units.front().craft,
            "shared view: sparse retry replaces whole rows and leaves earlier evaluator reads intact");
    }
    t::TacticalSetup small; small.players = start.players; small.units = {{1, 1, 1}};
    auto small_world = t::TacticalSession::create(small);
    expect(small_world.has_value(), "shared view: small inline fixture creates");
    if (small_world) {
        QueryExecutor executor(8); executor.fail = true;
        const auto view = foc::detail::build_view(small_world.value(), *small_world.value().snapshot(), &executor);
        expect(view->units.size() == 1 && executor.phases.empty(), "shared view: fixed row threshold avoids the pool for a small view");
    }
}


void shared_view_formation_join() {
    namespace t = eawr::sim::tactical;
    namespace m = eawr::sim::math;
    const auto q = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    const auto at = [&](std::int64_t x) { return m::Vec3{q(x), {}, {}}; };
    t::TacticalSetup start;
    start.players = {{1, 1, 100, t::player_flag_commandable}, {2, 2, 200, t::player_flag_commandable}};
    start.units = {{10, 100, 1, at(0)}, {11, 101, 1, at(0)}, {12, 101, 1, at(10)},
        {20, 100, 1, at(100)}, {21, 101, 1, at(100)}, {22, 101, 1, at(110)},
        {30, 100, 1, at(200)}, {31, 101, 1, at(200)}, {32, 101, 1, at(210)},
        {1000, 102, 2, at(2000)}, {1001, 102, 2, at(3000)}};
    start.squadrons = {{10, {11, 12}}, {20, {21, 22}}, {30, {31, 32}}};
    // Ensure the real worker path runs even with only three formation rows.
    for (eawr::sim::EntityId id = 2000; id < 2260; ++id) start.units.push_back({id, 102, 2, at(100000)});
    t::MotionTable motion;
    t::CraftProfile craft;
    craft.type_id = 101; craft.max_speed = q(5); craft.min_speed = q(1); craft.rate_of_turn = q(6);
    craft.lift = q(6); craft.thrust = q(1); craft.roll_rate = q(6); craft.bank_angle = q(70); craft.strafe_distance = q(200);
    motion.squadrons.craft = {craft};
    motion.squadrons.squadrons = {{100, {101, 101}, {at(0), at(10)}, q(1000), q(200), q(300), q(20)}};
    t::CombatProfile fighter, enemy;
    fighter.type_id = 101; fighter.max_attack_distance = q(450); enemy.type_id = 102;
    t::CombatTable combat; combat.profiles = {fighter, enemy};
    t::DurabilityProfile health; health.type_id = 101; health.max_hull = q(100);
    t::DurabilityTable durability; durability.profiles = {health};
    auto made = t::TacticalSession::create(start, {}, durability, motion, std::nullopt, combat);
    expect(made.has_value(), "formation join: valid moving/attacking squadron fixture creates");
    if (!made) return;
    auto& world = made.value();
    expect(world.submit({{0, 1, 0}, {10}, t::MovePayload{at(5000)}}).has_value()
        && world.submit({{0, 1, 1}, {20}, t::AttackPayload{1000}}).has_value()
        && world.submit({{0, 1, 2}, {30}, t::AttackPayload{1001}}).has_value()
        && world.submit({{0, 1, 3}, {11}, t::DamagePayload{q(25), t::attack_hull}}).has_value(),
        "formation join: distinct real formation orders and non-default damage submit");
    const eawr::sim::InlineExecutor inline_executor;
    expect(world.step(inline_executor).has_value(), "formation join: orders commit into live squadron states");
    const auto moving = world.squadron_state(10), first_attack = world.squadron_state(20), second_attack = world.squadron_state(30);
    expect(moving && moving->mode == t::SquadronMode::move && moving->target == 0
        && first_attack && first_attack->mode == t::SquadronMode::idle && first_attack->target == 1000
        && second_attack && second_attack->mode == t::SquadronMode::idle && second_attack->target == 1001,
        "formation join: fixture establishes distinct non-default modes and targets before testing the join");
    // Deliberately overlap an input member after valid simulation setup. The old
    // first-emplace contract picks the earlier container, whose movement differs.
    auto& duplicate_owner = const_cast<t::Squadron&>(world.squadrons()[1]);
    duplicate_owner.members.push_back(11);
    // PL-21: a recorded combat cell reaches the AI view of its container only.
    const_cast<t::SquadronState*>(world.find_squadron_state(30))->cell = t::CombatCell{3, 4};
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool reverse : {false, true}) {
        QueryExecutor executor(workers); executor.reverse = reverse;
        const auto view = foc::detail::build_view(world, *world.snapshot(), &executor);
        expect(executor.phases["ai-world-view"] == 2, "formation join: both preparation phases use the worker executor");
        const auto check = [&](const auto& ids, eawr::sim::EntityId target, bool travelling) {
            for (const auto id : ids) {
                const auto* row = view->find(id);
                expect(row && row->formation_target == target && row->formation_moving == travelling,
                    "formation join: each container and craft retains its own non-default target and movement flag");
            }
        };
        check(std::array<eawr::sim::EntityId, 3>{10, 11, 12}, 0, true);
        check(std::array<eawr::sim::EntityId, 3>{20, 21, 22}, 1000, false);
        check(std::array<eawr::sim::EntityId, 3>{30, 31, 32}, 1001, false);
        expect(view->find(30)->combat_cell && !view->find(20)->combat_cell && !view->find(10)->combat_cell,
            "PL-21: the view marks the container that records a combat cell, and no other");
        const auto* duplicate = view->find(11);
        expect(duplicate && duplicate->squadron == 10 && duplicate->formation_target == 0 && duplicate->formation_moving,
            "formation join: duplicate member keeps the first container instead of its attacking neighbour");
        const auto* damaged = view->find(11);
        expect(view->find(10)->can_move && !view->find(11)->can_move && !view->find(1000)->can_move,
            "EX-57: admitted formation containers move independently, their craft and stationary types do not");
        expect(damaged && damaged->hull == q(75) && damaged->max_hull == q(100)
            && damaged->health == ai::real(3) / ai::real(4),
            "formation join: non-default durability row survives the independent snapshot identity join");
    }
    duplicate_owner.members.pop_back();
    expect(world.stage_remove(2259).has_value(), "formation join: stage removal republishes current live identities");
    t::UnitState spawned; spawned.type_id = 102; spawned.owner = 2; spawned.position = at(4000);
    const auto added = world.stage_spawn(spawned);
    expect(added.has_value(), "formation join: stage spawn republishes current live identities");
    if (added) for (const auto workers : {1U, 2U, 4U, 8U}) {
        QueryExecutor executor(workers); executor.reverse = true;
        const auto view = foc::detail::build_view(world, *world.snapshot(), &executor);
        const auto census = world.units();
        expect(view->units.size() == census.size() && !view->find(2259) && view->find(added.value()),
            "formation join: view immediately sees staged removal and spawn without dropping a live unit");
        for (std::size_t index = 0; index < census.size(); ++index)
            expect(view->units[index].id == census[index].entity_id,
                "formation join: current publication identity domain matches the exact live census after staging");
    }
}

// FH-23, PL-21, PL-30: a team object's health share is its live members' average in every view the AI reads (the completed
// view and an object turn's), so the free store leaves out a team whose craft average below Health_Low_Percent_Threshold
// and a plan counts it at that share of its power. A team with no live member left answers 0.
void team_health_view() {
    namespace t = eawr::sim::tactical;
    namespace m = eawr::sim::math;
    const auto q = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    const auto at = [&](std::int64_t x) { return m::Vec3{q(x), {}, {}}; };
    t::TacticalSetup start;
    start.players = {{1, 1, 100, t::player_flag_commandable}, {2, 2, 200, t::player_flag_commandable}};
    start.units = {{10, 100, 1, at(0)}, {11, 101, 1, at(0)}, {12, 101, 1, at(10)},
        {30, 100, 1, at(100)}, {31, 101, 1, at(100)}, {32, 101, 1, at(110)}, {1000, 102, 2, at(5000)}};
    start.squadrons = {{10, {11, 12}}, {30, {31, 32}}};
    t::MotionTable motion;
    t::CraftProfile craft;
    craft.type_id = 101; craft.max_speed = q(5); craft.min_speed = q(1); craft.rate_of_turn = q(6);
    craft.lift = q(6); craft.thrust = q(1); craft.roll_rate = q(6); craft.bank_angle = q(70); craft.strafe_distance = q(200);
    motion.squadrons.craft = {craft};
    motion.squadrons.squadrons = {{100, {101, 101}, {at(0), at(10)}, q(1000), q(200), q(300), q(20)}};
    t::DurabilityProfile health; health.type_id = 101; health.max_hull = q(100);
    t::DurabilityTable durability; durability.profiles = {health};
    auto made = t::TacticalSession::create(start, {}, durability, motion);
    expect(made.has_value(), "FH-23: team health fixture creates");
    if (!made) return;
    auto& world = made.value();
    expect(world.submit({{0, 1, 0}, {11}, t::DamagePayload{q(80), t::attack_hull}}).has_value()
        && world.submit({{0, 1, 1}, {12}, t::DamagePayload{q(70), t::attack_hull}}).has_value()
        && world.submit({{0, 1, 2}, {31}, t::DamagePayload{q(50), t::attack_hull}}).has_value(),
        "FH-23: craft damage submits");
    const eawr::sim::InlineExecutor inline_executor;
    expect(world.step(inline_executor).has_value(), "FH-23: the damage commits");
    const auto near = [](Real value, double want) {
        const double got = std::bit_cast<double>(value.repr);
        return got > want - 1e-9 && got < want + 1e-9;
    };
    QueryExecutor executor(2);
    const auto view = foc::detail::build_view(world, *world.snapshot(), &executor);
    expect(view->find(10) && near(view->find(10)->health, 0.25) && view->find(30) && near(view->find(30)->health, 0.75),
        "FH-23: a team row's health share is its craft's average (0.2 and 0.3; 0.5 and 1)");
    expect(near(view->find(11)->health, 0.2) && near(view->find(32)->health, 1.0), "FH-23 guard: the team pass leaves a craft its own health share");

    std::vector<t::ObjectTurnRow> rows;
    for (const auto& instance : world.snapshot()->instances()) {
        t::ObjectTurnRow row;
        row.state = *world.unit_state(instance.entity_id);
        row.published = instance;
        const auto* unit = view->find(instance.entity_id);
        row.container = unit->container;
        row.members = unit->members;
        row.squadron_parent = unit->craft ? unit->squadron : 0;
        rows.push_back(std::move(row));
    }
    for (auto& row : rows) if (row.state.entity_id == 30) row.members = {};
    const t::ObjectTurnView turn{world.completed_tick(), rows, {}};
    const auto turn_view = foc::detail::build_turn_view(executor, turn, *view);
    expect(near(turn_view->find(10)->health, 0.25) && near(turn_view->find(30)->health, 0.0),
        "FH-23: an object turn's view gives a team its members' average, 0 with none left");

    auto host = ai::make_tactical_host();
    foc::AiType type;
    type.type_id = 100; type.locomotor = true; type.category_bits = 1;
    host->setup.content.types = {type};
    host->types.emplace(100, &host->setup.content.types[0]);
    host->view = view;
    ai::AiData data;
    data.constants.health_low_threshold = ai::to_single(ai::real(33) / ai::real(100));
    ai::Engine selection(host, data, {});
    ai::PlayerAi player;
    player.player = 1;
    ai::PlanDef plan;
    plan.allow_engaged = true;
    const ai::Goal goal;
    expect(ai::EngineContractAccess::eligible(selection, player, goal, plan) == std::vector<eawr::sim::EntityId>{30},
        "PL-21: the free store leaves out a team whose craft average below Health_Low_Percent_Threshold");
}


void shared_input_prepasses() {
    namespace t = eawr::sim::tactical;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool reverse : {false, true}) {
        QueryExecutor executor(workers); executor.reverse = reverse;
        t::TacticalSetup start;
        start.players = {{1, 1, 100, 1}, {2, 1, 200, 1}, {99, 99, 300, 0}};
        start.units = {{1, 10, 2}};
        for (eawr::sim::EntityId id = 1000; id < 1260; ++id) start.units.push_back({id, 20, 2});
        t::EconomyRules rules;
        rules.players = {{1, q(1000), 20, true}, {2, q(1000), 20, true}, {99, {}, 20}};
        rules.menus = {{10, 200, {{50, t::BuildKind::unit, t::BuildQueue::units, q(100), 30, 30, 0, true}}},
            {20, 100, {{30, t::BuildKind::structure, t::BuildQueue::units, q(100), 30, 30, 0, true}}, 0, false},
            {20, 200, {{30, t::BuildKind::structure, t::BuildQueue::units, q(100), 30, 30, 0, true}}, 0, false}};
        rules.pads.neutral = 99;
        rules.pads.capture = {{20, q(100), q(1), {100, 200}, false, true, true}};
        rules.pads.construction = {{30, 40, q(100), 1, 1}};
        rules.pads.influence = {{10, false}, {20, false}, {30, false}, {40, false}};
        auto world = t::TacticalSession::create(start, {}, {}, {}, {}, {}, {}, {}, rules);
        expect(world.has_value(), "shared inputs: large allied producer/pad fixture creates");
        if (!world) continue;
        auto host = ai::make_tactical_host(); host->world = &world.value(); host->snapshot = world.value().snapshot();
        host->view = foc::detail::build_view(world.value(), *host->snapshot, &executor);
        for (const auto& [id, name] : {std::pair{10U, "BASE"}, {20U, "PAD"}, {30U, "UC"}, {40U, "MINE"}}) {
            foc::AiType type; type.type_id = id; type.name = name; type.star_base = id == 10;
            host->setup.content.types.push_back(type);
        }
        for (const auto& type : host->setup.content.types) {
            host->types.emplace(type.type_id, &type); host->types_by_name.emplace(type.name, &type);
        }
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
        auto parsed = ai::EquationSet::parse({{"inputs.xml", "<Root><Open>Variable_Self.OpenBuildPadCount</Open>"
            "<Built>Variable_Self.TacticalBuiltStructureCount{Parameter_Type=\"UC\", Parameter_Type=\"UC\", Parameter_Type=\"MINE\"}</Built></Root>"}}, converters);
        expect(parsed.has_value(), "shared inputs: pad equations parse");
        if (!parsed) continue;
        ai::AiData data; data.equations = std::move(parsed).value();
        ai::Engine engine(host, std::move(data), {});
        ai::EngineContractAccess::perception_executor(engine, &executor);
        const auto uncached = engine.evaluate("Open", 1, nullptr);
        expect(uncached == ai::real(260), "shared inputs: all allied pads are initially open");
        ai::EngineContractAccess::request_open(engine, 1);
        ai::EngineContractAccess::prepare_inputs(engine, executor);
        expect(ai::EngineContractAccess::has_prepared_open(engine, 1) && !ai::EngineContractAccess::has_prepared_open(engine, 2),
            "shared inputs: only preceding actual open-query demand prepares broad-phase admission");
        expect(executor.phases["ai-producers"] == 1 && executor.phases["ai-pad-perception"] == 1,
            "shared inputs: each large census dispatches once before queries");
        std::vector<eawr::sim::EntityId> expected;
        for (eawr::sim::EntityId id = 1000; id < 1260; ++id) expected.push_back(id);
        expect(ai::EngineContractAccess::producers(engine, 1, 30) == expected
            && ai::EngineContractAccess::producers(engine, 1, 50) == std::vector<eawr::sim::EntityId>{1},
            "shared inputs: ordered merge preserves pad candidates and the distinct lower-ID station menu");
        const auto phases = executor.phases;
        executor.queries_only = true;
        expect(engine.evaluate("Open", 1, nullptr) == uncached && engine.producer(1, 30) == 1000,
            "shared inputs: prepared queries retain initial answers");
        ai::EngineContractAccess::reserve_pad(engine, 1000, 2, 30);
        expect(engine.evaluate("Open", 1, nullptr) == ai::real(259)
            && engine.evaluate("Built", 1, nullptr) == ai::real(3) && engine.producer(1, 30) == 1001,
            "shared inputs: later teammate reservation immediately changes open, typed aliases and producer selection");
        ai::EngineContractAccess::release_pad(engine, 1000);
        expect(engine.evaluate("Open", 1, nullptr) == uncached && engine.evaluate("Built", 1, nullptr) == Real{}
            && engine.producer(1, 30) == 1000 && executor.phases == phases,
            "shared inputs: release restores answers without any query-time worker phase");
        executor.queries_only = false;
        ai::EngineContractAccess::prepare_pads(engine, executor);
        expect(!ai::EngineContractAccess::has_prepared_open(engine, 1),
            "shared inputs: open-query demand expires after an unused service");
        executor.queries_only = true;
        expect(engine.evaluate("Open", 2, nullptr) == uncached,
            "shared inputs: a cold player uses the identical inline admission path without dispatch");
        ai::EngineContractAccess::reset_pads(engine);
        expect(world.value().stage_remove(1000).has_value(), "shared inputs: remove pad outside the service barrier");
        expect(engine.evaluate("Open", 1, nullptr) == ai::real(259),
            "shared inputs: unscoped pad read sees removal instead of stale prepared facts");
        executor.queries_only = false; executor.fail = true;
        bool refused = false;
        try { ai::EngineContractAccess::prepare_pads(engine, executor); } catch (const std::runtime_error&) { refused = true; }
        expect(refused && !ai::EngineContractAccess::has_prepared_pads(engine),
            "shared inputs: failed worker phase never publishes partial pad facts");
    }
}


void threat_preparation() {
    World world;
    auto& types = world.host->setup.content.types;
    types.front().combat_power = ai::real(1);
    auto large = types.front();
    large.type_id = 2;
    large.combat_power = ai::real(16777216);
    types.push_back(large);
    world.host->types.clear();
    for (const auto& type : types) world.host->types.emplace(type.type_id, &type);
    world.view->units.clear();
    for (const auto& [id, type, owner] : std::array<std::array<unsigned, 3>, 3>{{{1, 2, 2}, {2, 1, 1}, {3, 1, 1}}}) {
        ai::ViewUnit unit;
        unit.id = id; unit.type = type; unit.owner = owner;
        world.view->units.push_back(unit);
    }
    ai::ThreatGrid grid;
    const auto configure = [&] {
        grid.partition(foc::AiBounds{ai::real(-1000), ai::real(1000), ai::real(1000), ai::real(-1000)}, 5, 5, ai::Constants{});
        grid.service(*world.view, *world.host, 0);
    };
    configure();
    const auto all = ~std::uint64_t{};
    const auto original = grid.total_force(*world.host, *world.view, all, 0, true, Real{});
    expect(original.repr == ai::real(16777218).repr, "PG-06: player-first rounding fixture retains the two small contributions");
    const auto entity_fold = ai::to_single(ai::to_single(ai::real(16777216) + ai::real(1)) + ai::real(1));
    expect(original.repr != entity_fold.repr, "PG-06: fixture detects an entity-order or partition-subtotal fold");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        QueryExecutor executor(workers);
        {
            const auto preparation = grid.prepare(&executor, *world.host, *world.view);
            expect(grid.total_force(*world.host, *world.view, all, 0, true, Real{}).repr == original.repr,
                "PG-06: staged contributions retain player-first rounding");
            expect(grid.total_force(*world.host, *world.view, all, 0, true, Real{}).repr == original.repr,
                "PG-06: repeated query returns identical bits");
            expect(executor.phases.empty(), "PG-06: cold and repeated queries never dispatch a worker phase");
            expect(grid.query_counts().cold == 2 && grid.query_counts().repeats == 1
                && grid.query_counts().scalar_hits == 1, "PG-06: cold, repeated and scalar-hit demand is counted");
        }
        expect(grid.total_force(*world.host, *world.view, all, 0, true, Real{}).repr == original.repr,
            "PG-06: unscoped readers retain the const query path");
        expect(executor.phases.empty(), "PG-06: unscoped reads do not use the borrowed executor");
        {
            const auto preparation = grid.prepare(&executor, *world.host, *world.view);
            grid.prepare_contributions();
            expect(grid.total_force(*world.host, *world.view, all, 0, true, Real{}).repr == original.repr
                && grid.query_counts().warm == 1 && executor.phases.empty(),
                "PG-06: small prepass stays inline and retains adversarial player-first rounding");
        }
    }

    types[1].weapons = {{0, ai::real(127), ai::real(431), true, true},
        {1, ai::real(251) / ai::real(7), ai::real(719), true, true}};
    auto other_category = types.front();
    other_category.type_id = 3;
    other_category.category_bits = 1;
    other_category.combat_power = ai::real(73) / ai::real(11);
    types.push_back(other_category);
    world.host->types.clear();
    world.host->types_by_name.clear();
    for (const auto& type : types) world.host->types.emplace(type.type_id, &type);
    world.host->setup.players.push_back(foc::AiPlayer{3, "NEUTRAL", true, false, ""});
    world.host->setup.players.push_back(foc::AiPlayer{4, "ALLIED", false, true, ""});
    world.host->players.clear();
    for (const auto& player : world.host->setup.players) world.host->players.emplace(player.player, &player);
    world.view->players.push_back(foc::detail::ViewPlayer{3, 3, 2});
    world.view->players.push_back(foc::detail::ViewPlayer{4, 1, 3});
    world.view->units.clear();
    for (unsigned index = 0; index < 83; ++index) {
        ai::ViewUnit unit;
        unit.id = index + 1; unit.type = index % 3 + 1; unit.owner = index % 11 == 0 ? 9 : index % 5;
        unit.health = ai::real(1) / ai::real(index % 7 + 1);
        unit.visible_to = index % 16;
        unit.hardpoint_destroyed = {false, index % 2 == 0};
        unit.position.x = eawr::sim::math::Fixed::from_integer(static_cast<int>(index % 5) * 310 - 620).value();
        unit.position.y = eawr::sim::math::Fixed::from_integer(static_cast<int>(index % 7) * 210 - 630).value();
        world.view->units.push_back(unit);
    }
    // A non-AI player uses the authored visibility mask instead of omniscience.
    world.host->setup.players.front().ai = false;
    configure();
    const std::array<ai::Rect, 4> rectangles{{
        {ai::real(-1000), ai::real(-1000), ai::real(2000), ai::real(2000)},
        {ai::real(-413), ai::real(-217), ai::real(713), ai::real(507)},
        {ai::real(3000), ai::real(3000), ai::real(1), ai::real(1)},
        {ai::real(-1001), ai::real(99), ai::real(2), ai::real(803)}}};
    struct Query {
        std::uint64_t category;
        eawr::sim::tactical::PlayerId player;
        bool friendly;
        Real attenuator;
        eawr::sim::EntityId excluded;
    };
    const std::array<Query, 10> queries{{
        {all, 0, true, Real{}, 0}, {2, 1, false, ai::real(1) / ai::real(3), 0},
        {2, 2, true, ai::real(1) / ai::real(7), 13}, {1, 1, true, ai::real(1), 0},
        {all, 2, false, ai::real(1), 17}, {all, 9, false, ai::real(1) / ai::real(2), 0},
        {all, 1, false, Real{}, 0}, {all, 1, false, Real::from_repr(0x8000000000000000ULL), 0},
        {all, 3, false, ai::real(1) / ai::real(2), 0}, {2, 4, true, ai::real(1) / ai::real(5), 7}}};
    std::vector<std::uint64_t> expected;
    const auto read = [&](const Query& query, const auto& append) {
        append(grid.total_force(*world.host, *world.view, query.category, query.player, query.friendly, query.attenuator).repr);
        for (const auto& rect : rectangles) {
            append(grid.force(*world.host, *world.view, rect, query.category, query.player, query.friendly, query.attenuator, query.excluded).repr);
        }
    };
    for (const auto& query : queries) read(query, [&](auto value) { expected.push_back(value); });
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        QueryExecutor executor(workers);
        {
            const auto preparation = grid.prepare(&executor, *world.host, *world.view);
            grid.prepare_contributions();
            const auto prepass_phases = executor.phases;
            for (int repeat = 0; repeat < 2; ++repeat) {
                std::vector<std::uint64_t> actual;
                for (const auto& query : queries) read(query, [&](auto value) { actual.push_back(value); });
                expect(actual == expected, "PG-05/06: cell order, predicates, fractional health and query keys agree across workers");
            }
            expect(executor.phases == prepass_phases, "PG-05/06: all queries stay inline after the prepass");
            expect(executor.phases.size() <= 1 && executor.phases["ai-threat-cells"] == 0,
                "PG-05/06: only one contribution phase can run per prepass");
            expect(grid.query_counts().queries == queries.size() * 10
                && grid.query_counts().repeats == queries.size() * 10 - 8
                && grid.query_counts().cross_player > 0,
                "PG-05/06: repeated keys across query kinds and players are counted");
            if (workers != 1) expect(grid.query_counts().warm == grid.query_counts().queries
                && grid.query_counts().prepared_keys == 8,
                "PG-05/06: prior demand prepares all keys including distinct signed zero");
        }
        std::array<std::vector<std::uint64_t>, eawr::sim::tick_partition_count> concurrent;
        expect(executor.pool.execute(concurrent.size(), [&](const std::size_t partition) {
            for (const auto& query : queries) read(query, [&](auto value) { concurrent[partition].push_back(value); });
        }).has_value(), "PG-05/06: parallel unscoped readers complete");
        for (const auto& values : concurrent) expect(values == expected, "PG-05/06: Lua-style const readers preserve query results");
    }
    QueryExecutor executor(4);
    {
        const auto preparation = grid.prepare(&executor, *world.host, *world.view);
        const auto first = grid.total_force(*world.host, *world.view, all, 0, true, Real{});
        world.view->units.erase(world.view->units.begin() + 1);
        grid.service(*world.view, *world.host, 300);
        const auto changed = grid.total_force(*world.host, *world.view, all, 0, true, Real{});
        expect(changed.repr != first.repr && executor.phases.empty(),
            "PG-03: service invalidates cached totals after a death without dispatch");
        configure();
        expect(grid.total_force(*world.host, *world.view, all, 0, true, Real{}).repr == changed.repr,
            "PG-03: repartition invalidates the query cache");
        expect(executor.phases.empty(), "PG-03: repartition recomputes inline");
    }
    // Seed enough distinct demand for the fixed work-count partition threshold.
    {
        const auto preparation = grid.prepare(&executor, *world.host, *world.view);
        for (int denominator = 1; denominator <= 12; ++denominator)
            static_cast<void>(grid.total_force(*world.host, *world.view, all, 0, true,
                ai::real(1) / ai::real(denominator)));
    }
    executor.fail = true;
    bool refused = false;
    try {
        const auto preparation = grid.prepare(&executor, *world.host, *world.view);
        grid.prepare_contributions();
    } catch (const std::runtime_error&) {
        refused = true;
    }
    expect(refused, "PG-06: prepass executor failure cannot fabricate a threat result");
    expect(grid.total_force(*world.host, *world.view, all, 0, true, Real{}).repr != 0,
        "PG-06: failure unwinds preparation before later const readers");
    executor.fail = false;
    executor.phases.clear();
    {
        const auto preparation = grid.prepare(&executor, *world.host, *world.view);
        grid.prepare_contributions();
        expect(grid.query_counts().prepared_keys == 0,
            "PG-06: demand unused for one tick expires instead of accumulating");
        static_cast<void>(grid.total_force(*world.host, *world.view, all, 0, true, ai::real(1)));
    }
    // Change only health between ticks: a warm key must use the CURRENT completed view.
    const auto previous = grid.total_force(*world.host, *world.view, all, 0, true, ai::real(1));
    // Use a large contribution so the final single-precision fold cannot hide the change.
    world.view->units[3].health = ai::real(1) / ai::real(7);
    ++world.view->tick; // a new completed view (the unscoped query cache is bound to the view and its tick)
    const auto current = grid.total_force(*world.host, *world.view, all, 0, true, ai::real(1));
    expect(current.repr != previous.repr, "PG-06: current-view fixture detects stale health");
    {
        const auto preparation = grid.prepare(&executor, *world.host, *world.view);
        grid.prepare_contributions();
        expect(grid.total_force(*world.host, *world.view, all, 0, true, ai::real(1)).repr == current.repr
            && grid.query_counts().warm == 1, "PG-06: warm contributions read the current completed view");
    }
    // The same key stays warm while a unit's owner, and then its company's category, changes (#3681).
    const auto warm_equals_fresh = [&](const char* message) {
        ++world.view->tick;
        const auto fresh = grid.total_force(*world.host, *world.view, all, 1, true, ai::real(1));
        const auto fresh_category = grid.total_force(*world.host, *world.view, 2, 0, true, ai::real(1));
        const auto preparation = grid.prepare(&executor, *world.host, *world.view);
        grid.prepare_contributions();
        const auto warm = grid.total_force(*world.host, *world.view, all, 1, true, ai::real(1));
        const auto warm_category = grid.total_force(*world.host, *world.view, 2, 0, true, ai::real(1));
        expect(warm.repr == fresh.repr && warm_category.repr == fresh_category.repr
            && grid.query_counts().warm == 2 && grid.query_counts().cold == 0, message);
        return std::pair{warm.repr, warm_category.repr};
    };
    {
        // Seed the demand of both keys, so every pass below prepares them.
        const auto preparation = grid.prepare(&executor, *world.host, *world.view);
        static_cast<void>(grid.total_force(*world.host, *world.view, all, 1, true, ai::real(1)));
        static_cast<void>(grid.total_force(*world.host, *world.view, 2, 0, true, ai::real(1)));
    }
    const auto before = warm_equals_fresh("PG-06: warm keys equal the unprepared answer before any change");
    auto& changed_unit = world.view->units[3]; // a large LARGE-type contribution, so rounding cannot hide it
    expect(changed_unit.owner == 4, "PG-06: the owner fixture starts allied to player 1");
    changed_unit.owner = 2;
    const auto moved = warm_equals_fresh("PG-06: a warm key reads a unit's current owner");
    expect(moved.first != before.first, "PG-06: the owner fixture changes the allied total");
    changed_unit.type = 3; // the type whose category bit is 1, not 2
    const auto recategorized = warm_equals_fresh("PG-06: a warm key reads a unit's current category");
    expect(recategorized.second != moved.second, "PG-06: the category fixture changes the category's total");
}


// #3681: a pass prepares at most max_prepared_keys keys, the first ones in key order; the others stay on the cold path with
// the same bits, at every worker count.
void threat_prepared_key_cap() {
    World world;
    auto second = world.view->units.front();
    world.view->units.clear();
    for (unsigned id = 1; id <= 3; ++id) {
        second.id = id; second.owner = id % 2 + 1; second.health = ai::real(1) / ai::real(id + 1);
        world.view->units.push_back(second);
    }
    world.host->setup.content.types.front().combat_power = ai::real(73);
    ai::ThreatGrid grid;
    grid.partition(foc::AiBounds{ai::real(-1000), ai::real(1000), ai::real(1000), ai::real(-1000)}, 5, 5, ai::Constants{});
    grid.service(*world.view, *world.host, 0);
    const auto all = ~std::uint64_t{};
    const ai::Rect area{ai::real(-1000), ai::real(-1000), ai::real(2000), ai::real(2000)};
    constexpr std::size_t cap = ai::ThreatGrid::max_prepared_keys;
    const auto read = [&](const std::size_t keys) {
        std::vector<std::uint64_t> values;
        for (std::size_t key = 0; key < keys; ++key) {
            const Real attenuator = ai::real(1) / ai::real(static_cast<std::int64_t>(key) + 1);
            values.push_back(grid.total_force(*world.host, *world.view, all, 0, true, attenuator).repr);
            values.push_back(grid.force(*world.host, *world.view, area, all, 1, true, attenuator, 0).repr);
        }
        return values;
    };
    for (const std::size_t keys : {cap, cap + 9}) {
        const auto expected = read(keys);
        expect(std::set<std::uint64_t>(expected.begin(), expected.end()).size() > cap / 2, "key cap: the keys give distinct answers");
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            QueryExecutor executor(workers);
            {
                const auto preparation = grid.prepare(&executor, *world.host, *world.view);
                static_cast<void>(read(keys));
            }
            const auto preparation = grid.prepare(&executor, *world.host, *world.view);
            grid.prepare_contributions();
            expect(grid.query_counts().prepared_keys == cap && grid.query_counts().capped_keys == keys - cap,
                "key cap: a pass prepares at most the cap and counts the rest");
            expect(read(keys) == expected, "key cap: answers are bit-equal below and above the cap");
            expect(grid.query_counts().warm == 2 * cap && grid.query_counts().cold == 2 * (keys - cap),
                "key cap: only the keys above the cap take the cold path");
        }
    }
}


// PF item 5: queries outside a preparation are memoized per completed view and grid state. Random fixtures over every key kind
// and owner filter (neutral, allied, unknown owner, exclusions, signed-zero attenuators), with deaths and removals between
// ticks: every cached answer is bit-equal to a fresh grid's uncached answer, from repeated and from parallel readers.
void threat_unscoped_cache_equality() {
    World world;
    auto& types = world.host->setup.content.types;
    types.front().combat_power = ai::real(3);
    types.front().weapons = {{0, ai::real(127), ai::real(431), true, true}, {1, ai::real(251) / ai::real(7), ai::real(719), true, true}};
    auto large = types.front(); large.type_id = 2; large.name = "LARGE"; large.combat_power = ai::real(16777216); types.push_back(large);
    auto other = types.front(); other.type_id = 3; other.name = "OTHER"; other.category_bits = 1;
    other.combat_power = ai::real(73) / ai::real(11); types.push_back(other);
    world.host->types.clear(); world.host->types_by_name.clear();
    for (const auto& type : types) world.host->types.emplace(type.type_id, &type);
    world.host->setup.players.push_back(foc::AiPlayer{3, "NEUTRAL", true, false, ""});
    world.host->setup.players.push_back(foc::AiPlayer{4, "ALLIED", false, true, ""});
    world.host->setup.players.front().ai = false;
    world.host->players.clear();
    for (const auto& player : world.host->setup.players) world.host->players.emplace(player.player, &player);
    world.view->players.push_back(foc::detail::ViewPlayer{3, 3, 2});
    world.view->players.push_back(foc::detail::ViewPlayer{4, 1, 3});
    std::mt19937_64 random(0x5EEDC0DEULL);
    const auto pick = [&](std::uint64_t n) { return random() % n; };
    const std::array<eawr::sim::tactical::PlayerId, 6> owners{0, 1, 2, 3, 4, 9};
    world.view->units.clear();
    for (unsigned index = 0; index < 120; ++index) {
        ai::ViewUnit unit;
        unit.id = index + 1; unit.type = static_cast<unsigned>(pick(3) + 1); unit.owner = owners[pick(owners.size())];
        unit.health = ai::real(static_cast<std::int64_t>(pick(9) + 1)) / ai::real(9);
        unit.visible_to = static_cast<std::uint32_t>(pick(32));
        unit.position.x = eawr::sim::math::Fixed::from_integer(static_cast<int>(pick(1900)) - 950).value();
        unit.position.y = eawr::sim::math::Fixed::from_integer(static_cast<int>(pick(1900)) - 950).value();
        world.view->units.push_back(unit);
    }
    ai::ThreatGrid grid;
    grid.partition(foc::AiBounds{ai::real(-1000), ai::real(1000), ai::real(1000), ai::real(-1000)}, 7, 6, ai::Constants{});
    const auto all = ~std::uint64_t{};
    const std::array<Real, 5> attenuators{Real{}, Real::from_repr(0x8000000000000000ULL), ai::real(1), ai::real(1) / ai::real(3), ai::real(5) / ai::real(7)};
    struct Query { bool area; std::uint64_t category; eawr::sim::tactical::PlayerId player; bool friendly; Real attenuator; ai::Rect rect; eawr::sim::EntityId excluded; };
    const auto ask = [&](const ai::ThreatGrid& on, const Query& q) {
        return q.area ? on.force(*world.host, *world.view, q.rect, q.category, q.player, q.friendly, q.attenuator, q.excluded).repr
                      : on.total_force(*world.host, *world.view, q.category, q.player, q.friendly, q.attenuator).repr;
    };
    std::int64_t frame = 0;
    for (int tick = 0; tick < 5; ++tick) {
        grid.service(*world.view, *world.host, frame);
        std::vector<Query> queries;
        for (int index = 0; index < 80; ++index) {
            const std::uint64_t categories[3]{all, 1, 2};
            const auto x = static_cast<int>(pick(2200)) - 1100, y = static_cast<int>(pick(2200)) - 1100;
            queries.push_back({pick(2) == 0, categories[pick(3)], owners[pick(owners.size())], pick(2) == 0, attenuators[pick(attenuators.size())],
                {ai::real(x), ai::real(y), ai::real(static_cast<std::int64_t>(pick(1400) + 1)), ai::real(static_cast<std::int64_t>(pick(1400) + 1))},
                pick(4) == 0 ? static_cast<eawr::sim::EntityId>(pick(130)) : 0});
        }
        std::vector<std::uint64_t> expected;
        for (const auto& q : queries) { const ai::ThreatGrid fresh = grid; expected.push_back(ask(fresh, q)); }
        std::vector<std::uint64_t> first, again;
        for (const auto& q : queries) first.push_back(ask(grid, q));
        for (auto at = queries.rbegin(); at != queries.rend(); ++at) again.insert(again.begin(), ask(grid, *at));
        expect(first == expected, "item 5: unscoped cached answers equal a fresh grid's uncached answers bit for bit");
        expect(again == expected, "item 5: repeated unscoped answers (cache hits, reverse order) equal the uncached answers");
        QueryExecutor executor(4);
        std::array<std::vector<std::uint64_t>, eawr::sim::tick_partition_count> concurrent;
        expect(executor.pool.execute(concurrent.size(), [&](const std::size_t partition) {
            for (const auto& q : queries) concurrent[partition].push_back(ask(grid, q));
        }).has_value(), "item 5: parallel unscoped readers complete");
        for (const auto& values : concurrent) expect(values == expected, "item 5: parallel readers through the shared cache answer the uncached bits");
        // Between ticks: deaths (health), removals and a new completed view.
        for (int change = 0; change < 6 && !world.view->units.empty(); ++change) {
            auto& unit = world.view->units[pick(world.view->units.size())];
            unit.health = ai::real(static_cast<std::int64_t>(pick(9) + 1)) / ai::real(10);
        }
        for (int removal = 0; removal < 4 && world.view->units.size() > 1; ++removal)
            world.view->units.erase(world.view->units.begin() + static_cast<std::ptrdiff_t>(pick(world.view->units.size())));
        ++world.view->tick;
        frame += 300;
        grid.service(*world.view, *world.host, frame);
        std::vector<std::uint64_t> after, fresh_after;
        for (const auto& q : queries) { after.push_back(ask(grid, q)); const ai::ThreatGrid fresh = grid; fresh_after.push_back(ask(fresh, q)); }
        expect(after == fresh_after, "item 5: after deaths and removals no cached answer from the earlier view survives");
    }
    // A second completed view in the SAME tick (object scripts after the AI service) with other contents: the host's view
    // changes, so no answer from the first view may be reused; a query on a view that is not the host's is never cached.
    std::vector<Query> probe;
    for (int index = 0; index < 40; ++index)
        probe.push_back({index % 2 == 0, all, owners[static_cast<std::size_t>(index) % owners.size()], index % 3 == 0, ai::real(1),
            {ai::real(-1000), ai::real(-1000), ai::real(2000), ai::real(2000)}, 0});
    std::vector<std::uint64_t> before;
    for (const auto& q : probe) before.push_back(ask(grid, q));
    auto second = std::make_shared<ai::WorldView>(*world.view); // same tick
    for (auto& unit : second->units) unit.health = ai::real(1) / ai::real(3);
    const auto first_view = world.view;
    world.view = second;
    world.host->view = second;
    std::vector<std::uint64_t> on_second, fresh_second;
    for (const auto& q : probe) { on_second.push_back(ask(grid, q)); const ai::ThreatGrid fresh = grid; fresh_second.push_back(ask(fresh, q)); }
    expect(on_second == fresh_second && on_second != before,
        "item 5: a new host view in the same tick answers from its own contents, not the cached first view");
    world.view = first_view; // a view that is no longer the host's: answered uncached, equal to a fresh grid
    std::vector<std::uint64_t> off_host, fresh_off;
    for (const auto& q : probe) { off_host.push_back(ask(grid, q)); const ai::ThreatGrid fresh = grid; fresh_off.push_back(ask(fresh, q)); }
    expect(off_host == fresh_off && off_host == before, "item 5: queries on a view that is not the host's are not cached");
}

void threat_flat_storage() {
    World world;
    auto& types = world.host->setup.content.types;
    types.front().weapons = {{0, ai::real(127), ai::real(431), true, true},
        {1, ai::real(251) / ai::real(7), ai::real(719), true, true}};
    auto large = types.front(); large.type_id = 2; large.name = "LARGE"; large.combat_power = ai::real(16777216);
    large.weapons.clear(); types.push_back(large);
    auto other = large; other.type_id = 3; other.name = "OTHER"; other.category_bits = 1;
    other.combat_power = ai::real(73) / ai::real(11); types.push_back(other);
    auto zero_power = types.front(); zero_power.type_id = 4; zero_power.name = "ZERO_POWER";
    zero_power.category_bits = 8; zero_power.combat_power = Real{}; types.push_back(zero_power);
    auto zero_health = types.front(); zero_health.type_id = 5; zero_health.name = "ZERO_HEALTH";
    zero_health.category_bits = 16; types.push_back(zero_health);
    world.host->setup.content.categories.emplace("ZERO_POWER", 8);
    world.host->setup.content.categories.emplace("ZERO_HEALTH", 16);
    world.host->types.clear(); world.host->types_by_name.clear();
    for (const auto& type : types) {
        world.host->types.emplace(type.type_id, &type); world.host->types_by_name.emplace(type.name, &type);
    }
    world.host->setup.players.front().ai = false;
    world.host->setup.players.push_back(foc::AiPlayer{3, "NEUTRAL", true, false, ""});
    world.host->setup.players.push_back(foc::AiPlayer{4, "ALLIED", false, true, ""});
    world.host->players.clear();
    for (const auto& player : world.host->setup.players) world.host->players.emplace(player.player, &player);
    world.view->players.push_back(foc::detail::ViewPlayer{3, 3, 2});
    world.view->players.push_back(foc::detail::ViewPlayer{4, 1, 3});
    // Repeated owner traversal must repeat its individual rounded additions.
    world.view->players.push_back(world.view->players.front());
    constexpr eawr::sim::EntityId first = std::uint64_t{1} << 48;
    constexpr eawr::sim::EntityId stride = 1000003;
    const auto q = [](int value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    world.view->units.clear();
    for (unsigned index = 0; index < 96; ++index) {
        ai::ViewUnit unit;
        unit.id = first + index * stride; unit.type = index % 3 + 1;
        unit.owner = index % 11 == 0 ? 9 : index % 5;
        unit.health = ai::real(1) / ai::real(index % 7 + 1);
        unit.visible_to = index % 16;
        unit.hardpoint_destroyed = {false, index % 2 == 0};
        unit.position = {q(static_cast<int>(index % 5) * 310 - 620),
            q(static_cast<int>(index % 7) * 210 - 630), {}};
        world.view->units.push_back(unit);
    }
    world.view->units[1].type = 5; world.view->units[1].health = Real{};
    world.view->units[2].type = 4; world.view->units[2].health = ai::real(1); world.view->units[2].owner = 2;
    const foc::AiBounds bounds{ai::real(-1000), ai::real(1000), ai::real(1000), ai::real(-1000)};
    const auto all = ~std::uint64_t{};
    const auto negative_zero = Real::from_repr(0x8000000000000000ULL);
    const std::array<ai::Rect, 6> rectangles{{
        {ai::real(-1000), ai::real(-1000), ai::real(2000), ai::real(2000)},
        {ai::real(-600), ai::real(-600), ai::real(400), ai::real(400)},
        {ai::real(-1001), ai::real(99), ai::real(2), ai::real(803)},
        {ai::real(3000), ai::real(3000), ai::real(1), ai::real(1)},
        {Real{}, Real{}, ai::real(400), ai::real(400)},
        {negative_zero, Real{}, ai::real(400), ai::real(400)}}};
    const auto read = [&](const ai::ThreatGrid& subject) {
        std::vector<std::uint64_t> result;
        for (const auto category : {all, std::uint64_t{1}, std::uint64_t{2}, std::uint64_t{8}, std::uint64_t{16}})
            for (const auto attenuation : {Real{}, negative_zero, ai::real(1) / ai::real(3), ai::real(1)})
                for (const auto player : {0U, 1U, 2U, 3U, 4U, 9U}) for (const bool friendly : {false, true}) {
                    result.push_back(subject.total_force(*world.host, *world.view, category, player, friendly, attenuation).repr);
                    for (const auto& rect : rectangles) for (const auto excluded : {eawr::sim::EntityId{}, first + 13 * stride})
                        result.push_back(subject.force(*world.host, *world.view, rect, category, player, friendly, attenuation, excluded).repr);
                }
        return result;
    };
    ai::ThreatGrid grid;
    grid.partition(bounds, 5, 5, ai::Constants{}); grid.service(*world.view, *world.host, 0);
    expect(grid.total_force(*world.host, *world.view, 8, 0, true, ai::real(1)).repr == Real{}.repr
        && grid.total_force(*world.host, *world.view, 16, 0, true, ai::real(1)).repr == Real{}.repr,
        "PG-06: admitted zero-power and zero-health categories have zero totals");
    expect(grid.force(*world.host, *world.view, rectangles.front(), 8, 2, true, Real{}, 0) > Real{},
        "PG-05/06: a zero company total still admits nonzero weapon-entry threat");
    const auto verify = [&](ai::ThreatGrid& subject, QueryExecutor& executor) {
        const auto expected = read(subject); // Original const, uncached formula is the oracle.
        {
            const auto preparation = subject.prepare(&executor, *world.host, *world.view);
            expect(read(subject) == expected, "PG-05/06: sparse-ID cold queries equal the original formula");
        }
        {
            const auto preparation = subject.prepare(&executor, *world.host, *world.view);
            static_cast<void>(subject.total_force(*world.host, *world.view, all, 0, true, Real{}));
            subject.prepare_contributions();
            const auto phases = executor.phases;
            executor.queries_only = true;
            expect(read(subject) == expected && subject.query_counts().scalar_hits == 0,
                "PG-05/06: flat rows preserve every oracle bit and clear pre-prepass scalars");
            expect(read(subject) == expected, "PG-05/06: scalar hits retain signed-zero keys and all query events");
            expect(subject.query_counts().queries == 1 + expected.size() * 2
                && subject.query_counts().warm == expected.size() * 2
                && subject.query_counts().cold == 1 && subject.query_counts().scalar_hits == expected.size()
                && subject.query_counts().prepared_keys == 20 && executor.phases == phases,
                "PG-05/06: warm, cold, scalar-hit and full-key demand contracts stay exact without query dispatch");
            executor.queries_only = false;
        }
        expect(read(subject) == expected, "PG-05/06: scope exit expires prepared pointers before const readers");
    };
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        QueryExecutor executor(workers); executor.reverse = workers == 8;
        verify(grid, executor);
        expect(executor.phases["ai-threat-total"] == 1, "PG-05/06: flat arithmetic uses the existing fixed partition phase");
    }
    world.view->units[0].position.x = q(700);
    world.view->units[1].owner = 4;
    world.view->units[2].health = ai::real(1) / ai::real(7);
    world.view->units[3].hardpoint_destroyed[1] = true;
    world.view->units[4].type = 3;
    world.view->units[5].visible_to = 0;
    world.view->units.erase(world.view->units.begin() + 6);
    auto born = world.view->units.back(); born.id += stride; world.view->units.push_back(born);
    grid.service(*world.view, *world.host, 300);
    QueryExecutor executor(4); executor.reverse = true;
    verify(grid, executor);
    grid.partition(bounds, 7, 3, ai::Constants{}); grid.service(*world.view, *world.host, 600);
    verify(grid, executor);
    auto copied = grid;
    grid.partition(bounds, 2, 2, ai::Constants{});
    verify(copied, executor);
    const auto expected = copied.total_force(*world.host, *world.view, all, 0, true, Real{});
    const auto retry_expected = read(copied);
    executor.partial_failure = true;
    {
        const auto preparation = copied.prepare(&executor, *world.host, *world.view);
        bool refused = false;
        try { copied.prepare_contributions(); } catch (const std::runtime_error&) { refused = true; }
        expect(copied.query_counts().prepared_keys == 0, "PG-05/06: a failed prepass counts no prepared key");
        expect(refused && copied.total_force(*world.host, *world.view, all, 0, true, Real{}).repr == expected.repr
            && copied.query_counts().warm == 0 && copied.query_counts().cold == 1,
            "PG-05/06: a partially executed prepass publishes no rows even when failure is caught inside preparation");
        executor.partial_failure = false;
        copied.prepare_contributions();
        const auto phases = executor.phases;
        executor.queries_only = true;
        expect(read(copied) == retry_expected && copied.query_counts().warm == retry_expected.size()
            && executor.phases == phases,
            "PG-05/06: retry in the same preparation publishes only complete fresh rows");
        executor.queries_only = false;
    }
    executor.partial_failure = false;
    ai::Engine engine(world.host, {}, {});
    auto& native_grid = ai::EngineContractAccess::grid(engine);
    native_grid = copied;
    verify(native_grid, executor); // Leave demand recorded at the save boundary.
    auto scripts = auth::ScriptScheduler::create({}, {});
    expect(scripts.has_value(), "PG-05/06: threat restore fixture creates its scheduler");
    if (!scripts) return;
    const std::string identity(64, 'a');
    const auto saved = engine.save_tactical_native(identity, scripts.value());
    expect(saved.has_value(), "PG-05/06: a demanded threat grid saves its authoritative state");
    if (!saved) return;
    const auto saved_units = world.view->units;
    for (const bool same_size : {false, true}) {
        world.view->units = saved_units;
        if (same_size) {
            for (auto& unit : world.view->units) unit.id += stride * 1000;
        } else {
            world.view->units.resize(7);
        }
        native_grid.partition(bounds, 2, 2, ai::Constants{});
        native_grid.service(*world.view, *world.host, 900);
        verify(native_grid, executor); // Build a stale layout with different ids/size/geometry.
        world.view->units = saved_units;
        expect(engine.restore_tactical_native(saved.value(), identity, scripts.value()).has_value(),
            "PG-05/06: decode into a non-fresh engine invalidates stale slot ids, sizes and cell references");
        verify(native_grid, executor);
        expect(engine.save_tactical_native(identity, scripts.value()).value() == saved.value(),
            "PG-05/06: flat rows, topology references and demand hints never enter native bytes");
    }
}


// EX-46: a squadron member is its team container, which has no weapon state. Target_In_Range fires for
// it when the team leader holds the formation's enemy target within its weapon reach; a ship member
// still fires on its own attack target.
void squadron_target_in_range() {
    namespace tactical = eawr::sim::tactical;
    namespace math = eawr::sim::math;
    World world;
    const auto at = [](std::int64_t x) { return math::Vec3{math::Fixed::from_integer(x).value(), {}, {}}; };
    const auto unit = [&](sim::EntityId id, tactical::PlayerId owner, std::int64_t x) {
        ai::ViewUnit entry;
        entry.id = id;
        entry.type = 1;
        entry.owner = owner;
        entry.position = at(x);
        return entry;
    };
    // IDs ascend: container 10 (leader 11, second craft 12), ship 20, enemy 30.
    auto container = unit(10, 1, 0);
    container.container = true;
    container.members = {11, 12};
    container.formation_target = 30;
    auto leader = unit(11, 1, 0);
    leader.craft = true;
    leader.squadron = 10;
    auto second = leader;
    second.id = 12;
    auto ship = unit(20, 1, 0);
    ship.attack_target = 30;
    auto enemy = unit(30, 2, 800);
    const auto publish = [&](std::vector<ai::ViewUnit> units) {
        auto next = std::make_shared<ai::WorldView>(*world.view);
        next->units = std::move(units);
        world.view = next;
        world.host->view = next;
    };
    auth::ModuleManifest manifest;
    expect(manifest.add("RANGE.LUA", "function Default_Target_In_Range(tf, unit, target) end\n").has_value(),
        "EX-46: handler fixture loads");
    auth::SessionConfig config;
    config.tick_duration = auth::TickDuration{1, 30};
    auto scripts = auth::ScriptScheduler::create(std::move(config), std::move(manifest));
    expect(scripts.has_value() && scripts.value().create_instance(1, "RANGE.LUA").has_value(), "EX-46: plan instance loads");
    if (!scripts) return;
    ai::Engine engine(world.host, {}, {ai::PlanDef{}});
    ai::EngineContractAccess::event_force(engine, scripts.value(), {10, 20});
    const auto fired = [&](std::vector<ai::ViewUnit> units) {
        publish(std::move(units));
        std::vector<std::pair<std::uint64_t, std::uint64_t>> pairs;
        for (const auto& event : ai::EngineContractAccess::run_events(engine)) {
            if (event.name != "Default_Target_In_Range" || event.arguments.size() != 3) continue;
            pairs.emplace_back(std::get<auth::Handle>(event.arguments[1].data).id, std::get<auth::Handle>(event.arguments[2].data).id);
        }
        return pairs;
    };
    using Pairs = std::vector<std::pair<std::uint64_t, std::uint64_t>>;
    auto leader_holding = leader;
    leader_holding.attack_target = 30;
    auto second_holding = second;
    second_holding.attack_target = 30;
    // 800 apart, beyond the 500 reach: the leader holds the target but it is not in range yet.
    expect(fired({container, leader_holding, second_holding, ship, enemy}) == Pairs{{20, 30}},
        "EX-46: an out-of-range squadron stays silent while a ship member fires on its own target");
    enemy.position = at(400);
    expect(fired({container, leader_holding, second_holding, ship, enemy}) == Pairs{{10, 30}},
        "EX-46: the container fires once the leader holds the formation target within reach");
    expect(fired({container, leader_holding, second_holding, ship, enemy}).empty(), "EX-46: the same target does not repeat");
    expect(fired({container, leader, second_holding, ship, enemy}).empty(),
        "EX-46: a leader without the target does not fire, whatever the other craft hold");
    expect(fired({container, leader_holding, second_holding, ship, enemy}) == Pairs{{10, 30}},
        "EX-46: reacquiring the target fires again");
    auto friendly = enemy;
    friendly.owner = 1;
    expect(fired({container, leader_holding, second_holding, ship, friendly}).empty(),
        "EX-46: a friendly formation target is not a target in range");
    enemy.position = at(2000);
    expect(fired({container, leader_holding, second_holding, ship, enemy}).empty(), "EX-46: leaving the reach ends the range");
    enemy.position = at(400);
    expect(fired({container, second_holding, ship, enemy}) == Pairs{{10, 30}},
        "EX-46: the next live craft leads when the first dies");
}


// FH-23: the Lua freestore must see formation state even though the container has
// neither a ship locomotor nor weapon state. Exercise the real snapshot and bindings.
// WLD-10: the engine's stand-in for the Crusader's point-defence object script. It reads the deadly enemy's
// projectile types, switches LASER_DEFENSE on once a second per object, and only for an AI-owned,
// ready, inactive Crusader whose deadly enemy fires an affected projectile.
void point_defence_stand_in() {
    namespace math = eawr::sim::math;
    const auto fixed = [](std::int64_t value) { return math::Fixed::from_integer(value).value(); };
    const auto at = [&](std::int64_t x) { return math::Vec3{fixed(x), {}, {}}; };
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    // Unit 1: the AI's Crusader. Unit 2 fires a missile; unit 3 fires a laser-class shot only.
    setup.units = {{1, 100, 2, at(0), math::identity_quat(), {}}, {2, 101, 1, at(900), math::identity_quat(), {}},
        {3, 102, 1, at(-900), math::identity_quat(), {}}};
    tactical::AbilityProfile laser;
    laser.kind = tactical::AbilityKind::laser_defense;
    laser.expiration_frames = 1050;
    laser.recharge_frames = 1800;
    laser.recharge_at_activation = true;
    laser.gui_activated_ability_name = "Point_Defence";
    tactical::SpecialAbilityProfile handler;
    handler.name = "Point_Defence";
    handler.kind = tactical::SpecialAbilityKind::laser_defense;
    handler.style = tactical::SpecialActivationStyle::user_input;
    handler.service_interval = 1;
    handler.defence_duration_frames = 1050;
    handler.defence_look_frames = 15;
    handler.defence_radius = fixed(500);
    handler.defence_min_travel = fixed(100);
    handler.defence_categories = tactical::defence_category_missile;
    tactical::UnitAbilityProfile profile;
    profile.type_id = 100;
    profile.abilities = {laser};
    profile.special = {handler};
    tactical::AbilityTable table;
    table.profiles = {profile};
    tactical::CombatTable combat;
    tactical::CombatProfile crusader, missile_ship, laser_ship;
    crusader.type_id = 100;
    missile_ship.type_id = 101;
    laser_ship.type_id = 102;
    combat.profiles = {crusader, missile_ship, laser_ship};
    for (const bool omitted : {false, true}) for (const bool owned_by_ai : {true, false}) {
        auto created = tactical::TacticalSession::create(setup, {}, {}, {}, std::nullopt, combat, {}, table);
        expect(created.has_value(), "WLD-10: point defence world starts");
        if (!created) return;
        auto world = std::move(created).value();
        auto host = ai::make_tactical_host();
        foc::AiType shooter, lasers, defender;
        defender.type_id = 100; defender.locomotor = true; defender.point_defence_script = true;
        defender.lua_script = "ObjectScript_PointDefense";
        shooter.type_id = 101; shooter.locomotor = true; shooter.hardpoint_projectiles = {0, 300};
        lasers.type_id = 102; lasers.locomotor = true; lasers.hardpoint_projectiles = {301};
        host->setup.content.types = {defender, shooter, lasers};
        host->types.emplace(100, &host->setup.content.types[0]);
        host->types.emplace(101, &host->setup.content.types[1]);
        host->types.emplace(102, &host->setup.content.types[2]);
        host->setup.content.projectile_categories.emplace(300, foc::ai_projectile_missile);
        const std::string root = "Data/Scripts/GameObject/OBJECTSCRIPT_POINTDEFENSE.lua";
        const auto notes = foc::object_script_load_notes(host->setup, omitted
            ? std::map<std::string, std::string>{} : std::map<std::string, std::string>{{root, "function main() end"}});
        expect(notes.size() == (omitted ? 1U : 0U), "SOS-46: point defence root availability is classified");
        for (const auto& note : notes) host->omitted_object_scripts.insert(*note.logical_path);
        host->view = foc::detail::build_view(world, *world.snapshot());
        ai::Engine engine(host, {}, {});
        if (owned_by_ai) ai::EngineContractAccess::collect_fixture(engine);
        const auto count = [&](const std::int64_t frame) {
            ai::EngineContractAccess::point_defence(engine, frame);
            return ai::EngineContractAccess::point_defence_orders(engine);
        };
        expect(count(1) == 0, "WLD-10: with no threat nobody switches laser defence on");
        ai::EngineContractAccess::threat(engine, 1, 3, 5);
        expect(count(1) == 0, "WLD-10: a deadly enemy that fires only lasers does not switch it on");
        ai::EngineContractAccess::threat(engine, 1, 2, 9);
        expect(count(2) == 0, "WLD-10: the object's phase in the second decides when it looks");
        const auto issued = count(1);
        if (!owned_by_ai || omitted) {
            expect(issued == 0, "SOS-46: absent point defence Lua never makes native decisions");
            if (omitted) {
                expect(world.submit({{0, 2, 0}, {1}, tactical::AbilityPayload{
                    tactical::AbilityKind::laser_defense, tactical::AbilityAction::activate}}).has_value(),
                    "SOS-46: missing script preserves manual point defence input");
                expect(world.step(sim::InlineExecutor{}).has_value(), "SOS-46: manual point defence steps");
                host->view = foc::detail::build_view(world, *world.snapshot());
                expect(foc::detail::ability_view(*host, *host->view->find(1), tactical::AbilityKind::laser_defense).active,
                    "SOS-46: missing script preserves manual point defence activation");
            }
            continue;
        }
        expect(issued == 1, "WLD-10: a deadly enemy with a missile switches laser defence on");
        const auto command = ai::EngineContractAccess::last_order(engine);
        expect(command && command->verb == foc::verb_ability && command->arguments.size() == 4
            && std::get<auth::Handle>(command->arguments[1].data).id == 1
            && std::get<Real>(command->arguments[2].data) == Real(static_cast<int>(tactical::AbilityKind::laser_defense))
            && std::get<Real>(command->arguments[3].data) == Real(static_cast<int>(tactical::AbilityAction::activate)),
            "WLD-10: the request is the ordinary ability activation of the Crusader");
        // The command has to survive the translation into a world order as well: an ability kind beyond the
        // verb's bound would be dropped as malformed, and the stand-in's decision would never reach the world.
        const auto translated = foc::tactical_ai_detail::translate_order(*command);
        const auto* translated_payload = translated ? std::get_if<tactical::AbilityPayload>(&translated.value().payload) : nullptr;
        expect(translated_payload != nullptr && translated_payload->ability == tactical::AbilityKind::laser_defense
            && translated_payload->action == tactical::AbilityAction::activate
            && translated.value().units == std::vector<eawr::sim::EntityId>{1} && translated.value().issuer == 2,
            "WLD-10: the stand-in's request translates to LASER_DEFENSE activate for the Crusader");
        // Once the world has it on, the stand-in leaves it alone.
        tactical::PlayerCommand activate{{world.completed_tick(), 2, 0}, {1},
            tactical::AbilityPayload{tactical::AbilityKind::laser_defense, tactical::AbilityAction::activate}};
        expect(world.submit(activate).has_value(), "WLD-10: the world accepts the activation");
        const eawr::platform::ThreadWorkerAdapter executor(1);
        expect(world.step(executor).has_value(), "WLD-10: the world steps");
        host->view = foc::detail::build_view(world, *world.snapshot());
        expect(count(31) == issued, "WLD-10: an active laser defence is not requested again");
    }
}


void corrupt_systems_stand_in() {
    namespace math = eawr::sim::math;
    const auto fixed = [](std::int64_t value) { return math::Fixed::from_integer(value).value(); };
    for (const bool omitted : {false, true}) for (const bool human : {false, true}) {
        auto host = ai::make_tactical_host();
        host->setup.players = {{1, "REBEL", false, false, ""}, {2, "UNDERWORLD", false, !human, ""},
            {3, "NEUTRAL", true, false, ""}};
        for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
        foc::AiType hero, enemy_type;
        hero.type_id = 100; hero.corrupt_systems_script = true;
        hero.lua_script = "ObjectScript_IG2000";
        enemy_type.type_id = 101; enemy_type.combat_power = Real(1000);
        host->setup.content.types = {hero, enemy_type};
        const std::string root = "Data/Scripts/GameObject/OBJECTSCRIPT_IG2000.lua";
        const auto notes = foc::object_script_load_notes(host->setup, omitted
            ? std::map<std::string, std::string>{} : std::map<std::string, std::string>{{root, "function main() end"}});
        expect(notes.size() == (omitted ? 1U : 0U), "SOS-46: corrupt systems root availability is classified");
        for (const auto& note : notes) host->omitted_object_scripts.insert(*note.logical_path);
        host->types.emplace(100, &host->setup.content.types[0]);
        host->types.emplace(101, &host->setup.content.types[1]);
        auto view = std::make_shared<foc::detail::WorldView>();
        view->players = {{1, 1, 0}, {2, 2, 1}, {3, 3, 2}};
        foc::detail::ViewUnit source, enemy;
        source.id = 1; source.type = 100; source.owner = 2; source.team = 2;
        tactical::AbilityStatus status;
        status.kind = tactical::AbilityKind::corrupt_systems; status.ready = true;
        source.abilities = {status};
        enemy.id = 2; enemy.type = 101; enemy.owner = 1; enemy.team = 1;
        enemy.position.x = fixed(200); enemy.shield = Real(1);
        view->units = {source, enemy};
        auto neutral = enemy; neutral.id = 99; neutral.owner = neutral.team = 3;
        view->units.push_back(neutral);
        host->view = view;
        ai::Engine engine(host, {}, {});
        if (!human) ai::EngineContractAccess::collect_fixture(engine);
        const auto service = [&](std::int64_t frame) {
            std::sort(view->units.begin(), view->units.end(), [](const auto& left, const auto& right) { return left.id < right.id; });
            ai::EngineContractAccess::corrupt_systems(engine, frame);
            return ai::EngineContractAccess::point_defence_orders(engine);
        };
        expect(service(1) == 0, "WHE-67: threat equal to 1000 does not cast");
        enemy.id = 3; enemy.position.x = fixed(300);
        view->units.push_back(enemy);
        expect(service(2) == 0, "WHE-67: service waits for the object's one-second phase");
        expect(service(1) == (human || omitted ? 0U : 1U), "SOS-46: only an AI with a present script casts above the threshold");
        if (human || omitted) continue;
        const auto* command = ai::EngineContractAccess::last_order(engine);
        expect(command && command->arguments.size() == 7
            && std::get<Real>(command->arguments[4].data) == Real(250),
            "WHE-68: a small cluster casts at its planar mean");
        if (command) expect(foc::tactical_ai_detail::translate_order(*command).has_value(),
            "WHE-67: the native point activation reaches the ordinary command path");
        view->units[1].shield = view->units[2].shield = Real{};
        expect(service(31) == 1, "WHE-67: unshielded enemies are ignored without a deadly enemy");
        ai::EngineContractAccess::threat(engine, 1, 2, 10);
        enemy_type.combat_power = Real(1001);
        host->setup.content.types[1].combat_power = enemy_type.combat_power;
        expect(service(31) == 2, "WHE-67: an unshielded deadly enemy still triggers corruption");
        view->units[0].abilities[0].ready = false;
        expect(service(61) == 2, "WHE-67: a cooling-down hero does not issue another request");
        view->units[0].abilities[0].ready = true;
        for (auto& unit : view->units) if (unit.owner == 1) unit.shield = Real(1);
        for (std::uint64_t id = 4; id <= 6; ++id) {
            enemy.id = id; enemy.shield = Real(1); enemy.position.x = fixed(250);
            view->units.push_back(enemy);
        }
        ai::AiRandom draws;
        draws.set_seed(ai::EngineContractAccess::selection_seed(engine, 2));
        for (unsigned draw = 0; draw < 4; ++draw) static_cast<void>(draws.next());
        expect(service(91) == 3 && ai::EngineContractAccess::selection_seed(engine, 2) == draws.seed(),
            "WHE-68: five candidates use exactly two random planar cluster centers");
    }
}


void corrupt_systems_cluster_coordinates() {
    namespace math = eawr::sim::math;
    const auto fixed = [](std::int64_t value) { return math::Fixed::from_integer(value).value(); };
    const auto at = [&](std::int64_t x, std::int64_t y) { return math::Vec3{fixed(x), fixed(y), {}}; };
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        tactical::TacticalSetup setup;
        setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
        setup.units = {{1, 100, 2, at(0, 0), math::identity_quat(), {}}};
        const std::array points{at(100, 0), at(200, 100), at(300, -100), at(500, 150), at(650, -150)};
        for (std::size_t index = 0; index < points.size(); ++index)
            setup.units.push_back({index + 2, 101, 1, points[index], math::identity_quat(), {}});
        tactical::AbilityProfile cast;
        cast.kind = tactical::AbilityKind::corrupt_systems;
        cast.gui_activated_ability_name = "area";
        cast.recharge_frames = 1800; cast.recharge_at_activation = true; cast.effective_radius = fixed(400);
        tactical::SpecialAbilityProfile handler;
        handler.name = "area"; handler.kind = tactical::SpecialAbilityKind::corrupt_systems;
        handler.style = tactical::SpecialActivationStyle::user_input;
        handler.corrupt_min_range = fixed(20); handler.corrupt_max_range = fixed(350); handler.corrupt_duration_frames = 360;
        tactical::AbilityTable abilities;
        abilities.profiles = {{100, {cast}, false, {handler}}};
        tactical::MotionTable motion;
        motion.rules = {fixed(15), fixed(300)};
        const tactical::MotionProfile source_motion{100, fixed(1), fixed(1), fixed(1), fixed(1), fixed(1)};
        const tactical::MotionProfile enemy_motion{101, fixed(1), fixed(1), fixed(1), fixed(1), fixed(1)};
        motion.profiles = {source_motion, enemy_motion};
        tactical::CombatTable combat;
        tactical::CombatProfile source_combat, enemy_combat;
        source_combat.type_id = 100; enemy_combat.type_id = 101;
        combat.profiles = {source_combat, enemy_combat};
        auto created = tactical::TacticalSession::create(setup, {}, {}, motion, std::nullopt, combat, {}, abilities);
        expect(created.has_value(), "WHE-68: asymmetric cluster world starts");
        if (!created) continue;
        auto world = std::move(created).value();
        auto host = ai::make_tactical_host();
        host->setup.players = {{1, "REBEL", false, false, ""}, {2, "UNDERWORLD", false, true, ""}};
        for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
        foc::AiType hero, enemy_type;
        hero.type_id = 100; hero.corrupt_systems_script = true;
        enemy_type.type_id = 101; enemy_type.combat_power = Real(1000);
        host->setup.content.types = {hero, enemy_type};
        host->types.emplace(100, &host->setup.content.types[0]);
        host->types.emplace(101, &host->setup.content.types[1]);
        auto view = std::make_shared<foc::detail::WorldView>();
        view->players = {{1, 1, 0}, {2, 2, 1}};
        for (const auto& unit : setup.units) {
            foc::detail::ViewUnit shown;
            shown.id = unit.entity_id; shown.type = unit.type_id; shown.owner = shown.team = unit.owner;
            shown.position = unit.position; shown.shield = Real(1);
            if (shown.id == 1) {
                tactical::AbilityStatus status;
                status.kind = tactical::AbilityKind::corrupt_systems; status.ready = true;
                shown.abilities = {status};
            }
            view->units.push_back(shown);
        }
        host->view = view;
        ai::Engine engine(host, {}, {});
        ai::EngineContractAccess::collect_fixture(engine);
        ai::EngineContractAccess::set_selection_seed(engine, 2, 0);
        ai::EngineContractAccess::corrupt_systems(engine, 1);
        const auto* command = ai::EngineContractAccess::last_order(engine);
        expect(command && command->arguments.size() == 7, "WHE-68: asymmetric cluster issues a point request");
        if (!command || command->arguments.size() != 7) continue;
        expect(std::get<Real>(command->arguments[4].data) == Real(150)
            && std::get<Real>(command->arguments[5].data) == Real(50),
            "WHE-68: seed zero draws Y before X and selects the in-range point (150,50)");
        expect(ai::EngineContractAccess::selection_seed(engine, 2) == 2919708916U,
            "WHE-68: the asymmetric two-center search consumes exactly four synchronized draws");
        const auto order = foc::tactical_ai_detail::translate_order(*command);
        expect(order.has_value(), "WHE-68: asymmetric point request translates");
        if (!order) continue;
        expect(world.submit({{0, order.value().issuer, 0}, order.value().units, order.value().payload}).has_value(),
            "WHE-68: asymmetric point request enters the session");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(world.step(executor).has_value(), "WHE-68: asymmetric point request executes");
        const auto& instances = world.snapshot()->instances();
        const auto recipient = std::find_if(instances.begin(), instances.end(), [](const auto& instance) { return instance.entity_id == 2; });
        expect(recipient != instances.end() && recipient->corrupt.has_value(),
            "WHE-68: the selected point passes the authored 350 range and corrupts an enemy");
    }
}


void squadron_ability_context() {
    namespace tactical = eawr::sim::tactical;
    namespace math = eawr::sim::math;
    const auto fixed = [](std::int64_t value) { return math::Fixed::from_integer(value).value(); };
    const auto at = [&](std::int64_t x) { return math::Vec3{fixed(x), {}, {}}; };
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    setup.units = {{10, 100, 1, at(0), math::identity_quat(), {}},
        {11, 101, 1, at(0), math::identity_quat(), {}}, {20, 102, 2, at(2000), math::identity_quat(), {}}};
    setup.squadrons = {{10, {11}}};
    tactical::MotionTable motion;
    tactical::CraftProfile craft;
    craft.type_id = 101;
    craft.max_speed = fixed(5); craft.min_speed = fixed(1); craft.rate_of_turn = fixed(6);
    craft.lift = fixed(6); craft.thrust = fixed(1); craft.roll_rate = fixed(6);
    craft.bank_angle = fixed(70); craft.strafe_distance = fixed(200);
    motion.squadrons.craft = {craft};
    motion.squadrons.squadrons = {{100, {101}, {at(0)}, fixed(1000), fixed(200), fixed(300), fixed(20)}};
    tactical::CombatTable combat;
    tactical::CombatProfile fighter, enemy;
    fighter.type_id = 101; fighter.max_attack_distance = fixed(450);
    enemy.type_id = 102;
    combat.profiles = {fighter, enemy};
    tactical::AbilityProfile lock;
    lock.kind = tactical::AbilityKind::spoiler_lock;
    tactical::UnitAbilityProfile abilities;
    abilities.type_id = 101;
    abilities.abilities = {lock};
    tactical::AbilityTable table;
    table.profiles = {abilities};
    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto created = tactical::TacticalSession::create(setup, {}, {}, motion, std::nullopt, combat, {}, table);
        expect(created.has_value(), "FH-23: squadron context world starts");
        if (!created) return;
        auto world = std::move(created).value();
        auto host = ai::make_tactical_host();
        foc::AiType type;
        type.type_id = 100; type.locomotor = true; type.category_bits = 1;
        host->setup.content.types = {type};
        host->setup.content.categories.emplace("FIGHTER", 1);
        host->types.emplace(100, &host->setup.content.types[0]);
        auth::ModuleManifest modules;
        expect(modules.add("CONTEXT.LUA",
            "function Check(unit)\n"
            " target = unit.Get_Attack_Target()\n"
            " has = unit.Has_Attack_Target()\n"
            " busy = unit.Has_Active_Orders()\n"
            " if target then unit.Activate_Ability('SPOILER_LOCK', false)\n"
            " elseif not busy then unit.Activate_Ability('SPOILER_LOCK', true) end\n"
            "end\n").has_value(), "FH-23: query fixture loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
        if (!scripts) { expect(false, "FH-23: query scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "CONTEXT.LUA").has_value(),
            "FH-23: real object bindings register");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        const auto query = [&]() {
            host->view = foc::detail::build_view(world, *world.snapshot());
            auth::ScriptEvent event;
            event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, 1, 0};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
            event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 10}}};
            expect(scripts.value().submit_event(std::move(event)).has_value(), "FH-23: query queues");
            return scripts.value().service(executor);
        };
        const auto step = [&](tactical::CommandPayload payload, std::uint64_t sequence) {
            tactical::PlayerCommand command{{world.completed_tick(), 1, sequence}, {10}, std::move(payload)};
            expect(world.submit(command).has_value(), "FH-23: world order queues");
            auto result = world.step(executor);
            expect(result.has_value(), "FH-23: world steps");
            if (result) hashes.push_back(result.value().state_sha256);
        };
        const auto has_target = [&]() {
            const auto value = scripts.value().read_global(1, "has");
            const auto* found = value && value.value() ? std::get_if<bool>(&value.value()->data) : nullptr;
            return found != nullptr && *found;
        };
        const auto idle = query();
        expect(idle && idle.value().commands.size() == 1, "FH-23: idle freestore requests travel lock");
        expect(!has_target(), "FH-23a: a squadron without a target answers Has_Attack_Target false");
        step(tactical::AbilityPayload{tactical::AbilityKind::spoiler_lock, tactical::AbilityAction::activate}, 0);
        step(tactical::MovePayload{at(3000)}, 1);
        const auto travel = query();
        expect(travel && travel.value().commands.empty(), "FH-23: travelling formation is busy, no repeated idle toggle");
        expect(host->view->find(10)->formation_moving, "FH-23: container projects formation travel");
        expect(!host->view->find(10)->moving,
            "FH-23: Lua formation travel does not replace the separate taskforce completion input");
        step(tactical::AttackPayload{20}, 2);
        const auto engaged = query();
        expect(host->view->find(10)->formation_target == 20 && host->view->find(11)->formation_target == 20,
            "FH-23: container and craft project the live formation target");
        expect(host->view->find(10)->attack_target == 0 && host->view->find(11)->attack_target == 0,
            "PL-21: a distant formation target does not mark fighters engaged or fire an in-range event");
        const auto target = scripts.value().read_global(1, "target");
        expect(target && target.value() && std::get<auth::Handle>(target.value()->data).id == 20,
            "FH-23: Lua queries still return the commanded formation target");
        expect(has_target(),
            "FH-23a: a squadron holding a team target answers Has_Attack_Target true (the escort loop keeps its guard)");
        ai::Engine selection(host, {}, {});
        ai::PlayerAi player;
        player.player = 1;
        ai::PlanDef plan;
        plan.allow_engaged = false;
        ai::Goal goal;
        goal.id = 7;
        expect(!host->view->find(10)->combat_cell, "PL-21: a squadron far from its target team holds no combat cell");
        expect(ai::EngineContractAccess::eligible(selection, player, goal, plan) == std::vector<eawr::sim::EntityId>{10},
            "PL-21: a fighter approaching its commanded target can still join an unengaged-only plan");
        auto combat_view = std::make_shared<foc::detail::WorldView>(*host->view);
        for (auto& unit : combat_view->units) if (unit.id == 10 || unit.id == 11) unit.attack_target = 20;
        host->view = combat_view;
        expect(ai::EngineContractAccess::eligible(selection, player, goal, plan) == std::vector<eawr::sim::EntityId>{10},
            "PL-21: a squadron firing without a combat cell (a ship or a lone craft) can join an unengaged-only plan");
        auto cell_view = std::make_shared<foc::detail::WorldView>(*combat_view);
        for (auto& unit : cell_view->units) if (unit.id == 10) unit.combat_cell = true;
        host->view = cell_view;
        expect(ai::EngineContractAccess::eligible(selection, player, goal, plan).empty(),
            "PL-21: a squadron holding a combat cell is left out of an unengaged-only plan");
        player.reserved[10] = goal.id;
        expect(ai::EngineContractAccess::eligible(selection, player, goal, plan) == std::vector<eawr::sim::EntityId>{10},
            "PL-21: the goal that holds an engaged squadron is still offered it");
        player.reserved.clear();
        plan.allow_engaged = true;
        expect(ai::EngineContractAccess::eligible(selection, player, goal, plan) == std::vector<eawr::sim::EntityId>{10},
            "PL-21: a plan allowing engaged fighters can take the same squadron");
        expect(engaged && engaged.value().commands.size() == 1,
            "FH-23: engaged freestore requests open foils");
        if (engaged && engaged.value().commands.size() == 1) {
            const auto& request = engaged.value().commands.front();
            expect(request.verb == foc::verb_ability && request.arguments.size() == 4
                && std::get<Real>(request.arguments[3].data) == Real(static_cast<int>(tactical::AbilityAction::deactivate)),
                "FH-23: the engaged request deactivates travel lock");
        }
        const auto busy = scripts.value().read_global(1, "busy");
        expect(busy && busy.value() && std::get<bool>(busy.value()->data), "FH-23: engaged squadron reports active orders");
        step(tactical::AbilityPayload{tactical::AbilityKind::spoiler_lock, tactical::AbilityAction::deactivate}, 3);
        const auto state = world.ability_state(11);
        expect(state && !state->slots[0].active, "FH-23: engaged X-wing foils are open");
        if (baseline.empty()) baseline = hashes;
        else expect(hashes == baseline, "FH-23: squadron context hashes equally across workers");
    }
}


// OR-08/FO-03: a squadron whose attack order is on a target out of sight is busy while the order stands, and free for
// the script once the order has ended at the last seen place.
void squadron_lost_order_context() {
    namespace tactical = eawr::sim::tactical;
    namespace math = eawr::sim::math;
    const auto fixed = [](std::int64_t value) { return math::Fixed::from_integer(value).value(); };
    const auto at = [&](std::int64_t x) { return math::Vec3{fixed(x), {}, {}}; };
    const tactical::MapBox box{};
    const auto place = tactical::idle_cell_point(tactical::idle_cell_of(at(1500), box), {}, box);
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    setup.units = {{10, 100, 1, at(0), math::identity_quat(), {}},
        {11, 101, 1, at(0), math::identity_quat(), {}}, {20, 102, 2, place, math::identity_quat(), {}}};
    setup.squadrons = {{10, {11}}};
    tactical::MotionTable motion;
    tactical::CraftProfile craft;
    craft.type_id = 101;
    craft.max_speed = fixed(5); craft.min_speed = fixed(1); craft.rate_of_turn = fixed(6);
    craft.lift = fixed(6); craft.thrust = fixed(1); craft.roll_rate = fixed(6);
    craft.bank_angle = fixed(70); craft.strafe_distance = fixed(200);
    motion.squadrons.craft = {craft};
    motion.squadrons.squadrons = {{100, {101}, {at(0)}, fixed(1000), fixed(200), fixed(300), fixed(20)}};
    tactical::CombatTable combat;
    tactical::CombatProfile fighter, enemy;
    fighter.type_id = 101; fighter.max_attack_distance = fixed(450);
    enemy.type_id = 102;
    combat.profiles = {fighter, enemy};
    const std::vector<tactical::SensorProfile> eyes{{101, fixed(1)}};
    auto created = tactical::TacticalSession::create(setup, eyes, {}, motion, std::nullopt, combat);
    expect(created.has_value(), "FO-03: lost-order world starts");
    if (!created) return;
    auto world = std::move(created).value();
    auto host = ai::make_tactical_host();
    foc::AiType type;
    type.type_id = 100; type.locomotor = true; type.category_bits = 1;
    host->setup.content.types = {type};
    host->setup.content.categories.emplace("FIGHTER", 1);
    host->types.emplace(100, &host->setup.content.types[0]);
    auth::ModuleManifest modules;
    expect(modules.add("CONTEXT.LUA", "function Check(unit)\n busy = unit.Has_Active_Orders()\nend\n").has_value(),
        "FO-03: query fixture loads");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
    if (!scripts) { expect(false, "FO-03: query scheduler starts"); return; }
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
    expect(errors.empty() && scripts.value().create_instance(1, "CONTEXT.LUA").has_value(), "FO-03: object bindings register");
    const eawr::platform::ThreadWorkerAdapter executor(1);
    const auto busy = [&]() -> std::optional<bool> {
        host->view = foc::detail::build_view(world, *world.snapshot());
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, 1, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
        event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 10}}};
        if (!scripts.value().submit_event(std::move(event)) || !scripts.value().service(executor)) return std::nullopt;
        const auto answer = scripts.value().read_global(1, "busy");
        if (!answer || !answer.value() || !std::holds_alternative<bool>(answer.value()->data)) return std::nullopt;
        return std::get<bool>(answer.value()->data);
    };
    expect(world.submit({{0, 1, 0}, {10}, tactical::AttackPayload{20}}).has_value(), "FO-03: the attack order queues");
    const auto ordered = [&] {
        const auto units = world.units();
        return std::any_of(units.begin(), units.end(), [](const auto& unit) {
            return unit.entity_id == 10 && unit.order.kind == tactical::OrderKind::attack; });
    };
    for (int tick = 0; tick < 100; ++tick) expect(world.step(executor).has_value(), "FO-03: the world steps");
    expect(ordered() && busy() == std::optional<bool>{true}, "FO-03: the squadron is busy on its way to the last seen place");
    for (int tick = 0; tick < 1500 && ordered(); ++tick) expect(world.step(executor).has_value(), "FO-03: the world steps on");
    expect(!ordered() && busy() == std::optional<bool>{false}, "FO-03: the squadron is free once its order has ended");
}

// FH-23b: a squadron escorting or guarding a unit has active orders until it holds its idle cell at the unit and its
// leader is inside FM-20's 90-unit circle of the cell's point; on station with no target it is free for the free store.
void squadron_escort_underway_context() {
    namespace tactical = eawr::sim::tactical;
    namespace math = eawr::sim::math;
    const auto fixed = [](std::int64_t value) { return math::Fixed::from_integer(value).value(); };
    const auto at = [&](std::int64_t x) { return math::Vec3{fixed(x), {}, {}}; };
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    setup.units = {{10, 100, 1, at(0), math::identity_quat(), {}},
        {11, 101, 1, at(0), math::identity_quat(), {}}, {30, 103, 1, at(2000), math::identity_quat(), {}}};
    setup.squadrons = {{10, {11}}};
    tactical::MotionTable motion;
    tactical::CraftProfile craft;
    craft.type_id = 101;
    craft.max_speed = fixed(5); craft.min_speed = fixed(1); craft.rate_of_turn = fixed(6);
    craft.lift = fixed(6); craft.thrust = fixed(1); craft.roll_rate = fixed(6);
    craft.bank_angle = fixed(70); craft.strafe_distance = fixed(200);
    motion.squadrons.craft = {craft};
    motion.squadrons.squadrons = {{100, {101}, {at(0)}, fixed(1000), fixed(200), fixed(300), fixed(20)}};
    tactical::CombatTable combat;
    tactical::CombatProfile fighter;
    fighter.type_id = 101; fighter.max_attack_distance = fixed(450);
    combat.profiles = {fighter};
    const std::vector<tactical::SensorProfile> eyes{{101, fixed(1)}};
    auto created = tactical::TacticalSession::create(setup, eyes, {}, motion, std::nullopt, combat);
    expect(created.has_value(), "FH-23b: escort world starts");
    if (!created) return;
    auto world = std::move(created).value();
    auto host = ai::make_tactical_host();
    foc::AiType type;
    type.type_id = 100; type.locomotor = true; type.category_bits = 1;
    host->setup.content.types = {type};
    host->setup.content.categories.emplace("FIGHTER", 1);
    host->types.emplace(100, &host->setup.content.types[0]);
    auth::ModuleManifest modules;
    expect(modules.add("CONTEXT.LUA", "function Check(unit)\n busy = unit.Has_Active_Orders()\nend\n").has_value(),
        "FH-23b: query fixture loads");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
    if (!scripts) { expect(false, "FH-23b: query scheduler starts"); return; }
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
    expect(errors.empty() && scripts.value().create_instance(1, "CONTEXT.LUA").has_value(), "FH-23b: object bindings register");
    const eawr::platform::ThreadWorkerAdapter executor(1);
    const auto busy = [&]() -> std::optional<bool> {
        host->view = foc::detail::build_view(world, *world.snapshot());
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, 1, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
        event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 10}}};
        if (!scripts.value().submit_event(std::move(event)) || !scripts.value().service(executor)) return std::nullopt;
        const auto answer = scripts.value().read_global(1, "busy");
        if (!answer || !answer.value() || !std::holds_alternative<bool>(answer.value()->data)) return std::nullopt;
        return std::get<bool>(answer.value()->data);
    };
    expect(world.submit({{0, 1, 0}, {10}, tactical::GuardPayload{{}, 30}}).has_value(), "FH-23b: the guard order queues");
    const auto underway = [&] {
        const auto state = world.squadron_state(10);
        return state && state->mode == tactical::SquadronMode::escort && !state->idle_cell;
    };
    const auto circling = [&] {
        const auto state = world.squadron_state(10);
        const auto leader = world.unit_state(11);
        return state && leader && state->idle_cell
            && tactical::strictly_within_range(leader->position, state->anchor, fixed(90), tactical::RangeMetric::planar);
    };
    const auto on_station = [&] {
        const auto state = world.squadron_state(10);
        return state && state->mode == tactical::SquadronMode::escort && state->target == 0 && circling();
    };
    for (int tick = 0; tick < 5; ++tick) expect(world.step(executor).has_value(), "FH-23b: the world steps");
    expect(underway(), "FH-23b: the squadron is on its way to the guarded ship");
    expect(busy() == std::optional<bool>{true}, "FH-23b: an escort on its way has active orders");
    const auto has_cell = [&] { const auto state = world.squadron_state(10); return state && state->idle_cell.has_value(); };
    for (int tick = 0; tick < 3000 && !has_cell(); ++tick) expect(world.step(executor).has_value(), "FH-23b: the world steps on");
    expect(has_cell() && !circling(), "FH-23b: the squadron claims its idle cell before its leader reaches the cell's point");
    expect(busy() == std::optional<bool>{true}, "FH-23b: an escort that holds its cell is busy until its leader reaches the point");
    for (int tick = 0; tick < 3000 && !on_station(); ++tick) expect(world.step(executor).has_value(), "FH-23b: the world steps on");
    expect(on_station(), "FH-23b: the squadron's leader circles its idle cell's point at the ship");
    expect(busy() == std::optional<bool>{false}, "FH-23b: an escort on station without a target is free for the free store");
}

// WAB-70/76: the stock AI's Activate_Ability("BUZZ_DROIDS", object) reads the container's own team
// status and becomes a point ability command at the object's position; the unit call answers true.
void buzz_droids_lua_point(const bool corrupt) {
    namespace tactical = eawr::sim::tactical;
    namespace math = eawr::sim::math;
    const auto fixed = [](std::int64_t value) { return math::Fixed::from_integer(value).value(); };
    const auto at = [&](std::int64_t x) { return math::Vec3{fixed(x), {}, {}}; };
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    setup.units = {{10, 100, 1, at(0), math::identity_quat(), {}},
        {11, 101, 1, at(0), math::identity_quat(), {}}, {20, 102, 2, at(200), math::identity_quat(), {}}};
    setup.squadrons = {{10, {11}}};
    tactical::MotionTable motion;
    tactical::CraftProfile craft;
    craft.type_id = 101;
    craft.max_speed = fixed(5); craft.min_speed = fixed(1); craft.rate_of_turn = fixed(6);
    craft.lift = fixed(6); craft.thrust = fixed(1); craft.roll_rate = fixed(6);
    craft.bank_angle = fixed(70); craft.strafe_distance = fixed(200);
    motion.squadrons.craft = {craft};
    motion.squadrons.squadrons = {{100, {101}, {at(0)}, fixed(1000), fixed(200), fixed(300), fixed(20)}};
    tactical::CombatTable combat;
    tactical::CombatProfile fighter, enemy;
    fighter.type_id = 101; fighter.max_attack_distance = fixed(450);
    enemy.type_id = 102;
    combat.profiles = {fighter, enemy};
    tactical::AbilityProfile buzz;
    buzz.kind = tactical::AbilityKind::buzz_droids;
    buzz.team = true;
    buzz.recharge_frames = 1800;
    buzz.buzz = tactical::BuzzDroidsProfile{103, fixed(5), fixed(400), fixed(300), fixed(175), fixed(1), fixed(1), fixed(4), 30, 1, 0};
    tactical::UnitAbilityProfile abilities;
    abilities.type_id = 100;
    abilities.abilities = {buzz};
    const auto kind = corrupt ? tactical::AbilityKind::corrupt_systems : tactical::AbilityKind::buzz_droids;
    const std::string ability_name = corrupt ? "CORRUPT_SYSTEMS" : "BUZZ_DROIDS";
    if (corrupt) {
        abilities.type_id = 101;
        auto& cast = abilities.abilities[0];
        cast.kind = kind;
        cast.team = false;
        cast.buzz.reset();
        cast.recharge_at_activation = true;
        cast.gui_activated_ability_name = "area";
        tactical::SpecialAbilityProfile handler;
        handler.kind = tactical::SpecialAbilityKind::corrupt_systems;
        handler.name = "area";
        handler.style = tactical::SpecialActivationStyle::user_input;
        handler.corrupt_duration_frames = 360;
        handler.corrupt_max_range = fixed(350);
        abilities.special = {handler};
    }
    tactical::AbilityTable table;
    table.profiles = {abilities};
    auto created = tactical::TacticalSession::create(setup, {}, {}, motion, std::nullopt, combat, {}, table);
    expect(created.has_value(), "WAB-76: buzz-droid AI world starts");
    if (!created) return;
    auto world = std::move(created).value();
    auto host = ai::make_tactical_host();
    foc::AiType type;
    type.type_id = corrupt ? 101 : 100; type.locomotor = true; type.category_bits = 1;
    type.abilities = {ability_name};
    host->setup.content.types = {type};
    host->types.emplace(type.type_id, &host->setup.content.types[0]);
    auth::ModuleManifest modules;
    expect(modules.add("BUZZ.LUA",
        "function Check(unit, enemy)\n"
        " ready = unit.Is_Ability_Ready('" + ability_name + "')\n"
        " issued = unit.Activate_Ability('" + ability_name + "', enemy)\n"
        "end\n").has_value(), "WAB-76: query fixture loads");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
    if (!scripts) { expect(false, "WAB-76: scheduler starts"); return; }
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
    expect(errors.empty() && scripts.value().create_instance(1, "BUZZ.LUA").has_value(), "WAB-76: object bindings register");
    const eawr::platform::ThreadWorkerAdapter executor(1);
    expect(world.step(executor).has_value(), "WAB-76: world steps once");
    host->view = foc::detail::build_view(world, *world.snapshot());
    auth::ScriptEvent event;
    event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, 1, 0};
    event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
    event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, corrupt ? 11U : 10U}}, auth::Value{auth::Handle{foc::handle_game_object, 20}}};
    expect(scripts.value().submit_event(std::move(event)).has_value(), "WAB-76: query queues");
    const auto served = scripts.value().service(executor);
    expect(served && served.value().commands.size() == 1, "WAB-76: one ability command for the squadron container");
    if (served && served.value().commands.size() == 1) {
        const auto& request = served.value().commands.front();
        expect(request.verb == foc::verb_ability && request.arguments.size() == 7
            && std::get<Real>(request.arguments[2].data) == Real(static_cast<int>(kind))
            && std::get<Real>(request.arguments[4].data) == Real(200),
            "WAB-76: the request carries the object's position as its point");
    }
    const auto ready = scripts.value().read_global(1, "ready");
    const auto issued = scripts.value().read_global(1, "issued");
    expect(ready && ready.value() && std::get<bool>(ready.value()->data), "WAB-70: the container's own team slot answers ready");
    expect(issued && issued.value() && std::get<bool>(issued.value()->data), "WAB-76: the unit call answers true once issued");
}


// BARR-06: the stock AI's Activate_Ability("BARRAGE", target) (pgevents.lua, an attack plan's target in range) becomes the
// area command a click of the barrage button issues, at the target's position; the world then places its barrage target
// there. A true or false argument is no target position: nothing is issued, and the call is reported.
void barrage_lua_point() {
    namespace tactical = eawr::sim::tactical;
    namespace math = eawr::sim::math;
    const auto fixed = [](std::int64_t value) { return math::Fixed::from_integer(value).value(); };
    const auto at = [&](std::int64_t x) { return math::Vec3{fixed(x), {}, {}}; };
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    setup.units = {{10, 100, 1, at(0), math::identity_quat(), {}}, {20, 102, 2, at(600), math::identity_quat(), {}}};
    tactical::CombatTable combat;
    tactical::CombatProfile ship, enemy, marker;
    ship.type_id = 100; ship.category_bits = 1;
    tactical::WeaponProfile weapon;
    weapon.range = fixed(1500); weapon.pulse_count = 5; weapon.pulse_delay_frames = 30;
    tactical::ShotProfile shot;
    shot.damage = fixed(5); shot.speed = fixed(7); shot.max_travel = fixed(1500);
    weapon.shot = shot;
    weapon.barrage_shot = shot;
    ship.weapons.push_back(weapon);
    enemy.type_id = 102; enemy.category_bits = 1;
    marker.type_id = 77; marker.category_bits = 1;
    combat.profiles = {marker, ship, enemy};
    tactical::AbilityProfile barrage;
    barrage.kind = tactical::AbilityKind::barrage;
    barrage.expiration_frames = 300;
    barrage.recharge_frames = 1200;
    barrage.barrage_target_type = 77;
    tactical::UnitAbilityProfile abilities;
    abilities.type_id = 100;
    abilities.abilities = {barrage};
    tactical::AbilityTable table;
    table.profiles = {abilities};
    const std::vector<tactical::SensorProfile> sensors{{100, fixed(2000)}};
    const auto decimal = [](const char* text) { return math::Fixed::from_decimal(text).value(); };
    const tactical::MotionTable motion{{fixed(15), fixed(300)},
        {{100, decimal("3.72"), decimal("0.06"), decimal("0.06"), decimal("1.5"), fixed(2), decimal("0.24"), fixed(15)}},
        std::nullopt, {}, {}};
    auto created = tactical::TacticalSession::create(setup, sensors, {}, motion, std::nullopt, combat, {}, table);
    expect(created.has_value(), "BARR-06: barrage AI world starts" + (created ? std::string{} : " (" + created.error().message + ")"));
    if (!created) return;
    auto world = std::move(created).value();
    auto host = ai::make_tactical_host();
    foc::AiType type;
    type.type_id = 100; type.locomotor = true; type.category_bits = 1;
    type.abilities = {"BARRAGE"};
    host->setup.content.types = {type};
    host->types.emplace(type.type_id, &host->setup.content.types[0]);
    auth::ModuleManifest modules;
    expect(modules.add("BARRAGE.LUA",
        "function Fire(unit, enemy)\n"
        " ready = unit.Is_Ability_Ready('BARRAGE')\n"
        " unit.Activate_Ability('BARRAGE', enemy)\n"
        "end\n"
        "function Switch(unit)\n"
        " unit.Activate_Ability('BARRAGE', true)\n"
        "end\n").has_value(), "BARR-06: fixture loads");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
    if (!scripts) { expect(false, "BARR-06: scheduler starts"); return; }
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
    expect(errors.empty() && scripts.value().create_instance(1, "BARRAGE.LUA").has_value(), "BARR-06: object bindings register");
    const eawr::platform::ThreadWorkerAdapter executor(1);
    expect(world.step(executor).has_value(), "BARR-06: world steps once");
    host->view = foc::detail::build_view(world, *world.snapshot());
    const auto call = [&](std::string name, auth::ValueList arguments, std::uint64_t sequence) {
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, sequence, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = std::move(name);
        event.arguments = std::move(arguments);
        expect(scripts.value().submit_event(std::move(event)).has_value(), "BARR-06: call queues");
        return scripts.value().service(executor);
    };
    const auth::Value ship_handle{auth::Handle{foc::handle_game_object, 10}};
    const auto switched = call("Switch", {ship_handle}, 1);
    expect(switched && switched.value().commands.empty(), "BARR-06: a true or false argument issues no barrage");
    const auto served = call("Fire", {ship_handle, auth::Value{auth::Handle{foc::handle_game_object, 20}}}, 2);
    const auto ready = scripts.value().read_global(1, "ready");
    expect(ready && ready.value() && std::get<bool>(ready.value()->data), "BARR-06: the ship's barrage is ready");
    expect(served && served.value().commands.size() == 1, "BARR-06: one ability command for the ship");
    if (!served || served.value().commands.size() != 1) return;
    const auto order = foc::tactical_ai_detail::translate_order(served.value().commands.front());
    const auto* area = order ? std::get_if<tactical::AreaAbilityPayload>(&order.value().payload) : nullptr;
    expect(area != nullptr && area->ability == tactical::AbilityKind::barrage && area->point == at(600)
            && order.value().units == std::vector<eawr::sim::EntityId>{10} && order.value().issuer == 1,
        "BARR-06: the command is the barrage button's area command at the target's position");
    if (area == nullptr) return;
    expect(world.submit({{world.completed_tick(), order.value().issuer, 0}, order.value().units, order.value().payload}).has_value(),
        "BARR-06: the area command submits");
    expect(world.step(executor).has_value(), "BARR-06: the barrage tick steps");
    const auto units = world.units();
    expect(std::any_of(units.begin(), units.end(), [](const tactical::UnitState& unit) { return unit.barrage_source == 10; }),
        "BARR-06: the world places the ship's barrage target");
}

// AB-72: the stock AI's Try_Ability(unit, "SPREAD_OUT") (pgevents.lua) reaches the slot in space. In a land battle the
// name stays unmodelled for scripts: nothing reads ready or active and no command is issued.
void spread_out_script_is_space_only() {
    namespace tactical = eawr::sim::tactical;
    namespace math = eawr::sim::math;
    const auto fixed = [](std::int64_t value) { return math::Fixed::from_integer(value).value(); };
    const auto decimal = [](const char* text) { return math::Fixed::from_decimal(text).value(); };
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    setup.units = {{10, 100, 1, math::Vec3{}, math::identity_quat(), {}}};
    tactical::AbilityProfile spread;
    spread.kind = tactical::AbilityKind::spread_out;
    spread.recharge_frames = 30;
    tactical::UnitAbilityProfile abilities;
    abilities.type_id = 100;
    abilities.abilities = {spread};
    tactical::AbilityTable table;
    table.profiles = {abilities};
    const std::vector<tactical::SensorProfile> sensors{{100, fixed(2000)}};
    const tactical::MotionTable motion{{fixed(15), fixed(300)},
        {{100, decimal("3.72"), decimal("0.06"), decimal("0.06"), decimal("1.5"), fixed(2), decimal("0.24"), fixed(15)}},
        std::nullopt, {}, {}};
    for (const bool land : {false, true}) {
        auto created = tactical::TacticalSession::create(setup, sensors, {}, motion, std::nullopt, {}, {}, table);
        expect(created.has_value(), "AB-72: spread-out world starts" + (created ? std::string{} : " (" + created.error().message + ")"));
        if (!created) return;
        auto world = std::move(created).value();
        auto host = ai::make_tactical_host();
        foc::AiType type;
        type.type_id = 100; type.locomotor = true; type.category_bits = 1;
        type.abilities = {"SPREAD_OUT"};
        host->setup.content.types = {type};
        host->types.emplace(type.type_id, &host->setup.content.types[0]);
        auth::ModuleManifest modules;
        expect(modules.add("SPREAD.LUA",
            "function Try(unit)\n"
            " ready = unit.Is_Ability_Ready('SPREAD_OUT')\n"
            " unit.Activate_Ability('SPREAD_OUT', true)\n"
            "end\n").has_value(), "AB-72: fixture loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
        if (!scripts) { expect(false, "AB-72: scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "SPREAD.LUA").has_value(), "AB-72: object bindings register");
        const eawr::platform::ThreadWorkerAdapter executor(1);
        expect(world.step(executor).has_value(), "AB-72: world steps once");
        host->view = foc::detail::build_view(world, *world.snapshot());
        // The snapshot is a space one; the domain the bindings read is what differs.
        if (land) host->setup.domain = tactical::BattleDomain::land;
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, 1, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Try";
        event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 10}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "AB-72: call queues");
        const auto served = scripts.value().service(executor);
        const auto ready = scripts.value().read_global(1, "ready");
        expect(ready && ready.value() && std::get<bool>(ready.value()->data) == !land,
            "AB-72: a script reads SPREAD_OUT ready in space only");
        expect(served && served.value().commands.size() == (land ? 0U : 1U),
            "AB-72: a script's Activate_Ability(SPREAD_OUT) issues a command in space only");
    }
}

// WSPL-10: the ship a laser order aims at is the shooter's attack target for scripts, from the order until the target is
// gone. Stock Underworld mission 12 waits on it and starts the cut scene of the first shot from it.
void laser_target_is_attack_target() {
    namespace tactical = eawr::sim::tactical;
    namespace math = eawr::sim::math;
    const auto fixed = [](std::int64_t value) { return math::Fixed::from_integer(value).value(); };
    const auto decimal = [](const char* text) { return math::Fixed::from_decimal(text).value(); };
    const auto at = [&](std::int64_t x) { return math::Vec3{fixed(x), {}, {}}; };
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    setup.units = {{10, 100, 1, at(0), math::identity_quat(), {}}, {20, 102, 2, at(100), math::identity_quat(), {}}};
    tactical::DurabilityTable health;
    health.rules = {decimal("0.2"), decimal("0.4"), decimal("0.33")};
    tactical::DamageRules damage;
    damage.shield_recharge_frames = 90;
    damage.depleted_disable_seconds = fixed(5);
    damage.depleted_regen_cap = decimal("0.25");
    damage.damage_types = 1;
    damage.armor_types = 1;
    damage.armor_mods = {fixed(1)};
    damage.energy_recharge_frames = 150;
    damage.energy_to_shield = fixed(5);
    health.damage = damage;
    for (const int id : {100, 102}) {
        tactical::DurabilityProfile row;
        row.type_id = static_cast<decltype(row.type_id)>(id);
        row.max_hull = fixed(1000);
        row.armor_type = 0;
        row.shield_armor_type = 0;
        health.profiles.push_back(row);
    }
    tactical::CombatProfile ship, enemy;
    ship.type_id = 100; ship.category_bits = 1; // no weapon and no hard point, like the Eclipse
    enemy.type_id = 102; enemy.category_bits = 2;
    tactical::CombatTable combat;
    combat.profiles = {ship, enemy};
    tactical::AbilityProfile laser;
    laser.kind = tactical::AbilityKind::super_laser;
    laser.recharge_frames = 300;
    laser.expiration_frames = 4;
    laser.gui_activated_ability_name = "spha";
    tactical::SpecialAbilityProfile nested;
    nested.name = "spha";
    nested.style = tactical::SpecialActivationStyle::user_input;
    nested.kind = tactical::SpecialAbilityKind::super_laser;
    nested.service_interval = 1;
    nested.beam_max_range = fixed(300);
    nested.damage_per_frame = fixed(50);
    nested.fire_delay_frames = 10;
    nested.filter.applicable_categories = 2;
    tactical::UnitAbilityProfile holder;
    holder.type_id = 100;
    holder.abilities = {laser};
    holder.special = {nested};
    tactical::AbilityTable table;
    table.profiles = {holder};
    table.beam_damage_type = 0;
    const std::vector<tactical::SensorProfile> sensors{{100, fixed(2000)}, {102, fixed(2000)}};
    const tactical::MotionTable motion{{fixed(15), fixed(300)},
        {{102, decimal("3.72"), decimal("0.06"), decimal("0.06"), decimal("1.5"), fixed(2), decimal("0.24"), fixed(15)}},
        std::nullopt, {}, {}};
    auto created = tactical::TacticalSession::create(setup, sensors, health, motion, std::nullopt, combat, {}, table);
    expect(created.has_value(), "WSPL-10: the laser world starts" + (created ? std::string{} : " (" + created.error().message + ")"));
    if (!created) return;
    std::optional<tactical::TacticalSession> battle(std::move(created).value());
    auto& world = *battle;
    auto host = ai::make_tactical_host();
    foc::AiType type;
    type.type_id = 100; type.category_bits = 1;
    type.abilities = {"SUPER_LASER"};
    host->setup.content.types = {type};
    host->types.emplace(type.type_id, &host->setup.content.types[0]);
    auth::ModuleManifest modules;
    expect(modules.add("LASER.LUA",
        "seen = false\n"
        "function Ask(unit)\n"
        " busy = unit.Has_Attack_Target()\n"
        " target = unit.Get_Attack_Target()\n"
        " if seen == false and unit.Has_Attack_Target() == true then seen = true end\n"
        "end\n"
        "function Fire(unit, target) unit.Activate_Ability('SUPER_LASER', target) end\n").has_value(), "WSPL-10: fixture loads");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
    if (!scripts) { expect(false, "WSPL-10: scheduler starts"); return; }
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
    expect(errors.empty() && scripts.value().create_instance(1, "LASER.LUA").has_value(), "WSPL-10: object bindings register");
    const eawr::platform::ThreadWorkerAdapter executor(1);
    std::uint64_t sequence{};
    const auto ask = [&] {
        host->view = foc::detail::build_view(world, *world.snapshot());
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, ++sequence, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Ask";
        event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 10}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "WSPL-10: the question queues");
        expect(scripts.value().service(executor).has_value(), "WSPL-10: the question runs");
    };
    const auto flag = [&](const char* name) {
        const auto value = scripts.value().read_global(1, name);
        const auto* found = value && value.value() ? std::get_if<bool>(&value.value()->data) : nullptr;
        return found != nullptr && *found;
    };
    const auto target = [&]() -> std::uint64_t {
        const auto value = scripts.value().read_global(1, "target");
        const auto* found = value && value.value() ? std::get_if<auth::Handle>(&value.value()->data) : nullptr;
        return found != nullptr ? found->id : 0;
    };
    const auto active = [&] { return world.ability_state(10)->slots.front().active; };
    const auto hull = [&] { const auto state = world.durability_state(20); return state ? state->hull : math::Fixed{}; };
    expect(world.step(executor).has_value(), "WSPL-10: the world steps");
    ask();
    const auto answered = scripts.value().read_global(1, "busy");
    expect(answered && answered.value() && std::holds_alternative<bool>(answered.value()->data), "WSPL-10 control: the question answers");
    expect(!flag("busy") && target() == 0 && !flag("seen"), "WSPL-10 control: no laser order, no attack target");
    // The script's order: Activate_Ability with the ship to fire at. Without one it is reported and not issued.
    const auto fire = [&](std::vector<auth::Value> arguments) {
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, ++sequence, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Fire";
        event.arguments = std::move(arguments);
        expect(scripts.value().submit_event(std::move(event)).has_value(), "WSPL-10: the script's order queues");
        auto served = scripts.value().service(executor);
        expect(served.has_value(), "WSPL-10: the script's order runs");
        return served ? std::move(served).value() : auth::ServiceReport{};
    };
    const auth::Value ship_handle{auth::Handle{foc::handle_game_object, 10}};
    const auto aimless = fire({ship_handle});
    expect(aimless.commands.empty() && aimless.diagnostics.size() == 1, "WSPL-10: a laser order without a target is reported, not issued");
    const auto ordered = fire({ship_handle, auth::Value{auth::Handle{foc::handle_game_object, 20}}});
    expect(ordered.commands.size() == 1 && ordered.diagnostics.empty(), "WSPL-10: the script's laser order issues one command");
    if (ordered.commands.size() != 1) return;
    const auto order = foc::tactical_ai_detail::translate_order(ordered.commands.front());
    const auto* payload = order ? std::get_if<tactical::AbilityPayload>(&order.value().payload) : nullptr;
    expect(payload != nullptr && *payload == tactical::AbilityPayload{tactical::AbilityKind::super_laser, tactical::AbilityAction::activate, 20},
        "WSPL-10: the script's order is the command a click issues");
    if (payload == nullptr) return;
    expect(world.submit({{world.completed_tick(), 1, 0}, {10}, *payload}).has_value(), "WSPL-10: the laser order submits");
    expect(world.step(executor).has_value(), "WSPL-10: the order's tick steps");
    expect(active() && hull() == fixed(1000), "WSPL-10 control: the laser charges and has not fired");
    ask();
    expect(flag("busy"), "WSPL-10: the charging laser's target counts as an attack target");
    expect(target() == 20, "WSPL-10: the attack target is the laser's target");
    expect(flag("seen"), "WSPL-10: the first-shot watcher sees the shot");
    for (int tick = 0; tick < 40 && active(); ++tick) expect(world.step(executor).has_value(), "WSPL-10: the shot steps");
    expect(!active() && hull() < fixed(1000) && hull() > fixed(0), "WSPL-10 control: the shot is over and the target lives");
    ask();
    expect(flag("busy") && target() == 20, "WSPL-10: the target outlives the burn");
    const auto saved = world.save_checkpoint_state();
    auto loaded = tactical::TacticalSession::from_replay(world.record(), sensors, health, motion, std::nullopt, combat, {}, table);
    expect(saved && loaded && loaded.value().load_checkpoint_state(saved.value()), "WSPL-10: the battle saves and loads while a script waits");
    if (!saved || !loaded) return;
    battle.emplace(std::move(loaded).value());
    ask();
    expect(flag("busy") && target() == 20, "WSPL-10: the wait goes on after the load");
    expect(world.submit({{world.completed_tick(), 2, 0}, {20},
        tactical::DamagePayload{fixed(10000), tactical::hull_target}}).has_value(), "WSPL-10: the target's end submits");
    expect(world.step(executor).has_value(), "WSPL-10: the target's end steps");
    ask();
    expect(!flag("busy") && target() == 0, "WSPL-10: the wait ends with the target");
}

// EX-31: pad-capture plans must keep their travelling squadron reserved until its
// formation arrives. A container has no ship Motion; test the real simulation snapshot.
void squadron_movement_blocks() {
    namespace tactical = eawr::sim::tactical;
    namespace math = eawr::sim::math;
    const auto fixed = [](std::int64_t value) { return math::Fixed::from_integer(value).value(); };
    const auto at = [&](std::int64_t x) { return math::Vec3{fixed(x), {}, {}}; };
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    setup.units = {{10, 100, 1, at(0), math::identity_quat(), {}},
        {11, 101, 1, at(0), math::identity_quat(), {}}, {20, 102, 2, at(2000), math::identity_quat(), {}}};
    setup.squadrons = {{10, {11}}};
    tactical::MotionTable motion;
    tactical::CraftProfile craft;
    craft.type_id = 101;
    craft.max_speed = fixed(5); craft.min_speed = fixed(1); craft.rate_of_turn = fixed(6);
    craft.lift = fixed(6); craft.thrust = fixed(1); craft.roll_rate = fixed(6);
    craft.bank_angle = fixed(70); craft.strafe_distance = fixed(200);
    motion.squadrons.craft = {craft};
    motion.squadrons.squadrons = {{100, {101}, {at(0)}, fixed(1000), fixed(200), fixed(300), fixed(20)}};
    std::optional<std::uint64_t> baseline_arrival;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto created = tactical::TacticalSession::create(setup, {}, {}, motion);
        expect(created.has_value(), "EX-31: squadron movement world starts");
        if (!created) return;
        auto world = std::move(created).value();
        auto host = ai::make_tactical_host();
        auth::ModuleManifest modules;
        expect(modules.add("MOVEMENT.LUA", "function MainForce_Unit_Move_Finished(tf, unit) end\n").has_value(),
            "EX-31: movement handler loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
        expect(scripts && scripts.value().create_instance(1, "MOVEMENT.LUA").has_value(),
            "EX-31: movement handler instance starts");
        if (!scripts) return;
        ai::PlanDef definition;
        definition.name = "FormationMove";
        ai::Engine engine(host, {}, {definition});
        std::uint64_t sequence = 0;
        ai::EngineContractAccess::movement_fixture(engine, scripts.value(), sequence);
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const tactical::PlayerCommand move{{0, 1, 0}, {10}, tactical::MovePayload{at(300)}};
        expect(world.submit(move).has_value(), "EX-31: ordinary squadron move submits");
        for (int tick = 0; tick < 2; ++tick) expect(world.step(executor).has_value(), "EX-31: squadron moves");
        host->view = foc::detail::build_view(world, *world.snapshot());
        expect(host->view->find(10)->formation_moving && !host->view->find(10)->moving,
            "EX-31: travelling container has formation motion and no ship Motion");
        ai::EngineContractAccess::movement_service(engine, 2);
        expect(!ai::EngineContractAccess::movement_finished(engine, 1) &&
            !ai::EngineContractAccess::movement_finished(engine, 2) && ai::EngineContractAccess::event_sequence(engine) == 0,
            "EX-31: move and ambush blocks do not finish or signal two ticks after departure");
        while (world.completed_tick() < 5000 && world.squadron_state(10)->mode == tactical::SquadronMode::move) {
            if (!world.step(executor)) { expect(false, "EX-31: travelling world steps"); return; }
        }
        expect(world.squadron_state(10)->mode != tactical::SquadronMode::move,
            "EX-31: squadron reaches its destination within the bounded fixture");
        host->view = foc::detail::build_view(world, *world.snapshot());
        ai::EngineContractAccess::movement_service(engine, static_cast<std::int64_t>(world.completed_tick()));
        expect(ai::EngineContractAccess::movement_finished(engine, 1) &&
            ai::EngineContractAccess::movement_finished(engine, 2) && ai::EngineContractAccess::event_sequence(engine) == 2,
            "EX-31: both blocks finish and signal exactly once at actual formation arrival");
        ai::EngineContractAccess::movement_service(engine, static_cast<std::int64_t>(world.completed_tick() + 1));
        expect(ai::EngineContractAccess::event_sequence(engine) == 2, "EX-31: completed formation blocks do not signal again");
        if (!baseline_arrival) baseline_arrival = world.completed_tick();
        else expect(world.completed_tick() == *baseline_arrival, "EX-31: arrival agrees on 1/2/4/8 workers");
    }
}


// EX-36 / WBP-40: arrival is not completion of guarding a live capture point.
void guard_block_lifecycle() {
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
    for (const bool lose_force : {false, true}) {
        World world;
        ai::ViewUnit target;
        target.id = 20;
        world.view->units.push_back(target);
        auth::ModuleManifest modules;
        expect(modules.add("GUARD.LUA", "function MainForce_Unit_Move_Finished(tf, unit) end\n"
            "function MainForce_Current_Target_Destroyed(tf) end\n").has_value(), "EX-36: guard handlers load");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
        expect(scripts && scripts.value().create_instance(1, "GUARD.LUA").has_value(), "EX-36: guard instance starts");
        if (!scripts) return;
        ai::PlanDef definition;
        definition.name = "GuardCapturePoint";
        ai::Engine engine(world.host, {}, {definition});
        std::uint64_t sequence = 0;
        ai::EngineContractAccess::guard_fixture(engine, scripts.value(), sequence);
        ai::EngineContractAccess::movement_service(engine, 2);
        expect(!ai::EngineContractAccess::movement_finished(engine, 1)
            && ai::EngineContractAccess::movement_finished(engine, 2) && ai::EngineContractAccess::event_sequence(engine) == 2,
            "EX-36: stopped movers signal arrival once; only the ordinary move completes");
        for (const auto owner : {1U, 2U, 0U}) {
            world.view->units.back().owner = owner;
            ai::EngineContractAccess::movement_service(engine, 1802);
            expect(!ai::EngineContractAccess::movement_finished(engine, 1) && ai::EngineContractAccess::event_sequence(engine) == 2,
                "EX-36: guard survives neutral, friendly and hostile ownership after its mover list empties");
        }
        if (lose_force) ai::EngineContractAccess::empty_guard_force(engine);
        else world.view->units.pop_back();
        ai::EngineContractAccess::movement_service(engine, 1803);
        expect(ai::EngineContractAccess::movement_finished(engine, 1)
            && ai::EngineContractAccess::event_sequence(engine) == (lose_force ? 2U : 3U), "EX-36: force loss or target death releases the guard");
        ai::EngineContractAccess::movement_service(engine, 1804);
        expect(ai::EngineContractAccess::event_sequence(engine) == (lose_force ? 2U : 3U), "EX-36: released guard emits no duplicate events");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(scripts.value().service(executor).has_value(), "EX-36: lifecycle callbacks service on every worker count");
    }
    }
}


// EX-31 (#3087): an attack on a non-hostile object refuses its squadron and TARGETING movers (WHZ-51).
// A refused mover gets no order and signals nothing. With every mover refused, the block waits until
// the force empties, the target dies or its new owner is no enemy. Other movers move to the object.
void refused_attack_block() {
    for (const bool targeting : {true, false}) {
    for (const std::uint32_t owner : {4U, 2U}) { // the neutral player's, an enemy's
        World world;
        world.host->setup.players.push_back(foc::AiPlayer{4, "NEUTRAL", true, false, ""});
        world.host->players.clear();
        for (const foc::AiPlayer& player : world.host->setup.players) world.host->players.emplace(player.player, &player);
        world.host->setup.content.types.front().targeting = targeting;
        ai::ViewUnit target;
        target.id = 20;
        target.type = 1;
        target.owner = owner;
        world.view->units.push_back(target);
        auth::ModuleManifest modules;
        expect(modules.add("ATTACK.LUA", "function MainForce_Unit_Move_Finished(tf, unit) end\n").has_value(),
            "EX-31: attack handler loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
        expect(scripts && scripts.value().create_instance(1, "ATTACK.LUA").has_value(), "EX-31: attack instance starts");
        if (!scripts) return;
        ai::PlanDef definition;
        definition.name = "BombingRun";
        ai::Engine engine(world.host, {}, {definition});
        std::uint64_t sequence = 0;
        const auto& block = ai::EngineContractAccess::attack_fixture(engine, scripts.value(), sequence, 20);
        const bool refused = targeting && owner == 4;
        expect(block.movers.empty() == refused && (block.held_owner == 4) == refused && !block.finished
            && ai::EngineContractAccess::order_count(engine) == (refused ? 0U : 1U),
            "EX-31: only a TARGETING mover attacking a non-hostile object is refused, without an order");
        if (!refused) continue;
        for (const std::int64_t frame : {2, 1800}) {
            ai::EngineContractAccess::movement_service(engine, frame);
            expect(!block.finished && ai::EngineContractAccess::event_sequence(engine) == 0,
                "EX-31: a fully refused attack waits silently");
        }
        world.view->units.back().owner = 1;
        ai::EngineContractAccess::movement_service(engine, 1801);
        expect(block.finished && ai::EngineContractAccess::event_sequence(engine) == 0,
            "EX-31: the target's new non-enemy owner ends the wait");
    }
    }
}


// EX-33: a space TaskForce attack-move on an object is admitted like an attack: a non-hostile object refuses its
// TARGETING movers, and with every mover refused the block waits as EX-31's does. A land attack-move is not affected.
void refused_attack_move_block() {
    for (const auto domain : {eawr::sim::tactical::BattleDomain::space, eawr::sim::tactical::BattleDomain::land}) {
    for (const std::uint32_t owner : {4U, 2U}) { // the neutral player's, an enemy's
        World world;
        world.host->setup.domain = domain;
        world.host->setup.players.push_back(foc::AiPlayer{4, "NEUTRAL", true, false, ""});
        world.host->players.clear();
        for (const foc::AiPlayer& player : world.host->setup.players) world.host->players.emplace(player.player, &player);
        world.host->setup.content.types.front().targeting = true;
        ai::ViewUnit target;
        target.id = 20;
        target.type = 1;
        target.owner = owner;
        world.view->units.push_back(target);
        auth::ModuleManifest modules;
        expect(modules.add("ATTACK.LUA", "function MainForce_Unit_Move_Finished(tf, unit) end\n").has_value(),
            "EX-33: attack-move handler loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
        expect(scripts && scripts.value().create_instance(1, "ATTACK.LUA").has_value(), "EX-33: attack-move instance starts");
        if (!scripts) return;
        ai::PlanDef definition;
        definition.name = "DestroyUnit";
        ai::Engine engine(world.host, {}, {definition});
        std::uint64_t sequence = 0;
        const auto& block = ai::EngineContractAccess::attack_fixture(engine, scripts.value(), sequence, 20,
            ai::Block::Order::attack_move);
        const bool refused = owner == 4 && domain == eawr::sim::tactical::BattleDomain::space;
        expect(block.movers.empty() == refused && (block.held_owner == 4) == refused && !block.finished
            && ai::EngineContractAccess::order_count(engine) == (refused ? 0U : 1U),
            "EX-33: a space attack-move on a non-hostile object refuses its TARGETING mover, without an order");
        if (!refused) continue;
        for (const std::int64_t frame : {2, 1800}) {
            ai::EngineContractAccess::movement_service(engine, frame);
            expect(!block.finished && ai::EngineContractAccess::event_sequence(engine) == 0,
                "EX-33: a fully refused attack-move waits silently");
        }
        world.view->units.back().owner = 1;
        ai::EngineContractAccess::movement_service(engine, 1801);
        expect(block.finished && ai::EngineContractAccess::event_sequence(engine) == 0,
            "EX-33: the target's new non-enemy owner ends the wait");
    }
    }
}


// EX-31: an attack-move on a live enemy object. The mover reports its arrival and the block waits on the target; new
// orders of the last member's own finish the block while the target lives (the DestroyUnit handler re-orders the
// arrived unit, so the plan ends and frees it). A unit another block collects leaves the earlier block the same way.
void attack_move_block_members() {
    for (const auto order : {ai::Block::Order::attack_move, ai::Block::Order::attack}) {
        World world;
        ai::ViewUnit target;
        target.id = 20;
        target.type = 1;
        target.owner = 2;
        world.view->units.push_back(target);
        auth::ModuleManifest modules;
        expect(modules.add("ATTACK.LUA", "function MainForce_Unit_Move_Finished(tf, unit) end\n").has_value(),
            "EX-31: attack-move handler loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
        expect(scripts && scripts.value().create_instance(1, "ATTACK.LUA").has_value(), "EX-31: attack-move instance starts");
        if (!scripts) return;
        ai::PlanDef definition;
        definition.name = "DestroyUnit";
        ai::Engine engine(world.host, {}, {definition});
        std::uint64_t sequence = 0;
        const auto& block = ai::EngineContractAccess::attack_fixture(engine, scripts.value(), sequence, 20, order);
        expect(block.members == std::vector<eawr::sim::EntityId>{10} && block.movers == block.members && !block.finished,
            "EX-31: the order takes the force's mover as the block's member");
        ai::EngineContractAccess::movement_service(engine, 2);
        expect(block.movers.empty() && block.members.size() == 1 && !block.finished
            && ai::EngineContractAccess::event_sequence(engine) == 1,
            "EX-31: a mover attacking an enemy object reports its arrival; the block waits on the live target");
        ai::EngineContractAccess::new_orders(engine, 3, 99);
        expect(!block.finished && block.members.size() == 1, "EX-31: another unit's new orders leave the block alone");
        ai::EngineContractAccess::new_orders(engine, 4, 10);
        expect(block.finished && block.members.empty() && world.view->find(20) != nullptr,
            "EX-31: new orders of the last member finish the block while the target lives");

        const auto& again = ai::EngineContractAccess::attack_fixture(engine, scripts.value(), sequence, 20, order);
        ai::EngineContractAccess::collect_again(engine, 5);
        expect(again.finished && again.members.empty(), "EX-31: another block taking the member finishes the earlier one");
    }
}

// WTA-23, WTA-26 to WTA-28 (G-03, #731): an Acclamator of a destroy plan attacks the Rebel
// station from the quadrant its enemies defend least, flying in to that quadrant's attack position.
void attack_positioning() {
    namespace math = eawr::sim::math;
    const auto at = [](std::int64_t x, std::int64_t y) {
        return math::Vec3{math::Fixed::from_integer(x).value(), math::Fixed::from_integer(y).value(), {}};
    };
    auto host = std::make_shared<ai::Host>();
    auto view = std::make_shared<ai::WorldView>();
    const auto type = [&](tactical::TypeId id, const char* name, std::int64_t power, std::int64_t reach,
                          std::int64_t half, bool locomotor) {
        foc::AiType entry;
        entry.type_id = id;
        entry.name = name;
        entry.category_bits = 2;
        entry.combat_power = ai::real(power);
        entry.max_attack_distance = ai::real(reach);
        entry.bounds_half_x = entry.bounds_half_y = ai::real(half);
        entry.locomotor = locomotor;
        host->setup.content.types.push_back(entry);
    };
    type(1, "REBEL_SHIP", 1000, 500, 50, true);
    type(2, "REBEL_STATION", 0, 0, 300, false);
    type(3, "ACCLAMATOR", 0, 1000, 200, true);
    for (const foc::AiType& entry : host->setup.content.types) {
        host->types.emplace(entry.type_id, &entry);
        host->types_by_name.emplace(entry.name, &entry);
    }
    host->setup.players = {foc::AiPlayer{1, "REBEL", false, false, ""}, foc::AiPlayer{2, "EMPIRE", false, true, ""}};
    for (const foc::AiPlayer& player : host->setup.players) host->players.emplace(player.player, &player);
    view->players = {foc::detail::ViewPlayer{1, 1, 0}, foc::detail::ViewPlayer{2, 2, 1}};
    const auto unit = [&](sim::EntityId id, tactical::TypeId kind, tactical::PlayerId owner, math::Vec3 position) {
        ai::ViewUnit entry;
        entry.id = id;
        entry.type = kind;
        entry.owner = owner;
        entry.position = position;
        entry.visible_to = 3;
        view->units.push_back(entry);
    };
    unit(20, 2, 1, at(0, 0));       // the station
    unit(21, 1, 1, at(-800, 0));    // a Rebel ship on its near (-x) side
    unit(30, 3, 2, at(-3000, 0));   // the Acclamator, attacking the station
    view->units.back().order = tactical::OrderKind::attack;
    view->units.back().order_target = 20;
    host->view = view;
    ai::Engine engine(host, {}, {});
    ai::EngineContractAccess::positioning_fixture(engine);
    const auto orders = [&] { return ai::EngineContractAccess::point_defence_orders(engine); };
    const auto number = [](const auth::Value& value) { return std::get<ai::Real>(value.data); };

    // WTA-27 / WHE-SQ-02 (legacy #10142): a lone flyer is not a team, so it is positioned against a team too.
    {
        auto lone = std::make_shared<ai::WorldView>(*view);
        lone->units.front().container = true;
        lone->units.front().members = {99};
        lone->units.back().container = true;
        lone->units.back().members = {30};
        host->view = lone;
        ai::Engine flyer(host, {}, {});
        ai::EngineContractAccess::positioning_fixture(flyer);
        ai::EngineContractAccess::enable_positioning(flyer, 10, true);
        ai::EngineContractAccess::positioning_service(flyer, 11);
        expect(ai::EngineContractAccess::point_defence_orders(flyer) == 1, "WTA-27: a lone flyer attacking a team is positioned");
        host->view = view;
    }

    // WTA-23: a space TaskForce's Enable_Attack_Positioning(true) leaves the flag off; a land TaskForce's sets it.
    for (const char* mode : {"SPACE", "LAND"}) {
        auto world = std::make_shared<ModeWorld>();
        world->mode = mode;
        host->ai_world = world;
        ai::Engine moded(host, {}, {});
        ai::EngineContractAccess::positioning_fixture(moded);
        ai::EngineContractAccess::enable_positioning(moded, 10, true);
        const bool space = std::string_view(mode) == "SPACE";
        expect(ai::EngineContractAccess::positioning_on(moded, 30) != space,
            space ? "WTA-23: a space TaskForce's Enable_Attack_Positioning(true) leaves the flag off"
                  : "WTA-23: a land TaskForce's Enable_Attack_Positioning(true) flags the members");
        ai::EngineContractAccess::positioning_service(moded, 11);
        ai::EngineContractAccess::positioning_service(moded, 161);
        if (space) expect(ai::EngineContractAccess::point_defence_orders(moded) == 0,
            "WTA-23: a space TaskForce member is never attack-positioned");
    }
    host->ai_world = nullptr;

    ai::EngineContractAccess::positioning_service(engine, 5);
    expect(orders() == 0, "WTA-23: a unit without the flag is not positioned");
    ai::EngineContractAccess::enable_positioning(engine, 10, true);
    expect(ai::EngineContractAccess::positioning_on(engine, 30), "WTA-23: Enable_Attack_Positioning(true) flags the members");
    ai::EngineContractAccess::positioning_service(engine, 10);
    expect(orders() == 0, "WTA-27: the first positioning waits for the next service");
    ai::EngineContractAccess::positioning_service(engine, 11);
    const auth::ScriptCommand* order = ai::EngineContractAccess::last_order(engine);
    expect(orders() == 1 && order != nullptr && order->verb == foc::verb_attack_detour && order->arguments.size() == 5,
        "WTA-27/OR-29: beyond its attack distance of the ideal position the ship is diverted to a point, keeping its order");
    if (order != nullptr && order->arguments.size() == 5) {
        // WTA-28: s = min(|(300, 300)|, 1000 / 2) = 424.26; the +x squares hold no Rebel force and
        // the first of them, +x+y, keeps the tie. Its centre is s / 2 = 212.13 off the station on each axis.
        const ai::Real x = number(order->arguments[2]);
        const ai::Real y = number(order->arguments[3]);
        expect(ai::real(212) < x && x < ai::real(213) && ai::real(212) < y && y < ai::real(213)
                && number(order->arguments[4]) == ai::Real{},
            "WTA-28: the ideal position is the centre of the least-defended square cornered on the target, at height 0");
        // OR-29: the detour becomes the replay detour command (opcode 66) for the unit, from its owner.
        const auto translated = foc::tactical_ai_detail::translate_order(*order);
        const auto* detour = translated ? std::get_if<tactical::AttackDetourPayload>(&translated.value().payload) : nullptr;
        expect(detour != nullptr && translated.value().units == std::vector<sim::EntityId>{30} && translated.value().issuer == 2
                && detour->point.x.raw() > 0 && detour->point.y.raw() > 0 && detour->point.z.raw() == 0,
            "OR-29: the detour translates to the replay detour command for the unit, at the ideal position");
    }
    ai::EngineContractAccess::positioning_service(engine, 160);
    expect(orders() == 1, "WTA-27: positioning runs every 150 frames");
    // The sim keeps the unit's attack order under the detour (OR-29); the unit is on its way, within its attack
    // distance of the ideal position but not there yet.
    view->units.back().position = at(-600, 0);
    ai::EngineContractAccess::positioning_service(engine, 161);
    expect(orders() == 1, "WTA-27: within its attack distance of the ideal position it keeps flying its move, with no new order");
    // Still heading in, it is given the point again only when it is out of reach of it at a due service.
    view->units.back().position = at(-1000, 0);
    ai::EngineContractAccess::positioning_service(engine, 311);
    order = ai::EngineContractAccess::last_order(engine);
    expect(orders() == 2 && order != nullptr && order->verb == foc::verb_attack_detour && order->arguments.size() == 5,
        "WTA-27: the target is positioned again at the next due service, at its attack distance or farther");
    view->units.back().position = at(212, 212);
    view->units.back().order = tactical::OrderKind::attack;
    view->units.back().order_target = 20;
    ai::EngineContractAccess::positioning_service(engine, 461);
    expect(orders() == 2, "WTA-27: an attacking unit at its attack position is given nothing");
    view->units.back().order = tactical::OrderKind::move;
    view->units.back().order_target = sim::invalid_entity_id;
    ai::EngineContractAccess::positioning_service(engine, 611);
    expect(orders() == 2, "WTA-27: a formation without an attack target is not positioned");
    // U-05/WHZ-51: retaining an object across a point move must not turn an ownership
    // change into an attack on an ally or neutral. The query retains the live destination,
    // so a later ownership change back to hostile can expose it again.
    std::int64_t frame = 761;
    const auto refuse_retained = [&](tactical::PlayerId owner, bool neutral, bool neutral_mover = false) {
        auto& target = view->units.front();
        auto& mover = view->units.back();
        target.owner = 1;
        host->setup.players.front().neutral = false;
        host->setup.players.back().neutral = false;
        mover.position = at(-3000, 0);
        mover.order = tactical::OrderKind::attack_move;
        mover.order_target = 20;
        const auto before = orders();
        ai::EngineContractAccess::positioning_service(engine, frame);
        expect(orders() == before + 1, "U-05: hostile object positioning retains its point-move target");
        target.owner = owner;
        host->setup.players.front().neutral = neutral;
        host->setup.players.back().neutral = neutral_mover;
        mover.position = at(400, 400);
        mover.order_target = sim::invalid_entity_id;
        ai::EngineContractAccess::positioning_service(engine, frame + 150);
        expect(orders() == before + 1, "WHZ-51: positioning silently refuses a retained nonhostile target");
        target.owner = 1;
        host->setup.players.front().neutral = false;
        host->setup.players.back().neutral = false;
        mover.position = at(-3000, 0);
        ai::EngineContractAccess::positioning_service(engine, frame + 151);
        const auto* resumed = ai::EngineContractAccess::last_order(engine);
        expect(orders() == before + 2 && resumed != nullptr && resumed->verb == foc::verb_attack_detour
            && resumed->arguments.size() == 5,
            "U-05/FC-20: hostility returning resumes the due retained destination without another 150-frame wait");
        frame += 450;
    };
    refuse_retained(2, false);
    refuse_retained(0, false);
    refuse_retained(1, true);
    refuse_retained(1, false, true);
    const auto replacement = [&](bool nonhostile, bool scripted) {
        auto& target = view->units.front();
        auto& mover = view->units.back();
        target.owner = 1;
        mover.position = at(-3000, 0);
        mover.order = tactical::OrderKind::attack;
        mover.order_target = 20;
        const auto before = orders();
        ai::EngineContractAccess::positioning_service(engine, frame);
        expect(orders() == before + 1, "U-05: replacement fixture starts with a retained positioning object");
        mover.order = tactical::OrderKind::attack_move;
        mover.order_target = sim::invalid_entity_id;
        if (nonhostile) {
            target.owner = 2;
            ai::EngineContractAccess::positioning_service(engine, frame + 150);
            expect(orders() == before + 1, "WHZ-51: replacement fixture first refuses its nonhostile object");
        }
        const auto point = at(3000, -3000);
        if (scripted) ai::EngineContractAccess::positioning_script_point_order(engine, point);
        else ai::EngineContractAccess::positioning_point_order(engine, point);
        const auto after_replacement = orders();
        if (!scripted) expect(after_replacement == before + 2, "EX-30: the TaskForce emits the replacement point order");
        target.owner = 1;
        ai::EngineContractAccess::positioning_service(engine, frame + (nonhostile ? 151 : 150));
        expect(orders() == after_replacement,
            "U-05: a replacement point attack-move cannot be redirected to the previous positioning object");
        frame += 450;
    };
    replacement(false, false);
    replacement(true, false);
    replacement(true, true);
    ai::EngineContractAccess::enable_positioning(engine, frame, false);
    expect(!ai::EngineContractAccess::positioning_on(engine, 30), "WTA-23: Enable_Attack_Positioning(false) clears the flag");
}

// WTA-21: a plan's TaskForce Set_Targeting_Priorities orders the set for each member the filter admits, as after_service takes
// it (a fresh engine with the positioning fixture: unit 30, an Acclamator with category bit 2, is TaskForce 1's only member).
void taskforce_targeting_priorities() {
    namespace math = eawr::sim::math;
    const auto at = [](std::int64_t x, std::int64_t y) {
        return math::Vec3{math::Fixed::from_integer(x).value(), math::Fixed::from_integer(y).value(), {}};
    };
    auto host = std::make_shared<ai::Host>();
    auto view = std::make_shared<ai::WorldView>();
    const auto type = [&](tactical::TypeId id, const char* name, std::int64_t power, std::int64_t reach,
                          std::int64_t half, bool locomotor) {
        foc::AiType entry;
        entry.type_id = id;
        entry.name = name;
        entry.category_bits = 2;
        entry.combat_power = ai::real(power);
        entry.max_attack_distance = ai::real(reach);
        entry.bounds_half_x = entry.bounds_half_y = ai::real(half);
        entry.locomotor = locomotor;
        host->setup.content.types.push_back(entry);
    };
    type(1, "REBEL_SHIP", 1000, 500, 50, true);
    type(2, "REBEL_STATION", 0, 0, 300, false);
    type(3, "ACCLAMATOR", 0, 1000, 200, true);
    for (const foc::AiType& entry : host->setup.content.types) {
        host->types.emplace(entry.type_id, &entry);
        host->types_by_name.emplace(entry.name, &entry);
    }
    host->setup.players = {foc::AiPlayer{1, "REBEL", false, false, ""}, foc::AiPlayer{2, "EMPIRE", false, true, ""}};
    for (const foc::AiPlayer& player : host->setup.players) host->players.emplace(player.player, &player);
    view->players = {foc::detail::ViewPlayer{1, 1, 0}, foc::detail::ViewPlayer{2, 2, 1}};
    const auto unit = [&](sim::EntityId id, tactical::TypeId kind, tactical::PlayerId owner, math::Vec3 position) {
        ai::ViewUnit entry;
        entry.id = id;
        entry.type = kind;
        entry.owner = owner;
        entry.position = position;
        entry.visible_to = 3;
        view->units.push_back(entry);
    };
    unit(20, 2, 1, at(0, 0));       // the station
    unit(21, 1, 1, at(-800, 0));    // a Rebel ship on its near (-x) side
    unit(30, 3, 2, at(-3000, 0));   // the Acclamator, attacking the station
    view->units.back().order = tactical::OrderKind::attack;
    view->units.back().order_target = 20;
    host->view = view;
    ai::Engine engine(host, {}, {});
    ai::EngineContractAccess::positioning_fixture(engine);
    std::int64_t frame = 10;
    const auto set_orders = [&](const std::string& kind, const std::string& filter) {
        const auto issued = ai::EngineContractAccess::targeting_priorities(engine, frame++, 7, kind, filter);
        for (const auth::ScriptCommand& order : issued)
            expect(order.arguments.size() == 3 && std::get<auth::Handle>(order.arguments[1].data).id == 30
                    && std::get<ai::Real>(order.arguments[2].data) == ai::real(7),
                "WTA-21: the order names the member and the set index");
        return issued.size();
    };
    expect(set_orders("none", "") == 1, "WTA-21: without a filter every member takes the set");
    expect(set_orders("mask", "2") == 1, "WTA-21: a category mask the member's type carries admits it");
    expect(set_orders("mask", "4") == 0, "WTA-21: a category mask the member's type lacks leaves it alone");
    expect(set_orders("type", "ACCLAMATOR") == 1, "WTA-21: the member's own type name admits it");
    expect(set_orders("type", "REBEL_SHIP") == 0, "WTA-21: another type name leaves the member alone");
}


// WTA-24, L-57 (legacy #732): Lock_Current_Orders holds a unit's movement: the free store does not take it back until the
// movement ends. Only an AI player's mobile object takes the lock; a second lock does not stack.
void order_locks() {
    auto host = ai::make_tactical_host(); // in_freestore reads the host's AI world
    auto view = std::make_shared<ai::WorldView>();
    const auto type = [&](tactical::TypeId id, const char* name, bool locomotor) {
        foc::AiType entry;
        entry.type_id = id;
        entry.name = name;
        entry.category_bits = 2;
        entry.locomotor = locomotor;
        host->setup.content.types.push_back(entry);
    };
    type(1, "REBEL_SHIP", true);
    type(2, "REBEL_STATION", false);
    for (const foc::AiType& entry : host->setup.content.types) {
        host->types.emplace(entry.type_id, &entry);
        host->types_by_name.emplace(entry.name, &entry);
    }
    host->setup.players = {foc::AiPlayer{1, "REBEL", false, false, ""}, foc::AiPlayer{2, "EMPIRE", false, true, ""}};
    for (const foc::AiPlayer& player : host->setup.players) host->players.emplace(player.player, &player);
    view->players = {foc::detail::ViewPlayer{1, 1, 0}, foc::detail::ViewPlayer{2, 2, 1}};
    const auto unit = [&](sim::EntityId id, tactical::TypeId kind, tactical::PlayerId owner) {
        ai::ViewUnit entry;
        entry.id = id;
        entry.type = kind;
        entry.owner = owner;
        entry.visible_to = 3;
        view->units.push_back(entry);
    };
    unit(20, 2, 2);  // an AI player's station: immobile
    unit(21, 1, 1);  // a ship of a player with no AI
    unit(30, 1, 2);  // the AI player's ship
    unit(31, 1, 2);  // the squadron container (a craft's lock key)
    view->units.back().container = true;
    unit(32, 1, 2);  // a craft of that squadron
    view->units.back().craft = true;
    view->units.back().squadron = 31;
    host->view = view;
    ai::Engine engine(host, {}, {});
    ai::EngineContractAccess::positioning_fixture(engine);
    const auto find = [&](sim::EntityId id) -> const ai::ViewUnit& { return *view->find(id); };

    expect(engine.order_lock_check(21) == ai::OrderLockCheck::not_ai, "L-57: a unit of a player without an AI cannot lock its orders");
    expect(engine.order_lock_check(20) == ai::OrderLockCheck::immobile, "L-57: an immobile object cannot lock its orders");
    expect(engine.order_lock_check(99) == ai::OrderLockCheck::dead, "a missing object has nothing to lock");
    expect(engine.order_lock_check(30) == ai::OrderLockCheck::ok && engine.in_freestore(find(30), 2),
        "WTA-24: an AI player's mobile unit takes the lock and is in the free store before it");

    view->units[2].moving = true; // the sim has applied the unit's flee move
    ai::EngineContractAccess::lock_orders(engine, 100, 30);
    expect(engine.order_locked(30) && !engine.in_freestore(find(30), 2),
        "WTA-24: a locked unit is not the free store's, so no plan or free-store order takes it back");
    expect(engine.order_lock_check(30) == ai::OrderLockCheck::already_locked, "L-57: a second lock only warns, locks do not stack");
    ai::EngineContractAccess::lock_orders(engine, 100, 21);
    ai::EngineContractAccess::lock_orders(engine, 100, 20);
    expect(!engine.order_locked(21) && !engine.order_locked(20), "L-57: a refused lock writes nothing");

    ai::EngineContractAccess::order_lock_service(engine, 140);
    expect(engine.order_locked(30), "WTA-24: the lock holds while the unit moves");
    view->units[2].moving = false;
    ai::EngineContractAccess::order_lock_service(engine, 141);
    expect(!engine.order_locked(30) && engine.in_freestore(find(30), 2),
        "WTA-24: the free store takes the unit back once its movement ends");

    // The order is applied after the commit that locked it: a unit not yet seen moving keeps the lock for the grace
    // of the movement-finished signal (EX-31), then ends it (nothing was moving to hold).
    ai::EngineContractAccess::lock_orders(engine, 200, 30);
    ai::EngineContractAccess::order_lock_service(engine, 201);
    expect(engine.order_locked(30), "WTA-24: the lock survives the frame the order is still being applied");
    ai::EngineContractAccess::order_lock_service(engine, 202);
    expect(!engine.order_locked(30), "WTA-24: a lock on a unit that never moves ends after the grace");

    // A craft locks through its squadron's container, whose formation travel is the movement (EX-31).
    expect(engine.order_lock_check(32) == ai::OrderLockCheck::ok, "WTA-24: a craft answers for its squadron");
    view->units[3].formation_moving = true;
    ai::EngineContractAccess::lock_orders(engine, 300, 32);
    expect(engine.order_locked(31) && !engine.order_locked(32) && !engine.in_freestore(find(31), 2),
        "WTA-24: the lock of a craft is held on its squadron container");
    expect(engine.order_lock_check(32) == ai::OrderLockCheck::already_locked, "WTA-24: the craft's check sees its squadron's lock");
    ai::EngineContractAccess::order_lock_service(engine, 310);
    expect(engine.order_locked(31), "EX-31: a squadron's formation travel holds its lock");
    view->units[3].formation_moving = false;
    ai::EngineContractAccess::order_lock_service(engine, 311);
    expect(!engine.order_locked(31), "WTA-24: the squadron's lock ends with its formation travel");

    // A unit that is gone loses its lock.
    view->units[2].moving = true;
    ai::EngineContractAccess::lock_orders(engine, 400, 30);
    expect(engine.order_locked(30), "WTA-24: the lock is held before the unit dies");
    {
        auto saved = view->units[2];
        view->units.erase(view->units.begin() + 2);
        ai::EngineContractAccess::order_lock_service(engine, 401);
        expect(!engine.order_locked(30), "WTA-24: a unit that dies loses its lock");
        view->units.insert(view->units.begin() + 2, saved);
        view->units[2].moving = false;
    }

    // A plan's selection offers only the free store (EX-01): a locked unit is not offered while its flee move runs, and
    // the stock sequence Move_To, Lock_Current_Orders, Release_Unit leaves it unrecruited until the move is over.
    auto& lock_owner = ai::EngineContractAccess::checked_player(engine, 2);
    const ai::Goal selection_goal;
    const ai::PlanDef selection_plan;
    const auto offered = [&](sim::EntityId id) {
        for (const sim::EntityId listed : ai::EngineContractAccess::eligible(engine, lock_owner, selection_goal, selection_plan))
            if (listed == id) return true;
        return false;
    };
    view->units[2].moving = true;
    expect(offered(30), "EX-01: an unlocked free-store unit is offered to a plan's selection");
    ai::EngineContractAccess::lock_orders(engine, 600, 30);
    expect(!offered(30), "WTA-24: a locked unit is not offered to a plan's selection");
    ai::EngineContractAccess::release_unit(engine, 601, 1, 30);
    {
        const auto* force = engine.taskforce(1);
        bool member = force == nullptr;
        if (force != nullptr) for (const sim::EntityId held : force->units) member = member || held == 30;
        expect(force != nullptr && !member && !lock_owner.assigned.contains(30),
            "EX-12: Release_Unit took the unit out of its TaskForce and its assignment");
    }
    ai::EngineContractAccess::order_lock_service(engine, 604);
    expect(engine.order_locked(30) && !offered(30) && !engine.in_freestore(find(30), 2),
        "WTA-24: Release_Unit after the lock leaves the unit unrecruited while its move runs");
    view->units[2].moving = false;
    ai::EngineContractAccess::order_lock_service(engine, 605);
    expect(!engine.order_locked(30) && offered(30), "WTA-24: once the move is over the released unit is the free store's again");

    // The lock follows the order it holds: from the grace it is bound to the order the unit carries, and another order
    // (a later issue tick) cancels it although the unit still moves.
    view->units[2].moving = true;
    view->units[2].order_issued = 50;
    ai::EngineContractAccess::lock_orders(engine, 700, 30);
    ai::EngineContractAccess::order_lock_service(engine, 702);
    expect(engine.order_locked(30), "WTA-24: the lock binds to the order the unit carries and holds while it runs");
    view->units[2].order_issued = 60; // another script gave the unit a new order
    ai::EngineContractAccess::order_lock_service(engine, 703);
    expect(!engine.order_locked(30) && engine.in_freestore(find(30), 2),
        "WTA-24: a replacing order cancels the lock even though the unit is still moving");
    view->units[2].moving = false;
    view->units[2].order_issued = 0;

    // A unit that changes owner after the lock stays held: the lock is filed under the owner at commit time, and the free
    // store of the new owner must see it (a restore files a lock under the unit's current owner).
    ai::EngineContractAccess::add_player(engine, 3); // a second AI player: the unit changes owner below
    view->units[2].moving = true;
    ai::EngineContractAccess::lock_orders(engine, 750, 30);
    expect(engine.order_locked(30), "WTA-24: the lock is filed under the unit's owner");
    view->units[2].owner = 3;
    expect(engine.order_locked(30) && !engine.in_freestore(find(30), 3),
        "WTA-24: a unit that changed owner since the lock is still held in the new owner's free store");
    view->units[2].owner = 2;
    view->units[2].moving = false;
    ai::EngineContractAccess::order_lock_service(engine, 760);
    expect(!engine.order_locked(30), "WTA-24: the lock ends with the move");

    // A battle's end leaves no live unit in the world, which is the unit-gone case: the lock goes with it.
    view->units[2].moving = true;
    ai::EngineContractAccess::lock_orders(engine, 800, 30);
    expect(engine.order_locked(30), "WTA-24: a lock is held before the battle ends");
    view->units.clear();
    ai::EngineContractAccess::order_lock_service(engine, 801);
    expect(!engine.order_locked(30), "WTA-24: a battle that ends leaves no lock behind");
}


// EX-62: Release_Unit names an object a script created directly by the reference its creation answered (SSU-12); the
// release takes the object itself out of its TaskForce and its assignment.
void release_by_creation_reference() {
    auto host = ai::make_tactical_host();
    auto view = std::make_shared<ai::WorldView>();
    foc::AiType ship;
    ship.type_id = 1;
    ship.name = "REBEL_SHIP";
    ship.category_bits = 2;
    ship.locomotor = true;
    host->setup.content.types.push_back(ship);
    for (const foc::AiType& entry : host->setup.content.types) {
        host->types.emplace(entry.type_id, &entry);
        host->types_by_name.emplace(entry.name, &entry);
    }
    host->setup.players = {foc::AiPlayer{1, "REBEL", false, false, ""}, foc::AiPlayer{2, "EMPIRE", false, true, ""}};
    for (const foc::AiPlayer& player : host->setup.players) host->players.emplace(player.player, &player);
    view->players = {foc::detail::ViewPlayer{1, 1, 0}, foc::detail::ViewPlayer{2, 2, 1}};
    ai::ViewUnit created;
    created.id = 30;
    created.type = 1;
    created.owner = 2;
    created.visible_to = 3;
    view->units.push_back(created);
    const std::uint64_t reference = tactical::script_creation_namespace | 7U;
    view->script_references = {{reference, 30}};
    view->physical_references = {{30, reference}};
    host->view = view;
    ai::Engine engine(host, {}, {});
    ai::EngineContractAccess::positioning_fixture(engine);
    auto& owner = ai::EngineContractAccess::checked_player(engine, 2);
    owner.assigned.emplace(30, 1);
    expect(!engine.in_freestore(*view->find(30), 2), "EX-62: the created unit is its TaskForce's before the release");

    ai::EngineContractAccess::release_unit(engine, 100, 1, reference);
    const auto* force = engine.taskforce(1);
    bool member = force == nullptr;
    if (force != nullptr) for (const sim::EntityId held : force->units) member = member || held == 30;
    expect(force != nullptr && !member && !owner.assigned.contains(30),
        "EX-62: Release_Unit by the creation reference took the created unit out of its TaskForce and its assignment");
    expect(engine.in_freestore(*view->find(30), 2), "EX-62: the released created unit is the free store's again");
}

// WTA-24: a held (suspended) AI turn does not service the locks: they stay as they are until the AI runs again, then end
// with the movement that is over.
void release_claims_check(bool all) {
    auto host = ai::make_tactical_host();
    auto view = std::make_shared<ai::WorldView>();
    foc::AiType entry;
    entry.type_id = 1;
    entry.name = "REBEL_SHIP";
    entry.category_bits = 2;
    entry.locomotor = true;
    host->setup.content.types.push_back(entry);
    host->types.emplace(1, &host->setup.content.types.front());
    host->types_by_name.emplace(entry.name, &host->setup.content.types.front());
    host->setup.players = {foc::AiPlayer{2, "EMPIRE", false, true, ""}};
    host->players.emplace(2, &host->setup.players.front());
    view->players = {foc::detail::ViewPlayer{2, 2, 1}};
    for (const sim::EntityId id : {30, 31}) {
        ai::ViewUnit unit;
        unit.id = id;
        unit.type = 1;
        unit.owner = 2;
        unit.visible_to = 3;
        view->units.push_back(unit);
    }
    host->view = view;
    ai::Engine engine(host, {}, {});
    ai::EngineContractAccess::positioning_fixture(engine);
    auto& owner = ai::EngineContractAccess::checked_player(engine, 2);
    ai::Goal goal;
    goal.id = 7;
    goal.plan = 1;
    ai::PotentialPlan allocation;
    allocation.units = {1, 1, 1};
    allocation.freestore = {30, 31, 0};
    allocation.sources = {0, 0, 2};
    allocation.producers = {0, 0, 20};
    allocation.pool_tokens = {0, 0, 0};
    allocation.taskforce_of_unit = {0, 0, 0};
    allocation.team_of_unit = {0, 0, 0};
    allocation.contrast_indices = {0, 1, 2};
    goal.potential = allocation;
    owner.active.push_back(goal);
    owner.running.at(1).goal = 7;
    owner.taskforces.at(1).units = {30, 31};
    owner.reserved[30] = owner.reserved[31] = 7;
    const ai::Goal other_goal;
    const ai::PlanDef other_plan;
    const auto offered = [&](sim::EntityId id) {
        for (const sim::EntityId listed : ai::EngineContractAccess::eligible(engine, owner, other_goal, other_plan))
            if (listed == id) return true;
        return false;
    };
    expect(!offered(30) && !offered(31), "EX-14: a goal's reserved objects are not offered to another goal");
    const auto& held = *owner.active.back().potential;
    if (!all) {
        ai::EngineContractAccess::release_unit(engine, 10, 1, 30);
        expect(!owner.reserved.contains(30) && owner.reserved.contains(31) && offered(30) && !offered(31),
            "EX-14: Release_Unit ends the goal's claim on that object only");
        expect(held.freestore == std::vector<sim::EntityId>{31, 0} && held.units.size() == 2
                && held.producers == std::vector<sim::EntityId>{0, 20} && held.contrast_indices == std::vector<std::size_t>{1, 2},
            "EX-14: the released object leaves the goal's allocation");
        return;
    }
    ai::EngineContractAccess::release_forces(engine, 10, 1);
    expect(owner.reserved.empty() && offered(30) && offered(31), "EX-14: Release_Forces ends the claim on every member");
    expect(held.freestore == std::vector<sim::EntityId>{0} && held.sources == std::vector<std::uint8_t>{2},
        "EX-14: Release_Forces keeps only the allocations that hold no object");
}

// EX-14: a released TaskForce member is free for other goals.
void release_claims() {
    release_claims_check(false);
    release_claims_check(true);
}

void order_locks_suspended() {
    auto host = std::make_shared<ai::Host>();
    auto mode = std::make_shared<ModeWorld>();
    mode->mode = "SPACE";
    mode->frame = 1;
    auto view = std::make_shared<ai::WorldView>();
    ai::ViewUnit ship;
    ship.id = 30;
    ship.type = 1;
    ship.owner = 2;
    ship.visible_to = 3;
    view->units.push_back(ship);
    mode->world_view = view;
    host->ai_world = mode;
    host->view = view;
    host->setup.players = {foc::AiPlayer{2, "EMPIRE", false, true, "OPENING"}};
    host->setup.schedule.mode = foc::AiSchedule::Mode::faithful;
    host->setup.journal = std::make_shared<foc::AiJournal>();
    const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
    ai::AiData data;
    data.equations = std::move(ai::EquationSet::parse({{"Opening.xml", "<Root><Positive>2</Positive></Root>"}}, converters)).value();
    ai::PlayerType player_type;
    player_type.function_sets = {"OPENING"};
    data.players["OPENING"] = player_type;
    ai::GoalType goal;
    goal.mode = "SPACE";
    goal.application = {"GLOBAL"};
    data.goals["OPENING"] = goal;
    data.function_sets["OPENING"] = {{"OPENING", "Positive"}};
    ai::Engine engine(host, std::move(data), {});
    auto scripts = auth::ScriptScheduler::create({}, {});
    std::uint64_t sequence{};
    const eawr::platform::ThreadWorkerAdapter executor(1);
    host->ai_suspended = true;
    expect(engine.before_service(*mode, scripts.value(), sequence, &executor).has_value(), "WTA-24: a held AI initializes");
    ai::EngineContractAccess::checked_player(engine, 2).order_locks.emplace(30, ai::OrderLock{0, false, 0});
    for (mode->frame = 2; mode->frame <= 5; ++mode->frame)
        expect(engine.before_service(*mode, scripts.value(), sequence, &executor).has_value() && engine.order_locked(30),
            "WTA-24: a suspended AI turn leaves the lock as it is, though the unit does not move");
    host->ai_suspended = false;
    expect(engine.before_service(*mode, scripts.value(), sequence, &executor).has_value(), "WTA-24: the released AI turn runs");
    expect(!engine.order_locked(30), "WTA-24: the first turn after the hold ends the lock of a movement that is over");
}


void target_choice() {
    int draws = 0;
    const auto choose = [&draws](std::vector<Real> scores, Real fraction, Real unit) {
        return ai::choose_target(scores, fraction, [&draws, unit] {
            ++draws;
            return unit;
        });
    };
    const Real half = ai::real(1) / ai::real(2);
    expect(!choose({}, half, 0), "FT-03: no candidate answers nil");
    expect(!choose({0, 0, 0}, half, 0) && !choose({0, 0, 0}, 0, 0), "FT-03: every score at 0 answers nil");
    expect(!choose({-1, -3}, half, 0) && !choose({-1, -3}, 0, 0) && !choose({-2, 0}, half, 0),
        "FT-03: every score at or below 0 answers nil");
    expect(draws == 0, "FT-03: no draw without a positive weight");
    expect(choose({0, 3, 0, -1}, half, 0) == 1U && draws == 0,
        "FT-03: a best with only zero or negative others is the answer, without a draw");
    expect(choose({0, 4}, half, 0) == 1U, "FT-03: a later positive score replaces the empty best");
    expect(choose({2, 2, 1}, 0, 0) == 0U && draws == 0, "FT-03: equal scores keep the earlier target as the best");
    // {2, 2, 1} at fraction 1/2: the draw weighs [#1: 2, #2: 1, best #0: 3 / (1/2) = 6], total 9.
    expect(choose({2, 2, 1}, half, 0) == 1U, "FT-01: the draw walks the others in list order first");
    expect(choose({2, 2, 1}, half, ai::real(1) / ai::real(4)) == 2U, "FT-01: 2.25 of 9 falls on the third target");
    expect(choose({2, 2, 1}, half, half) == 0U, "FT-01: the best weighs the others' total over the fraction");
    expect(draws == 3, "FT-01: one draw per weighted choice");
}


// DT-02: the decay step is read under its real tag name, and is 1 when the file has none.
void threat_decay_constant() {
    const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> {
        return std::nullopt;
    };
    const auto load = [&](const std::string& constants) {
        std::map<std::string, std::string, std::less<>> xml;
        for (const std::string& path : ai::ai_xml_files()) xml.emplace(path, "<Root></Root>");
        xml["data/xml/gameconstants.xml"] = constants;
        return ai::load_ai_data(xml, converters);
    };
    const auto authored = load("<Root><AI_SpaceThreatDecayStep>0.05</AI_SpaceThreatDecayStep></Root>");
    expect(authored && Real{} < authored.value().constants.threat_decay_step
            && authored.value().constants.threat_decay_step < ai::real(1) / ai::real(10),
        "DT-02: AI_SpaceThreatDecayStep is read from gameconstants.xml");
    const auto misspelled = load("<Root><AI_SpaceThreatDecay>0.05</AI_SpaceThreatDecay></Root>");
    expect(misspelled && misspelled.value().constants.threat_decay_step == ai::real(1),
        "DT-02: the engine default is 1 when the tag is absent");

    // #2894 (D-12): the constants are XML values, not the first text match in the file.
    const auto cap = [&](const std::string& body) {
        const auto loaded = load("<?xml version=\"1.0\"?><GameConstants>" + body + "</GameConstants>");
        return loaded ? std::optional(loaded.value().constants.threat_range_cap) : std::nullopt;
    };
    const std::string plain = "<AI_SpaceThreatRangeCap>1500</AI_SpaceThreatRangeCap>";
    expect(cap(plain) == ai::real(1500), "an ordinary constant is read");
    expect(cap("<!-- <AI_SpaceThreatRangeCap>900</AI_SpaceThreatRangeCap> -->" + plain) == ai::real(1500),
        "a commented-out older value is not read");
    expect(cap("<AI_SpaceThreatRangeCap> <!-- was 900 --> 1500 </AI_SpaceThreatRangeCap>") == ai::real(1500),
        "a comment inside the value is not part of it");
    expect(cap("<ai_spacethreatrangecap >\n 1500\n</ai_spacethreatrangecap>") == ai::real(1500),
        "the tag name is read in any case and with white space");
    expect(cap("<AI_SpaceThreatRangeCap Note=\"a > b\">1500</AI_SpaceThreatRangeCap>") == ai::real(1500),
        "attributes do not hide the value");
    expect(cap("<AI_SpaceThreatRangeCap>900</AI_SpaceThreatRangeCap>" + plain) == ai::real(1500), "ML-23: the last occurrence wins");
    for (const char* blank : {"<AI_SpaceThreatRangeCap/>", "<AI_SpaceThreatRangeCap>TBD</AI_SpaceThreatRangeCap>",
             "<AI_SpaceThreatRangeCap></AI_SpaceThreatRangeCap>"})
        expect(cap(plain + blank) == ai::real(1500), "ML-24: an empty or TBD value changes nothing");
    expect(cap("<Other><AI_SpaceThreatRangeCap>900</AI_SpaceThreatRangeCap></Other>") == ai::real(1000),
        "a tag nested in another constant is not this constant");
    expect(cap("<Broken a=b>x</Wrong>" + plain) == ai::real(1500), "a mistake in another constant does not cost this one");

    // TCFA-11 / SK-45: load the authored policy, then exercise the qualified object query.
    for (const auto* flag : {"False", "True", "0", "1", "TBD"}) {
        const auto loaded = load(std::string("<Root><AIUsesFogOfWarSpace>") + flag
            + "</AIUsesFogOfWarSpace></Root>");
        expect(loaded.has_value(), "TCFA-11: the AI fog policy loads from XML");
        if (!loaded) continue;
        const bool uses_fog = std::string_view(flag) == "True" || std::string_view(flag) == "1";
        expect(loaded.value().constants.uses_fog_space == uses_fog, "TCFA-11: retail booleans retain the authored policy");
        World world;
        world.view->units.front().visible_to = 2; // hidden from player one
        ai::ThreatGrid grid;
        grid.partition({-1000, 1000, 1000, -1000}, 5, 5, loaded.value().constants);
        grid.service(*world.view, *world.host, 0);
        expect(grid.force_visibility(*world.host, *world.view, 2, 1) == (uses_fog ? Real{} : ai::real(1)),
            "TCFA-11: True respects hidden objects; stock False bypasses object fog");
        expect(grid.force(*world.host, *world.view, {-1000, -1000, 2000, 2000}, 2, 1, false, Real{}, 0)
            == (uses_fog ? Real{} : ai::real(1440)), "TCFA-11: the same policy filters regional threat queries");
        world.view->units.front().visible_to = 3;
        expect(grid.force_visibility(*world.host, *world.view, 2, 1) == ai::real(1),
            "TCFA-11: a revealed object is visible under either policy");
        world.view->units.front().visible_to = 2;
        world.host->setup.players.front().ai = false;
        expect(grid.force_visibility(*world.host, *world.view, 2, 1) == Real{},
            "TCFA-11: the space AI override never grants a human visibility");
        world.host->setup.players.front().ai = true;
        world.host->setup.domain = tactical::BattleDomain::land;
        expect(grid.force_visibility(*world.host, *world.view, 2, 1) == ai::real(1),
            "TCFA-11: the space flag does not change the land policy");
        world.host->setup.domain = tactical::BattleDomain::space;
        ai::Engine engine(world.host, loaded.value(), {});
        ai::EngineContractAccess::grid(engine).partition({-1000, 1000, 1000, -1000}, 5, 5, loaded.value().constants);
        ai::EngineContractAccess::grid(engine).service(*world.view, *world.host, 0);
        auto scripts = auth::ScriptScheduler::create({}, {});
        expect(scripts.has_value(), "TCFA-11: fog continuation scheduler creates");
        if (!scripts) continue;
        const std::string identity(64, 'a');
        const auto saved = engine.save_tactical_native(identity, scripts.value());
        expect(saved.has_value(), "TCFA-11: fog policy continuation saves");
        if (!saved) { std::cerr << saved.error().message << '\n'; continue; }
        ai::Engine restored(world.host, loaded.value(), {});
        const auto resumed = restored.restore_tactical_native(saved.value(), identity, scripts.value());
        expect(resumed.has_value(), "TCFA-11: fog policy continuation restores");
        if (!resumed) { std::cerr << resumed.error().message << '\n'; continue; }
        expect(ai::EngineContractAccess::grid(restored).force_visibility(*world.host, *world.view, 2, 1)
            == (uses_fog ? Real{} : ai::real(1)), "TCFA-11: restored object queries retain the authored fog policy");
        expect(restored.save_tactical_native(identity, scripts.value()).value() == saved.value(),
            "TCFA-11: fog continuation round trips canonically");
        auto opposite = loaded.value(); opposite.constants.uses_fog_space = !uses_fog;
        ai::Engine mismatched(world.host, std::move(opposite), {});
        expect(!mismatched.restore_tactical_native(saved.value(), identity, scripts.value()),
            "TCFA-11: a continuation refuses the opposite effective fog configuration");
        // A refusal names its cause: another record version, other scripts or data, other settings.
        const auto refusal = [&](ai::Engine& engine_, const std::vector<std::uint8_t>& bytes, const std::string& closure) {
            const auto refused = engine_.restore_tactical_native(bytes, closure, scripts.value());
            return refused ? std::string("accepted") : refused.error().message;
        };
        const std::string current(saved.value().begin() + 8, saved.value().begin() + 8 + static_cast<std::ptrdiff_t>(saved.value().front()));
        auto older = saved.value();
        expect(current.starts_with("eawr-tactical-ai-v") && current.size() == 20, "the battle AI record starts with its tag");
        older[8 + current.size() - 2] = static_cast<std::uint8_t>('1');
        older[8 + current.size() - 1] = static_cast<std::uint8_t>('1'); // the tag the threat grid's rotation was first written under
        const auto version = refusal(restored, older, identity);
        expect(version.find("eawr-tactical-ai-v11") != std::string::npos && version.find(current) != std::string::npos
            && version.find("another EAWR version") != std::string::npos, "a record of another version is refused by both tags");
        expect(refusal(restored, saved.value(), std::string(64, 'b')).find("AI scripts or AI data") != std::string::npos,
            "a record of another closure is refused for its scripts or data");
        expect(refusal(mismatched, saved.value(), identity).find("battle settings") != std::string::npos,
            "a record of another configuration is refused for its settings");
    }
    expect(misspelled && !misspelled.value().constants.uses_fog_space,
        "TCFA-11: omitted space AI fog retains the stock False fallback");
}

// GS-31 (debug build; retail bench kp-retail6, Kessel piracy): a goal whose activation check failed stays failed for the pass.
// The pad's goal can fail its check because the drawn start leaves the main group empty (PL-34); pass 2 then draws it again.
void activation_failure_holds() {
    struct Outcome { bool active{}; long failures{}; };
    // `next`: a second pass with a new proposal of the goal, the player's draws from that seed.
    const auto run = [](const std::uint32_t seed, const std::optional<std::uint32_t> next = std::nullopt) {
        PadWorld pad;
        pad.add(20, PadWorld::fighter, 2, 3);
        pad.add(50, PadWorld::enemy_ship, 1, 1);
        ai::Engine engine(pad.world.host, {}, {pad_plan(true)});
        pad.service(engine);
        ai::GoalType goal; goal.application = {"GLOBAL"}; goal.category = "HIGH";
        goal.activation_tracking_duration = ai::real(60);
        auto& player = ai::EngineContractAccess::candidate_fixture(engine, goal, PadWorld::pad, seed);
        auth::ModuleManifest modules;
        expect(modules.add("HELD.LUA", "function Hold() Sleep(120) end\n").has_value(), "GS-31: pad plan module loads");
        auto scripts = auth::ScriptScheduler::create({}, std::move(modules));
        if (!scripts) { expect(false, "GS-31: pad plan scheduler starts"); return Outcome{}; }
        std::uint64_t sequence = 0;
        ai::EngineContractAccess::bind_scripts(engine, scripts.value(), sequence);
        ai::EngineContractAccess::maintain(engine, player);
        if (next) {
            ai::Goal again; again.id = 2; again.target = 1; again.desire = ai::real(10);
            again.potential.emplace();
            again.potential->valid = true;
            player.proposed = {again};
            player.next_goal_id = 3;
            player.sync.set_seed(*next);
            ai::EngineContractAccess::maintain(engine, player);
        }
        Outcome outcome;
        const std::uint64_t id = next ? 2 : 1;
        outcome.active = std::any_of(player.active.begin(), player.active.end(), [&](const auto& entry) { return entry.id == id; });
        if (const auto found = player.activations.find({"PAD", 1}); found != player.activations.end())
            outcome.failures = std::count_if(found->second.entries.begin(), found->second.entries.end(),
                [](const auto& entry) { return !entry.first; });
        return outcome;
    };
    long failed = 0;
    std::optional<std::uint32_t> passing, failing;
    for (std::uint32_t seed = 1; seed <= 32; ++seed) {
        const auto outcome = run(seed);
        expect((outcome.active && outcome.failures == 0) || (!outcome.active && outcome.failures == 2),
            "GS-31: the goal goes in at its first check, or fails it and then fails pass 2's draw at once (seed "
                + std::to_string(seed) + ")");
        failed += outcome.failures == 2 ? 1 : 0;
        if (outcome.active && !passing) passing = seed;
        if (outcome.failures == 2 && !failing) failing = seed;
    }
    expect(failed > 0 && passing.has_value(), "GS-31: the drawn start fails the first check at some seeds and passes it at others");
    // The failure lasts one pass: the next proposal makes the goal anew and its check selects again.
    if (passing && failing) {
        const auto later = run(*failing, *passing);
        expect(later.active && later.failures == 2, "GS-31: a goal that failed in one pass goes in at the next pass's new proposal");
    }
}

} // namespace foc_contract
