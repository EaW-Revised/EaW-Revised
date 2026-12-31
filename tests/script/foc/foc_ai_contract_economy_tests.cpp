#include "foc_ai_contract_fixtures.hpp"
#include "tactical_ai_world.hpp"
#include "tactical_ai_internal.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/abilities.hpp"
#include "../../skirmish/land_test_support.hpp"
#include "../../support/reverse_partition_executor.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace foc_contract {


void station_barrier_expiry() {
    for (const auto workers : {1U, 2U, 4U, 6U, 8U}) {
        World world;
        auto& station = world.host->setup.content.types.front();
        station.star_base = true;
        station.base_level = 3;
        auto replacement = station;
        replacement.type_id = 2;
        replacement.name = "REPLACEMENT_STATION";
        replacement.base_level = 5;
        world.host->setup.content.types.push_back(replacement);
        world.host->types.clear();
        for (const auto& type : world.host->setup.content.types) world.host->types.emplace(type.type_id, &type);
        world.host->setup.schedule.mode = foc::AiSchedule::Mode::faithful;
        world.host->setup.players = {foc::AiPlayer{1, "REBEL", false, true, "STATION"}};
        tactical::TacticalSetup setup;
        setup.players = {{1, 1, 1, tactical::player_flag_commandable}};
        setup.units = {{10, 1, 1, {}}, {20, 2, 1, {}}};
        tactical::EconomyRules economy;
        economy.players = {{1, {}, 20}};
        auto session = tactical::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, {}, economy);
        expect(session.has_value(), "station expiry: tactical session creates");
        if (!session) return;
        world.host->world = &session.value();
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> {
            return std::nullopt;
        };
        auto equations = ai::EquationSet::parse({{"station.xml", "<Root><Level>Variable_Self.BaseLevel</Level></Root>"}}, converters);
        expect(equations.has_value(), "station expiry: equation parses");
        if (!equations) return;
        ai::AiData data;
        data.equations = std::move(equations).value();
        data.players["STATION"] = ai::PlayerType{};
        ai::Engine engine(world.host, std::move(data), {});
        auto scripts = auth::ScriptScheduler::create({}, {});
        expect(scripts.has_value(), "station expiry: scheduler creates");
        if (!scripts) return;
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::uint64_t sequence = 0;
        for (const auto expected : {5, 3}) {
            world.host->snapshot = session.value().snapshot();
            world.host->view = foc::detail::build_view(session.value(), *world.host->snapshot, &executor);
            unsigned calls = 0;
            const ai::Engine::ExecutionHook hook = [&](tactical::PlayerId player, ai::Engine::ExecutionEffects&) {
                ++calls;
                expect(player == 1 && ai::EngineContractAccess::has_prepared_station_levels(engine),
                    "station expiry: real service retains prepared levels inside the barrier");
                expect(engine.input_counts().producer_prepasses == 1 && engine.input_counts().pad_prepasses == 1
                    && engine.input_counts().late_prepasses == 0 && ai::EngineContractAccess::has_prepared_pads(engine),
                    "shared inputs: producer and pad preparation precede the actual player hook");
                expect(engine.evaluate("Level", player, nullptr) == ai::real(expected),
                    "station expiry: barrier query sees the current station level");
                return eawr::core::Result<void>::success();
            };
            expect(engine.before_service(*world.host->ai_world, scripts.value(), sequence, &executor, hook).has_value(),
                "station expiry: real before_service completes");
            expect(calls == 1, "station expiry: execution hook observed the prepared barrier");
            expect(!ai::EngineContractAccess::has_prepared_pads(engine), "shared inputs: barrier pad rows expire before Lua reads");
            expect(!ai::EngineContractAccess::has_prepared_station_levels(engine),
                "station expiry: real before_service expires prepared levels on return");
            expect(session.value().stage_remove(expected == 5 ? 20 : 10).has_value(),
                "station expiry: station removal between services succeeds");
            expect(engine.evaluate("Level", 1, nullptr) == ai::real(expected == 5 ? 3 : 0),
                "station expiry: later query sees removal instead of stale prepared levels");
            expect(scripts.value().service(executor).has_value(), "station expiry: later script service completes");
            // The faithful execution service is due again after three tactical ticks.
            for (unsigned tick = 0; tick < 3; ++tick)
                expect(session.value().step(executor).has_value(), "station expiry: next service frame advances");
        }
    }
}


void shared_station_perception() {
    for (const auto workers : {1U, 2U, 4U, 6U, 8U}) {
        World world;
        auto& station = world.host->setup.content.types.front();
        station.star_base = true;
        station.base_level = 3;
        station.previous_base_levels = {2, 1};
        station.tech_level = 7;
        auto enemy = station;
        enemy.type_id = 2;
        enemy.name = "ENEMY_STATION";
        enemy.base_level = 5;
        world.host->setup.content.types.push_back(enemy);
        world.host->types.clear();
        for (const auto& type : world.host->setup.content.types) world.host->types.emplace(type.type_id, &type);
        world.view->players = {{1, 0, 0}, {2, 1, 1}, {3, 0, 2}, {4, 1, 3}};
        eawr::sim::tactical::TacticalSetup setup;
        setup.players = {{1, 0, 1, eawr::sim::tactical::player_flag_commandable},
            {2, 1, 2, eawr::sim::tactical::player_flag_commandable},
            {3, 0, 1, eawr::sim::tactical::player_flag_commandable},
            {4, 1, 2, eawr::sim::tactical::player_flag_commandable}};
        setup.units = {{10, 1, 3, {}}, {20, 2, 2, {}}, {25, 2, 1, {}}};
        eawr::sim::tactical::EconomyRules economy;
        economy.players = {{1, {}, 20}, {2, {}, 20}, {3, {}, 20}, {4, {}, 20}};
        for (auto& player : economy.players) { player.start_tech = 1; player.max_tech = 5; }
        namespace tactical = eawr::sim::tactical;
        const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
        tactical::DurabilityTable health;
        tactical::DurabilityProfile profile;
        profile.type_id = 1;
        profile.max_hull = q(1000);
        profile.hardpoints.resize(10);
        for (std::size_t index = 0; index < 9; ++index) {
            profile.hardpoints[index].destroyable = true;
            profile.hardpoints[index].max_health = q(100);
        }
        health.profiles.push_back(profile);
        auto session = tactical::TacticalSession::create(setup, {}, health, {}, std::nullopt, {}, {}, {}, economy);
        expect(static_cast<bool>(session), "SAE-02: four ledgers share three live stations");
        if (!session) return;
        world.host->world = &session.value();
        world.host->snapshot = session.value().snapshot();
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> {
            return std::nullopt;
        };
        auto equations = ai::EquationSet::parse({{"team.xml", "<Root><Level>Variable_Self.BaseLevel</Level></Root>"}}, converters);
        expect(static_cast<bool>(equations), "SAE-02: shared station perception equation parses");
        if (!equations) return;
        ai::AiData data;
        data.equations = std::move(equations).value();
        ai::Engine engine(world.host, std::move(data), {});
        eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto level = [&](tactical::PlayerId player) {
            const auto direct = engine.evaluate("Level", player, nullptr);
            const auto prepared = ai::EngineContractAccess::prepared_station_level(engine, player, executor);
            expect(prepared == direct,
                "partitioned station perception matches live queries after damage, content edits and removals");
            expect(engine.evaluate("Level", player, nullptr) == direct,
                "clearing the test preparation restores uncached live station queries");
            return prepared;
        };
        for (const auto player : {1U, 3U})
            expect(level(player) == ai::real(3),
                "SAE-02: both teammates read the LAST allied station (#9007), ignoring the earlier higher one and the enemy level");
        for (const auto player : {2U, 4U})
            expect(level(player) == ai::real(5),
                "SAE-02: the opposing team's second player also sees its shared station");
        auto& first = world.host->setup.content.types.front();
        first.capture_point = true;
        expect(level(1) == ai::real(5),
            "SAE-02: a capture-point station is skipped for the next qualifying ally");
        first.capture_point = false;
        first.unit_ai = false;
        expect(level(3) == ai::real(5),
            "SAE-02: a non-UnitAI station does not enter allied station perception");
        first.unit_ai = true;
        const auto configuration = foc::tactical_ai_detail::native_configuration(world.host->setup);
        auto changed = world.host->setup;
        changed.content.types.front().previous_base_levels = {1};
        const auto changed_configuration = foc::tactical_ai_detail::native_configuration(changed);
        expect(configuration && changed_configuration && configuration.value() != changed_configuration.value(),
            "SAE-02: predecessor levels participate in the native configuration identity");
        first.base_level = 12;
        expect(level(1) == ai::real(12),
            "SAE-02: an undersized hardpoint layout retains its authored level");
        first.base_level = 3;
        for (std::uint32_t index = 0; index < 9; ++index) {
            const auto frame = session.value().completed_tick();
            expect(session.value().submit({{frame, 1, index}, {10}, tactical::DamagePayload{q(100), index}}).has_value(),
                "SAE-02: targeted station hardpoint damage is admitted");
            expect(session.value().step(executor).has_value(), "SAE-02: station damage commits on every worker count");
            world.host->snapshot = session.value().snapshot();
            world.host->view = foc::detail::build_view(session.value(), *world.host->snapshot, &executor);
            const auto expected = index == 8 ? 0 : 3 - (3 * (index + 1)) / 9;
            for (const auto player : {1U, 3U})
                expect(level(player) == ai::real(expected),
                    "SAE-02: only destroyed destroyable hardpoints reduce the last allied station's level");
            if (index == 2) {
                first.previous_base_levels.clear();
                expect(level(1) == Real{},
                    "SAE-02: damage with a missing predecessor returns zero");
                first.previous_base_levels = {1};
                expect(level(3) == Real{},
                    "SAE-02: a predecessor chain that skips the surviving level returns zero");
                first.previous_base_levels = {2, 1};
            }
            expect(session.value().ledgers().front().tech_level == 1,
                "SAE-02: perceived station damage leaves the player's tech ledger independent");
        }
        expect(static_cast<bool>(session.value().stage_remove(10)), "SAE-02: remove shared station");
        expect(level(1) == ai::real(5),
            "SAE-02: station removal advances to the next qualifying ally");
        expect(static_cast<bool>(session.value().stage_remove(25)), "SAE-02: remove remaining allied station");
        for (const auto player : {1U, 3U})
            expect(level(player) == Real{},
                "SAE-02: station loss clears both teammates' level without borrowing the enemy's");
        expect(level(4) == ai::real(5), "SAE-02: other team's station survives independently");
    }
}


// The live BaseLevel read walks the unit identities once; it must name the same station as the player-by-player loop over
// units(): the last qualifying station (ascending ID) of the allied owner last in player order, with ties between allies,
// capture points, non-UnitAI stations, empty teams, creations, owner changes and removals.
void station_level_single_walk_random() {
    namespace tactical = eawr::sim::tactical;
    std::uint64_t state = 0x9E3779B97F4A7C15ull;
    const auto next = [&](std::uint64_t bound) {
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        return state % bound;
    };
    std::size_t compared = 0, nonzero = 0;
    for (int round = 0; round < 60; ++round) {
        World world;
        auto& types = world.host->setup.content.types;
        for (tactical::TypeId id = 2; id <= 7; ++id) {
            auto type = types.front();
            type.type_id = id;
            type.name = "STATION_" + std::to_string(id);
            type.star_base = next(10) < 7;
            type.unit_ai = next(10) < 8;
            type.capture_point = next(10) < 2;
            type.base_level = static_cast<std::uint32_t>(1 + next(9));
            types.push_back(type);
        }
        world.host->types.clear();
        for (const auto& type : types) world.host->types.emplace(type.type_id, &type);
        const std::size_t count = 2 + next(7);
        std::vector<tactical::PlayerId> ids;
        for (tactical::PlayerId id = 1; ids.size() < count; ++id) if (next(3) != 0) ids.push_back(id);
        tactical::TacticalSetup setup;
        tactical::EconomyRules economy;
        world.view->players.clear();
        for (std::size_t index = 0; index < ids.size(); ++index) {
            const auto team = static_cast<tactical::TeamId>(next(3));
            setup.players.push_back({ids[index], team, 1, tactical::player_flag_commandable});
            world.view->players.push_back(foc::detail::ViewPlayer{ids[index], team, index});
            economy.players.push_back({ids[index], {}, 20});
        }
        for (auto& player : economy.players) { player.start_tech = 1; player.max_tech = 5; }
        std::vector<eawr::sim::EntityId> units;
        const auto last_id = static_cast<eawr::sim::EntityId>(10 + 3 * next(8));
        for (eawr::sim::EntityId id = 10; id < last_id; id += static_cast<eawr::sim::EntityId>(1 + next(3))) {
            setup.units.push_back({id, static_cast<tactical::TypeId>(1 + next(7)), ids[next(ids.size())], {}});
            units.push_back(id);
        }
        auto session = tactical::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, {}, economy);
        expect(static_cast<bool>(session), "station single walk: random session builds");
        if (!session) return;
        world.host->world = &session.value();
        world.host->snapshot = session.value().snapshot();
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> {
            return std::nullopt;
        };
        auto equations = ai::EquationSet::parse({{"team.xml", "<Root><Level>Variable_Self.BaseLevel</Level></Root>"}}, converters);
        if (!equations) { expect(false, "station single walk: equation parses"); return; }
        ai::AiData data;
        data.equations = std::move(equations).value();
        ai::Engine engine(world.host, std::move(data), {});
        const eawr::platform::ThreadWorkerAdapter executor(1 + static_cast<unsigned>(next(8)));
        // The player-by-player loop the single walk replaces, kept here as the reference.
        const auto reference = [&](tactical::PlayerId player) {
            std::optional<Real> result;
            const auto live = session.value().units();
            for (const auto& owner : session.value().players()) {
                if (!world.host->allied(player, owner.player_id)) continue;
                for (const auto& unit : live) {
                    if (unit.owner != owner.player_id) continue;
                    const auto* type = world.host->type(unit.type_id);
                    if (type && type->star_base && type->unit_ai && !type->capture_point)
                        result = ai::real(static_cast<std::int64_t>(type->base_level));
                }
            }
            return result.value_or(Real{});
        };
        std::uint32_t sequence = 0;
        for (int change = 0; change < 5; ++change) {
            const auto states = session.value().units();
            std::vector<tactical::UnitIdentity> projected;
            for (const auto& unit : states) projected.push_back({unit.entity_id, unit.type_id, unit.owner});
            expect(session.value().unit_identities() == projected,
                "unit identities: the same units, order, types and owners as units()");
            for (const auto player : ids) {
                const auto expected = reference(player);
                expect(engine.evaluate("Level", player, nullptr) == expected,
                    "station single walk: live BaseLevel equals the player-by-player loop");
                expect(ai::EngineContractAccess::prepared_station_level(engine, player, executor) == expected,
                    "station single walk: prepared BaseLevel equals the player-by-player loop");
                ++compared;
                if (expected != Real{}) ++nonzero;
            }
            const auto kind = next(3);
            if (kind == 0 && !units.empty()) {
                const auto victim = next(units.size());
                expect(static_cast<bool>(session.value().stage_remove(units[victim])), "station single walk: staged removal");
                units.erase(units.begin() + static_cast<std::ptrdiff_t>(victim));
            } else if (kind == 1) {
                const auto born = session.value().stage_spawn(
                    {0, static_cast<tactical::TypeId>(2 + next(6)), ids[next(ids.size())], {}, eawr::sim::math::identity_quat(), {}});
                expect(static_cast<bool>(born), "station single walk: staged creation");
                if (born) units.push_back(born.value());
            } else if (!states.empty()) {
                const auto& unit = states[next(states.size())];
                const auto frame = session.value().completed_tick();
                expect(static_cast<bool>(session.value().submit({{frame, unit.owner, sequence++}, {unit.entity_id},
                    tactical::ScriptChangeOwnerPayload{ids[next(ids.size())]}})), "station single walk: owner change submits");
                expect(static_cast<bool>(session.value().step(executor)), "station single walk: owner change commits");
                world.host->snapshot = session.value().snapshot();
            }
        }
    }
    expect(compared > 500 && nonzero > 100, "station single walk: the random cases reach many nonzero station levels");
}


void campaign_defender_fallback() {
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        World world;
        world.host->setup.perception.campaign_game = true;
        world.host->setup.perception.campaign_defender = 2;
        world.host->setup.perception.base_level = 1;
        auth::ModuleManifest manifest;
        expect(manifest.add("DEFENDER.LUA", "function Check(player) Allowed = EvaluatePerception(\"Allowed_As_Defender_Land\", player) end\n").has_value(),
            "campaign defender fallback fixture loads");
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest)).value();
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts, world.host, errors);
        expect(errors.empty() && scripts.create_instance(1, "DEFENDER.LUA").has_value(), "perception fallback binds without a goal engine");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (const tactical::PlayerId player : {1U, 2U}) {
            auth::ScriptEvent event; event.key = {scripts.completed_tick() + 1, auth::first_simulation_producer, 1, 0};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
            event.arguments = {auth::Value{auth::Handle{foc::handle_player, player}}};
            expect(scripts.submit_event(std::move(event)).has_value() && scripts.service(executor).has_value(), "fallback player call services");
            const auto allowed = scripts.read_global(1, "Allowed");
            expect(allowed && allowed.value() && std::get<Real>(allowed.value()->data) == ai::real(player == 1 ? 1 : 0),
                "campaign fallback qualifies each player's defender role without an engine");
        }
    }
}


void campaign_retreat_inputs() {
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        World world;
        auto& setup = world.host->setup;
        setup.perception.campaign_game = true;
        setup.perception.campaign_defender = 2;
        eawr::sim::tactical::TacticalSetup initial;
        initial.players = {{1, 1, 1, eawr::sim::tactical::player_flag_commandable},
            {2, 2, 2, eawr::sim::tactical::player_flag_commandable}};
        auto child = eawr::sim::tactical::TacticalSession::create(initial).value();
        world.host->snapshot = child.snapshot();
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return {}; };
        auto equations = ai::EquationSet::parse({{"campaign.xml", "<Root><Retreat>Variable_Self.CanRetreat</Retreat>"
            "<Defender>Variable_Self.IsDefender</Defender></Root>"}}, converters).value();
        ai::AiData data; data.equations = std::move(equations);
        ai::Engine engine(world.host, std::move(data), {});
        world.host->engine = &engine;
        ai::EngineContractAccess::collect_fixture(engine);
        expect(engine.evaluate("Retreat", 2, nullptr) == Real{}, "WGT-33: absent retreat qualification remains inert");
        setup.campaign_can_retreat = [](const auto& snapshot, auto player) { return player == 2 && snapshot.completed_tick() == 0; };
        expect(engine.evaluate("Retreat", 2, nullptr) == Real{}, "WGT-33: eligibility alone cannot enable an unroutable retreat");
        setup.campaign_retreat_order = [](eawr::sim::tactical::PlayerId player) {
            return eawr::core::Result<auth::TacticalOrder>::success({player, {}, eawr::sim::tactical::QuitPayload{}});
        };
        expect(engine.evaluate("Retreat", 2, nullptr) == ai::real(1) && engine.evaluate("Retreat", 1, nullptr) == Real{},
            "WGT-33: retreat reads the owning campaign's per-player snapshot qualification");
        expect(engine.evaluate("Defender", 2, nullptr) == ai::real(1) && engine.evaluate("Defender", 1, nullptr) == Real{},
            "WGT-33: defender is per player");
        auth::ModuleManifest manifest;
        expect(manifest.add("WITHDRAW.LUA", "function Check(tf) tf.Withdraw_Units() end\n").has_value(), "campaign withdrawal fixture loads");
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest)).value();
        std::vector<eawr::core::Diagnostic> errors;
        foc::detail::register_plan_bindings(scripts, world.host, errors);
        expect(errors.empty() && scripts.create_instance(1, "WITHDRAW.LUA").has_value(), "stock withdrawal binding registers");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (const bool campaign : {true, false}) {
            setup.perception.campaign_game = campaign;
            auth::ScriptEvent event; event.key = {scripts.completed_tick() + 1, auth::first_simulation_producer, 1, 0};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
            event.arguments = {auth::Value{auth::Handle{ai::handle_taskforce, 1}}};
            expect(scripts.submit_event(std::move(event)).has_value(), "withdrawal call queues");
            const auto report = scripts.service(executor).value();
            expect(report.diagnostics.empty(), "withdrawal binding has no diagnostic");
            expect(report.commands.size() == (campaign ? 1U : 0U), "only qualified campaign withdrawal stages a command");
            if (campaign) expect(report.commands[0].verb == foc::verb_campaign_retreat
                && report.commands[0].arguments.size() == 1, "withdrawal uses the ordinary deferred replay command route");
            else expect(engine.evaluate("Retreat", 2, nullptr) == Real{}, "standalone still perceives retreat disabled");
        }
    }
}


// PE-07: a normalised force divides by its maximum evaluated without the token's parameters, so a category or an
// attenuator narrows the value only. Player 2 holds a corvette (1000, bit 2) and a half-health fighter (100, bit 1);
// player 1 a frigate (900, bit 4): the whole force on the map is 2000.
void normalised_force_parameters() {
    World world;
    foc::AiType fighter;
    fighter.type_id = 2; fighter.name = "FIGHTER"; fighter.unit_ai = true; fighter.locomotor = true;
    fighter.category_bits = 1; fighter.combat_power = ai::real(100);
    foc::AiType frigate = fighter;
    frigate.type_id = 3; frigate.name = "FRIGATE"; frigate.category_bits = 4; frigate.combat_power = ai::real(900);
    world.host->setup.content.types.push_back(fighter);
    world.host->setup.content.types.push_back(frigate);
    world.host->types.clear(); world.host->types_by_name.clear();
    for (const foc::AiType& entry : world.host->setup.content.types) {
        world.host->types.emplace(entry.type_id, &entry);
        world.host->types_by_name.emplace(entry.name, &entry);
    }
    ai::ViewUnit unit = world.view->units.front();
    unit.id = 11; unit.type = 2; unit.health = ai::real(1) / ai::real(2);
    world.view->units.push_back(unit);
    unit.id = 12; unit.type = 3; unit.owner = 1; unit.health = ai::real(1);
    world.view->units.push_back(unit);
    const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return {}; };
    auto equations = ai::EquationSet::parse({{"force.xml", "<Root>"
        "<Fighters>Variable_Self.FriendlyForce {Parameter_Category = 1}</Fighters>"
        "<Escort>Variable_Self.FriendlyForce {Parameter_Category = 3}</Escort>"
        "<Attenuated>Variable_Self.FriendlyForce {Parameter_Attenuator = 1}</Attenuated>"
        "<Frigates>Variable_Self.EnemyForce {Parameter_Category = 4}</Frigates>"
        "<OwnShare>Variable_Self.ForceNBTD {Parameter_Category = 1}</OwnShare>"
        "<UnitShare>Variable_Target.Force {Parameter_Category = 1}</UnitShare>"
        "<UnitOwnShare>Variable_Target.ForceNBTD {Parameter_Category = 1}</UnitOwnShare>"
        "</Root>"}}, converters).value();
    ai::AiData data; data.equations = std::move(equations);
    ai::Engine engine(world.host, std::move(data), {});
    world.host->engine = &engine;
    ai::EngineContractAccess::collect_fixture(engine);
    ai::EngineContractAccess::grid(engine).partition({-1000, 1000, 1000, -1000}, 5, 5, engine.data().constants);
    ai::EngineContractAccess::grid(engine).service(*world.view, *world.host, 0);
    const auto share = [](std::int64_t value, std::int64_t whole) { return ai::real(value) / ai::real(whole); };
    expect(engine.evaluate("Fighters", 2, nullptr) == share(100, 2000),
        "PE-07: a category's force share is over the whole force, not the category's");
    expect(engine.evaluate("Escort", 2, nullptr) == share(1100, 2000),
        "PE-07: the corvette and fighter share of the side holding every one of them is below 1");
    expect(engine.evaluate("Attenuated", 2, nullptr) == share(1050, 2000),
        "PE-07: the attenuator weighs the value's health only; the whole force is unattenuated");
    expect(engine.evaluate("Frigates", 2, nullptr) == share(900, 2000),
        "PE-07: an enemy category share is over the whole force");
    expect(engine.evaluate("OwnShare", 2, nullptr) == share(100, 1100),
        "PE-07: ForceNBTD is the category's share of the player's whole force");
    ai::Target target; target.id = 1; target.object = 11;
    expect(engine.evaluate("UnitShare", 2, &target) == share(100, 2000),
        "PE-07: a unit's force is over the game's whole force");
    expect(engine.evaluate("UnitOwnShare", 2, &target) == share(100, 1100),
        "PE-07: a unit's ForceNBTD is over its owner's whole force");
}


// WLAI-41 / WAS-27. Give the goal service a definition and a menu, never a selected
// potential, attachment event or order. Observe the Lua request before the engine
// consumes it and the resulting buy after the normal scripted input barrier.
static std::vector<std::string> autonomous_land_buyer(const sim::PartitionExecutor& executor, bool request) {
    using eawr::land_test::whole;
    namespace t = tactical;
    t::TacticalSetup setup;
    t::TacticalContent content;
    setup.domain = content.domain = t::BattleDomain::land;
    setup.players = {{1, 1, 100, t::player_flag_commandable}, {2, 2, 200, t::player_flag_commandable}};
    setup.units = {{1, 10, 1, {whole(80), whole(80), {}}}};
    content.land_terrain = eawr::land_test::make_field(std::vector<std::string>(32, std::string(32, '.'))).terrain;
    content.land.clear_bit = eawr::land_test::clear;
    content.land.contacts = {4096, 1, sim::math::Fixed::from_ratio(1, 3).value(), whole(1)};
    content.land.point_objects = {10};
    content.economy.players = {{1, whole(1000), 2, true}, {2, whole(1000), 2}};
    content.economy.menus = {{10, 100, {{50, t::BuildKind::unit, t::BuildQueue::units, whole(100), 2, 2, 1, true}}}};
    auto world = t::TacticalSession::create(setup, content);
    expect(world.has_value(), "land buyer: factory opens");
    if (!world) return {};

    struct Buyer final : auth::ScriptEngine {
        std::shared_ptr<ai::Host> host = ai::make_tactical_host();
        std::unique_ptr<ai::Engine> engine;
        const sim::PartitionExecutor& pool;
        std::uint64_t sequence{}, issuer{};
        explicit Buyer(const sim::PartitionExecutor& workers) : pool(workers) {}

        eawr::core::Result<auth::ServiceOptions> before_service(const t::TacticalSession& live,
            const t::TacticalTick&, auth::ScriptScheduler& scripts) override {
            using Result = eawr::core::Result<auth::ServiceOptions>;
            host->world = &live;
            host->snapshot = live.snapshot();
            host->view = foc::detail::build_view(live, *host->snapshot, &pool);
            host->credit_changes.clear();
            if (auto step = engine->before_service(*host->ai_world, scripts, sequence, &pool); !step)
                return Result::failure(step.error());
            return Result::success({});
        }

        eawr::core::Result<void> after_service(auth::ServiceReport& report) override {
            for (const auto& command : report.commands) {
                if (command.verb != ai::verb_ai || command.arguments.empty()) continue;
                const auto* op = std::get_if<std::string>(&command.arguments.front().data);
                if (!op || *op != "produce") continue;
                const auto* plan = engine->plan_of_instance(command.issuer);
                expect(!issuer && plan && plan->player == 1 && plan->requires_production,
                    "land buyer: one attached plan requests production through Lua");
                issuer = command.issuer;
            }
            return engine->after_service(report);
        }
    };
    auto buyer = std::make_shared<Buyer>(executor);
    auto& host = *buyer->host;
    host.setup.domain = setup.domain;
    host.setup.perception.campaign_game = false;
    host.setup.journal = std::make_shared<foc::AiJournal>();
    host.setup.players = {{1, "SYNTHETIC", false, true, "BUYER"}};
    host.players.emplace(1, &host.setup.players.front());
    foc::AiType factory, company;
    factory.type_id = 10; factory.name = "FACTORY";
    company.type_id = 50; company.name = "COMPANY";
    host.setup.content.types = {factory, company};
    for (const auto& type : host.setup.content.types) host.types.emplace(type.type_id, &type);
    ai::AiData data;
    const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
    auto equations = ai::EquationSet::parse({{"Buyer.xml", "<Root><Room>Variable_Self.UnitSpaceAvailable</Room></Root>"}}, converters);
    expect(equations.has_value(), "land buyer: room proposal parses");
    if (!equations) return {};
    data.equations = std::move(equations).value();
    data.players["BUYER"].function_sets = {"OPENING"};
    data.function_sets["OPENING"] = {{"BUY", "Room"}};
    auto& goal = data.goals["BUY"];
    goal.name = "BUY"; goal.mode = "LAND"; goal.application = {"GLOBAL"};
    ai::PlanDef plan;
    plan.name = "Factory"; plan.module = "Factory.lua"; plan.goals = {"BUY"};
    plan.ignore_target = true; plan.allow_free_store = false;
    plan.taskforces.push_back({"Force", {{1, 1, 0, false, {50}}}, false, true, {}, 1});
    buyer->engine = std::make_unique<ai::Engine>(buyer->host, std::move(data), std::vector<ai::PlanDef>{plan});
    host.engine = buyer->engine.get();

    auth::ModuleManifest modules;
    std::string source = "function Base_Definitions() end\nfunction Force_Thread()\n";
    if (request) source += "local block = Force.Produce_Force()\n";
    source += "while true do coroutine.yield(true) end\nend\n";
    expect(modules.add(plan.module, source).has_value(), "land buyer: plan loads");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
    expect(scripts.has_value(), "land buyer: scheduler starts");
    if (!scripts) return {};
    std::vector<eawr::core::Diagnostic> errors;
    foc::detail::register_plan_bindings(scripts.value(), buyer->host, errors);
    expect(errors.empty(), "land buyer: bindings register");
    auto session = auth::ScriptedTacticalSession::create(std::move(world).value(), std::move(scripts).value());
    if (!session || !session.value().set_engine(buyer)) { expect(false, "land buyer: engine binds"); return {}; }
    for (const auto verb : {foc::verb_reservation_debit, foc::verb_credit_grant, foc::verb_buy})
        expect(session.value().register_verb(verb, foc::tactical_ai_detail::translate_order).has_value(), "land buyer: verb registers");

    std::vector<std::string> hashes;
    std::optional<sim::CommandKey> debit, buy;
    std::uint64_t token = 0;
    bool funded = false, issued = false;
    for (int tick = 0; tick < 24; ++tick) {
        auto step = session.value().step(executor);
        if (!step) { expect(false, "land buyer: " + step.error().message); return {}; }
        hashes.push_back(step.value().state_sha256);
        expect(step.value().scripts.diagnostics.empty(), "land buyer: plan runs without diagnostics");
        const auto& live = session.value().world();
        const auto& ledger = live.ledgers().front();
        const auto& queue = ledger.queues[0];
        expect(step.value().refused_input.empty(), "land buyer: no refused player input");
        for (const auto& route : step.value().script_input) {
            expect(route.submitted && route.key.player_id == 1,
                "land buyer: buyer input submitted " + route.command.verb + " " + route.dropped.message);
            if (route.command.verb == foc::verb_reservation_debit) {
                expect(!debit && !buy, "land buyer: one debit precedes production");
                debit = route.key;
            } else {
                expect(route.command.verb == foc::verb_buy && request && debit && issued && !buy
                    && buyer->issuer && route.command.issuer == buyer->issuer,
                    "land buyer: only the requesting Lua instance issues a buy");
                buy = route.key;
                expect(queue.size() == 1 && queue.front().station == 1 && queue.front().type == 50
                    && queue.front().paid == whole(100) && ledger.pool.empty(),
                    "land buyer: the factory queues one company at its cancellation price");
            }
        }
        expect(ledger.player == 1 && ledger.credits == whole(debit ? 900 : 1000)
            && live.ledgers().back().credits == whole(1000),
            "land buyer: the reservation debits only the buyer and the prepaid order costs nothing further");
        const auto* player = ai::EngineContractAccess::player(*buyer->engine, 1);
        if (player && !player->running.empty()) {
            const auto& active = player->running.begin()->second;
            const auto& funds = player->reserved_credits;
            expect(player->running.size() == 1 && funds.size() == 1 && funds.contains(active.goal)
                && funds.at(active.goal) == (buy ? Real{} : ai::real(100)),
                "land buyer: only accepted work consumes the active goal's refundable balance");
            if (!buy) funded = true;
            if (!buy && !player->tasks.empty() && player->tasks.front().issued) {
                const auto& task = player->tasks.front();
                expect(request && active.instance == buyer->issuer && player->tasks.size() == 1
                    && active.taskforces.size() == 1 && active.taskforces.front() == task.taskforce
                    && task.source == 2 && task.type == 50 && task.producer == 1 && task.prepaid,
                    "land buyer: the selected plan issues its own funded production task");
                issued = true;
            }
        }
        if (!buy) expect(queue.empty() && ledger.pool.empty() && ledger.pool_tokens.empty(),
            "land buyer: reservation alone creates no company");
        if (!ledger.pool.empty() || token) {
            if (!token && !ledger.pool_tokens.empty()) token = ledger.pool_tokens.front();
            expect(buy && queue.empty() && ledger.pool == std::vector<t::TypeId>{50} && token
                && ledger.pool_tokens == std::vector<std::uint64_t>{token},
                "land buyer: one stable purchase token remains after the queue drains");
        }
    }
    // Match the world's entire input history to bridge keys. A separate player
    // order must never be able to supply a missing payment or company.
    const auto commands = session.value().world().executed_commands();
    const auto* payment = commands.empty() ? nullptr : std::get_if<t::AiReservationDebitPayload>(&commands.front().payload);
    expect(debit && commands.size() == (request ? 2U : 1U) && commands.front().key == *debit
        && payment && payment->amount == whole(100),
        "land buyer: the host executed the exact routed reservation debit");
    if (request) {
        const auto* order = commands.empty() ? nullptr : std::get_if<t::BuyPayload>(&commands.back().payload);
        expect(buy && order && commands.back().key == *buy
            && commands.back().units == std::vector<sim::EntityId>{1}
            && order->type == 50 && order->prepaid,
            "land buyer: the host executed the routed prepaid factory buy");
    }
    const auto& events = host.setup.journal->plans;
    expect(std::any_of(events.begin(), events.end(), [](const auto& event) {
        return event.player == 1 && event.goal == "BUY" && event.event == "selected";
    }), "land buyer: the global goal passes proposal and unit selection");
    expect(std::count_if(events.begin(), events.end(), [](const auto& event) {
        return event.player == 1 && event.goal == "BUY" && event.plan == "Factory" && event.event == "started";
    }) == 1, "land buyer: both variants attach the selected plan once");
    const auto* player = ai::EngineContractAccess::player(*buyer->engine, 1);
    expect(funded && player && player->running.size() == 1 && player->tasks.empty()
        && (request ? buyer->issuer && buy && token : !buyer->issuer && !buy && !token),
        "land buyer: only the Lua production call turns the reservation into a pooled company");
    return hashes;
}

void economy_inputs() {
    for (const bool request : {false, true}) {
        const auto expected = autonomous_land_buyer(eawr::platform::ThreadWorkerAdapter(1), request);
        for (const auto workers : {2U, 4U, 8U})
            expect(autonomous_land_buyer(eawr::platform::ThreadWorkerAdapter(workers), request) == expected,
                "land buyer: hashes agree on 1/2/4/8 workers");
        expect(autonomous_land_buyer(eawr::test_support::ReverseOrderExecutor(8), request) == expected,
            "land buyer: reversed partitions agree");
    }
    World world;
    foc::AiType other; other.type_id = 2; other.name = "OTHER";
    world.host->types.emplace(2, &other); world.host->types_by_name.emplace(other.name, &other);
    world.host->setup.perception.campaign_game = false;
    const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
    auto equations = ai::EquationSet::parse({{"economy.xml", "<Root>"
        "<Campaign>Game.IsCampaignGame</Campaign>"
        "<Credits>Variable_Self.CreditsUnnormalized</Credits>"
        "<Room>Variable_Self.UnitSpaceAvailable</Room>"
        "<Pool>Variable_Self.ReinforcementsUnnormalized</Pool>"
        "<Level>Variable_Self.BaseLevel</Level>"
        "<Tech>Variable_Self.TechLevel</Tech>"
        "<Structures>Variable_Self.TacticalBuiltStructureCount{Parameter_Type = \"SHIP\"}</Structures>"
        "<FilteredPool>Variable_Self.ReinforcementsUnnormalized{Parameter_Category = 1}</FilteredPool>"
        "<OpenPads>Variable_Self.OpenBuildPadCount{Parameter_Type = \"SHIP\"}</OpenPads>"
        "<OtherPads>Variable_Self.OpenBuildPadCount{Parameter_Type = \"OTHER\"}</OtherPads>"
        "<Contestable>Variable_Target.IsContestable</Contestable>"
        "<BuildPad>Variable_Target.IsBuildPad</BuildPad>"
        "</Root>"}}, converters);
    expect(static_cast<bool>(equations), "SAE-02: economy equations parse");
    if (!equations) return;
    ai::AiData data;
    data.equations = std::move(equations).value();
    ai::Engine engine(world.host, std::move(data), {});
    expect(engine.evaluate("Campaign", 1, nullptr) == Real{}, "SAE-01: skirmish campaign input is zero");
    expect(engine.evaluate("Credits", 1, nullptr) == Real{}, "SAE-02: absent economy has no spendable credits");
    expect(engine.evaluate("Tech", 1, nullptr) == Real{}, "PE-21: a player with no account reads tech level 0, as Get_Tech_Level does");
    const auto snapshot = [&](std::uint32_t population, std::uint32_t cap, std::int64_t credits) {
        eawr::sim::tactical::EconomyView account;
        account.player = 1;
        account.credits = eawr::sim::math::Fixed::from_integer(credits).value();
        account.population = population;
        account.population_cap = cap;
        account.tech_level = 3;
        account.pool = {1, 1};
        world.host->snapshot = std::make_shared<eawr::sim::tactical::TacticalSnapshot>(0,
            std::vector<eawr::sim::tactical::SnapshotPlayer>{}, std::vector<eawr::sim::tactical::TacticalInstance>{},
            std::vector<eawr::sim::tactical::Event>{}, std::vector<eawr::sim::tactical::CombatEvent>{},
            std::vector<eawr::sim::tactical::Projectile>{}, std::nullopt,
            std::vector<eawr::sim::tactical::SpinningCraft>{}, std::vector<eawr::sim::tactical::SquadronTarget>{},
            std::vector<eawr::sim::tactical::Squadron>{}, std::vector<eawr::sim::tactical::EconomyView>{account});
    };
    snapshot(7, 20, 1499);
    expect(engine.evaluate("Tech", 1, nullptr) == ai::real(3),
        "PE-21: a battle player answers TechLevel with its account tech level (a mod skirmish equation reads it)");
    expect(engine.evaluate("Credits", 1, nullptr) == ai::real(1499), "SAE-02: credits read the completed account");
    expect(engine.evaluate("Room", 1, nullptr) == ai::real(13), "SAE-02: population room is cap minus population");
    expect(engine.evaluate("Pool", 1, nullptr) == ai::real(2000), "SAE-02: reinforcement power includes both pooled units");
    expect(engine.evaluate("FilteredPool", 1, nullptr) == Real{}, "SAE-02: reinforcement power honors the requested category");
    snapshot(23, 20, 1500);
    expect(engine.evaluate("Room", 1, nullptr) == Real{}, "SAE-02: an over-cap account never underflows room");
    expect(engine.evaluate("Credits", 1, nullptr) == ai::real(1500), "SAE-02: the saving threshold uses current credits");
    eawr::sim::tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, eawr::sim::tactical::player_flag_commandable},
                     {2, 2, 2, eawr::sim::tactical::player_flag_commandable}};
    setup.units = {{10, 1, 1}, {11, 1, 1}, {12, 1, 2}};
    eawr::sim::tactical::EconomyRules rules;
    rules.players = {{1, eawr::sim::math::Fixed::from_integer(1000).value(), 0},
        {2, eawr::sim::math::Fixed::from_integer(1000).value(), 0}};
    rules.pads.neutral = 2;
    rules.pads.capture = {{1, eawr::sim::math::Fixed::from_integer(100).value(),
        eawr::sim::math::Fixed::from_integer(1).value(), {1, 2}, false, true, true}};
    auto session = eawr::sim::tactical::TacticalSession::create(setup, {}, {}, {}, {}, {}, {}, {}, rules);
    expect(static_cast<bool>(session), "SAE-02: the synthetic ownership world starts");
    if (session) {
        world.host->world = &session.value();
        world.host->setup.content.types[0].star_base = true;
        world.host->setup.content.types[0].base_level = 3;
        world.host->setup.content.types[0].tech_level = 7;
        expect(engine.evaluate("Level", 1, nullptr) == ai::real(3), "SAE-02: station level uses Base_Level, independently of Tech_Level");
        expect(engine.evaluate("Structures", 1, nullptr) == Real{}, "WAS-10: unbuilt pads are not completed structures");
        expect(session.value().production_counts(1, 1).owned_player == 2, "SAE-03: ownership cache starts from live units");
        expect(session.value().production_counts(99, 1).current_allies == 0,
            "SAE-02: an undeclared AI service slot has no production ownership");
        expect(!session.value().build_allowed(99, 10, 1), "SAE-03: an undeclared buyer cannot use a live producer");
        world.host->setup.content.types[0].capture_point = true;
        world.view->units.clear();
        for (const auto& placed : setup.units) {
            ai::ViewUnit unit;
            unit.id = placed.entity_id;
            unit.type = placed.type_id;
            unit.owner = placed.owner;
            world.view->units.push_back(unit);
        }
        expect(engine.evaluate("OpenPads", 1, nullptr) == ai::real(2), "SAE-02: open pad count excludes the other player's pads");
        expect(engine.evaluate("OtherPads", 1, nullptr) == Real{}, "SAE-02: open pad count honors the requested type");
        ai::Target target;
        target.object = 10;
        expect(engine.evaluate("Contestable", 1, &target) == ai::real(1), "SAE-02: capture targets expose real contestability");
        expect(engine.evaluate("BuildPad", 1, &target) == ai::real(1), "SAE-02: capture targets expose their build capability");
    }
    ai::GoalType goal;
    goal.time_limit = ai::real(30);
    goal.build_time_delay_tolerance = ai::real(2);
    expect(ai::production_time_limit(goal, std::nullopt, ai::real(5)) == ai::real(35), "SAE-05: no potential uses the authored time limit");
    expect(ai::production_time_limit(goal, ai::real(10), ai::real(5)) == ai::real(30), "SAE-05: potential limit multiplies duration plus adjustment");
    expect(ai::production_time_allowed(goal, ai::real(10), ai::real(20)), "SAE-05: equality is admitted");
    expect(!ai::production_time_allowed(goal, ai::real(10), ai::real(21)), "SAE-05: exceeding a positive limit is rejected");
    goal.build_time_delay_tolerance = Real{};
    expect(ai::production_time_allowed(goal, ai::real(10), ai::real(200)), "SAE-05: a zero limit does not reject");
}


// PE-38 / PE-39: HardPointHealth reads the object's targetable destroyable hardpoints of the converter's type; ContainsHero
// reads the object's type, its squadron's craft and the objects its transport carries itself.
void hardpoint_and_hero_inputs() {
    World world;
    const auto converters = foc::tactical_ai_detail::converters(world.host);
    const std::vector<std::pair<std::string, int>> names{{"Engine", 0}, {"Shield_Generator", 1}, {"Gravity_Well", 2},
        {"Fighter_Bay", 3}, {"Tractor_Beam", 4}, {"Weapon_Laser", 5}, {"Weapon_Missile", 6}, {"Weapon_Torpedo", 7},
        {"Weapon_Ion_Cannon", 8}, {"Weapon_Mass_Driver", 9}, {"Weapon_Special", 10}, {"Dummy_Art", 12}};
    for (const auto& [name, value] : names)
        expect(converters("HardPointType", name) == std::optional<Real>{ai::real(value)}, "PE-38: HardPointType[" + name + "] value");
    expect(converters("hardpointtype", " shield_generator ") == std::optional<Real>{ai::real(1)}, "PE-38: names ignore case and spaces");
    expect(!converters("HardPointType", "Enable_Special_Ability") && !converters("HardPointType", "Shield"),
        "PE-38: a name the converter lacks is invalid");
    auto equations = ai::EquationSet::parse({{"hardpoints.xml", "<Root>"
        "<Shield>Variable_Target.HardPointHealth{Parameter_Hard_Point_Type = HardPointType[Shield_Generator]}</Shield>"
        "<Laser>Variable_Target.HardPointHealth{Parameter_Hard_Point_Type = HardPointType[Weapon_Laser]}</Laser>"
        "<Engine>Variable_Target.HardPointHealth{Parameter_Hard_Point_Type = HardPointType[Engine]}</Engine>"
        "<Bare>Variable_Target.HardPointHealth</Bare>"
        "<Hero>Variable_Target.ContainsHero</Hero>"
        "<Named>Variable_Target.ContainsHero{Parameter_Type = \"HERO\"}</Named>"
        "</Root>"}}, converters);
    expect(static_cast<bool>(equations), "PE-38: hardpoint and hero equations parse");
    if (!equations) return;
    expect(equations.value().warnings().empty(), "PE-38: known names give no load warning");
    // A name the converter lacks keeps the file loading, reads 0 and warns once per file and name.
    expect(static_cast<bool>(equations.value().append({{"mod.xml", "<Root>"
        "<ModOne>5 + HardPointType[ Enable_Special_Ability ]</ModOne>"
        "<ModTwo>HardPointType[Enable_Special_Ability]</ModTwo>"
        "</Root>"}}, converters)), "PE-38: a file with an unknown hardpoint type name loads");
    expect(equations.value().warnings()
            == std::vector<std::string>{"mod.xml: unknown HardPointType[Enable_Special_Ability] reads 0"},
        "PE-38: one load warning naming the file and the name");
    ai::AiData data;
    data.equations = std::move(equations).value();
    foc::AiType hero; hero.type_id = 2; hero.name = "HERO"; hero.named_hero = true;
    world.host->types.emplace(hero.type_id, &hero);
    world.host->types_by_name.emplace(hero.name, &hero);
    // Two shield generators, one not targetable (not counted), and a laser.
    world.host->setup.content.types[0].hardpoint_health_types = {1, -1, 1, 5};
    ai::Engine engine(world.host, std::move(data), {});
    ai::Target ship;
    ship.object = 10;
    expect(engine.evaluate("ModOne", 1, &ship) == ai::real(5), "PE-38: the unknown name reads 0");
    expect(engine.evaluate("Shield", 1, &ship) == ai::real(1), "PE-38: a unit without hardpoint state counts them whole");
    const auto fixed = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    world.view->units[0].hardpoint_health = {{fixed(500), fixed(1000)}, {fixed(0), fixed(1000)}, {fixed(0), fixed(1000)},
        {fixed(300), fixed(300)}};
    expect(engine.evaluate("Shield", 1, &ship) == ai::real(1) / ai::real(4), "PE-38: the mean share, a destroyed generator counting 0");
    expect(engine.evaluate("Laser", 1, &ship) == ai::real(1), "PE-38: the asked type only");
    expect(engine.evaluate("Engine", 1, &ship) == Real{}, "PE-38: no hardpoint of the type gives 0");
    expect(!engine.evaluate("Bare", 1, &ship).has_value(), "PE-38: without the type parameter the lookup fails");
    expect(engine.evaluate("Hero", 1, &ship) == Real{} && engine.evaluate("Named", 1, &ship) == Real{},
        "PE-39: a ship that is no hero");
    ai::ViewUnit flagship;
    flagship.id = 11; flagship.type = 2; flagship.owner = 2; flagship.visible_to = 3;
    world.view->units.push_back(flagship);
    ai::Target named;
    named.object = 11;
    expect(engine.evaluate("Hero", 1, &named) == ai::real(1) && engine.evaluate("Named", 1, &named) == ai::real(1),
        "PE-39: a named hero, by flag and by listed name");
    // A transport carrying a hero company whose member is no hero (Tyber_Zann_Team_No_Peacebringer), one carrying a plain
    // company whose member is the hero, and a squadron whose craft is the hero.
    foc::AiType hero_team; hero_team.type_id = 3; hero_team.name = "HERO_TEAM"; hero_team.named_hero = true;
    foc::AiType rider; rider.type_id = 4; rider.name = "RIDER";
    foc::AiType plain_team; plain_team.type_id = 5; plain_team.name = "PLAIN_TEAM";
    foc::AiType squad; squad.type_id = 6; squad.name = "SQUAD";
    for (foc::AiType* type : {&hero_team, &rider, &plain_team, &squad}) {
        world.host->types.emplace(type->type_id, type);
        world.host->types_by_name.emplace(type->name, type);
    }
    const auto row = [&](eawr::sim::EntityId id, eawr::sim::tactical::TypeId type) {
        ai::ViewUnit unit = flagship;
        unit.id = id; unit.type = type;
        return unit;
    };
    const auto carried = [&](eawr::sim::EntityId id, eawr::sim::tactical::TypeId type, eawr::sim::EntityId carrier,
                             eawr::sim::EntityId company) {
        ai::ViewUnit unit = row(id, type);
        unit.carrier = carrier; unit.company = company;
        return unit;
    };
    world.view->units.push_back(row(12, 1));
    world.view->units.push_back(row(15, 1));
    auto container = row(18, 6);
    container.container = true; container.members = {19};
    world.view->units.push_back(container);
    auto craft = row(19, 2);
    craft.craft = true; craft.squadron = 18;
    world.view->units.push_back(craft);
    world.view->passengers = {carried(13, 3, 12, 0), carried(14, 4, 12, 13), carried(16, 5, 15, 0), carried(17, 2, 15, 16)};
    const auto evaluate = [&](const char* equation, eawr::sim::EntityId id) {
        ai::Target target;
        target.object = id;
        return engine.evaluate(equation, 1, &target);
    };
    expect(evaluate("Hero", 12) == ai::real(1), "PE-39: a carried company counts by its own type");
    expect(evaluate("Hero", 15) == Real{} && evaluate("Named", 15) == Real{},
        "PE-39: a hero member of a plain carried company does not count");
    expect(evaluate("Hero", 18) == ai::real(1) && evaluate("Named", 18) == ai::real(1), "PE-39: a squadron's hero craft counts");
}


void tactical_activation_estimate() {
    namespace t = eawr::sim::tactical;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    for (const int scenario : {0, 1, 2}) {
        t::TacticalSetup start;
        start.players = {{1, 1, 100, t::player_flag_commandable}};
        start.units = {{1, 10, 1}};
        t::EconomyRules rules;
        rules.players = {{1, q(scenario == 2 ? 0 : 1000), 20}};
        rules.menus = {{10, 100, {{50, t::BuildKind::unit, t::BuildQueue::units, q(100), 900, 900, 1, true}}}};
        auto made = t::TacticalSession::create(start, {}, {}, {}, {}, {}, {}, {}, rules);
        expect(static_cast<bool>(made), "SAE-09: activation fixture starts");
        if (!made) continue;
        if (scenario == 1) {
            expect(made.value().submit({{0, 1, 0}, {1}, t::BuyPayload{50}}).has_value(),
                "SAE-09: long-running production enters the queue");
            eawr::sim::InlineExecutor executor;
            expect(made.value().step(executor).has_value(), "SAE-09: queued purchase advances");
            expect(!made.value().ledgers().front().queues[0].empty(), "SAE-09: existing delay is present");
        }
        auto host = ai::make_tactical_host();
        host->setup.perception.campaign_game = false;
        foc::AiType factory;
        factory.type_id = 10;
        factory.star_base = true;
        host->types.emplace(10, &factory);
        host->world = &made.value();
        host->snapshot = made.value().snapshot();
        host->view = foc::detail::build_view(made.value(), *host->snapshot);
        ai::PlanDef definition;
        definition.allow_free_store = false;
        definition.ignore_target = true;
        ai::TaskForceDef force;
        ai::TeamDef team;
        team.min_count = team.max_count = 1;
        team.types = {50};
        force.teams = {team};
        definition.taskforces = {force};
        ai::Engine engine(host, {}, {definition});
        ai::EngineContractAccess::prepare_producers(engine);
        expect(engine.producer(1, 50) == 1 && host->economy(1) != nullptr,
            "SAE-09: tactical selection has a producer and a current credit account");
        ai::GoalType type;
        type.time_limit = ai::real(1);
        type.build_time_delay_tolerance = ai::real(1) / ai::real(100);
        ai::PlayerAi player;
        player.player = 1;
        ai::GoalFunctionEntry function;
        function.goal = &type;
        player.functions.push_back(function);
        ai::Goal goal;
        goal.id = 1;
        goal.potential.emplace();
        goal.potential->valid = true;
        const bool allowed = ai::EngineContractAccess::test_valid(engine, player, goal);
        expect(allowed == (scenario != 2),
            "SAE-09/03: production duration and queue delay do not block selection; insufficient credits do");
        if (allowed) expect(goal.potential->units == std::vector<t::TypeId>{50}
            && goal.potential->sources == std::vector<std::uint8_t>{2},
            "SAE-09: selected new production survives a positive delay limit below its duration");
        if (scenario == 0) {
            foc::AiPlayer buyer{1, "LOCAL", false, true, ""};
            host->players.emplace(1, &buyer);
            foc::AiType unit;
            unit.type_id = 50;
            host->types.emplace(50, &unit);
            const auto selects = [&](std::vector<std::string> affiliations) {
                unit.affiliations = std::move(affiliations);
                ai::PotentialPlan candidate;
                return ai::EngineContractAccess::selection(engine, player, candidate, 7);
            };
            expect(!selects({"FOREIGN"}), "Space skirmish AI skips a foreign unit");
            expect(!selects({}), "Space skirmish AI skips a unit with no authored affiliation");
            expect(selects({"FOREIGN", "LOCAL"}), "Space skirmish AI accepts any matching affiliation");
        }
    }
}


namespace {
// A binding contract, independent of goal desirability. The test asks for one company, then for
// that type from the pool (WAS-27). Selection, funding, plan attachment and execution are the AI's.
struct LandRequests final : auth::ScriptEngine {
    using Access = ai::EngineContractAccess;
    std::shared_ptr<ai::Host> host = ai::make_tactical_host();
    ai::Engine engine;
    ai::PlayerAi& buyer;
    ai::Goal unused, production, landing;
    std::optional<Real> joined;

    explicit LandRequests(const ai::PlanDef& build, const ai::PlanDef& deploy)
        : engine(host, {}, {build, deploy}), buyer(Access::add_player(engine, 1)) {
        host->setup.domain = tactical::BattleDomain::land;
        host->engine = &engine;
        Access::target_fixture(engine, 1, 1);
        unused.id = 1;
        production.id = 2;
        landing.id = 3;
        landing.target = 1;
    }

    eawr::core::Result<auth::ServiceOptions> before_service(const tactical::TacticalSession& world,
        const tactical::TacticalTick&, auth::ScriptScheduler& scripts) override {
        using Result = eawr::core::Result<auth::ServiceOptions>;
        host->world = &world;
        host->snapshot = world.snapshot();
        host->view = foc::detail::build_view(world, *host->snapshot);
        host->credit_changes.clear();
        if (const auto plan = buyer.running.find(landing.plan); plan != buyer.running.end()) {
            const auto count = scripts.read_global(plan->second.instance, "Joined");
            if (count && count.value() && std::holds_alternative<Real>(count.value()->data))
                joined = std::get<Real>(count.value()->data);
        }
        Access::service(engine, buyer, static_cast<std::int64_t>(world.completed_tick()));
        // Release one unused reservation before the purchase to exercise the other half of WAS-26.
        ai::Goal* request = nullptr;
        if (world.completed_tick() == 1) request = &unused;
        else if (world.completed_tick() == 2) Access::release(engine, buyer, unused);
        else if (world.completed_tick() == 3) request = &production;
        else if (!landing.potential && !world.ledgers().front().pool.empty()) request = &landing;
        if (!request) return Result::success({});

        auto& plan = request->potential.emplace();
        plan.plan = request == &landing ? 1U : 0U;
        const bool selected = Access::selection(engine, buyer, plan, 1, request->id);
        expect(selected, "WAS-27: selection finds the factory or its completed pool entry");
        if (!selected) return Result::success({});
        Access::reserve(engine, buyer, *request);
        if (request == &unused) return Result::success({});

        std::uint64_t sequence = 0;
        if (auto attached = Access::attach(engine, buyer, *request, scripts, sequence); !attached)
            return Result::failure(attached.error());
        for (auto& event : Access::take_attachment_events(engine)) {
            event.key.tick = scripts.completed_tick() + 1;
            if (auto queued = scripts.submit_event(std::move(event)); !queued) return Result::failure(queued.error());
        }
        return Result::success({});
    }

    eawr::core::Result<void> after_service(auth::ServiceReport& report) override {
        return engine.after_service(report);
    }
};

enum class LandForce { teams, individuals, direct, scout, scout_pair, mixed };

// Restore the child and land sections in loader order. Neither a transient
// unload event nor the caller's old view can be required for settlement.
void restore_landing(tactical::TacticalSession& world, const tactical::TacticalContent& content) {
    const auto child = world.save_checkpoint_state();
    const auto land = world.save_land_checkpoint_state();
    auto resumed = tactical::TacticalSession::from_replay(world.record(), content);
    if (!child || !land || !resumed || !resumed.value().load_checkpoint_state(child.value())
        || !resumed.value().load_land_checkpoint_state(land.value())) {
        expect(false, "WLAI-24: restore a transport and its live roster");
        return;
    }
    expect(resumed.value().canonical_state_bytes() == world.canonical_state_bytes(),
        "WLAI-24: the purchase, group cursor and roster survive restore");
    world = std::move(resumed).value();
}

// Each scout travels under its own company root. Identity comes from the
// movement links, even when both bodies have the same purchase and type.
void check_scout_roster(const tactical::TacticalSession& world, const std::size_t count,
    const std::uint64_t token, const bool settled) {
    const auto members = world.land_movement()->members();
    const auto squads = world.land_movement()->squads();
    const auto rows = world.land_landings();
    const auto view = foc::detail::build_view(world, *world.snapshot());
    std::vector<sim::EntityId> ids;
    for (const auto& member : members) {
        if (member.squad >= squads.size()) { expect(false, "WLAI-24: missing scout root"); return; }
        const auto root = squads[member.squad].object;
        for (const auto id : {root, member.object}) {
            const auto* unit = view->find(id);
            expect(unit && unit->owner == 1 && unit->type == (id == root ? 50U : 51U)
                && unit->purchase_token == (settled ? token : 0) && unit->ai_excluded == !settled
                && !world.arrivals().contains(id), "WLAI-24: root and scout change ownership together at unload");
            ids.push_back(id);
        }
    }
    std::sort(ids.begin(), ids.end());
    expect(members.size() == count && squads.size() == count
        && std::adjacent_find(ids.begin(), ids.end()) == ids.end()
        && world.land_purchase_pending(1, token) == !settled
        && (settled ? rows.empty() || (rows.size() == 1 && rows.front().phase == 3 && rows.front().deployed.empty())
                    : rows.size() == 1 && rows.front().owner == 1 && rows.front().deployed == ids),
        "LR5-14..18: one distinct root per scout and exactly the pending roster");
    for (const auto& unit : view->units)
        if (unit.purchase_token == token || unit.type == 50 || unit.type == 51)
            expect(std::binary_search(ids.begin(), ids.end(), unit.id), "WLAI-24: no ghost scout or purchase");
}

// Seed the already-issued block against a freshly loaded world. The restored
// snapshot has no unload event to drive a second claim or repair a missing root.
void poll_restored_scouts(const tactical::TacticalSession& world, const std::uint64_t token, const bool settled) {
    using Access = ai::EngineContractAccess;
    std::vector<sim::EntityId> roots;
    for (const auto& squad : world.land_movement()->squads()) roots.push_back(squad.object);
    if (roots.empty()) { expect(false, "WLAI-24: expected a deployed scout"); return; }
    for (const bool missing : {false, true}) {
        if (missing && !settled) continue;
        auto host = ai::make_tactical_host();
        host->setup.domain = tactical::BattleDomain::land;
        host->world = &world;
        host->snapshot = world.snapshot();
        auto view = std::make_shared<ai::WorldView>(*foc::detail::build_view(world, *host->snapshot));
        if (missing) std::erase_if(view->units, [&](const auto& row) { return row.id == roots.back(); });
        host->view = view;
        ai::Engine engine(host, {}, {ai::PlanDef{}});
        auto& buyer = Access::concurrent_fixture(engine);
        buyer.blocks.at(2).finished = true;
        buyer.running.at(1).goal = 1;
        buyer.reserved_pool = {{50, 1}};
        buyer.reserved_pool_tokens = {{token, 1}};
        auto& force = buyer.taskforces.at(1);
        force.pooled = {{50, token}};
        auto& block = buyer.blocks.at(1);
        block.reinforcing = 50;
        block.pool_token = token;
        for (int i = 0; i < 2; ++i) {
            const auto frame = static_cast<std::int64_t>(world.completed_tick()) + i;
            expect(Access::reinforce_service(engine, buyer, frame).empty() && block.finished == settled
                && (settled ? force.pooled.empty() && buyer.reserved_pool_tokens.empty() && buyer.reserved_pool.at(50) == 0
                            : force.pooled.size() == 1 && force.pooled.front().token == token
                                && buyer.reserved_pool_tokens.at(token) == 1 && buyer.reserved_pool.at(50) == 1),
                "WLAI-24: restored request waits or retires exactly once without reissue");
            if (settled && !missing)
                expect(block.result && force.had_units && force.units == roots && buyer.assigned.size() == roots.size()
                    && std::all_of(roots.begin(), roots.end(), [&](auto id) { return buyer.assigned.at(id) == force.id; }),
                    "WLAI-24: only the recovered scout roots join the waiting force");
            else
                expect((!settled || !block.result) && !force.had_units && force.units.empty() && buyer.assigned.empty(),
                    "WLAI-24: a pending or incomplete scout purchase cannot leave ghost membership");
        }
    }
}

// Two waiting blocks, one player, same company. Resolve their physical drops
// in reverse order, then exercise the callback against the published roster.
void concurrent_land_arrival(const tactical::TacticalSetup& setup, const tactical::TacticalContent& content,
    const sim::PartitionExecutor& executor) {
    namespace t = tactical;
    using eawr::land_test::whole;
    auto made = t::TacticalSession::create(setup, content);
    expect(made.has_value(), "WLAI-24: concurrent purchase session starts");
    if (!made) return;
    auto& world = made.value();
    const auto type = content.land.companies.front().type;
    expect(world.submit({{0, 1, 1}, {1}, t::BuyPayload{type}})
        && world.submit({{1, 1, 2}, {1}, t::BuyPayload{type}}), "WLAI-24: both purchases submit");
    for (int i = 0; i < 10; ++i) expect(world.step(executor).has_value(), "WLAI-24: factories advance");
    const auto tokens = world.ledgers().front().pool_tokens;
    expect(tokens.size() == 2, "WLAI-24: two identical purchases reach the pool");
    if (tokens.size() != 2) return;
    const auto tick = world.completed_tick();
    expect(world.submit({{tick, 1, 3}, {}, t::ReinforcePayload{type, {whole(300), whole(240), {}}, tokens[1]}})
        && world.submit({{tick, 1, 4}, {}, t::ReinforcePayload{type, {whole(180), whole(240), {}}, tokens[0]}}),
        "WLAI-24: the second purchase lands first");
    bool between = false, departing = false;
    for (int i = 0; i < 10; ++i) {
        expect(world.step(executor).has_value(), "WLAI-24: concurrent landings advance");
        const auto rows = world.land_landings();
        if (rows.size() != 2) continue;
        if (!between && rows.front().groups_done == 1 && rows.back().groups_done == 1) {
            between = true;
            restore_landing(world, content);
            auto host = ai::make_tactical_host();
            host->setup.domain = t::BattleDomain::land;
            host->world = &world;
            host->snapshot = world.snapshot();
            host->view = foc::detail::build_view(world, *host->snapshot);
            ai::Engine engine(host, {}, {ai::PlanDef{}});
            foc::AiType mobile;
            mobile.locomotor = true;
            for (const auto& row : rows) for (const auto id : row.deployed) {
                const auto* unit = host->view->find(id);
                if (!unit) { expect(false, "LR5-14: pending object is live"); continue; }
                host->types.emplace(unit->type, &mobile);
                auto unlocked = *unit;
                unlocked.ai_excluded = false;
                expect(!unit->purchase_token && !ai::EngineContractAccess::in_freestore(engine, *unit)
                    && ai::EngineContractAccess::in_freestore(engine, unlocked),
                    "LR5-14: neither a deployed root nor its body can enter freestore, even without a reservation");
            }
        }
        if (!departing && rows.front().phase == 3 && rows.back().phase == 3) {
            departing = true;
            restore_landing(world, content);
        }
    }
    expect(between && departing && !world.land_purchase_pending(1, tokens[0])
        && !world.land_purchase_pending(1, tokens[1]), "WLAI-24: restored takeoff is already settled");
    const auto members = world.land_movement()->members();
    expect(members.size() == 6, "WLAI-24: two complete companies unload");
    if (members.size() != 6) return;
    enum class Fault { none, missing, dead, owner, identity, claimed, reservation, floor, unissued };
    for (const auto fault : {Fault::none, Fault::missing, Fault::dead, Fault::owner, Fault::identity,
            Fault::claimed, Fault::reservation, Fault::floor, Fault::unissued}) {
        auto host = ai::make_tactical_host();
        host->setup.domain = t::BattleDomain::land;
        host->world = &world;
        host->snapshot = world.snapshot();
        auto view = std::make_shared<ai::WorldView>(*foc::detail::build_view(world, *host->snapshot));
        host->view = view;
        ai::Engine engine(host, {}, {ai::PlanDef{}});
        auto& buyer = ai::EngineContractAccess::concurrent_fixture(engine);
        buyer.reserved_pool = {{type, 2}};
        buyer.reserved_pool_tokens = {{tokens[0], 1}, {tokens[1], 2}};
        for (const auto id : {1U, 2U}) {
            buyer.running.at(id).goal = id;
            buyer.taskforces.at(id).pooled = {{type, tokens[id - 1]}};
            auto& block = buyer.blocks.at(id);
            block.reinforcing = type;
            block.pool_token = tokens[id - 1];
        }
        const auto last = std::find_if(view->units.begin(), view->units.end(),
            [&](const auto& unit) { return unit.id == members.back().object; });
        expect(last != view->units.end(), "WLAI-24: final member is published");
        if (last == view->units.end()) return;
        if (fault == Fault::owner) last->owner = 2;
        if (fault == Fault::dead) last->hull = sim::math::Fixed{};
        if (fault == Fault::identity) last->purchase_token = 0;
        if (fault == Fault::claimed) buyer.assigned[last->id] = 3;
        if (fault == Fault::reservation) buyer.reserved_pool_tokens[tokens[0]] = 3;
        if (fault == Fault::floor) buyer.blocks.at(1).entity_floor = members[1].object;
        if (fault == Fault::unissued) buyer.blocks.at(1).reinforcing = 0;
        if (fault == Fault::missing) view->units.erase(last);
        ai::EngineContractAccess::reinforce_service(engine, buyer, 21);
        ai::EngineContractAccess::reinforce_service(engine, buyer, 22);
        // Each transport creates one body per hold, in reverse purchase order.
        const std::vector<sim::EntityId> first{members[1].object, members[3].object, members[5].object};
        const std::vector<sim::EntityId> second{members[0].object, members[2].object, members[4].object};
        expect(buyer.taskforces.at(2).units == second && buyer.blocks.at(2).finished && buyer.blocks.at(2).result
            && buyer.blocks.at(1).finished && buyer.blocks.at(1).result == (fault == Fault::none)
            && (fault == Fault::none ? buyer.taskforces.at(1).units == first : buyer.taskforces.at(1).units.empty())
            && buyer.assigned.size() == (fault == Fault::none ? 6U : fault == Fault::claimed ? 4U : 3U)
            && (fault != Fault::claimed || buyer.assigned.at(members.back().object) == 3)
            && (fault == Fault::reservation
                ? buyer.reserved_pool_tokens.size() == 1 && buyer.reserved_pool_tokens.contains(tokens[0])
                    && buyer.reserved_pool_tokens.at(tokens[0]) == 3 && buyer.reserved_pool.at(type) == 1
                : buyer.reserved_pool_tokens.empty() && buyer.reserved_pool.at(type) == 0),
            "WLAI-24: only complete live purchases join once and a failed claim leaves its neighbour intact");
    }
}

// One spare identity cannot create a root and body. Three permit exactly one
// group. Drive both failures through the actual landing, then poll twice.
void failed_land_arrival(tactical::TacticalSetup setup, const tactical::TacticalContent& content,
    const sim::PartitionExecutor& executor, const bool partial) {
    namespace t = tactical;
    using Access = ai::EngineContractAccess;
    using eawr::land_test::whole;
    setup.first_free_entity_id = std::numeric_limits<sim::EntityId>::max() - (partial ? 3U : 1U);
    auto made = t::TacticalSession::create(setup, content);
    expect(made.has_value(), "WLAI-24: limited identity session starts");
    if (!made) return;
    auto& world = made.value();
    const auto type = content.land.companies.front().type;
    expect(world.submit({{0, 1, 1}, {1}, t::BuyPayload{type}}).has_value(), "WLAI-24: buy one company");
    for (int i = 0; i < 10; ++i) expect(world.step(executor).has_value(), "WLAI-24: advance production");
    const auto& tokens = world.ledgers().front().pool_tokens;
    expect(tokens.size() == 1, "WLAI-24: one purchase is ready");
    if (tokens.size() != 1) return;
    const auto token = tokens.front();
    auto host = ai::make_tactical_host();
    host->setup.domain = t::BattleDomain::land;
    host->world = &world;
    ai::Engine engine(host, {}, {ai::PlanDef{}});
    auto& buyer = Access::concurrent_fixture(engine);
    buyer.reserved_pool = {{type, 1}};
    buyer.reserved_pool_tokens = {{token, 1}};
    buyer.running.at(1).goal = 1;
    buyer.taskforces.at(1).pooled = {{type, token}};
    buyer.blocks.at(2).finished = true;
    auto& block = buyer.blocks.at(1);
    const auto poll = [&] {
        host->snapshot = world.snapshot();
        host->view = foc::detail::build_view(world, *host->snapshot);
        return Access::reinforce_service(engine, buyer, static_cast<std::int64_t>(world.completed_tick())).size();
    };
    expect(poll() == 1 && block.pool_token == token, "WLAI-24: issue the reserved purchase");
    // Outside the enabling ring. A refusal before consumption keeps the same token.
    expect(world.submit({{world.completed_tick(), 1, 2}, {}, t::ReinforcePayload{type, {whole(60), whole(60), {}}, token}})
        && world.step(executor) && poll() == 1 && block.pool_token == token && !block.finished
        && buyer.reserved_pool_tokens.contains(token), "WLAI-24: retry after point refusal");
    if (!partial) {
        buyer.reserved_pool_tokens.at(token) = 2;
        expect(poll() == 0 && block.finished && !block.result && buyer.reserved_pool_tokens.at(token) == 2
            && buyer.reserved_pool.at(type) == 1, "WLAI-24: a stale retry cannot spend another goal's token");
        buyer.running.at(1).goal = 2;
        buyer.taskforces.at(1).pooled = {{type, token}};
        block.finished = false;
        block.result = true;
        expect(poll() == 1, "WLAI-24: the new owner can still issue the purchase");
    }
    expect(world.submit({{world.completed_tick(), 1, 3}, {}, t::ReinforcePayload{type, {whole(300), whole(240), {}}, token}})
        .has_value(), "WLAI-24: submit the retry");
    unsigned rejects = 0, unloads = 0;
    bool deployed = false;
    for (int i = 0; i < 10; ++i) {
        auto step = world.step(executor);
        if (!step) { expect(false, "WLAI-24: advance failing landing"); return; }
        for (const auto& event : step.value().snapshot->events()) {
            if (event.kind == t::EventKind::order_rejected) ++rejects;
            if (event.kind == t::EventKind::reinforcement_unloaded) ++unloads;
        }
        const auto rows = world.land_landings();
        if (!rows.empty() && !rows.front().deployed.empty()) {
            deployed = true;
            restore_landing(world, content);
        }
        expect(poll() == 0 && buyer.assigned.empty() && buyer.taskforces.at(1).units.empty(),
            "WLAI-24: no duplicate request or partial claims");
        if (world.land_purchase_pending(1, token))
            expect(!block.finished && buyer.reserved_pool_tokens.contains(token), "WLAI-24: hold through the last live group");
    }
    const auto& pool = world.ledgers().front().pool_tokens;
    expect(deployed == partial && block.finished && !block.result && buyer.taskforces.at(1).pooled.empty()
        && buyer.reserved_pool_tokens.empty() && buyer.reserved_pool.at(type) == 0
        && (partial ? unloads == 1 && !rejects && pool.empty() && world.land_movement()->members().size() == 1
                    : rejects == 1 && !unloads && pool.size() == 1 && pool.front() != token),
        "WLAI-24: partial unload or fresh-token refund fails the old block and releases only its purchase");
}

std::vector<std::string> land_plan_purchase(const sim::PartitionExecutor& executor, const LandForce kind) {
    using eawr::land_test::whole;
    namespace t = tactical;
    t::TacticalSetup setup;
    t::TacticalContent content;
    setup.domain = content.domain = t::BattleDomain::land;
    setup.players = {{1, 1, 100, t::player_flag_commandable}, {2, 2, 200, t::player_flag_commandable}};
    setup.units = {{1, 10, 1, {whole(80), whole(80), {}}}, {2, 20, 1, {whole(240), whole(240), {}}}};
    content.land_terrain = eawr::land_test::make_field(std::vector<std::string>(32, std::string(32, '.'))).terrain;
    content.land.clear_bit = eawr::land_test::clear;
    content.land.contacts = {4096, 1, sim::math::Fixed::from_ratio(1, 3).value(), whole(1)};
    content.land.point_objects = {10, 20};
    auto& rules = content.land.reinforcement;
    rules.enabled = true;
    rules.points = {{20, whole(120)}};
    rules.capacities = {{20, 2}};
    rules.caps = {{1, 2}};
    rules.delay_frames = rules.unload_frames = 1;
    auto& company = content.land.companies.emplace_back();
    company.type = 50;
    company.company.id = "Company";
    company.company.population_value = 1;
    company.company.direct_object = kind == LandForce::direct;
    const bool scouts = kind == LandForce::scout || kind == LandForce::scout_pair;
    // LR5-11: a mixed company lands two team members under one root, then a member that asks for no team.
    const bool mixed = kind == LandForce::mixed;
    const bool teams = kind == LandForce::teams || mixed || scouts;
    const auto bodies = kind == LandForce::scout_pair ? 2U : kind == LandForce::scout || company.company.direct_object ? 1U : 3U;
    company.company.max_squad_size = scouts ? 1 : 2;
    auto& transport = company.company.landing;
    transport.present = true;
    transport.type = "Transport";
    transport.landing_clip_frames = 2;
    transport.landing_clip_fps = whole(30);
    if (kind != LandForce::direct) {
        transport.takeoff_clip_frames = 30;
        transport.takeoff_clip_fps = whole(30);
    }
    if (teams) company.company.team_locomotor = "TEAM_LOCOMOTOR";
    company.formation_spacing = sim::math::Fixed::from_ratio(1, 5).value();
    for (unsigned index = 0; index < bodies; ++index) {
        auto& member = company.company.members.emplace_back();
        member.type = scouts ? "Scout" : company.company.direct_object ? "Company" : "Member" + std::to_string(index);
        member.max_speed = whole(80);
        member.movement_class = "walker";
        member.locomotor = "walking";
        member.kind = scouts ? eawr::units::LandObjectKind::vehicle : eawr::units::LandObjectKind::infantry;
        member.create_team = teams && !(mixed && index == 2);
        company.members.push_back({company.company.direct_object ? company.type : 51U + (scouts ? 0U : index),
            {whole(80), whole(120), whole(150), whole(2), whole(1), false,
                scouts ? eawr::units::LandCollisionGroup::bike : eawr::units::LandCollisionGroup::infantry}, 0, {}, {}, {}});
    }
    content.economy.players = {{1, whole(1000), 2, true}, {2, whole(1000), 2}};
    content.economy.menus = {{10, 100, {{50, t::BuildKind::unit, t::BuildQueue::units, whole(100), 2, 2, 1, true}}}};
    if (kind == LandForce::individuals) {
        concurrent_land_arrival(setup, content, executor);
        failed_land_arrival(setup, content, executor, false);
        failed_land_arrival(setup, content, executor, true);
    }
    if (kind == LandForce::scout_pair) failed_land_arrival(setup, content, executor, true);
    // Even in a debug-enabled battle the reservation route belongs to the engine.
    auto debug_setup = setup;
    debug_setup.debug_permitted = true;
    auto guards = t::TacticalSession::create(debug_setup, content);
    expect(guards.has_value(), "WAS-25: land wallet admission fixture starts");
    if (!guards) return {};
    for (const auto& payload : {t::CommandPayload{t::AiReservationDebitPayload{whole(1)}},
            t::CommandPayload{t::CreditGrantPayload{whole(1)}}}) {
        expect(!guards.value().submit_human({{1}, 1}, {{0, {1}, 1}, 1, {}, payload}, 1)
            && !guards.value().submit({{0, 1, 1}, {}, payload, {1}, t::CommandOrigin::seat}),
            "WAS-25/26: seats cannot use the AI wallet route");
        expect(!guards.value().submit({{0, 2, 1}, {}, payload}), "WAS-25/26: a human account has no AI reservation");
    }
    // The console may grant money in a local debug battle, but it cannot debit a reservation.
    expect(!guards.value().submit({{0, 1, 1}, {}, t::AiReservationDebitPayload{whole(1)}, {}, t::CommandOrigin::ordinary, true})
        && !guards.value().submit({{0, 1, 1}, {}, t::CreditGrantPayload{whole(1)}}),
        "WAS-25/26: a debug order cannot debit and a refund needs engine provenance");
    auto world = t::TacticalSession::create(setup, content);
    expect(world.has_value(), "WAS-25: land factory session starts");
    if (!world) return {};

    ai::PlanDef build;
    build.module = "Produce.lua";
    build.ignore_target = true;
    build.allow_free_store = false;
    auto& force = build.taskforces.emplace_back();
    force.name = "Force";
    force.teams.push_back({1, 1, 0, false, {50}});
    auto deploy = build;
    deploy.module = "Deploy.lua";
    deploy.allow_free_store = true;
    auto requests = std::make_shared<LandRequests>(build, deploy);
    auth::ModuleManifest modules;
    const std::string start = "function Base_Definitions() end\nfunction Force_Thread()\n"
        "local build = Force.Produce_Force()\nwhile not build.IsFinished() do coroutine.yield(true) end\n";
    expect(modules.add(build.module, start + "end\n").has_value()
        && modules.add(deploy.module, start + "local arrival = Force.Reinforce(Target)\n"
            "while not arrival.IsFinished() do coroutine.yield(true) end\n"
            "Joined = arrival.Result() and Force.Get_Force_Count() or -1\nend\n").has_value(),
        "WAS-27: production and pool request probes load");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    config.preserve_output_on_lua_error = true;
    auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
    expect(scripts.has_value(), "WAS-27: land scheduler starts");
    if (!scripts) return {};
    std::vector<eawr::core::Diagnostic> errors;
    foc::detail::register_plan_bindings(scripts.value(), requests->host, errors);
    expect(errors.empty(), "WAS-27: TaskForce bindings register");
    auto session = auth::ScriptedTacticalSession::create(std::move(world).value(), std::move(scripts).value());
    expect(session && session.value().set_engine(requests), "WAS-27: script bridge binds");
    if (!session) return {};
    for (const auto verb : {foc::verb_reservation_debit, foc::verb_credit_grant, foc::verb_buy, foc::verb_reinforce})
        expect(session.value().register_verb(verb, foc::tactical_ai_detail::translate_order).has_value(), "WAS-27: verb registers");

    std::vector<std::string> hashes;
    std::vector<std::string> verbs;
    std::uint64_t token = 0, landing_sequence = 0;
    bool accepted = false, in_flight = false, unloaded = false, saw_locked = false;
    for (int i = 0; i < 32 && !requests->joined; ++i) {
        auto step = session.value().step(executor);
        if (!step) { expect(false, "WAS-27: land script step: " + step.error().message); break; }
        hashes.push_back(step.value().state_sha256);
        expect(step.value().scripts.diagnostics.empty(), "WAS-27: Lua requests complete without a fault");
        for (const auto& route : step.value().script_input) {
            expect(route.submitted, "WAS-27: land bridge submitted " + route.command.verb + " " + route.dropped.message);
            verbs.push_back(route.command.verb);
        }
        const auto& live = session.value().world();
        const auto& ledger = live.ledgers().front();
        expect(ledger.credits == whole(i == 0 || i == 2 ? 1000 : 900),
            "WAS-25/26: reserve, refund, reserve once and never pay twice for the prepaid buy");
        if (!ledger.pool.empty()) {
            expect(ledger.pool == std::vector<t::TypeId>{50} && ledger.pool_tokens.size() == 1,
                "WAS-27: exactly one paid company reaches the pool");
            if (!ledger.pool_tokens.empty()) token = ledger.pool_tokens.front();
        }
        const auto pending = live.land_landings();
        const bool departing = !pending.empty() && pending.front().phase == 3;
        if (!pending.empty() && !departing) {
            const auto commands = live.executed_commands();
            const auto* order = commands.empty() ? nullptr : std::get_if<t::ReinforcePayload>(&commands.back().payload);
            const auto near = [](sim::math::Fixed value, sim::math::Fixed expected) {
                constexpr auto tolerance = sim::math::Fixed::scale / 50;
                return value.raw() >= expected.raw() - tolerance && value.raw() <= expected.raw() + tolerance;
            };
            expect(token && order && order->pool_token == token && pending.size() == 1 && ledger.pool.empty()
                && pending.front().position == order->position && near(order->position.x, whole(300)) && near(order->position.y, whole(240)),
                "WLAI-21..23: the chooser lands the exact purchase on the allied ring away from the plan target");
            expect(requests->buyer.reserved_pool_tokens.contains(token) && requests->buyer.assigned.empty()
                && !requests->joined && live.land_purchase_pending(1, token),
                "WLAI-24: the reservation is held without assigning a unit during flight");
            landing_sequence = pending.front().sequence;
            in_flight = true;
            if (scouts) {
                const auto& buyer = requests->buyer;
                const auto force_row = std::find_if(buyer.taskforces.begin(), buyer.taskforces.end(),
                    [&](const auto& row) { return row.second.plan == requests->landing.plan; });
                expect(force_row != buyer.taskforces.end() && force_row->second.units.empty() && !force_row->second.had_units
                    && force_row->second.pooled.size() == 1 && force_row->second.pooled.front().token == token
                    && buyer.reserved_pool.at(company.type) == 1 && buyer.reserved_pool_tokens.at(token) == requests->landing.id
                    && std::any_of(buyer.blocks.begin(), buyer.blocks.end(), [&](const auto& row) {
                        const auto& block = row.second;
                        return block.kind == ai::Block::Kind::reinforce && block.taskforce == force_row->first
                            && block.pool_token == token && !block.finished;
                    }), "WLAI-24: the waiting scout force holds just its purchase without membership or completion");
            }
            for (const auto id : pending.front().deployed) {
                saw_locked = true;
                const auto* row = requests->host->view->find(id);
                expect(row && !row->purchase_token && row->ai_excluded,
                    "LR5-14: even the final group remains unclaimed until handoff");
            }
        }
        for (const auto& event : step.value().world.snapshot->events()) {
            if (event.kind == t::EventKind::order_accepted && event.order == t::OrderKind::reinforce) {
                expect(!accepted && in_flight && !saw_locked && !unloaded, "WLAI-24: acceptance precedes deployment");
                accepted = true;
            }
            if (event.kind != t::EventKind::reinforcement_unloaded || event.player != 1) continue;
            const auto* arrived = requests->host->view->find(event.unit);
            expect(!unloaded && accepted && saw_locked && ledger.pool.empty() && arrived && arrived->type == company.type
                && arrived->purchase_token == token && landing_sequence == event.sequence
                && !live.land_purchase_pending(1, token) && !arrived->ai_excluded
                && (kind == LandForce::direct ? pending.empty() : departing && pending.front().deployed.empty()),
                "LR5-15..18: one unload hands off the purchase before takeoff ends, or immediately without a clip");
            unloaded = true;
        }
        if (scouts && in_flight && (unloaded || !pending.empty()))
            check_scout_roster(live, unloaded ? bodies : pending.front().groups_done, token, unloaded);
        if (departing) expect(unloaded && !live.land_purchase_pending(1, token),
            "WLAI-24: departure never blocks or repeats the arrival");
        if (!unloaded) expect(requests->buyer.assigned.empty() && !requests->joined,
            "WLAI-24: no plan members or completed Lua block before physical unload");
    }
    expect(unloaded && verbs == std::vector<std::string>{std::string(foc::verb_reservation_debit),
        std::string(foc::verb_credit_grant), std::string(foc::verb_reservation_debit), std::string(foc::verb_buy),
        std::string(foc::verb_reinforce)}, "WAS-27/LC-51: the script orders pay for and unload one company");
    const auto& live = session.value().world();
    std::vector<sim::EntityId> expected;
    if (mixed) {
        const auto squads = live.land_movement()->squads();
        const auto members = live.land_movement()->members();
        if (squads.size() == 2 && members.size() == 3) expected = {squads[0].object, members[2].object};
    } else if (teams) {
        for (const auto& squad : live.land_movement()->squads()) expected.push_back(squad.object);
    } else {
        for (const auto& body : live.land_movement()->members()) expected.push_back(body.object);
    }
    const auto count = kind == LandForce::teams || mixed ? 2U : bodies;
    const auto& buyer = requests->buyer;
    const auto force_it = std::find_if(buyer.taskforces.begin(), buyer.taskforces.end(),
        [&](const auto& row) { return row.second.plan == requests->landing.plan; });
    expect(expected.size() == count && requests->joined == ai::real(count)
        && (kind == LandForce::direct || !live.land_landings().empty())
        && force_it != buyer.taskforces.end() && force_it->second.units == expected && force_it->second.had_units
        && force_it->second.pooled.empty() && buyer.assigned.size() == count
        && std::all_of(expected.begin(), expected.end(), [&](const auto id) {
            const auto* row = requests->host->view->find(id);
            return row && row->purchase_token == token && buyer.assigned.contains(id)
                && buyer.assigned.at(id) == force_it->first;
        }) && buyer.reserved_pool_tokens.empty() && buyer.reserved_pool.at(company.type) == 0,
        "WLAI-24: Lua resumes with the exact squad roots, individual members or direct body and releases one purchase");
    if (scouts && force_it != buyer.taskforces.end())
        expect(force_it->second.types == std::vector<t::TypeId>(count, company.type),
            "each scout forms its own team and contributes exactly one company root type to the loss check");
    const auto record = live.record();
    const auto* buy = record.commands.size() == 5 ? std::get_if<t::BuyPayload>(&record.commands[3].payload) : nullptr;
    const auto remainder = requests->buyer.reserved_credits.find(requests->production.id);
    expect(buy && buy->prepaid && buy->type == company.type
        && remainder != requests->buyer.reserved_credits.end() && remainder->second == Real{},
        "WAS-26: the accepted prepaid buy consumes the refundable remainder");
    auto replay = t::TacticalSession::from_replay(record, content);
    expect(replay.has_value(), "WAS-27: the resolved land orders replay without the script host");
    if (replay) {
        unsigned restored_groups = 0;
        bool restored_departure = false;
        for (std::uint64_t tick = 0; tick < record.final_tick_count; ++tick) {
            expect(replay.value().step(executor).has_value(), "WAS-27: land replay advances");
            if (!scouts) continue;
            const auto rows = replay.value().land_landings();
            if (rows.empty() || !rows.front().groups_done) continue;
            const bool departing = rows.front().phase == 3;
            if (departing ? restored_departure : rows.front().groups_done == restored_groups) continue;
            if (departing) restored_departure = true;
            else ++restored_groups;
            restore_landing(replay.value(), content);
            check_scout_roster(replay.value(), restored_groups, token, departing);
            poll_restored_scouts(replay.value(), token, departing);
        }
        expect(replay.value().canonical_state_bytes() == live.canonical_state_bytes(),
            "WAS-27: the replay reproduces the wallet and unloaded company");
        if (scouts) {
            expect(restored_groups == bodies && restored_departure, "LR5-19: recover every scout hold and takeoff");
            for (unsigned i = 0; i <= transport.takeoff_clip_frames && !replay.value().land_landings().empty(); ++i) {
                auto step = replay.value().step(executor);
                if (!step) { expect(false, "LR5-18: restored scout takeoff advances"); break; }
                for (const auto& event : step.value().snapshot->events())
                    expect(event.kind != t::EventKind::reinforcement_unloaded, "LR5-18: no second scout completion");
                check_scout_roster(replay.value(), bodies, token, true);
            }
            expect(replay.value().land_landings().empty(), "LR5-18: takeoff retires the transport");
        }
    }
    return hashes;
}
} // namespace

void production_lifecycle() {
    for (const auto kind : {LandForce::teams, LandForce::individuals, LandForce::direct, LandForce::scout, LandForce::scout_pair,
             LandForce::mixed}) {
        const auto land = land_plan_purchase(eawr::platform::ThreadWorkerAdapter(1), kind);
        for (const auto workers : {2U, 4U, 8U})
            expect(land_plan_purchase(eawr::platform::ThreadWorkerAdapter(workers), kind) == land,
                "WAS-27: scripted land purchase hashes agree across workers");
        expect(land_plan_purchase(eawr::test_support::ReverseOrderExecutor{}, kind) == land,
            "WAS-27: scripted land purchase hashes agree with reversed partitions");
    }
    namespace t = eawr::sim::tactical;
    namespace m = eawr::sim::math;
    const auto q = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    // WAS-27 / #4717: authoritative admission already accepted ordinary allied
    // factories on BASE; the AI census alone omitted them. Exercise real menu
    // metadata without giving these factories the starbase behavior.
    std::vector<std::string> ordinary_baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
      std::vector<std::string> hashes;
      for (const int scenario : {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}) {
        const std::string label = "WAS-27 ordinary producer case " + std::to_string(scenario);
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        t::TacticalSetup setup;
        setup.players = {{1, 1, 100, 1}, {2, 1, scenario >= 2 ? 200U : 100U, 1},
            {3, 3, 300, 1}, {4, 1, 400, 0}};
        const t::PlayerId owner = scenario == 1 ? 1U : scenario == 12 ? 3U : scenario == 13 ? 4U : 2U;
        setup.units = {{1, 10, owner}};
        if (scenario == 1) setup.units.push_back({2, 51, 1}); // the buyer's own ship, separate from the purchase
        if (scenario == 0) for (eawr::sim::EntityId id = 1000; id < 1260; ++id)
            setup.units.push_back({id, 10, 3}); // force partitioned preparation; hostile rows never merge
        t::EconomyRules economy;
        economy.players = {{1, q(1000), 20, true}, {2, q(1000), 20}, {3, q(1000), 20}, {4, {}, 20}};
        const t::BuildOption ship{50, t::BuildKind::unit, t::BuildQueue::units, q(100), 1, 1, 1, true};
        economy.menus = {{10, 100, {ship}}, {10, 200, {ship}}, {10, 300, {ship}}, {10, 400, {ship}}};
        if (scenario == 2) economy.menus[0].options[0].type = 51; // visibility need not contain the purchased type
        if (scenario == 3) economy.menus.erase(economy.menus.begin()); // no buyer-faction menu
        if (scenario == 4) economy.menus[0].options.clear();
        if (scenario == 5) economy.menus[1].options.clear();
        if (scenario == 6) economy.disabled_types = {50};
        if (scenario == 7) economy.menus[1].options[0].available = false;
        if (scenario == 8) economy.menus[1].station_producer = false;
        if (scenario == 9) {
            economy.pads.neutral = 4;
            economy.pads.capture = {{10, q(100), q(1), {100, 200}, false, true, true}};
        }
        if (scenario == 10) economy.pads.construction = {{10, 40, q(100), 1, 1}};
        if (scenario == 11) economy.menus[1].options[0].requirements.prerequisites = {99};
        if (scenario == 14) economy.menus[1].options[0].requirements.current_player = 0;
        if (scenario == 15) economy.menus.erase(economy.menus.begin() + 1); // no owner-faction menu
        if (scenario == 16) economy.menus[1].options[0].kind = t::BuildKind::structure;
        t::CombatTable combat; combat.pad_neutral_factions = {400};
        auto session = t::TacticalSession::create(setup, {}, {}, {}, {}, combat, {}, {}, economy);
        expect(session.has_value(), label + ": fixture starts");
        if (!session) continue;
        auto& world = session.value();
        auto ordinary_host = ai::make_tactical_host();
        foc::AiType factory; factory.type_id = 10;
        ordinary_host->types.emplace(10, &factory);
        ordinary_host->world = &world;
        const auto refresh = [&] {
            ordinary_host->snapshot = world.snapshot();
            ordinary_host->view = foc::detail::build_view(world, *ordinary_host->snapshot, &pool);
        };
        refresh();
        ai::Engine ordinary(ordinary_host, {}, {ai::PlanDef{}});
        ai::EngineContractAccess::prepare_inputs(ordinary, pool);
        const bool allowed = scenario <= 2;
        const bool admitted = allowed || scenario == 3 || scenario == 4;
        expect(world.build_allowed(1, 1, 50) == admitted, label + ": queue admission is distinct from registration");
        expect(ordinary.producer(1, 50) == (allowed ? 1U : 0U), label + ": menu-driven census agrees with registration and admission");
        for (int repeat = 0; repeat < 10; ++repeat) {
            static_cast<void>(ordinary.producer(1, 50));
            expect(ordinary.producer(1, 999) == 0, label + ": absent type has no candidate");
        }
        expect(ordinary.producer_work().entities == world.pads().size() + setup.units.size()
            && ordinary.input_counts().producer_prepasses == 1,
            label + ": repeated lookups reuse one completed-input census");
        if (!allowed) continue;

        // A tiny plan uses the production Lua binding and the ordinary command
        // translator, preserving the AI buyer all the way into its pool.
        ordinary_host->engine = &ordinary;
        auto& buyer = ai::EngineContractAccess::add_player(ordinary, 1);
        ai::Goal purchase; purchase.id = 1;
        ai::EngineContractAccess::purchase(ordinary, buyer, purchase, 50, 1);
        buyer.tasks.clear(); buyer.plan_of_instance[1] = 1;
        auto& selected_force = buyer.taskforces.at(1);
        selected_force.types = {50}; selected_force.sources = {2};
        selected_force.producers = {0}; // execution must use the census
        ai::EngineContractAccess::reindex(ordinary);
        expect(ordinary.plan_of_instance(1) != nullptr, label + ": retained plan instance is indexed before Lua");
        auth::ModuleManifest modules;
        expect(modules.add("FACTORY.LUA", "function Request(tf) result = tf.Produce_Force() end\n"
            "function Default_Unit_Destroyed(tf) end\nfunction Default_No_Units_Remaining(tf) end\n").has_value(), label + ": plan loads");
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
        expect(scripts.has_value(), label + ": scheduler starts");
        if (!scripts) continue;
        std::uint64_t sequence = 0;
        ai::EngineContractAccess::bind_scripts(ordinary, scripts.value(), sequence);
        std::vector<eawr::core::Diagnostic> errors;
        foc::detail::register_plan_bindings(scripts.value(), ordinary_host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "FACTORY.LUA").has_value(), label + ": plan registers");
        auth::ScriptEvent request;
        request.key = {1, auth::first_simulation_producer, 1, 0};
        request.target = 1; request.kind = auth::ScriptEvent::Kind::call; request.name = "Request";
        request.arguments = {auth::Value{auth::Handle{ai::handle_taskforce, 1}}};
        expect(scripts.value().submit_event(std::move(request)).has_value(), label + ": request submits");
        auto report = scripts.value().service(pool);
        expect(report && report.value().diagnostics.empty(), label + ": Produce_Force runs");
        if (!report) continue;
        expect(ordinary.after_service(report.value()).has_value(), label + ": request becomes a task");
        expect(buyer.tasks.size() == 1 && buyer.tasks.front().source == 2 && buyer.tasks.front().producer == 0,
            label + ": Lua stages one new-production task for census resolution");
        ai::EngineContractAccess::service(ordinary, buyer, 1);
        const auto orders = ai::EngineContractAccess::take_orders(ordinary);
        expect(orders.size() == 1, label + ": AI emits one purchase");
        for (const auto& command : orders) {
            const auto order = foc::tactical_ai_detail::translate_order(command);
            expect(order && order.value().issuer == 1 && order.value().units == std::vector<eawr::sim::EntityId>{1}
                && std::holds_alternative<t::BuyPayload>(order.value().payload), label + ": buyer and chosen factory reach BuyPayload");
            if (order) expect(world.submit({{world.completed_tick(), order.value().issuer, sequence++},
                order.value().units, order.value().payload}).has_value(), label + ": ordinary purchase submits");
        }
        for (int tick = 0; tick < 3; ++tick) {
            const auto stepped = world.step(pool);
            expect(stepped.has_value(), label + ": purchase advances");
            if (stepped) hashes.push_back(stepped.value().state_sha256);
        }
        refresh();
        ai::EngineContractAccess::service(ordinary, buyer, 4);
        expect(buyer.tasks.empty() && world.ledgers()[0].pool.size() == 1
            && world.ledgers()[0].credits == q(900) && world.ledgers()[1].credits == q(1000)
            && world.ledgers()[1].pool.empty(), label + ": completion belongs to the AI buyer and only its wallet pays");
        if (scenario == 1) {
            for (bool all : {false, true}) {
                selected_force.join_tactical(2, 51);
                auth::ServiceReport release;
                auth::ScriptCommand command; command.issuer = 1; command.verb = ai::verb_ai;
                command.arguments = {auth::Value::text(all ? "release_all" : "release"), auth::Value{auth::Handle{ai::handle_taskforce, 1}}};
                if (!all) command.arguments.push_back(auth::Value{auth::Handle{foc::handle_game_object, 2}});
                release.commands.push_back(std::move(command));
                expect(ordinary.after_service(release).has_value(), label + ": release applies");
                const auto notices = ai::EngineContractAccess::take_attachment_events(ordinary);
                expect(selected_force.units.empty() && selected_force.types == std::vector<t::TypeId>{50}
                    && (all ? notices.size() == 1 && notices.front().name == "Default_No_Units_Remaining" : notices.empty()),
                    label + ": both releases keep the finished purchase and only the whole release signals");
            }
            selected_force.join_tactical(2, 51);
            expect(world.stage_remove(2).has_value(), label + ": last ship removal stages");
        }
        expect(world.stage_remove(1).has_value(), label + ": producer removal stages");
        expect(world.step(pool).has_value(), label + ": producer removal commits");
        refresh();
        if (scenario == 1) {
            const auto notices = ai::EngineContractAccess::run_events(ordinary);
            expect(notices.size() == 1 && notices.front().name == "Default_Unit_Destroyed" && selected_force.units.empty()
                && selected_force.types == std::vector<t::TypeId>{50}, label + ": the finished purchase prevents an empty notice after loss");
        }
        ai::EngineContractAccess::pause_planning(ordinary);
        expect(ordinary.before_service(*ordinary_host->ai_world, scripts.value(), sequence, &pool).has_value(), label + ": new input refreshes the index");
        expect(ordinary.producer(1, 50) == 0, label + ": deleted factory is no longer discovered");
        setup.units.front().owner = 3;
        auto changed_owner = t::TacticalSession::create(setup, {}, {}, {}, {}, combat, {}, {}, economy);
        expect(changed_owner.has_value(), label + ": changed-owner input starts");
        if (changed_owner) {
            ordinary_host->world = &changed_owner.value();
            ordinary_host->snapshot = changed_owner.value().snapshot();
            ordinary_host->view = foc::detail::build_view(changed_owner.value(), *ordinary_host->snapshot, &pool);
            expect(ordinary.before_service(*ordinary_host->ai_world, scripts.value(), sequence, &pool).has_value()
                && ordinary.producer(1, 50) == 0, label + ": refreshed hostile ownership cannot retain a registered factory");
            ordinary_host->world = &world;
        }
      }
      if (workers == 1) ordinary_baseline = hashes;
      else expect(hashes == ordinary_baseline, "WAS-27: ordinary production hashes agree on 1/2/4/8 workers");
    }
    // Stations use the owner's faction even when an allied buyer has another menu.
    t::TacticalSetup start;
    start.players = {{1, 1, 100, 1}, {2, 1, 200, 1}};
    start.units = {{1, 10, 2}};
    t::EconomyRules rules;
    rules.players = {{1, q(1000), 20}, {2, q(1000), 20}};
    rules.menus = {{10, 100, {{50, t::BuildKind::unit, t::BuildQueue::units, q(900), 30, 30, 1, true}}},
        {10, 200, {{50, t::BuildKind::unit, t::BuildQueue::units, q(100), 30, 30, 1, true},
                  {51, t::BuildKind::unit, t::BuildQueue::units, q(200), 30, 30, 1, true}}}};
    auto made = t::TacticalSession::create(start, {}, {}, {}, {}, {}, {}, {}, rules);
    expect(static_cast<bool>(made), "SAE-03: allied producer fixture starts");
    if (!made) return;
    auto host = ai::make_tactical_host();
    auto view = std::make_shared<ai::WorldView>();
    ai::ViewUnit station;
    station.id = 1; station.type = 10; station.owner = 2;
    view->units.push_back(station);
    for (eawr::sim::EntityId id = 2; id <= 1001; ++id) {
        ai::ViewUnit unit; unit.id = id; unit.type = 99;
        view->units.push_back(unit);
    }
    foc::AiType station_type;
    station_type.type_id = 10; station_type.star_base = true;
    host->types.emplace(10, &station_type);
    host->view = view; host->world = &made.value();
    ai::Engine engine(host, {}, {});
    ai::EngineContractAccess::prepare_producers(engine);
    expect(made.value().build_allowed(1, 1, 51) && engine.producer(1, 51) == 1,
        "SAE-03: AI discovers a type exclusive to its allied station owner's faction");
    const auto* option = engine.build_option(1, 50, 1);
    expect(option != nullptr && option->price == q(100), "SAE-03: AI uses owner-faction station price");
    for (std::uint32_t i = 0; i < 100; ++i) {
        expect(engine.producer(1, 500 + i) == 0, "SAE-03: missing type has no producer");
        expect(engine.producer(1, 50) == 1, "SAE-03: indexed producer remains deterministic");
    }
    expect(engine.producer_work().entities == 1001 && engine.producer_work().candidates == 101,
        "SAE-03: repeated candidates and misses scan world entities only once per service");
    eawr::sim::InlineExecutor executor;
    expect(made.value().submit({{0, 1, 0}, {1}, t::BuyPayload{50}}).has_value(), "SAE-03: allied purchase submits");
    expect(made.value().step(executor).has_value() && made.value().ledgers().front().credits == q(900),
        "SAE-03: ordinary purchase debits the same owner-faction price");
    auth::SessionConfig config;
    config.tick_duration = auth::TickDuration{1, 30};
    auto scripts = auth::ScriptScheduler::create(std::move(config), auth::ModuleManifest{});
    expect(static_cast<bool>(scripts), "SAE-03: lifecycle scheduler starts");
    if (!scripts) return;
    std::uint64_t sequence = 0;
    const auto snapshot = made.value().snapshot();
    expect(engine.before_service(*host->ai_world, scripts.value(), sequence).has_value(),
        "SAE-03: next AI service resets its derived producer index");
    ai::EngineContractAccess::prepare_producers(engine); // no AI player here, so the service itself prepared none
    expect(engine.producer(1, 50) == 1 && engine.producer_work().entities == 1001 && engine.producer_work().candidates == 1,
        "SAE-03: producer work counters reset and the next service rebuilds once");

    // Rejection and pad destruction finish the block. After constructor removal and a failed final replacement it waits on while
    // the pad lives (WBP-48). Each of them releases the reservation; the ordinary successful build still waits.
    // The allied pad owner remains a combatant; neutral capture ownership is a distinct player.
    for (const int scenario : {0, 1, 2, 3, 4}) {
        start.players = {{1, 1, 100, 1}, {2, 1, 200, 1}, {3, 3, 300, 0}};
        start.units = {{1, 20, 2}};
        rules.players = {{1, q(1000), 20, true}, {2, q(1000), 20}, {3, q(1000), 20}};
        rules.menus = {{20, 100, {{30, t::BuildKind::structure, t::BuildQueue::units, q(100), 30, 30, 0, true}}, 0, false},
            {20, 200, {{31, t::BuildKind::structure, t::BuildQueue::units, q(900), 30, 30, 0, true}}, 0, false}};
        rules.pads.neutral = 3;
        rules.pads.capture = {{20, q(100), q(1), {100, 200}, false, true, true}};
        rules.pads.construction = {{30, 40, q(100), 1, 1}, {31, 41, q(100), 1, 1}};
        rules.pads.influence = {{20, false}, {30, false}, {40, false}};
        t::DurabilityTable health;
        for (const t::TypeId type : {20U, 30U, 31U, 40U, 41U}) {
            if (scenario == 3 && type == 40) continue;
            t::DurabilityProfile profile; profile.type_id = type; profile.max_hull = q(300);
            health.profiles.push_back(profile);
        }
        auto pad_world = t::TacticalSession::create(start, {}, health, {}, {}, {}, {}, {}, rules);
        expect(static_cast<bool>(pad_world), "SAE-03: pad lifecycle fixture starts");
        if (!pad_world) continue;
        host = ai::make_tactical_host();
        host->world = &pad_world.value(); host->snapshot = pad_world.value().snapshot();
        host->view = foc::detail::build_view(pad_world.value(), *host->snapshot);
        ai::Engine pad_engine(host, {}, {ai::PlanDef{}});
        expect(pad_engine.build_option(1, 30, 1) != nullptr && pad_engine.build_option(1, 31, 1) == nullptr,
            "SAE-03: allied pad preserves buyer-faction menu exception");
        ai::EngineContractAccess::prepare_producers(pad_engine);
        expect(pad_engine.producer(1, 30) == 1, "SAE-03: indexed allied pad is initially available");
        auto& player = ai::EngineContractAccess::add_player(pad_engine, 1);
        ai::EngineContractAccess::seed(pad_engine, player, scripts.value());
        expect(pad_engine.producer(1, 30) == 0, "SAE-03: a reservation made after indexing blocks the next ordered lookup");
        ai::EngineContractAccess::service(pad_engine, player, 1);
        expect(ai::EngineContractAccess::orders(pad_engine) == 1 && !pad_engine.block(1)->finished,
            "SAE-03: pad production emits an ordinary command and waits");
        if (scenario == 0) {
            expect(pad_world.value().submit({{0, 2, 0}, {1}, t::PadBuildPayload{31}}).has_value(), "SAE-03: competing allied build submits");
            expect(pad_world.value().step(executor).has_value(), "SAE-03: competing construction occupies pad");
            expect(pad_world.value().submit({{1, 1, 0}, {1}, t::PadBuildPayload{30}}).has_value(), "SAE-03: stale AI request submits for Core rejection");
        } else {
            expect(pad_world.value().step(executor).has_value(), "SAE-03: the battle reaches the tick of the order");
            expect(pad_world.value().submit({{1, 1, 0}, {1}, t::PadBuildPayload{30}}).has_value(), "SAE-03: pad build submits");
        }
        expect(pad_world.value().step(executor).has_value(), "SAE-03: pad command delivery completes");
        const auto strike = [&](const eawr::sim::EntityId victim, const std::uint64_t order) {
            expect(victim != 0 && pad_world.value().submit({{pad_world.value().completed_tick(), 1, order}, {victim},
                t::DamagePayload{q(1000), t::attack_hull}}).has_value(), "SAE-03: constructor or pad destruction submits");
            expect(pad_world.value().step(executor).has_value(), "SAE-03: destruction commits");
        };
        if (scenario != 0) {
            host->snapshot = pad_world.value().snapshot();
            host->view = foc::detail::build_view(pad_world.value(), *host->snapshot);
            ai::EngineContractAccess::service(pad_engine, player, 4);
            expect(!pad_engine.block(1)->finished, "SAE-03: accepted construction remains pending while its child lives");
        }
        if (scenario == 1 || scenario == 2) strike(scenario == 1 ? pad_world.value().pads().at(1).under_construction : 1, 1);
        else if (scenario >= 3) {
            for (int frame = 0; frame < 31; ++frame) expect(pad_world.value().step(executor).has_value(), "SAE-03: construction advances");
        }
        host->snapshot = pad_world.value().snapshot();
        host->view = foc::detail::build_view(pad_world.value(), *host->snapshot);
        ai::EngineContractAccess::service(pad_engine, player, 100);
        if (scenario == 1 || scenario == 3) {
            expect(player.tasks.size() == 1 && !pad_engine.block(1)->finished && pad_engine.plan(1)->reserved_pads.empty()
                && !ai::EngineContractAccess::claim(pad_engine, 1), "WBP-48: the block waits on while the pad lives, and the pad is free for another plan");
            strike(1, 2);
            host->snapshot = pad_world.value().snapshot();
            host->view = foc::detail::build_view(pad_world.value(), *host->snapshot);
            ai::EngineContractAccess::service(pad_engine, player, 101);
        }
        expect(player.tasks.empty() && pad_engine.block(1)->finished && pad_engine.block(1)->result,
            "SAE-03: pad outcome completes the production block with the correct result");
        expect(pad_engine.plan(1)->reserved_pads.empty() && player.reserved_credits.at(1) == Real{},
            "SAE-03: completed or failed pad task releases pad and credit reservations");
        if (scenario == 4) expect(ai::EngineContractAccess::completed_pad_contrast(pad_engine, player),
            "GS-22: real completed pad build remains valid after execution releases its reservation");
    }
}


void spending_pad_states() {
    namespace t = eawr::sim::tactical;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        t::TacticalSetup start;
        start.players = {{1, 1, 100, 1}, {2, 1, 100, 1}, {3, 2, 200, 1}, {4, 1, 300, 1}};
        start.units = {{1, 20, 1}, {2, 20, 2}, {3, 20, 3}, {4, 20, 4}, {5, 10, 1}, {6, 20, 2}};
        for (std::size_t i = 0; i < start.units.size(); ++i) start.units[i].position.x = q(static_cast<std::int64_t>(i) * 1000);
        t::EconomyRules rules;
        rules.players = {{1, q(1000), 20}, {2, q(1000), 20, true}, {3, q(1000), 20, true}, {4, q(1000), 20}};
        rules.pads.neutral = 4;
        rules.pads.capture = {{20, q(100), q(1), {100, 200, 300}, true, true, true, {}, false, 6}};
        rules.pads.construction = {{30, 40, q(100), 1, 1}, {31, 41, q(100), 1, 1}, {32, 42, q(100), 1, 1}};
        rules.pads.influence = {{10, false}, {20, false}, {30, false}, {31, false}, {32, false}, {40, false}, {41, false}, {42, false}};
        for (const auto& [faction, type] : {std::pair{100U, 30U}, std::pair{200U, 31U}, std::pair{300U, 32U}})
            rules.menus.push_back({20, faction, {{type, t::BuildKind::structure, t::BuildQueue::units, q(100), 30, 30, 0, true}}, 0, false});
        t::DurabilityTable health;
        for (const auto type : {20U, 30U, 31U, 32U, 40U, 41U, 42U}) {
            t::DurabilityProfile row; row.type_id = type; row.max_hull = q(300); health.profiles.push_back(row);
        }
        auto made = t::TacticalSession::create(start, {}, health, {}, {}, {}, {}, {}, rules);
        expect(static_cast<bool>(made), "WAS-10/11: typed allied pad fixture starts");
        if (!made) continue;
        auto& world = made.value();
        auto host = ai::make_tactical_host(); host->world = &world;
        host->setup.journal = std::make_shared<foc::AiJournal>();
        for (const auto& [type, name] : {std::pair{20U, "PAD"}, {30U, "UC_E"}, {31U, "UC_R"}, {32U, "UC_U"},
                {40U, "MINE_E"}, {41U, "MINE_R"}, {42U, "MINE_U"}}) {
            foc::AiType row; row.type_id = type; row.name = name; host->setup.content.types.push_back(row);
        }
        for (const auto& type : host->setup.content.types) {
            host->types.emplace(type.type_id, &type); host->types_by_name.emplace(type.name, &type);
        }
        using CatalogNames = std::vector<std::pair<std::string, t::TypeId>>;
        host->setup.content.catalog_types = std::make_shared<const CatalogNames>(CatalogNames{{"CATALOG_ONLY", 99}});
        host->setup.players = {{1, "EMPIRE", false, false, "", true}, {2, "EMPIRE", false, true, ""},
            {3, "REBEL", false, true, ""}, {4, "NEUTRAL", true, false, ""}};
        for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
        const auto refresh = [&] {
            host->snapshot = world.snapshot(); host->view = foc::detail::build_view(world, *host->snapshot, &executor);
            host->credit_changes.clear();
        };
        refresh();
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
        auto parsed = ai::EquationSet::parse({{"spending.xml", "<Root>"
            "<Resources>Variable_Self.TacticalBuiltStructureCount{Parameter_Type=\"MINE_E\", Parameter_Type=\"MINE_R\", Parameter_Type=\"MINE_U\"}</Resources>"
            "<ResourceDesire>Function_Resources.Evaluate > 0</ResourceDesire>"
            "<Constructors>Variable_Self.TacticalBuiltStructureCount{Parameter_Type=\"UC_E\"}</Constructors>"
            "<AllStructures>Variable_Self.TacticalBuiltStructureCount</AllStructures>"
            "<ForeignStructures>Variable_Enemy.TacticalBuiltStructureCount</ForeignStructures>"
            "<Open>Variable_Self.OpenBuildPadCount</Open>"
            "<Menu>Variable_Self.OpenBuildPadCount{Parameter_Type=\"UC_E\"}</Menu>"
            "<Multiple>Variable_Self.OpenBuildPadCount{Parameter_Type=\"PAD\", Parameter_Type=\"UC_E\", Parameter_Type=\"PAD\"}</Multiple>"
            "<WrongMenu>Variable_Self.OpenBuildPadCount{Parameter_Type=\"UC_R\"}</WrongMenu>"
            "<CatalogOnly>Variable_Self.OpenBuildPadCount{Parameter_Type=\"PAD\", Parameter_Type=\"CATALOG_ONLY\"}</CatalogOnly>"
            "<CatalogMiss>Variable_Self.OpenBuildPadCount{Parameter_Type=\"CATALOG_ONLY\"}</CatalogMiss>"
            "<Unknown>Variable_Self.TacticalBuiltStructureCount{Parameter_Type=\"UNKNOWN\"}</Unknown>"
            "<MixedResources>Variable_Self.TacticalBuiltStructureCount{Parameter_Type=\"UNKNOWN\", Parameter_Type=\"MINE_E\", Parameter_Type=\"MINE_R\", Parameter_Type=\"MINE_U\"}</MixedResources>"
            "<Savings>(Function_Menu.Evaluate > 0) * (Variable_Self.CreditsUnnormalized < 1500)</Savings>"
            "</Root>"}}, converters);
        expect(static_cast<bool>(parsed), "WAS-10/12: resource and savings equations parse");
        if (!parsed) continue;
        ai::AiData data; data.equations = std::move(parsed).value();
        ai::Engine engine(host, std::move(data), {});
        ai::EngineContractAccess::perception_executor(engine, &executor);
        const auto value = [&](const char* equation) {
            const auto journals = host->setup.journal->plans.size();
            const auto direct = engine.evaluate(equation, 2, nullptr);
            host->setup.journal->plans.resize(journals);
            ai::EngineContractAccess::prepare_pads(engine, executor);
            const auto prepared = engine.evaluate(equation, 2, nullptr);
            ai::EngineContractAccess::reset_pads(engine);
            expect(prepared == direct, "WAS-10/11: prepared pads preserve every live-state and typed-filter result");
            return prepared;
        };
        const auto foreign = [&] {
            ai::AiRandom random;
            return host->ai_world->perception(engine, *engine.data().equations.find("FOREIGNSTRUCTURES"),
                ai::Context{2, 1, {}, nullptr}, random);
        };
        auto& pads = const_cast<std::map<eawr::sim::EntityId, t::PadState>&>(world.pads());
        pads.at(2).cooldown_until = 6;
        pads.at(6).cooldown_until = 1000;
        expect(value("Open") == ai::real(1) && value("Menu") == ai::real(1)
            && value("Multiple") == ai::real(1) && value("WrongMenu") == Real{},
            "WAS-11: eligible human ally matches faction menu once, hostile/neutral/cooldown pads do not");
        expect(value("CatalogOnly") == ai::real(1) && value("CatalogMiss") == Real{},
            "WAS-11: catalog-only filters resolve without hiding a matching loaded pad");
        expect(value("Savings") == ai::real(1), "WAS-12: allied menu-capable open pad enables refinery savings");
        expect(value("AllStructures") == Real{}, "WAS-10: an unfiltered empty pad census is zero");
        expect(!foreign(), "WAS-10: foreign built-count context rejects an allied player too");
        host->setup.journal->plans.clear();
        expect(value("Unknown") == Real{}, "WAS-10: unknown resource types contribute zero without failing evaluation");
        expect(host->setup.journal->plans.size() == 1
            && host->setup.journal->plans.back().player == 2
            && host->setup.journal->plans.back().event == "error"
            && host->setup.journal->plans.back().detail == "TacticalBuiltStructureCount: unknown type UNKNOWN",
            "WAS-10: unknown type is reported through the existing AI journal");
        expect(value("MixedResources") == Real{}, "WAS-10: missing resource filters retain the known empty counts");
        ai::PlayerAi player; player.player = 2;
        for (const auto type : {30U, 31U, 32U}) {
            ai::Goal goal; goal.id = type; goal.potential = ai::PotentialPlan{};
            goal.potential->valid = true; goal.potential->sources = {2}; goal.potential->units = {type};
            goal.potential->producers = {1}; goal.potential->cost = ai::real(100);
            ai::EngineContractAccess::reserve(engine, player, goal);
            expect(value("AllStructures") == ai::real(1), "WAS-10: unfiltered pending reservation counts once");
            expect(value("Resources") == ai::real(1) && value("ResourceDesire") == ai::real(1),
                "WAS-10: every faction's pending constructor alias enables resource-gated desire before completion");
            expect(value("MixedResources") == ai::real(1), "WAS-10: an unknown filter does not discard a known pending resource");
            expect(value("Open") == Real{}, "WAS-11: pending reservation excludes the last eligible pad");
            ai::EngineContractAccess::release(engine, player, goal);
            expect(value("Resources") == Real{} && value("Menu") == ai::real(1),
                "WAS-10/11: abandonment releases typed and open-pad reservation inputs");
        }
        for (int frame = 0; frame < 5; ++frame) expect(world.step(executor).has_value(), "WAS-11: cooldown advances");
        refresh();
        expect(value("Open") == ai::real(1), "WAS-11: cooldown still excludes the pad before its deadline");
        expect(world.step(executor).has_value(), "WAS-11: cooldown reaches deadline");
        refresh();
        expect(value("Open") == ai::real(2), "WAS-11: cooldown deadline is inclusive");
        expect(world.submit({{6, 1, 0}, {1}, t::PadBuildPayload{30}}).has_value()
            && world.step(executor).has_value(), "WAS-10: human allied construction starts");
        refresh();
        expect(value("Menu") == ai::real(1), "WAS-11: actual construction excludes its pad");
        // WAS-10: the fallback tests the actual child's type when no reservation is stored.
        const auto child = world.pads().at(1).under_construction;
        expect(child != 0, "WAS-10: under-construction child is live");
        expect(value("AllStructures") == ai::real(1), "WAS-10: unfiltered census includes live construction");
        expect(value("Constructors") == ai::real(1) && value("Resources") == Real{},
            "WAS-10: an unreserved allied child matches its actual type, without a completed-type alias");
        for (int frame = 0; frame < 31; ++frame) expect(world.step(executor).has_value(), "WAS-10: mine completes");
        refresh();
        expect(value("Resources") == ai::real(1) && value("Menu") == ai::real(1),
            "WAS-10/11: completed human mine remains visible to allied AI and excludes open-pad count");
        expect(value("MixedResources") == ai::real(1), "WAS-10: an unknown filter does not discard a known completed resource");
        expect(value("AllStructures") == ai::real(1) && !foreign(),
            "WAS-10: unfiltered census includes completion and foreign context still rejects it");
        expect(world.submit({{world.completed_tick(), 2, 0}, {2}, t::PadBuildPayload{30}}).has_value()
            && world.step(executor).has_value(), "WAS-10: a second allied pad starts construction");
        refresh();
        ai::Goal pending; pending.id = 100; pending.potential = ai::PotentialPlan{};
        pending.potential->valid = true; pending.potential->sources = {2}; pending.potential->units = {32};
        pending.potential->producers = {6}; pending.potential->cost = ai::real(100);
        ai::EngineContractAccess::reserve(engine, player, pending);
        expect(world.pads().at(1).constructed != 0 && world.pads().at(2).under_construction != 0
            && value("Resources") == ai::real(2) && value("Constructors") == ai::real(1)
            && value("AllStructures") == ai::real(3)
            && value("AllStructures") == *value("Resources") + *value("Constructors"),
            "WAS-10: unfiltered completed, constructing and reserved pads equal the nonoverlapping typed sum");
        ai::EngineContractAccess::release(engine, player, pending);
        expect(value("AllStructures") == ai::real(2), "WAS-10: releasing one reservation retains both live children");
        expect(world.stage_remove(world.pads().at(2).under_construction).has_value(),
            "WAS-10: second construction destruction stages");
        refresh();
        expect(value("AllStructures") == ai::real(1), "WAS-10: destroying construction retains the completed child");
        expect(world.stage_remove(world.pads().at(1).constructed).has_value(), "WAS-10: completed mine destruction stages");
        refresh();
        expect(value("Resources") == Real{}, "WAS-10: destroyed mine cannot retain the resource gate");
        expect(value("AllStructures") == Real{}, "WAS-10: unfiltered census drops destroyed children");
        const auto hash = world.step(executor);
        expect(static_cast<bool>(hash), "WAS-10/11: post-destruction tick commits");
        if (hash) {
            const auto digest = hash.value().state_sha256;
            if (workers == 1) baseline.push_back(digest);
            else expect(digest == baseline.front(), "WAS-10/11: pad state hashes equal on 1/2/4/8 workers");
        }
    }
}


void spending_pad_refunds() {
    namespace t = eawr::sim::tactical;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    std::vector<std::string> baseline;
    std::vector<std::string> callback_baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
      {
        auto host = ai::make_tactical_host();
        ai::Engine engine(host, ai::AiData{}, {ai::PlanDef{}});
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, auth::ModuleManifest{});
        expect(scripts.has_value(), "WAS-26: station refusal interleaving scheduler starts");
        if (scripts) {
            std::uint64_t sequence = 0;
            ai::EngineContractAccess::bind_scripts(engine, scripts.value(), sequence);
            auto& player = ai::EngineContractAccess::rejected_station_fixture(engine);
            ai::EngineContractAccess::direct_pad_service(engine, player);
            expect(player.tasks.size() == 1 && !engine.block(1)->finished,
                "WAS-26/WBP-47: pad-only service retains observed station refusal for ordinary execution");
            ai::EngineContractAccess::service(engine, player, 2);
            expect(player.tasks.empty() && engine.block(1)->finished && engine.block(1)->result,
                "WAS-26: ordinary execution settles the retained station refusal block");
        }
      }
      for (const auto multiplier : {1, 2}) {
       for (const auto scenario : {0, 1, 2, 3, 4}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        t::TacticalSetup start; start.players = {{1, 1, 100, 1}, {2, 1, 100, 1}, {3, 3, 300, 0}};
        start.units = {{1, 20, 1}};
        t::EconomyRules rules; rules.players = {{1, q(1000), 20}, {2, q(1000), 20, true}};
        rules.players[1].credit_multiplier = q(multiplier);
        rules.menus = {{20, 100, {{30, t::BuildKind::structure, t::BuildQueue::units, q(300), 30, 30, 0, true}}, 0, false}};
        rules.pads.capture = {{20, q(100), q(1), {100}, false, true, true}};
        rules.pads.neutral = 3;
        rules.pads.construction = {{30, 40, q(300), 100, 100}};
        rules.pads.influence = {{20, false}, {30, false}, {40, false}};
        t::DurabilityTable health;
        for (const auto type : {20U, 30U, 40U}) {
            if ((scenario == 1 || scenario == 3) && type == 30) continue; // Core refuses creation after AI precheck.
            t::DurabilityProfile row; row.type_id = type; row.max_hull = q(300); health.profiles.push_back(row);
        }
        auto made = t::TacticalSession::create(start, {}, health, {}, {}, {}, {}, {}, rules);
        expect(static_cast<bool>(made), "WBP-47/48: pad refund fixture starts"); if (!made) continue;
        auto& world = made.value(); auto host = ai::make_tactical_host(); host->world = &world;
        foc::AiType constructor; constructor.type_id = 30; constructor.name = "UC"; constructor.tactical_cost = q(100);
        host->setup.content.types = {constructor}; host->types.emplace(30, &host->setup.content.types.front());
        host->types_by_name.emplace("UC", &host->setup.content.types.front());
        const auto refresh = [&] {
            host->snapshot = world.snapshot(); host->view = foc::detail::build_view(world, *host->snapshot, &executor);
            host->credit_changes.clear();
        };
        expect(world.step(executor).has_value(), "WBP-47: initial barrier completes"); refresh();
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
        auto parsed = ai::EquationSet::parse({{"pad.xml", "<Root><Resource>Variable_Self.TacticalBuiltStructureCount{Parameter_Type=\"UC\"}</Resource></Root>"}}, converters);
        expect(static_cast<bool>(parsed), "WAS-10: refund fixture resource equation parses"); if (!parsed) continue;
        ai::AiData data; data.equations = std::move(parsed).value();
        ai::Engine engine(host, std::move(data), {ai::PlanDef{}}); auto& player = ai::EngineContractAccess::add_player(engine, 2);
        auth::SessionConfig callback_config; callback_config.tick_duration = {1, 30};
        auto callbacks = auth::ScriptScheduler::create(callback_config, auth::ModuleManifest{});
        expect(static_cast<bool>(callbacks), "WBP-47/48: execution callback scheduler starts"); if (!callbacks) continue;
        ai::Goal goal; goal.id = 1; goal.potential = ai::PotentialPlan{};
        goal.potential->valid = true; goal.potential->cost = ai::real(300);
        goal.potential->sources = {2}; goal.potential->units = {30}; goal.potential->producers = {1};
        std::uint64_t sequence = 0;
        ai::EngineContractAccess::bind_scripts(engine, callbacks.value(), sequence);
        const auto deliver = [&] {
            for (const auto& command : ai::EngineContractAccess::take_orders(engine)) {
                const auto order = foc::tactical_ai_detail::translate_order(command);
                expect(static_cast<bool>(order), "WBP-47/48: pad accounting command translates");
                if (order) expect(world.submit({{world.completed_tick(), order.value().issuer, sequence++},
                    order.value().units, order.value().payload}).has_value(), "WBP-47/48: pad accounting command submits");
            }
            expect(world.step(executor).has_value(), "WBP-47/48: pad accounting barrier commits"); refresh();
        };
        ai::EngineContractAccess::reserve(engine, player, goal); deliver();
        expect(engine.evaluate("Resource", 2, nullptr) == ai::real(1), "WAS-10: pad reservation enables the resource gate");
        if (scenario == 3 || scenario == 4) {
            host->engine = &engine;
            auto& installed = ai::EngineContractAccess::direct_pad_fixture(engine, 30, 1);
            auth::ModuleManifest manifest;
            expect(manifest.add("PAD.LUA", "refused = 0\nfunction Default_No_Units_Remaining(tf) refused = refused + 1 end\n"
                "function Request(tf,pad) tf.Build(\"UC\",pad) rest = tf.Build_All() end\n")
                .has_value(), "WBP-47: direct pad Lua loads");
            auth::SessionConfig config; config.tick_duration = {1, 30};
            auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
            expect(static_cast<bool>(scripts), "WBP-47: direct pad scheduler starts"); if (!scripts) continue;
            std::vector<eawr::core::Diagnostic> errors;
            ai::EngineContractAccess::bind_scripts(engine, scripts.value(), sequence);
            foc::detail::register_plan_bindings(scripts.value(), host, errors);
            expect(errors.empty() && scripts.value().create_instance(1, "PAD.LUA").has_value(), "WBP-47: direct pad binding registers");
            if (scenario == 4) {
                const_cast<std::map<eawr::sim::EntityId, t::PadState>&>(world.pads()).at(1).cooldown_until = 100;
                ai::EngineContractAccess::pause_planning(engine);
                const auto prepare = [&] {
                    std::uint64_t temporary_sequence = 7;
                    return engine.before_service(*host->ai_world, scripts.value(), temporary_sequence, &executor);
                };
                expect(prepare().has_value(), "WBP-47: direct refusal preparation completes before Lua service");
            }
            auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, 1, 0};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Request";
            event.arguments = {auth::Value{auth::Handle{ai::handle_taskforce, 1}}, auth::Value{auth::Handle{foc::handle_game_object, 1}}};
            expect(scripts.value().submit_event(std::move(event)).has_value(), "WBP-47: direct pad call submits");
            auto report = scripts.value().service(executor);
            expect(report && engine.after_service(report.value()).has_value(), "WBP-47: direct pad call applies in its current barrier");
            if (!report) continue;
            if (scenario == 4) {
                expect(report.value().commands.empty(), "WBP-47: cooldown refuses the direct purchase");
                // EX-11 is for units: a TaskForce that has only pad builds never had one, and the plan goes on (WBP-48).
                expect(ai::EngineContractAccess::attachment_events(engine).empty() && installed.tasks.empty(),
                    "WBP-48: a refused pad order ends without No_Units_Remaining");
                const auto next_service = [&] {
                    std::uint64_t temporary_sequence = 7;
                    expect(engine.before_service(*host->ai_world, scripts.value(), temporary_sequence, &executor).has_value(),
                        "WBP-47: the barrier after a refusal prepares");
                    expect(scripts.value().service(executor).has_value(), "WBP-47: the scripts go on after a refusal");
                };
                next_service();
                next_service();
                const auto refused = scripts.value().read_global(1, "refused");
                expect(refused && refused.value() && std::get<Real>(refused.value()->data) == Real{},
                    "WBP-48: the plan's handler is not called for a refused pad order");
                const auto hash = scripts.value().state_hash();
                expect(hash.has_value(), "WBP-47: the script state after a refusal hashes");
                if (hash) {
                    if (workers == 1) callback_baseline.push_back(hash.value());
                    else expect(hash.value() == callback_baseline[static_cast<std::size_t>(multiplier - 1)],
                        "WBP-47: script hashes after a refusal equal on 1/2/4/8 workers");
                }
                continue;
            }
            expect(report.value().commands.size() == 1 && report.value().commands.front().verb == foc::verb_pad_build
                && installed.tasks.size() == 1 && installed.tasks.front().issued == world.completed_tick(),
                "WBP-47: direct Lua Build runs precheck now and Build_All cannot duplicate the allocation");
            const auto rest = scripts.value().read_global(1, "rest");
            expect(rest && rest.value() && engine.block(std::get<auth::Handle>(rest.value()->data).id)->finished,
                "WBP-47: Build_All with no remaining allocation returns a completed block");
            ai::EngineContractAccess::return_orders(engine, report.value());
            ai::EngineContractAccess::bind_scripts(engine, callbacks.value(), sequence);
        } else {
            ai::EngineContractAccess::purchase(engine, player, goal, 30, 1);
            if (scenario == 0)
                const_cast<std::map<eawr::sim::EntityId, t::PadState>&>(world.pads()).at(1).cooldown_until = 100;
            ai::EngineContractAccess::service(engine, player, static_cast<std::int64_t>(world.completed_tick()));
        }
        expect(player.reserved_credits.at(1) == ai::real(scenario == 0 ? 300 : 200),
            "WBP-47/48: only a passed precheck consumes the generic tactical cost");
        if (scenario == 0) expect(engine.plan(1)->reserved_pads == std::vector<eawr::sim::EntityId>{1},
            "WBP-48: early refusal retains the pad allocation for a later retry or plan release");
        deliver();
        ai::EngineContractAccess::service(engine, player, static_cast<std::int64_t>(world.completed_tick()));
        expect(engine.evaluate("Resource", 2, nullptr) == ai::real(scenario == 1 || scenario == 3 ? 0 : 1),
            "WAS-10: Core no-child refusal clears its typed gate; pending and live child states keep it");
        if (scenario == 2) {
            const auto child = world.pads().at(1).under_construction;
            expect(child != 0 && world.submit({{world.completed_tick(), 2, sequence++}, {child},
                t::DamagePayload{q(1000), t::attack_hull}}).has_value(), "WBP-48: accepted child destruction submits");
            expect(world.step(executor).has_value(), "WBP-48: accepted child destruction commits"); refresh();
            expect(engine.evaluate("Resource", 2, nullptr) == Real{},
                "WAS-10: destroyed construction child clears the gate before the next execution service");
            ai::EngineContractAccess::service(engine, player, static_cast<std::int64_t>(world.completed_tick()));
        }
        const auto expected_immediate = 700 + (scenario == 1 || scenario == 3 ? 100 * multiplier : 0);
        expect(host->credits(2) == q(expected_immediate),
            "WBP-48: no-child Core refusal refunds once; early refusal and later child death do not");
        // A second observation of the same rejection must not repeat its direct refund.
        ai::EngineContractAccess::service(engine, player, static_cast<std::int64_t>(world.completed_tick()));
        expect(host->credits(2) == q(expected_immediate), "WBP-48: repeated observation cannot duplicate a refund");
        ai::EngineContractAccess::release(engine, player, goal); deliver();
        expect(world.ledgers()[1].credits == q(700 + (scenario == 2 ? 200 : 300) * multiplier),
            "WBP-47/48: abandonment refunds only the unconsumed pad allocation through the positive-credit path");
        const auto result = world.step(executor);
        expect(static_cast<bool>(result), "WBP-47/48: final pad refund tick commits");
        if (result) {
            const auto index = static_cast<std::size_t>((multiplier - 1) * 4 + scenario);
            if (workers == 1) baseline.push_back(result.value().state_sha256);
            else expect(result.value().state_sha256 == baseline[index], "WBP-47/48: refund hashes equal on 1/2/4/8 workers");
        }
       }
      }
    }
}


// WBP-48, L-61: a plan that orders a structure it holds no reservation for ends with a script error after its thread's
// pass (a mod's refinery plan reserves one structure and orders another at random). The reserved structure is built, and
// a pad that takes no construction yet only refuses: the plan goes on. The reservations of the whole plan count, type and
// pad apart, so an order for what another TaskForce of the plan reserved does not end it; that TaskForce then has nothing left, and
// its own order ends the plan. A TaskForce that has no pad build may order none.
void unreserved_pad_build_ends_the_plan() {
    namespace t = eawr::sim::tactical;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    struct Case {
        const char* name;
        std::uint64_t force;
        const char* type;
        eawr::sim::EntityId pad;
        bool cooling, ends;
        std::size_t builds;
    };
    // TaskForce 1 holds UC on pad 1, TaskForce 2 holds SECOND on pad 2, TaskForce 3 holds nothing and nobody holds OTHER.
    for (const Case& item : {Case{"another structure", 1, "OTHER", 1, false, true, 0},
             Case{"the reserved structure", 1, "UC", 1, false, false, 1},
             Case{"another structure on a cooling pad", 1, "OTHER", 1, true, false, 0},
             Case{"the other TaskForce's structure on its pad", 1, "SECOND", 2, false, true, 1},
             Case{"the own structure on the other TaskForce's pad", 1, "UC", 2, false, false, 1},
             Case{"a TaskForce without a pad build", 3, "UC", 1, false, true, 0}}) {
        const std::string label = std::string("WBP-48: ") + item.name;
        const eawr::platform::ThreadWorkerAdapter executor(1);
        t::TacticalSetup start; start.players = {{1, 1, 100, 1}, {2, 1, 100, 1}, {3, 3, 300, 0}};
        start.units = {{1, 20, 1}, {2, 20, 1}};
        t::EconomyRules rules; rules.players = {{1, q(1000), 20}, {2, q(1000), 20, true}};
        rules.menus = {{20, 100, {{30, t::BuildKind::structure, t::BuildQueue::units, q(300), 30, 30, 0, true},
            {31, t::BuildKind::structure, t::BuildQueue::units, q(300), 30, 30, 0, true},
            {32, t::BuildKind::structure, t::BuildQueue::units, q(300), 30, 30, 0, true}}, 0, false}};
        rules.pads.capture = {{20, q(100), q(1), {100}, false, true, true}};
        rules.pads.neutral = 3;
        rules.pads.construction = {{30, 40, q(300), 100, 100}, {31, 40, q(300), 100, 100},
            {32, 40, q(300), 100, 100}};
        rules.pads.influence = {{20, false}, {30, false}, {31, false}, {32, false}, {40, false}};
        t::DurabilityTable health;
        for (const auto type : {20U, 30U, 31U, 32U, 40U}) {
            t::DurabilityProfile row; row.type_id = type; row.max_hull = q(300); health.profiles.push_back(row);
        }
        auto made = t::TacticalSession::create(start, {}, health, {}, {}, {}, {}, {}, rules);
        expect(static_cast<bool>(made), label + ": the fixture starts"); if (!made) return;
        auto& world = made.value(); auto host = ai::make_tactical_host(); host->world = &world;
        foc::AiType reserved; reserved.type_id = 30; reserved.name = "UC"; reserved.tactical_cost = q(100);
        foc::AiType other = reserved; other.type_id = 31; other.name = "OTHER";
        foc::AiType second = reserved; second.type_id = 32; second.name = "SECOND";
        host->setup.content.types = {reserved, other, second};
        for (const auto& type : host->setup.content.types) {
            host->types.emplace(type.type_id, &type); host->types_by_name.emplace(type.name, &type);
        }
        expect(world.step(executor).has_value(), label + ": the first tick completes");
        host->snapshot = world.snapshot(); host->view = foc::detail::build_view(world, *host->snapshot, &executor);
        ai::Engine engine(host, ai::AiData{}, {ai::PlanDef{}}); auto& player = ai::EngineContractAccess::add_player(engine, 2);
        ai::Goal goal; goal.id = 1; goal.potential = ai::PotentialPlan{};
        goal.potential->valid = true; goal.potential->cost = ai::real(300);
        goal.potential->sources = {2, 2}; goal.potential->units = {30, 32}; goal.potential->producers = {1, 2};
        goal.potential->taskforce_of_unit = {0, 1}; goal.potential->team_of_unit = {0, 0};
        ai::EngineContractAccess::reserve(engine, player, goal);
        host->engine = &engine;
        ai::EngineContractAccess::pad_forces_fixture(engine, goal);
        if (item.cooling) const_cast<std::map<eawr::sim::EntityId, t::PadState>&>(world.pads()).at(item.pad).cooldown_until = 100;
        auth::ModuleManifest manifest;
        expect(manifest.add("PAD.LUA", "after = 0\nfunction Request(tf,pad,type) tf.Build(type,pad) after = after + 1 end\n").has_value(), label + ": the plan loads");
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        expect(static_cast<bool>(scripts), label + ": the scheduler starts"); if (!scripts) return;
        std::vector<eawr::core::Diagnostic> errors;
        std::uint64_t sequence = 0;
        ai::EngineContractAccess::bind_scripts(engine, scripts.value(), sequence);
        foc::detail::register_plan_bindings(scripts.value(), host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "PAD.LUA").has_value(), label + ": the bindings register");
        const auto request = [&](const std::uint64_t order, const std::uint64_t force, const char* type, const eawr::sim::EntityId pad) {
            auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, 1, order};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Request";
            event.arguments = {auth::Value{auth::Handle{ai::handle_taskforce, force}},
                auth::Value{auth::Handle{foc::handle_game_object, pad}}, auth::Value::text(type)};
            expect(scripts.value().submit_event(std::move(event)).has_value(), label + ": the call submits");
        };
        request(0, item.force, item.type, item.pad);
        // Another TaskForce's pad was asked for: its holder orders its own build after that. It has none left when its type is used up;
        // when only the pad is, the pad counts as blocked.
        const bool holder_orders = item.pad == 2;
        if (holder_orders) request(1, 2, "SECOND", 2);
        auto report = scripts.value().service(executor);
        expect(static_cast<bool>(report), label + ": the service completes"); if (!report) return;
        const bool ended = report.value().removed_instances == std::vector<std::uint64_t>{1};
        expect(ended == item.ends, label + (item.ends ? " ends the plan's script" : " keeps the plan's script"));
        const auto faults = std::count_if(report.value().diagnostics.begin(), report.value().diagnostics.end(),
            [](const auto& row) { return row.code == auth::codes::invalid_request; });
        expect(faults == (item.ends ? 1 : 0), label + ": its report");
        if (!item.ends) {
            const auto after = scripts.value().read_global(1, "after");
            expect(after && after.value() && std::get<Real>(after.value()->data) == ai::real(holder_orders ? 2 : 1),
                label + ": the thread runs on");
        }
        expect(engine.after_service(report.value()).has_value(), label + ": the engine takes the service");
        const auto builds = std::count_if(report.value().commands.begin(), report.value().commands.end(),
            [](const auto& command) { return command.verb == foc::verb_pad_build; });
        expect(static_cast<std::size_t>(builds) == item.builds, label + ": its pad orders");
    }
}


// WBP-47/48: an order takes the first equal type and the pad out of the whole plan's reservations, each for itself, and the rest is
// paired anew in the order of the selection. A pair belongs to the TaskForce its type was selected for. The end of the plan gives
// back once what the orders left. UC costs 100, SECOND 50 and THIRD 25; the selection is paid with 300 credits.
void crossed_pad_builds() {
    namespace t = eawr::sim::tactical;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    struct Order { std::uint64_t force; const char* type; eawr::sim::EntityId pad; }; // no type: Build_All
    using Built = std::vector<std::pair<eawr::sim::EntityId, t::TypeId>>;
    struct Selected { t::TypeId type; eawr::sim::EntityId pad; std::size_t force; }; // force 0 is TaskForce 1
    const std::vector<Selected> two = {{30, 1, 0}, {32, 2, 1}};
    const std::vector<Selected> three = {{30, 1, 0}, {32, 2, 1}, {33, 3, 2}};
    const std::vector<Selected> twice = {{30, 1, 0}, {30, 2, 1}};
    struct Case {
        const char* name;
        std::vector<Selected> selection;
        std::vector<std::vector<Order>> passes;
        std::vector<Built> built; // for each pass
        bool ends;
        std::int64_t refund;
        t::TypeId left{};  // what pad 2 is still reserved for when the script ends
        bool blocked{};    // pad 1 cools down
    };
    const std::vector<Case> cases = {
        {"a crossed order and the left-over pair", two, {{{1, "SECOND", 1}}, {{1, "UC", 2}}}, {{{1, 32}}, {{2, 30}}}, false, 150},
        {"the left-over pair through Build_All", two, {{{1, "SECOND", 1}}, {{2, nullptr, 0}}, {{1, nullptr, 0}}},
            {{{1, 32}}, {}, {{2, 30}}}, false, 150},
        {"both crossed orders in one pass", two, {{{1, "SECOND", 1}, {1, "UC", 2}}}, {{{1, 32}, {2, 30}}}, false, 150},
        {"the left-over pair by the TaskForce whose type is used up", two, {{{1, "SECOND", 1}}, {{2, "UC", 2}}}, {{{1, 32}}, {}}, true, 250, 30},
        {"another TaskForce's pair", two, {{{1, "SECOND", 2}}, {{2, nullptr, 0}}, {{1, "UC", 1}}}, {{{2, 32}}, {}, {{1, 30}}}, false, 150},
        {"the same type a second time", two, {{{1, "SECOND", 1}}, {{1, "SECOND", 2}}}, {{{1, 32}}, {}}, true, 250, 30},
        {"the same type a second time in one pass", two, {{{1, "SECOND", 1}, {1, "SECOND", 2}}}, {{{1, 32}}}, true, 250, 30},
        {"an order after the own Build_All", two, {{{1, nullptr, 0}, {1, "SECOND", 2}}}, {{{1, 30}}}, true, 200, 32},
        {"an order after a refused Build_All in one pass", two, {{{1, nullptr, 0}, {1, "UC", 2}}}, {{{2, 30}}}, false, 200, 0, true},
        {"an order after a refused Build_All", two, {{{1, nullptr, 0}}, {{1, "UC", 2}}}, {{}, {{2, 30}}}, false, 200, 0, true},
        {"three pairs", three, {{{1, "THIRD", 1}}, {{1, nullptr, 0}}, {{2, nullptr, 0}}}, {{{1, 33}}, {{2, 30}}, {{3, 32}}}, false, 125},
        {"a type that two TaskForces hold", twice, {{{1, "UC", 2}}, {{1, nullptr, 0}}, {{2, nullptr, 0}}},
            {{{2, 30}}, {}, {{1, 30}}}, false, 100}};
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) for (std::size_t index = 0; index < cases.size(); ++index) {
        const Case& item = cases[index];
        const std::string label = std::string("WBP-48: ") + item.name;
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        t::TacticalSetup start; start.players = {{1, 1, 100, 1}, {2, 1, 100, 1}, {3, 3, 300, 0}};
        start.units = {{1, 20, 1}, {2, 20, 1}, {3, 20, 1}};
        t::EconomyRules rules; rules.players = {{1, q(1000), 20}, {2, q(1000), 20, true}};
        rules.menus = {{20, 100, {{30, t::BuildKind::structure, t::BuildQueue::units, q(300), 30, 30, 0, true},
            {32, t::BuildKind::structure, t::BuildQueue::units, q(300), 30, 30, 0, true},
            {33, t::BuildKind::structure, t::BuildQueue::units, q(300), 30, 30, 0, true}}, 0, false}};
        rules.pads.capture = {{20, q(100), q(1), {100}, false, true, true}};
        rules.pads.neutral = 3;
        rules.pads.construction = {{30, 40, q(300), 100, 100}, {32, 40, q(300), 100, 100}, {33, 40, q(300), 100, 100}};
        rules.pads.influence = {{20, false}, {30, false}, {32, false}, {33, false}, {40, false}};
        t::DurabilityTable health;
        for (const auto type : {20U, 30U, 32U, 33U, 40U}) {
            t::DurabilityProfile row; row.type_id = type; row.max_hull = q(300); health.profiles.push_back(row);
        }
        auto made = t::TacticalSession::create(start, {}, health, {}, {}, {}, {}, {}, rules);
        expect(static_cast<bool>(made), label + ": the fixture starts"); if (!made) return;
        auto& world = made.value(); auto host = ai::make_tactical_host(); host->world = &world;
        foc::AiType first; first.type_id = 30; first.name = "UC"; first.tactical_cost = q(100);
        foc::AiType second; second.type_id = 32; second.name = "SECOND"; second.tactical_cost = q(50);
        foc::AiType third; third.type_id = 33; third.name = "THIRD"; third.tactical_cost = q(25);
        host->setup.content.types = {first, second, third};
        for (const auto& type : host->setup.content.types) {
            host->types.emplace(type.type_id, &type); host->types_by_name.emplace(type.name, &type);
        }
        const auto refresh = [&] {
            host->snapshot = world.snapshot(); host->view = foc::detail::build_view(world, *host->snapshot, &executor);
            host->credit_changes.clear();
        };
        expect(world.step(executor).has_value(), label + ": the first tick completes"); refresh();
        ai::Engine engine(host, ai::AiData{}, {ai::PlanDef{}}); auto& player = ai::EngineContractAccess::add_player(engine, 2);
        ai::Goal goal; goal.id = 1; goal.potential = ai::PotentialPlan{};
        goal.potential->valid = true; goal.potential->cost = ai::real(300);
        for (const auto& row : item.selection) {
            goal.potential->sources.push_back(2); goal.potential->units.push_back(row.type); goal.potential->producers.push_back(row.pad);
            goal.potential->taskforce_of_unit.push_back(row.force); goal.potential->team_of_unit.push_back(0);
        }
        ai::EngineContractAccess::reserve(engine, player, goal);
        host->engine = &engine;
        ai::EngineContractAccess::pad_forces_fixture(engine, goal);
        auth::ModuleManifest manifest;
        expect(manifest.add("PAD.LUA", "function Request(tf,pad,type) tf.Build(type,pad) end\nfunction Rest(tf) tf.Build_All() end\n").has_value(),
            label + ": the plan loads");
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        expect(static_cast<bool>(scripts), label + ": the scheduler starts"); if (!scripts) return;
        std::vector<eawr::core::Diagnostic> errors;
        std::uint64_t sequence = 0;
        foc::detail::register_plan_bindings(scripts.value(), host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "PAD.LUA").has_value(), label + ": the bindings register");
        std::string state;
        // Delivers the engine's orders to the battle and answers the structures among them.
        const auto deliver = [&] {
            Built built;
            for (const auto& command : ai::EngineContractAccess::take_orders(engine)) {
                const auto order = foc::tactical_ai_detail::translate_order(command);
                expect(static_cast<bool>(order), label + ": an order translates"); if (!order) continue;
                if (const auto* pad = std::get_if<t::PadBuildPayload>(&order.value().payload)) built.emplace_back(order.value().units.front(), pad->type);
                expect(world.submit({{world.completed_tick(), order.value().issuer, sequence++}, order.value().units, order.value().payload}).has_value(),
                    label + ": an order submits");
            }
            const auto stepped = world.step(executor);
            expect(stepped.has_value(), label + ": the battle goes on"); if (stepped) state = stepped.value().state_sha256;
            refresh();
            return built;
        };
        expect(deliver().empty() && host->credits(2) == q(700), "WBP-47: the selection is paid once, before any order");
        if (item.blocked) const_cast<std::map<eawr::sim::EntityId, t::PadState>&>(world.pads()).at(1).cooldown_until = 1000;
        std::size_t faults = 0;
        bool ended = false;
        Built all;
        for (std::size_t pass = 0; pass < item.passes.size(); ++pass) {
            ai::EngineContractAccess::service(engine, player, static_cast<std::int64_t>(world.completed_tick()));
            ai::EngineContractAccess::bind_scripts(engine, scripts.value(), sequence);
            std::uint64_t place = 0;
            for (const auto& order : item.passes[pass]) {
                auth::ScriptEvent event; event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, 1, place++};
                event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = order.type != nullptr ? "Request" : "Rest";
                event.arguments = {auth::Value{auth::Handle{ai::handle_taskforce, order.force}}};
                if (order.type != nullptr) {
                    event.arguments.push_back(auth::Value{auth::Handle{foc::handle_game_object, order.pad}});
                    event.arguments.push_back(auth::Value::text(order.type));
                }
                expect(scripts.value().submit_event(std::move(event)).has_value(), label + ": the call submits");
            }
            auto report = scripts.value().service(executor);
            expect(static_cast<bool>(report), label + ": the script service completes"); if (!report) return;
            faults += static_cast<std::size_t>(std::count_if(report.value().diagnostics.begin(), report.value().diagnostics.end(),
                [](const auto& row) { return row.code == auth::codes::invalid_request; }));
            ended = ended || !report.value().removed_instances.empty();
            expect(engine.after_service(report.value()).has_value(), label + ": the engine takes the service");
            ai::EngineContractAccess::return_orders(engine, report.value());
            // Build and Build_All have given their orders already; the execution service adds nothing.
            ai::EngineContractAccess::service(engine, player, static_cast<std::int64_t>(world.completed_tick()));
            const auto built = deliver();
            expect(built == item.built[pass], label + ": the orders of pass " + std::to_string(pass + 1));
            all.insert(all.end(), built.begin(), built.end());
        }
        expect(ended == item.ends && faults == (item.ends ? 1U : 0U), label + (item.ends ? " ends the plan's script" : " keeps the plan's script"));
        for (const auto& [pad, type] : all) {
            const auto site = world.unit_state(world.pads().at(pad).under_construction);
            expect(site && site->type_id == type, label + ": pad " + std::to_string(pad) + " builds the ordered type");
        }
        expect(host->credits(2) == q(700) && player.reserved_credits.at(1) == ai::real(item.refund),
            label + ": each order takes its own type's cost out of the refund and debits nothing again");
        if (item.ends) {
            const auto left = ai::EngineContractAccess::claim(engine, 2);
            expect(left && !left->consumed && left->type == item.left, label + ": pad 2 is still held for the unused type");
        }
        ai::EngineContractAccess::release(engine, player, player.active.front());
        ai::EngineContractAccess::release(engine, player, player.active.front());
        static_cast<void>(deliver());
        expect(host->credits(2) == q(700 + item.refund), label + ": the end of the plan refunds the rest once");
        expect(!ai::EngineContractAccess::claim(engine, 1) && !ai::EngineContractAccess::claim(engine, 2)
            && !ai::EngineContractAccess::claim(engine, 3), label + ": every pad is free again");
        if (workers == 1U) baseline.push_back(state);
        else expect(state == baseline.at(index), label + ": equal on 1/2/4/8 workers");
    }
}


// WBP-48: plans of the computer player with pad builds alone, attached the way a battle attaches them. Each case runs through and also
// with the AI and the battle saved and loaded after every pass, between its orders and the start of the buildings. TaskForce First
// holds UC (100 credits, 100 s) on pad 1, Second holds SECOND (50 credits, 40 s) on pad 2; the selection is paid with 300 credits.
// The plan's No_Units_Remaining handler ends it, as the stock default one does.
void pad_plans_across_a_load() {
    namespace t = eawr::sim::tactical;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    using Built = std::vector<std::pair<eawr::sim::EntityId, t::TypeId>>;
    struct Call { std::size_t force; const char* function; const char* type; eawr::sim::EntityId pad; };
    struct Pass {
        std::vector<Call> calls;
        Built built;
        std::vector<eawr::sim::EntityId> pads{}; // what the pass's Pads call got
        eawr::sim::EntityId struck{};            // after the orders: the ship, or the pad whose unfinished structure goes
        bool removed{};                          // it is taken off the map instead of destroyed
        std::optional<bool> finished{};          // what the block of the last Rest or Produce call says in this pass (Rest, Check, Produce)
        bool pad_itself{};                       // `struck` means the pad, not the structure on it
        bool freed{};                            // after the pass no plan holds pad 1
        std::optional<std::int64_t> failures{};  // how many Production_Failed calls the plan got so far, each with the type UC
    };
    enum class Ship { none, with_pad, alone }; // First's selection: UC alone, a ship and UC, or a ship and no pad build
    constexpr eawr::sim::EntityId ship = 5;
    constexpr t::TypeId ship_type = 50;
    struct Case {
        const char* name;
        std::vector<Pass> passes;
        bool ends;
        std::int64_t refund;
        bool cooling{}; // pad 1 takes no construction yet
        bool split{};   // pad 1 offers only UC and pad 2 only SECOND
        Ship first{};
        std::optional<t::BattleDomain> refused_purchases{};
        bool missing_free{};
        bool mixed{};
    };
    const std::vector<Case> cases = {
        {"a refused purchase before two free ships", {{{{0, "Produce", nullptr, 0}}, {}}, {}},
            false, 0, false, false, Ship::alone, t::BattleDomain::space, false, true},
        {"three missing free ships", {{{{0, "Produce", nullptr, 0}}, {}}, {}}, false, 0, false, false, Ship::none, t::BattleDomain::space, true},
        {"three refused space purchases", {{{{0, "Produce", nullptr, 0}}, {}}, {}}, false, 0, false, false, Ship::none, t::BattleDomain::space},
        {"three refused land purchases", {{{{0, "Produce", nullptr, 0}}, {}}, {}}, false, 0, false, false, Ship::none, t::BattleDomain::land},
        {"a cooling pad refuses and the plan builds on another one", {{{{0, "Request", "UC", 1}}, {}}, {{{0, "Request", "UC", 2}}, {{2, 30}}}}, false, 200, true},
        {"the plan ends right after Build_All", {{{{0, "Last", nullptr, 0}}, {{1, 30}}}}, true, 200},
        {"Build_All of both TaskForces", {{{{0, "Rest", nullptr, 0}, {1, "Rest", nullptr, 0}}, {{1, 30}, {2, 32}}}}, false, 150},
        {"each TaskForce is given the pads that are left for it", {
            {{{0, "Pads", nullptr, 0}}, {}, {1}}, {{{1, "Pads", nullptr, 0}}, {}, {2}},
            {{{0, "Request", "UC", 1}, {0, "Pads", nullptr, 0}}, {{1, 30}}, {}}, {{{0, "Pads", nullptr, 0}}, {}, {}},
            {{{1, "Pads", nullptr, 0}}, {}, {2}}}, false, 200},
        {"the left-over pad goes to the TaskForce of the left-over type", {
            {{{0, "Request", "SECOND", 1}, {1, "Pads", nullptr, 0}}, {{1, 32}}, {}}, {{{0, "Pads", nullptr, 0}}, {}, {2}},
            {{{1, "Pads", nullptr, 0}}, {}, {}}, {{{0, "Rest", nullptr, 0}, {0, "Pads", nullptr, 0}}, {{2, 30}}, {}}}, false, 150},
        {"crossed orders on pads with different menus", {{{{0, "Request", "SECOND", 1}, {0, "Request", "UC", 2}}, {{1, 32}, {2, 30}}}},
            false, 150, false, true},
        {"Build_All after a crossed order on pads with different menus", {{{{0, "Request", "SECOND", 1}}, {{1, 32}}},
            {{{0, "Rest", nullptr, 0}}, {{2, 30}}}}, false, 150, false, true},
        {"every pad refuses Build_All", {{{{0, "Rest", nullptr, 0}}, {}, {}, 0, false, true}, {{{0, "Request", "UC", 2}}, {{2, 30}}},
            {{{1, "Rest", nullptr, 0}}, {}, {}, 0, false, true}}, false, 200, true},
        {"a construction is lost and its pad lives", {{{{0, "Rest", nullptr, 0}}, {{1, 30}}, {}, 0, false, false}, {{}, {}, {}, 1},
            {{{0, "Check", nullptr, 0}}, {}, {}, 0, false, false, false, true}, {{{0, "Check", nullptr, 0}}, {}, {}, 0, false, false, false, true},
            {{{1, "Rest", nullptr, 0}}, {{2, 32}}}}, false, 150},
        {"a construction is lost and then its pad", {{{{0, "Rest", nullptr, 0}}, {{1, 30}}, {}, 0, false, false}, {{}, {}, {}, 1},
            {{{0, "Check", nullptr, 0}}, {}, {}, 0, false, false}, {{{0, "Check", nullptr, 0}}, {}, {}, 1, true, false, true},
            {{{0, "Check", nullptr, 0}}, {}, {}, 0, false, true, false, true}, {{{1, "Rest", nullptr, 0}}, {{2, 32}}}}, false, 150},
        {"Produce_Force fails for a pad type, and Build_All still builds it", {{{{0, "Produce", nullptr, 0}}, {}, {}, 0, false, false, false, false, 0},
            {{{0, "Check", nullptr, 0}}, {}, {}, 0, false, true, false, false, 1}, {{{0, "Check", nullptr, 0}}, {}, {}, 0, false, true, false, false, 1},
            {{{0, "Rest", nullptr, 0}}, {{1, 30}}, {}, 0, false, false, false, false, 1}}, false, 200},
        {"Produce_Force after the pad was ordered asks for nothing", {{{{0, "Request", "UC", 1}}, {{1, 30}}},
            {{{0, "Produce", nullptr, 0}}, {}}, {{{0, "Check", nullptr, 0}}, {}, {}, 0, false, true, false, false, 0}}, false, 200},
        {"a construction is cancelled", {{{{0, "Request", "UC", 1}}, {{1, 30}}}, {{}, {}, {}, 1, true}, {{}, {}}, {{}, {}},
            {{{1, "Rest", nullptr, 0}}, {{2, 32}}}}, false, 150},
        {"a TaskForce with a pad build loses its last ship", {{{{0, "Rest", nullptr, 0}}, {{1, 30}}, {}, 0, false, false}, {{}, {}, {}, 1},
            {{}, {}, {}, ship}, {{}, {}}, {{}, {}}, {{{1, "Rest", nullptr, 0}}, {{2, 32}}}}, false, 150, false, false, Ship::with_pad},
        {"a TaskForce with a pad build releases its last ship", {{{{0, "Rest", nullptr, 0}}, {{1, 30}}}, {{}, {}, {}, 1}, {{}, {}},
            {{{0, "Release", "", ship}}, {}}, {{}, {}}, {{{1, "Rest", nullptr, 0}}, {{2, 32}}}}, false, 150, false, false, Ship::with_pad},
        {"a TaskForce without a pad build loses its last ship", {{{{0, "Rest", nullptr, 0}}, {}, {}, 0, false, false}, {{}, {}, {}, ship},
            {{}, {}}}, true, 300, false, false, Ship::alone},
        {"a TaskForce without a pad build releases its last ship", {{{{0, "Rest", nullptr, 0}}, {}}, {{}, {}},
            {{{0, "Release", "", ship}}, {}}, {{}, {}}}, true, 300, false, false, Ship::alone}};
    const std::string identity(64, 'a');
    std::vector<std::vector<std::string>> baseline(cases.size());
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool load : {false, true}) for (std::size_t index = 0; index < cases.size(); ++index) {
        const Case& item = cases[index];
        const std::string label = std::string("WBP-48: ") + item.name + (load ? ", loaded between order and start" : "");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        t::TacticalSetup start; start.players = {{1, 1, 100, 1}, {2, 1, 100, 1}, {3, 3, 300, 0}};
        start.units = {{1, 20, 1}, {2, item.split ? 21U : 20U, 1}, {3, 20, 1}};
        if (item.first != Ship::none) start.units.push_back({ship, ship_type, 2});
        if (item.mixed) start.units.push_back({ship + 1, 51, 2});
        t::EconomyRules rules; rules.players = {{1, q(1000), 20}, {2, q(1000), 20, true}};
        const t::BuildOption uc{30, t::BuildKind::structure, t::BuildQueue::units, q(300), 30, 30, 0, true};
        const t::BuildOption second{32, t::BuildKind::structure, t::BuildQueue::units, q(200), 30, 30, 0, true};
        if (item.split) rules.menus = {{20, 100, {uc}, 0, false}, {21, 100, {second}, 0, false}};
        else rules.menus = {{20, 100, {uc, second}, 0, false}};
        rules.pads.capture = {{20, q(100), q(1), {100}, false, true, true}, {21, q(100), q(1), {100}, false, true, true}};
        rules.pads.neutral = 3;
        rules.pads.construction = {{30, 40, q(300), 100, 100}, {32, 40, q(200), 40, 40}};
        rules.pads.influence = {{20, false}, {21, false}, {30, false}, {32, false}, {40, false}, {ship_type, false}};
        if (item.mixed) rules.pads.influence.push_back({51, false});
        t::DurabilityTable health;
        for (const t::TypeId type : {t::TypeId{20}, t::TypeId{21}, t::TypeId{30}, t::TypeId{32}, t::TypeId{40}, ship_type, t::TypeId{51}}) {
            t::DurabilityProfile row; row.type_id = type; row.max_hull = q(300); health.profiles.push_back(row);
        }
        auto made = t::TacticalSession::create(start, {}, health, {}, {}, {}, {}, {}, rules);
        expect(static_cast<bool>(made), label + ": the fixture starts"); if (!made) return;
        auto world = std::move(made).value(); auto host = ai::make_tactical_host(); host->world = &world;
        if (item.refused_purchases) host->setup.domain = *item.refused_purchases;
        host->setup.players = {{1, "SYNTHETIC", false, false, ""}, {2, "SYNTHETIC", false, true, "PADS"}, {3, "NEUTRAL", true, false, ""}};
        for (const auto& row : host->setup.players) host->players.emplace(row.player, &row);
        foc::AiType first; first.type_id = 30; first.name = "UC"; first.tactical_cost = q(100);
        foc::AiType other; other.type_id = 32; other.name = "SECOND"; other.tactical_cost = q(50);
        foc::AiType vessel; vessel.type_id = ship_type; vessel.name = "SHIP"; vessel.unit_ai = vessel.locomotor = true;
        host->setup.content.types = {first, other, vessel};
        if (item.mixed) {
            vessel.type_id = 51; vessel.name = "ESCORT";
            host->setup.content.types.push_back(vessel);
        }
        for (const auto& type : host->setup.content.types) {
            host->types.emplace(type.type_id, &type); host->types_by_name.emplace(type.name, &type);
        }
        const auto refresh = [&] {
            host->snapshot = world.snapshot(); host->view = foc::detail::build_view(world, *host->snapshot, &executor);
            host->credit_changes.clear();
        };
        const auto make_engine = [&] {
            const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
            auto equations = ai::EquationSet::parse({{"pads.xml", "<Root><Zero>0</Zero></Root>"}}, converters);
            if (!equations) throw std::runtime_error("pad plan fixture equations failed");
            ai::AiData data; data.equations = std::move(equations).value();
            ai::GoalType goal; goal.name = "PADS"; goal.mode = host->ai_world->goal_mode(); goal.application = {"GLOBAL"};
            data.goals.emplace(goal.name, goal); data.function_sets["PADS"] = {{"PADS", "Zero"}};
            ai::PlayerType type; type.name = "PADS"; type.function_sets = {"PADS"}; data.players.emplace(type.name, type);
            ai::PlanDef plan; plan.name = "PADS"; plan.module = "PADS.LUA"; plan.goals = {"PADS"};
            for (const char* name : {"First", "Second"}) {
                ai::TaskForceDef force; force.name = name; force.teams.resize(1); plan.taskforces.push_back(std::move(force));
            }
            return std::make_unique<ai::Engine>(host, std::move(data), std::vector<ai::PlanDef>{plan});
        };
        expect(world.step(executor).has_value(), label + ": the first tick completes"); refresh();
        auth::ModuleManifest manifest;
        expect(manifest.add("PADS.LUA", "function Base_Definitions() end\n"
            "function First_Thread() while true do coroutine.yield(true) end end\n"
            "function Second_Thread() while true do coroutine.yield(true) end end\n"
            "function Default_No_Units_Remaining(tf) _ScriptExit() end\n"
            "function Request(tf,pad,type) tf.Build(type,pad) end\n"
            "failures = 0\n"
            "function Default_Production_Failed(tf,type) failures = failures + 1 failed = type end\n"
            "function Check(tf) done = block.IsFinished() if done then answer = block.Result() end end\n"
            "function Rest(tf) block = tf.Build_All() Check(tf) end\n"
            "function Produce(tf) block = tf.Produce_Force() Check(tf) end\n"
            "function Release(tf,unit) tf.Release_Unit(unit) end\n"
            "function Pads(tf) local left = tf.Get_Reserved_Build_Pads() count = table.getn(left) pad = left[1] end\n"
            "function Last(tf) tf.Build_All() _ScriptExit() end\n").has_value(), label + ": the plan loads");
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        expect(static_cast<bool>(scripts), label + ": the scheduler starts"); if (!scripts) return;
        std::vector<eawr::core::Diagnostic> errors;
        foc::detail::register_plan_bindings(scripts.value(), host, errors);
        expect(errors.empty(), label + ": the bindings register");
        auto engine = make_engine(); host->engine = engine.get();
        std::uint64_t sequence = 0;
        expect(engine->before_service(*host->ai_world, scripts.value(), sequence, &executor).has_value(), label + ": the engine starts");
        std::uint64_t instance = 0;
        std::vector<std::uint64_t> forces;
        {
            auto& player = ai::EngineContractAccess::checked_player(*engine, 2);
            ai::Goal goal; goal.id = player.next_goal_id++; goal.active = true; goal.potential.emplace();
            auto& selection = *goal.potential; selection.valid = true; selection.cost = ai::real(300);
            const auto select = [&](const t::TypeId type, const eawr::sim::EntityId object, const eawr::sim::EntityId pad, const std::size_t force) {
                selection.units.push_back(type); selection.freestore.push_back(object); selection.producers.push_back(pad);
                selection.sources.push_back(static_cast<std::uint8_t>(pad != 0 ? 2 : 0)); selection.pool_tokens.push_back(0);
                selection.contrast_indices.push_back(0); selection.taskforce_of_unit.push_back(force); selection.team_of_unit.push_back(0);
            };
            if (item.first != Ship::none && !item.mixed) select(ship_type, ship, 0, 0);
            if (item.mixed) {
                select(ship_type, 0, 0, 0); selection.sources.back() = 2;
                select(51, ship + 1, 0, 0);
                select(ship_type, ship, 0, 0);
            } else if (item.refused_purchases) {
                for (int i = 0; i < 3; ++i) {
                    select(ship_type, 0, 0, 0); // no producer offers this type
                    if (!item.missing_free) selection.sources.back() = 2;
                }
            } else if (item.first != Ship::alone) select(30, 0, 1, 0);
            select(32, 0, 2, 1);
            player.active.push_back(std::move(goal));
            ai::EngineContractAccess::reserve(*engine, player, player.active.back());
            expect(ai::EngineContractAccess::attach(*engine, player, player.active.back(), scripts.value(), sequence).has_value(),
                label + ": the plan attaches");
            const auto* plan = engine->plan(player.active.back().plan);
            expect(plan != nullptr && plan->taskforces.size() == 2, label + ": both TaskForces start"); if (plan == nullptr) return;
            instance = plan->instance; forces = plan->taskforces;
        }
        if (forces.size() != 2) return;
        std::vector<std::string> states;
        // Delivers the engine's orders to the battle and answers the structures among them.
        const auto deliver = [&](const std::vector<auth::ScriptCommand>& commands) {
            Built built;
            for (const auto& command : commands) {
                const auto order = foc::tactical_ai_detail::translate_order(command);
                expect(static_cast<bool>(order), label + ": an order translates"); if (!order) continue;
                if (const auto* pad = std::get_if<t::PadBuildPayload>(&order.value().payload)) built.emplace_back(order.value().units.front(), pad->type);
                expect(world.submit({{world.completed_tick(), order.value().issuer, sequence++}, order.value().units, order.value().payload}).has_value(),
                    label + ": an order submits");
            }
            const auto stepped = world.step(executor);
            expect(stepped.has_value(), label + ": the battle goes on"); if (stepped) states.push_back(stepped.value().state_sha256);
            refresh();
            return built;
        };
        const auto reload_battle = [&] {
            const auto battle = world.save_checkpoint_state();
            expect(battle.has_value(), label + ": the battle saves"); if (!battle) return false;
            auto resumed = t::TacticalSession::from_replay(world.record(), {}, health, {}, std::nullopt, {}, {}, {}, rules);
            expect(resumed && resumed.value().load_checkpoint_state(battle.value()).has_value()
                && resumed.value().state_sha256() == world.state_sha256(), label + ": the battle loads"); if (!resumed) return false;
            world = std::move(resumed).value(); refresh();
            return true;
        };
        const auto reload = [&] {
            const auto brain = engine->save_tactical_native(identity, scripts.value());
            expect(brain.has_value(), label + ": the battle's AI saves"); if (!brain) { std::cerr << brain.error().message << '\n'; return false; }
            if (!reload_battle()) return false;
            auto restored = make_engine();
            const auto loaded = restored->restore_tactical_native(brain.value(), identity, scripts.value());
            expect(loaded.has_value(), label + ": the AI loads"); if (!loaded) { std::cerr << loaded.error().message << '\n'; return false; }
            const auto again = restored->save_tactical_native(identity, scripts.value());
            expect(again && again.value() == brain.value(), label + ": the loaded AI saves the same state");
            engine = std::move(restored); host->engine = engine.get();
            return true;
        };
        if (item.cooling) {
            // The battle keeps its state in two copies that take turns, and this writes into one of them; a load brings it into both.
            const_cast<std::map<eawr::sim::EntityId, t::PadState>&>(world.pads()).at(1).cooldown_until = 1000;
            if (!reload_battle()) return;
        }
        bool ended = false;
        Built all;
        for (std::size_t pass = 0; pass < item.passes.size(); ++pass) {
            const std::string step = label + ", pass " + std::to_string(pass + 1);
            // As the barrier does: the events the last service left, those of the TaskForces' losses, then the execution service.
            auto events = ai::EngineContractAccess::take_attachment_events(*engine);
            static_cast<void>(ai::EngineContractAccess::run_events(*engine));
            ai::EngineContractAccess::service(*engine, ai::EngineContractAccess::checked_player(*engine, 2),
                static_cast<std::int64_t>(world.completed_tick()));
            auto later = ai::EngineContractAccess::take_attachment_events(*engine);
            if (item.refused_purchases && pass == 1) {
                std::string notices;
                for (const auto& event : later) {
                    if (event.name == "Default_Production_Failed" && event.arguments.size() == 2
                        && std::get<auth::Handle>(event.arguments.back().data) == auth::Handle{foc::handle_type, ship_type}) notices += 'F';
                    else if (event.name == "Default_No_Units_Remaining") notices += 'N';
                    else notices += '?';
                }
                states.push_back(notices);
                if (!item.mixed) {
                    expect(notices == "FFNFN" && !engine->taskforce(forces.front())->has_types(),
                        step + ": three equal refusals signal empty after the second and third failures");
                    break; // inspect all notices before the first empty handler exits the script
                }
                expect(notices == "F", step + ": only the refused purchase reports failure");
                // Finish this script tick before saving the settled roster so its barrier matches the AI frame.
            }
            std::move(later.begin(), later.end(), std::back_inserter(events));
            const auto tick = scripts.value().completed_tick() + 1;
            for (auto& event : events) {
                event.key.tick = tick; event.key.sequence = sequence++;
                expect(scripts.value().submit_event(std::move(event)).has_value(), step + ": an engine event submits");
            }
            ai::EngineContractAccess::bind_scripts(*engine, scripts.value(), sequence);
            for (const auto& call : item.passes[pass].calls) {
                auth::ScriptEvent event; event.key = {tick, auth::first_simulation_producer, instance, sequence++};
                event.target = instance; event.kind = auth::ScriptEvent::Kind::call; event.name = call.function;
                event.arguments = {auth::Value{auth::Handle{ai::handle_taskforce, forces[call.force]}}};
                if (call.type != nullptr) {
                    event.arguments.push_back(auth::Value{auth::Handle{foc::handle_game_object, call.pad}});
                    event.arguments.push_back(auth::Value::text(call.type));
                }
                expect(scripts.value().submit_event(std::move(event)).has_value(), step + ": a call submits");
            }
            auto report = scripts.value().service(executor);
            expect(static_cast<bool>(report), step + ": the script service completes"); if (!report) return;
            ended = ended || !report.value().removed_instances.empty();
            expect(report.value().diagnostics.empty(), step + ": the script has no error");
            // The orders are given here, in the script's own barrier; no execution service follows before they are delivered.
            expect(engine->after_service(report.value()).has_value(), step + ": the engine takes the service");
            if (load && !reload()) return;
            if (item.mixed && pass == 1) {
                const auto* force = engine->taskforce(forces.front());
                expect(force && force->units.size() == 2 && force->types == std::vector<t::TypeId>{0, 51, 0},
                    step + ": failure skips the escort and removes both matching entries in plan order");
                break;
            }
            if (const auto struck = item.passes[pass].struck; struck != 0) {
                const auto target = struck == ship || item.passes[pass].pad_itself ? struck : world.pads().at(struck).under_construction;
                expect(target != 0 && world.unit_state(target).has_value(), step + ": the object is there");
                if (item.passes[pass].removed) expect(world.stage_remove(target).has_value(), step + ": the object is taken off the map");
                else expect(world.submit({{world.completed_tick(), 2, sequence++}, {target}, t::DamagePayload{q(1000), t::attack_hull}}).has_value(),
                    step + ": the damage submits");
                std::erase_if(all, [&](const auto& row) { return row.first == struck; });
            }
            const auto built = deliver(report.value().commands);
            expect(built == item.passes[pass].built, step + ": its pad orders");
            if (const auto& finished = item.passes[pass].finished) {
                const auto done = scripts.value().read_global(instance, "done");
                if (*finished) {
                    const auto answer = scripts.value().read_global(instance, "answer");
                    expect(answer && answer.value() && std::get<bool>(answer.value()->data), step + ": finished production returns true");
                }
                expect(done && done.value() && std::holds_alternative<bool>(done.value()->data) && std::get<bool>(done.value()->data) == *finished,
                    step + (*finished ? ": the block is finished" : ": the block waits"));
            }
            if (item.passes[pass].freed) expect(!ai::EngineContractAccess::claim(*engine, 1), step + ": another plan may build on the pad");
            if (const auto& failures = item.passes[pass].failures) {
                const auto told = scripts.value().read_global(instance, "failures");
                expect(told && told.value() && std::get<Real>(told.value()->data) == ai::real(*failures), step + ": the plan hears of each failed production once");
                const auto type = scripts.value().read_global(instance, "failed");
                if (*failures != 0) expect(type && type.value() && std::holds_alternative<auth::Handle>(type.value()->data)
                    && std::get<auth::Handle>(type.value()->data) == auth::Handle{foc::handle_type, 30}, step + ": it is told the type");
            }
            const auto& calls = item.passes[pass].calls;
            if (std::any_of(calls.begin(), calls.end(), [](const Call& call) { return std::string_view(call.function) == "Pads"; })) {
                const auto& pads = item.passes[pass].pads;
                const auto count = scripts.value().read_global(instance, "count");
                expect(count && count.value() && std::get<Real>(count.value()->data) == ai::real(static_cast<std::int64_t>(pads.size())),
                    step + ": the number of pads left");
                const auto held = scripts.value().read_global(instance, "pad");
                if (!pads.empty()) expect(held && held.value() && std::holds_alternative<auth::Handle>(held.value()->data)
                    && std::get<auth::Handle>(held.value()->data).id == pads.front(), step + ": the pad that is left");
            }
            all.insert(all.end(), built.begin(), built.end());
        }
        if (item.refused_purchases) {
            if (baseline[index].empty()) baseline[index] = states;
            else expect(states == baseline[index], label + ": identical across workers and a save before refusal");
            continue;
        }
        expect(ended == item.ends, label + (item.ends ? ": the plan's script ended" : ": the plan's script goes on"));
        for (const auto& [pad, type] : all) {
            const auto child = world.pads().at(pad).under_construction;
            const auto site = world.unit_state(child);
            const auto timer = world.construction().find(child);
            expect(site && site->type_id == type && timer != world.construction().end()
                && timer->second.finish_frame - timer->second.start_frame == (type == 30 ? 100U : 40U) * 30U,
                label + ": pad " + std::to_string(pad) + " builds the ordered type in its own time");
        }
        expect(host->credits(2) == q(700), label + ": the selection is paid once");
        ai::EngineContractAccess::bind_scripts(*engine, scripts.value(), sequence);
        ai::EngineContractAccess::retire_pool_goal(*engine, ai::EngineContractAccess::checked_player(*engine, 2), scripts.value(), !item.ends);
        static_cast<void>(deliver(ai::EngineContractAccess::take_orders(*engine)));
        expect(host->credits(2) == q(700 + item.refund), label + ": the end of the plan refunds only what was not ordered");
        expect(!ai::EngineContractAccess::claim(*engine, 1) && !ai::EngineContractAccess::claim(*engine, 2), label + ": both pads are free again");
        if (baseline[index].empty()) baseline[index] = states;
        else expect(states == baseline[index], label + ": equal on 1/2/4/8 workers, with and without the load");
        if (!item.split) continue;
        // WBP-09: a human player still orders only what the pad's menu offers.
        for (const t::TypeId type : {32U, 30U}) {
            expect(world.submit({{world.completed_tick(), 1, sequence++}, {3}, t::PadBuildPayload{type}}).has_value(), label + ": a human's order submits");
            expect(world.step(executor).has_value() && world.step(executor).has_value(), label + ": a human's order is answered");
            expect((world.pads().at(3).under_construction != 0) == (type == 30U), label + ": a human builds only what the menu offers");
        }
    }
}


// EX-40, WBP-48: a plan whose target is the capturable pad 1 orders a structure there with Build_All, and the pad changes hands. The
// battle is real, and so are the pad's turn to neutral with the lost construction and the cooldown after it. A pass is one tick. With
// `load` the AI and the battle are saved and loaded in every pass, after the script service. Type 30 becomes 40 and 32 becomes 41.
void pad_target_changes_owner() {
    namespace t = eawr::sim::tactical;
    using Access = ai::EngineContractAccess;
    using eawr::sim::EntityId;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    enum class Way {
        ends,        // the default handler ends the plan; the pad is recaptured, and after the cooldown a new plan orders there
        own,         // the plan's own handler goes before the default one, so it stays
        silent,      // neither function: the plan stays
        steady,      // another pad changes owner, the target does not
        twice,       // two changes in one tick
        unseen,      // a change that the battle names in no event of this tick, as when a leaving player's objects go to an ally
        other_type,  // the plan's own player finishes another structure on the pad
        other_owner, // another player finishes one there
        cancelled    // the construction is taken off the map, which is no loss: the pad keeps its owner
    };
    const std::array names{"the default handler ends the plan", "the plan's own handler", "no handler", "the target keeps its owner",
        "two changes in one tick", "a change without an event", "another type ends the wait", "another owner ends the wait", "a cancelled construction"};
    const std::string identity(64, 'a');
    std::array<std::vector<std::string>, 9> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool load : {false, true}) for (std::size_t index = 0; index < names.size(); ++index) {
        const auto way = static_cast<Way>(index);
        const std::string label = std::string("EX-40: ") + names[index] + (load ? ", loaded in every pass" : "");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        t::TacticalSetup start; start.players = {{1, 1, 100, 1}, {2, 1, 100, 1}, {3, 3, 300, 0}};
        start.units = {{1, 20, 2}, {2, 20, 2}};
        t::EconomyRules rules; rules.players = {{1, q(1000), 20}, {2, q(1000), 20, true}};
        rules.menus = {{20, 100, {{30, t::BuildKind::structure, t::BuildQueue::units, q(300), 30, 30, 0, true},
            {32, t::BuildKind::structure, t::BuildQueue::units, q(200), 30, 30, 0, true}}, 0, false}};
        t::CaptureProfile point{20, q(100), q(1), {100}, true, true, true}; point.rebuild_frames = 20;
        rules.pads.capture = {point}; rules.pads.neutral = 3;
        rules.pads.construction = {{30, 40, q(300), 1, 1}, {32, 41, q(200), 1, 1}};
        t::DurabilityTable health;
        for (const t::TypeId type : {20U, 30U, 32U, 40U, 41U}) {
            rules.pads.influence.push_back({type, false});
            t::DurabilityProfile row; row.type_id = type; row.max_hull = q(300); health.profiles.push_back(row);
        }
        auto made = t::TacticalSession::create(start, {}, health, {}, {}, {}, {}, {}, rules);
        expect(static_cast<bool>(made), label + ": the fixture starts"); if (!made) return;
        auto world = std::move(made).value(); auto host = ai::make_tactical_host(); host->world = &world;
        host->setup.players = {{1, "SYNTHETIC", false, false, ""}, {2, "SYNTHETIC", false, true, "PADS"}, {3, "NEUTRAL", true, false, ""}};
        for (const auto& row : host->setup.players) host->players.emplace(row.player, &row);
        foc::AiType uc; uc.type_id = 30; uc.name = "UC"; uc.tactical_cost = q(100);
        foc::AiType place; place.type_id = 20; place.name = "PAD"; place.space_evaluator = true; // a target of the plans
        host->setup.content.types = {uc, place};
        for (const auto& type : host->setup.content.types) { host->types.emplace(type.type_id, &type); host->types_by_name.emplace(type.name, &type); }
        const auto refresh = [&] {
            host->snapshot = world.snapshot(); host->view = foc::detail::build_view(world, *host->snapshot, &executor);
            host->credit_changes.clear();
        };
        const auto make_engine = [&] {
            const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
            auto equations = ai::EquationSet::parse({{"pads.xml", "<Root><Zero>0</Zero></Root>"}}, converters);
            if (!equations) throw std::runtime_error("pad target fixture equations failed");
            ai::AiData data; data.equations = std::move(equations).value();
            ai::GoalType goal; goal.name = "PADS"; goal.mode = "SPACE"; goal.application = {"GLOBAL"};
            data.goals.emplace(goal.name, goal); data.function_sets["PADS"] = {{"PADS", "Zero"}};
            ai::PlayerType type; type.name = "PADS"; type.function_sets = {"PADS"}; data.players.emplace(type.name, type);
            ai::PlanDef plan; plan.name = "PADS"; plan.module = "PADS.LUA"; plan.goals = {"PADS"};
            ai::TaskForceDef force; force.name = "First"; force.teams.resize(1); plan.taskforces.push_back(std::move(force));
            return std::make_unique<ai::Engine>(host, std::move(data), std::vector<ai::PlanDef>{plan});
        };
        expect(world.step(executor).has_value(), label + ": the first tick completes"); refresh();
        // The handler that hears a change keeps both owners of the first two; `heard` says which function it was.
        const std::string hears = "(tf, old, new) changes = changes + 1 if changes == 1 then old1 = old new1 = new else old2 = old new2 = new end";
        std::string source = "function Base_Definitions() end\nfunction First_Thread() while true do coroutine.yield(true) end end\n"
            "changes = 0 heard = 'nothing'\n"
            "function Rest(tf) block = tf.Build_All() done = block.IsFinished() end\n"
            "function Check(tf) done = block.IsFinished() end\n";
        if (way != Way::silent) source += "function Default_Original_Target_Owner_Changed" + hears + " heard = 'default' _ScriptExit() end\n";
        if (way != Way::silent && way != Way::ends) source += "function First_Original_Target_Owner_Changed" + hears + " heard = 'own' end\n";
        auth::ModuleManifest manifest;
        expect(manifest.add("PADS.LUA", source).has_value(), label + ": the plan loads");
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto created = auth::ScriptScheduler::create(config, std::move(manifest));
        expect(static_cast<bool>(created), label + ": the scheduler starts"); if (!created) return;
        auto& scripts = created.value();
        std::vector<eawr::core::Diagnostic> errors;
        foc::detail::register_plan_bindings(scripts, host, errors);
        expect(errors.empty(), label + ": the bindings register");
        auto engine = make_engine(); host->engine = engine.get();
        std::uint64_t sequence = 0;
        expect(engine->before_service(*host->ai_world, scripts, sequence, &executor).has_value(), label + ": the engine starts");
        std::uint64_t instance = 0, force = 0;
        const auto attach = [&] {
            auto& player = Access::checked_player(*engine, 2);
            const auto* target = engine->target_of_object(1);
            expect(target != nullptr, label + ": the pad is a target"); if (target == nullptr) return false;
            ai::Goal goal; goal.id = player.next_goal_id++; goal.active = true; goal.target = target->id; goal.potential.emplace();
            auto& selection = *goal.potential; selection.valid = true; selection.cost = ai::real(100);
            selection.units = {30}; selection.freestore = {0}; selection.producers = {1}; selection.sources = {2}; selection.pool_tokens = {0};
            selection.contrast_indices = {0}; selection.taskforce_of_unit = {0}; selection.team_of_unit = {0};
            player.active.push_back(std::move(goal));
            Access::reserve(*engine, player, player.active.back());
            const bool attached = Access::attach(*engine, player, player.active.back(), scripts, sequence).has_value();
            const auto* plan = attached ? engine->plan(player.active.back().plan) : nullptr;
            expect(plan != nullptr && plan->target_object == 1 && plan->taskforces.size() == 1, label + ": the plan attaches with the pad as its target");
            if (plan == nullptr || plan->taskforces.size() != 1) return false;
            instance = plan->instance; force = plan->taskforces.front();
            return true;
        };
        if (!attach()) return;
        std::vector<std::string> states;
        bool ended = false;
        using Command = std::pair<t::PlayerId, std::pair<EntityId, t::CommandPayload>>;
        // One tick: the engine's events and its execution, the script with an optional call, a load, then the orders and `extra` in the
        // battle. `ticks` battles go by before the AI looks again; more than one hides the events of all but the last.
        const auto pass = [&](const char* call, const std::vector<Command>& extra = {}, const unsigned ticks = 1) {
            auto events = Access::take_attachment_events(*engine);
            static_cast<void>(Access::run_events(*engine));
            Access::service(*engine, Access::checked_player(*engine, 2), static_cast<std::int64_t>(world.completed_tick()));
            auto later = Access::take_attachment_events(*engine);
            std::move(later.begin(), later.end(), std::back_inserter(events));
            const auto tick = scripts.completed_tick() + 1;
            for (auto& event : events) {
                event.key.tick = tick; event.key.sequence = sequence++;
                expect(scripts.submit_event(std::move(event)).has_value(), label + ": an engine event submits");
            }
            Access::bind_scripts(*engine, scripts, sequence);
            if (call != nullptr) {
                auth::ScriptEvent event; event.key = {tick, auth::first_simulation_producer, instance, sequence++};
                event.target = instance; event.kind = auth::ScriptEvent::Kind::call; event.name = call;
                event.arguments = {auth::Value{auth::Handle{ai::handle_taskforce, force}}};
                expect(scripts.submit_event(std::move(event)).has_value(), label + ": a call submits");
            }
            auto report = scripts.service(executor);
            expect(report && report.value().diagnostics.empty(), label + ": the script service has no error"); if (!report) return false;
            ended = ended || !report.value().removed_instances.empty();
            expect(engine->after_service(report.value()).has_value(), label + ": the engine takes the service");
            if (load) {
                const auto brain = engine->save_tactical_native(identity, scripts);
                const auto battle = world.save_checkpoint_state();
                expect(brain.has_value() && battle.has_value(), label + ": the battle and its AI save"); if (!brain || !battle) return false;
                auto resumed = t::TacticalSession::from_replay(world.record(), {}, health, {}, std::nullopt, {}, {}, {}, rules);
                expect(resumed && resumed.value().load_checkpoint_state(battle.value()).has_value(), label + ": the battle loads"); if (!resumed) return false;
                world = std::move(resumed).value(); refresh();
                auto restored = make_engine();
                const auto loaded = restored->restore_tactical_native(brain.value(), identity, scripts);
                expect(loaded.has_value(), label + ": the AI loads"); if (!loaded) { std::cerr << loaded.error().message << '\n'; return false; }
                const auto again = restored->save_tactical_native(identity, scripts);
                expect(again && again.value() == brain.value(), label + ": the loaded AI saves the same state");
                engine = std::move(restored); host->engine = engine.get();
            }
            for (const auto& command : report.value().commands) {
                const auto order = foc::tactical_ai_detail::translate_order(command);
                expect(order && world.submit({{world.completed_tick(), order.value().issuer, sequence++}, order.value().units, order.value().payload}).has_value(),
                    label + ": an order submits");
            }
            for (const auto& [issuer, order] : extra)
                expect(world.submit({{world.completed_tick(), issuer, sequence++}, {order.first}, order.second}).has_value(), label + ": a command submits");
            for (unsigned count = 0; count < ticks; ++count) {
                if (count != 0) expect(scripts.service(executor).has_value(), label + ": the scripts keep pace with the battle");
                const auto stepped = world.step(executor);
                expect(stepped.has_value(), label + ": the battle goes on"); if (!stepped) return false;
                states.push_back(stepped.value().state_sha256);
            }
            refresh();
            return true;
        };
        const auto text = [&](const char* name) {
            const auto value = scripts.read_global(instance, name);
            const auto* found = value && value.value() ? std::get_if<std::string>(&value.value()->data) : nullptr;
            return found ? *found : std::string{};
        };
        const auto number = [&](const char* name) {
            const auto value = scripts.read_global(instance, name);
            return value && value.value() && std::holds_alternative<Real>(value.value()->data) ? std::get<Real>(value.value()->data) : ai::real(-1);
        };
        const auto player_is = [&](const char* name, const t::PlayerId player) {
            const auto value = scripts.read_global(instance, name);
            const auto* found = value && value.value() ? std::get_if<auth::Handle>(&value.value()->data) : nullptr;
            return found && *found == auth::Handle{foc::handle_player, player};
        };
        const auto done = [&] {
            const auto value = scripts.read_global(instance, "done");
            const auto* found = value && value.value() ? std::get_if<bool>(&value.value()->data) : nullptr;
            return found && *found;
        };
        const auto owner = [&](const EntityId id) { return world.unit_state(id)->owner; };
        const auto site = [&] { return world.pads().at(1).under_construction; };
        const auto give = [](const EntityId pad, const t::PlayerId player) { return Command{2, {pad, t::ScriptChangeOwnerPayload{player}}}; };

        if (!pass("Rest") || !pass("Check")) return;
        expect(site() != 0 && !done() && text("heard") == "nothing", label + ": the structure is begun and the block waits");
        if (way == Way::steady || way == Way::twice || way == Way::unseen) {
            if (way == Way::steady && !pass(nullptr, {give(2, 1)})) return;
            if (way == Way::twice && !pass(nullptr, {give(1, 1), give(1, 3)})) return;
            if (way == Way::unseen && !pass(nullptr, {give(1, 1)}, 2)) return;
            expect(owner(1) == (way == Way::steady ? 2U : way == Way::twice ? 3U : 1U) && owner(2) == (way == Way::steady ? 1U : 2U), label + ": the pads have their new owners");
            if (!pass(nullptr) || !pass(nullptr)) return;
            const auto changes = way == Way::steady ? 0 : way == Way::twice ? 2 : 1;
            expect(number("changes") == ai::real(changes) && text("heard") == (changes ? "own" : "nothing") && !ended, label + ": each change is told once");
            if (changes) expect(player_is("old1", 2) && player_is("new1", 1), label + ": the first change has its own owners");
            if (changes == 2) expect(player_is("old2", 1) && player_is("new2", 3), label + ": so has the second");
        } else {
            const bool cancelled = way == Way::cancelled;
            if (!pass(nullptr, {{2, {site(), cancelled ? t::CommandPayload{t::ScriptDespawnPayload{}}
                    : t::CommandPayload{t::DamagePayload{q(1000), t::attack_hull}}}}})) return;
            if (site() != 0 && !pass(nullptr)) return;
            expect(site() == 0 && owner(1) == (cancelled ? 2U : 3U), label + ": the construction is gone, and only a lost one turns the pad neutral");
            if (!pass(nullptr)) return;
            if (cancelled || way == Way::silent) expect(text("heard") == "nothing" && !ended, label + ": the plan hears nothing");
            else
                expect((way == Way::ends) == ended && (ended || (text("heard") == "own" && number("changes") == ai::real(1) && player_is("old1", 2) && player_is("new1", 3))),
                    label + ": the plan hears once that its pad went from it to neutral");
            if (way != Way::ends && (!pass("Check") || !pass("Check"))) return;
            if (way != Way::ends) expect(!ended && !done() && !Access::claim(*engine, 1), label + ": the plan stays, its block waits and the pad is free for others");
            if (way == Way::other_type || way == Way::other_owner) {
                const t::PlayerId builder = way == Way::other_type ? 2 : 1;
                const t::TypeId type = way == Way::other_type ? 32 : 30;
                if (!pass(nullptr, {give(1, builder)})) return;
                for (unsigned wait = 0; wait < 20; ++wait) if (!pass(nullptr)) return;
                if (!pass(nullptr, {{builder, {1, t::PadBuildPayload{type}}}}) || !pass(nullptr) || !pass("Check") || !pass("Check")) return;
                expect(site() != 0 && world.unit_state(site())->type_id == type && !done(), label + ": starting another construction does not end the wait");
                for (unsigned wait = 0; wait < 30; ++wait) if (!pass(nullptr)) return;
                if (!pass("Check") || !pass("Check")) return;
                const auto finished = world.pads().at(1).constructed;
                expect(finished != 0 && world.unit_state(finished)->type_id == (type == 32 ? 41U : 40U) && owner(finished) == builder && done(),
                    label + ": its end does, whatever its type and owner");
            }
            if (way == Way::ends) {
                Access::pump_plans(*engine, Access::checked_player(*engine, 2), scripts);
                const auto& player = Access::checked_player(*engine, 2);
                expect(player.running.empty() && player.active.size() == 1 && player.active.front().finished, label + ": the plan and its goal are over");
                Access::checked_player(*engine, 2).active.clear(); // the goal service does this for a finished goal
                if (!pass(nullptr, {give(1, 2)})) return;
                for (unsigned wait = 0; wait < 21; ++wait) if (!pass(nullptr)) return;
                expect(owner(1) == 2, label + ": the pad is recaptured");
                if (!attach() || !pass("Rest") || !pass("Check") || !pass("Check")) return;
                expect(site() != 0 && world.unit_state(site())->type_id == 30 && owner(site()) == 2 && !done(), label + ": after the cooldown a new plan orders there");
            }
        }
        if (baseline[index].empty()) baseline[index] = states;
        else expect(states == baseline[index], label + ": equal on 1/2/4/8 workers, with and without the loads");
    }
}


// WBP-54: a structure an AI plan builds on a pad joins no TaskForce when it is finished, and having no locomotor it is in
// no free store either, so no plan's TaskForce events reach it.
void pad_built_structure_joins_no_taskforce() {
    namespace t = eawr::sim::tactical;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    const eawr::platform::ThreadWorkerAdapter executor(1);
    t::TacticalSetup start; start.players = {{1, 1, 100, 1}, {3, 3, 300, 0}};
    start.units = {{1, 20, 1}};
    t::EconomyRules rules; rules.players = {{1, q(1000), 20, true}};
    rules.menus = {{20, 100, {{30, t::BuildKind::structure, t::BuildQueue::units, q(300), 30, 30, 0, true}}, 0, false}};
    rules.pads.capture = {{20, q(100), q(1), {100}, false, true, true}};
    rules.pads.neutral = 3;
    rules.pads.construction = {{30, 40, q(300), 1, 1}};
    rules.pads.influence = {{20, false}, {30, false}, {40, false}};
    t::DurabilityTable health;
    for (const auto type : {20U, 30U, 40U}) { t::DurabilityProfile row; row.type_id = type; row.max_hull = q(300); health.profiles.push_back(row); }
    auto made = t::TacticalSession::create(start, {}, health, {}, {}, {}, {}, {}, rules);
    expect(static_cast<bool>(made), "WBP-54: pad build fixture starts"); if (!made) return;
    auto& world = made.value(); auto host = ai::make_tactical_host(); host->world = &world;
    foc::AiType constructor; constructor.type_id = 30; constructor.name = "UC"; constructor.tactical_cost = q(100);
    foc::AiType structure; structure.type_id = 40; structure.name = "SATELLITE";
    host->setup.content.types = {constructor, structure};
    host->types.emplace(30, &host->setup.content.types[0]); host->types.emplace(40, &host->setup.content.types[1]);
    const auto refresh = [&] {
        host->snapshot = world.snapshot(); host->view = foc::detail::build_view(world, *host->snapshot, &executor);
        host->credit_changes.clear();
    };
    expect(world.step(executor).has_value(), "WBP-54: initial barrier completes"); refresh();
    ai::Engine engine(host, ai::AiData{}, {ai::PlanDef{}}); auto& player = ai::EngineContractAccess::add_player(engine, 1);
    auth::SessionConfig config; config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, auth::ModuleManifest{});
    expect(static_cast<bool>(scripts), "WBP-54: callback scheduler starts"); if (!scripts) return;
    std::uint64_t sequence = 0;
    ai::EngineContractAccess::bind_scripts(engine, scripts.value(), sequence);
    const auto deliver = [&] {
        for (const auto& command : ai::EngineContractAccess::take_orders(engine)) {
            const auto order = foc::tactical_ai_detail::translate_order(command);
            expect(static_cast<bool>(order), "WBP-54: pad command translates");
            if (order) expect(world.submit({{world.completed_tick(), order.value().issuer, sequence++},
                order.value().units, order.value().payload}).has_value(), "WBP-54: pad command submits");
        }
        expect(world.step(executor).has_value(), "WBP-54: pad barrier commits"); refresh();
    };
    ai::Goal goal; goal.id = 1; goal.potential = ai::PotentialPlan{};
    goal.potential->valid = true; goal.potential->cost = ai::real(300);
    goal.potential->sources = {2}; goal.potential->units = {30}; goal.potential->producers = {1};
    ai::EngineContractAccess::reserve(engine, player, goal); deliver();
    ai::EngineContractAccess::purchase(engine, player, goal, 30, 1);
    ai::EngineContractAccess::service(engine, player, static_cast<std::int64_t>(world.completed_tick()));
    deliver();
    expect(world.pads().at(1).under_construction != 0, "WBP-54: the AI's pad construction starts");
    for (int frame = 0; frame < 120 && world.pads().at(1).constructed == 0; ++frame)
        expect(world.step(executor).has_value(), "WBP-54: construction advances");
    refresh();
    const auto built = world.pads().at(1).constructed;
    expect(built != 0, "WBP-54: the structure is finished on the pad");
    ai::EngineContractAccess::service(engine, player, static_cast<std::int64_t>(world.completed_tick()));
    expect(engine.block(1) != nullptr && engine.block(1)->finished, "WBP-54: the build block finishes with the structure");
    expect(engine.taskforce(1) != nullptr && engine.taskforce(1)->units.empty(), "WBP-54: the finished structure joins no TaskForce");
    const auto* unit = host->view->find(built);
    expect(unit != nullptr && !ai::EngineContractAccess::in_freestore(engine, *unit),
        "WBP-54: the finished structure has no locomotor and is in no free store");
}

// SOS-T1: an object script's debit is charged after the tick's commands, so it cannot get an AI reservation, already
// agreed against the larger balance, refused whole.
static void object_turn_debit_after_commands() {
    namespace t = eawr::sim::tactical;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    t::TacticalSetup setup;
    setup.players = {{1, 1, 1, t::player_flag_commandable}};
    setup.units = {{10, 100, 1}};
    t::EconomyRules economy;
    t::EconomyPlayer account; account.player = 1; account.credits = q(50); account.ai = true;
    economy.players = {account};
    auto world = t::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, {}, economy);
    expect(static_cast<bool>(world), "SOS-T1: the debit order fixture creates");
    if (!world) return;
    expect(world.value().submit({{0, 1, 0}, {}, t::AiReservationDebitPayload{q(40)}}).has_value()
        && world.value().submit_object_turn({0, {10, 0, t::AbilityKind::none, t::object_turn_credit_debit, 1,
            eawr::sim::math::Vec3{q(20), {}, {}}}}).has_value(), "SOS-T1: the reservation and the debit queue");
    eawr::sim::InlineExecutor executor;
    expect(world.value().step(executor).has_value() && world.value().ledgers()[0].credits == q(0),
        "SOS-T1: the reservation is taken whole, then the object debit floors the rest at zero");
}

void spending_wallet_reservations() {
    object_turn_debit_after_commands();
    namespace t = eawr::sim::tactical;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
      for (const auto multiplier : {1, 2}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        t::TacticalSetup start; start.players = {{1, 1, 100, 1}, {2, 1, 100, 1}};
        start.units = {{1, 10, 1}};
        t::EconomyRules rules;
        rules.players = {{1, q(1000), 20}, {2, q(1000), 20, true}};
        rules.players[1].credit_multiplier = q(multiplier);
        rules.menus = {{10, 100, {{50, t::BuildKind::unit, t::BuildQueue::units, q(300), 100, 100, 0, true}}}};
        rules.menus.front().options.front().requirements.current_allies = 1;
        rules.menus.front().options.push_back({51, t::BuildKind::unit, t::BuildQueue::units, q(300), 100, 100, 0, true});
        auto made = t::TacticalSession::create(start, {}, {}, {}, {}, {}, {}, {}, rules);
        expect(static_cast<bool>(made), "WAS-25/26: reservation accounting fixture starts");
        if (!made) continue;
        auto& world = made.value();
        auto host = ai::make_tactical_host(); host->world = &world;
        foc::AiType station; station.type_id = 10; station.name = "STATION"; station.star_base = true;
        foc::AiType unit; unit.type_id = 50; unit.name = "SHIP"; unit.tactical_cost = q(200);
        host->setup.content.types = {station, unit};
        for (const auto& type : host->setup.content.types) {
            host->types.emplace(type.type_id, &type); host->types_by_name.emplace(type.name, &type);
        }
        const auto refresh = [&] {
            host->snapshot = world.snapshot(); host->view = foc::detail::build_view(world, *host->snapshot, &executor);
            host->credit_changes.clear();
        };
        expect(world.step(executor).has_value(), "WAS-25: first barrier completes"); refresh();
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
        auto parsed = ai::EquationSet::parse({{"wallet.xml", "<Root><Wallet>Variable_Self.CreditsUnnormalized</Wallet></Root>"}}, converters);
        expect(static_cast<bool>(parsed), "WAS-05: wallet equation parses");
        if (!parsed) continue;
        ai::AiData data; data.equations = std::move(parsed).value(); ai::Engine engine(host, std::move(data), {ai::PlanDef{}});
        auth::ModuleManifest manifest;
        expect(manifest.add("WALLET.LUA", "function Read(player) wallet = player.Get_Credits() end\n").has_value(), "WAS-05: wallet Lua loads");
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        expect(static_cast<bool>(scripts), "WAS-05: wallet scheduler starts"); if (!scripts) continue;
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "WALLET.LUA").has_value(), "WAS-05: player credit binding registers");
        std::uint64_t event_sequence = 0, command_sequence = 0;
        ai::EngineContractAccess::bind_scripts(engine, scripts.value(), event_sequence);
        const auto wallet = [&](const std::int64_t expected) {
            expect(engine.evaluate("Wallet", 2, nullptr) == ai::real(expected), "WAS-05/25: perception sees reservation-time wallet");
            auth::ScriptEvent event; event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, 1, event_sequence++};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Read";
            event.arguments = {auth::Value{auth::Handle{foc::handle_player, 2}}};
            expect(scripts.value().submit_event(std::move(event)).has_value() && scripts.value().service(executor).has_value(), "WAS-05: Lua wallet read runs");
            const auto value = scripts.value().read_global(1, "wallet");
            expect(value && value.value() && std::get<Real>(value.value()->data) == ai::real(expected), "WAS-05: Get_Credits sees the same immediate wallet");
        };
        t::TacticalReplay replay; replay.setup = start;
        const auto deliver = [&] {
            for (const auto& command : ai::EngineContractAccess::take_orders(engine)) {
                const auto order = foc::tactical_ai_detail::translate_order(command);
                expect(static_cast<bool>(order), "WAS-25/26: reservation/refund/prepaid command translates");
                if (!order) continue;
                t::PlayerCommand routed{{world.completed_tick(), order.value().issuer, command_sequence++}, order.value().units, order.value().payload};
                expect(world.submit(routed).has_value(), "WAS-25/26: deterministic accounting command submits"); replay.commands.push_back(routed);
            }
            expect(world.step(executor).has_value(), "WAS-25/26: accounting command commits"); refresh();
        };
        auto& player = ai::EngineContractAccess::add_player(engine, 2);
        ai::Goal goal; goal.id = 1; goal.potential = ai::PotentialPlan{}; goal.potential->valid = true; goal.potential->cost = ai::real(300);
        ai::Goal competing = goal; competing.id = 2; competing.potential->cost = ai::real(100);
        wallet(1000);
        ai::EngineContractAccess::reserve(engine, player, goal); wallet(700);
        ai::EngineContractAccess::reserve(engine, player, goal); wallet(700);
        ai::EngineContractAccess::reserve(engine, player, competing); wallet(600);
        expect(goal.potential->cost == Real{} && player.reserved_credits.at(1) == ai::real(300), "WAS-25: pending cost clears and remainder persists");
        ai::EngineContractAccess::release(engine, player, competing, false); competing.potential->reserved = false;
        ai::EngineContractAccess::reserve(engine, player, competing); wallet(600);
        deliver(); wallet(600);
        ai::EngineContractAccess::release(engine, player, competing); wallet(600 + 100 * multiplier);
        ai::EngineContractAccess::release(engine, player, competing); wallet(600 + 100 * multiplier);
        deliver();
        ai::EngineContractAccess::purchase(engine, player, goal, 50, 1);
        ai::EngineContractAccess::service(engine, player, static_cast<std::int64_t>(world.completed_tick()));
        deliver();
        ai::EngineContractAccess::service(engine, player, static_cast<std::int64_t>(world.completed_tick()));
        expect(player.reserved_credits.at(1) == ai::real(100), "WAS-26: accepted effective-price purchase consumes generic cost only");
        wallet(600 + 100 * multiplier);
        expect(world.ledgers()[1].queues[0].size() == 1 && world.ledgers()[1].queues[0].front().paid == q(300),
            "WAS-26: prepaid queue entry keeps its ordinary cancellation price");
        // PU-17: an AI cancel returns the built share of the price (100 frames, 300 credits: 3 per built frame).
        const auto& started = world.ledgers()[1].queues[0].front();
        const auto cancel_tick = world.completed_tick();
        const auto left = started.complete_frame > cancel_tick - 1 ? started.complete_frame - (cancel_tick - 1) : 0U;
        const std::int64_t refunded = 3 * static_cast<std::int64_t>(started.frames - std::min<std::uint64_t>(left, started.frames));
        expect(refunded < 300, "PU-17: the cancelled AI entry is only partly built");
        const t::PlayerCommand cancel{{world.completed_tick(), 2, command_sequence++}, {}, t::CancelPayload{0, 0}};
        replay.commands.push_back(cancel);
        expect(world.submit(cancel).has_value()
            && world.step(executor).has_value(), "WPR-31: started queue cancellation commits"); refresh();
        wallet(600 + (100 + refunded) * multiplier);
        ai::EngineContractAccess::release(engine, player, goal); wallet(600 + (200 + refunded) * multiplier); deliver();
        wallet(600 + (200 + refunded) * multiplier);
        const auto prior = 600 + (200 + refunded) * multiplier;
        ai::Goal partial; partial.id = 3; partial.potential = ai::PotentialPlan{};
        partial.potential->valid = true; partial.potential->cost = ai::real(600);
        ai::EngineContractAccess::reserve(engine, player, partial); deliver();
        ai::EngineContractAccess::purchase(engine, player, partial, 50, 1);
        ai::EngineContractAccess::purchase(engine, player, partial, 50, 1);
        ai::EngineContractAccess::service(engine, player, static_cast<std::int64_t>(world.completed_tick()));
        deliver();
        ai::EngineContractAccess::service(engine, player, static_cast<std::int64_t>(world.completed_tick()));
        expect(world.ledgers()[1].queues[0].size() == 1 && player.reserved_credits.at(3) == ai::real(400),
            "WAS-26: partial start consumes one generic allocation; refused shared-limit work stays refundable");
        ai::EngineContractAccess::abandon_goal(engine, player, 3, scripts.value());
        wallet(prior - 600 + 400 * multiplier); deliver();
        expect(!player.reserved_credits.contains(3), "WAS-26: plan abandonment returns the unused remainder once");
        const auto human_tick = world.completed_tick();
        for (const auto& payload : {t::CommandPayload{t::AiReservationDebitPayload{q(100)}},
                t::CommandPayload{t::BuyPayload{51, true}}}) {
            const t::PlayerCommand control{{human_tick, 1, command_sequence++},
                std::holds_alternative<t::BuyPayload>(payload) ? std::vector<eawr::sim::EntityId>{1} : std::vector<eawr::sim::EntityId>{}, payload};
            expect(world.submit(control).has_value(), "WAS-25/26: human account control submits"); replay.commands.push_back(control);
        }
        // #10169: the script's own debit (opcode 70) reaches a human at once and floors at zero.
        const t::PlayerCommand script_debit{{human_tick, 1, command_sequence++}, {}, t::ScriptDebitPayload{q(100)}};
        expect(world.submit(script_debit).has_value(), "#10169: a script debit submits"); replay.commands.push_back(script_debit);
        const t::PlayerCommand too_large{{human_tick, 2, command_sequence++}, {}, t::AiReservationDebitPayload{q(5000)}};
        expect(world.submit(too_large).has_value(), "WAS-25: unaffordable reservation debit submits"); replay.commands.push_back(too_large);
        expect(world.step(executor).has_value() && world.ledgers()[0].credits == q(800)
            && world.ledgers()[0].queues[0].empty() && world.ledgers()[1].credits == q(prior - 600 + 400 * multiplier),
            "WGA-100, WAS-25/26: a script debit reaches a human account; humans cannot use prepaid buys and an AI "
            "reservation above the balance is refused"); refresh();
        replay.final_tick_count = world.completed_tick();
        const auto bytes = t::write_replay(replay);
        expect(static_cast<bool>(bytes), "WAS-25/26: new opcodes encode");
        if (bytes) {
            const auto decoded = t::parse_replay(bytes.value());
            expect(decoded && decoded.value() == replay, "WAS-25/26: reservation/prepaid opcodes round-trip exactly");
        }
        const auto result = world.step(executor);
        expect(static_cast<bool>(result), "WAS-25/26: final accounting tick commits");
        if (result) {
            if (workers == 1) baseline.push_back(result.value().state_sha256);
            else expect(result.value().state_sha256 == baseline[static_cast<std::size_t>(multiplier - 1)], "WAS-25/26: wallet/queue hashes equal on 1/2/4/8 workers");
        }
      }
    }
}


void allied_resource_upgrade_selection() {
    namespace t = eawr::sim::tactical;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    t::TacticalSetup start;
    start.players = {{1, 1, 100, 1}, {2, 1, 100, 1}, {3, 1, 100, 1}, {4, 2, 200, 1}};
    start.units = {{1, 10, 1}, {2, 20, 1}, {3, 20, 4}, {6, 21, 1}, {7, 21, 4}};
    t::EconomyRules rules;
    for (const auto player : {1U, 2U, 3U, 4U}) rules.players.push_back({player, q(1000), 20, false, {}, 1, 5});
    t::BuildOption option{50, t::BuildKind::upgrade, t::BuildQueue::upgrades, q(100), 10, 10, 0, true};
    option.requirements.current_allies = 1;
    option.requirements.prerequisites = {20};
    rules.menus = {{10, 100, {option, {20, t::BuildKind::unit, t::BuildQueue::units, q(100), 50, 50, 0, true}}}};
    rules.upgrades = {{50, false, true, 0, {}}};
    rules.pads.capture = {{21, q(100), q(1), {100, 200}, false, true, true}};
    rules.pads.neutral = 4;
    auto made = t::TacticalSession::create(start, {}, {}, {}, {}, {}, {}, {}, rules);
    expect(static_cast<bool>(made), "SAE-12: human owns the shared station and resource structure");
    if (!made) return;
    auto& placed_pads = const_cast<std::map<eawr::sim::EntityId, t::PadState>&>(made.value().pads());
    placed_pads.at(6).constructed = 2; placed_pads.at(7).constructed = 3;
    auto host = ai::make_tactical_host();
    host->setup.perception.campaign_game = false;
    foc::AiType station; station.type_id = 10; station.name = "STATION"; station.star_base = true; station.base_level = 1;
    foc::AiType mine; mine.type_id = 20; mine.name = "MINE";
    foc::AiType upgrade; upgrade.type_id = 50; upgrade.name = "RESEARCH"; upgrade.category_bits = 1;
    host->setup.content.types = {station, mine, upgrade};
    for (const auto& type : host->setup.content.types) {
        host->types.emplace(type.type_id, &type);
        host->types_by_name.emplace(type.name, &type);
    }
    host->world = &made.value();
    const auto refresh = [&] {
        host->snapshot = made.value().snapshot();
        host->view = foc::detail::build_view(made.value(), *host->snapshot);
    };
    refresh();
    const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
    auto equations = ai::EquationSet::parse({{"resources.xml", "<Root>"
        "<Resources>Variable_Self.TacticalBuiltStructureCount{Parameter_Type = \"MINE\"}</Resources>"
        "<Desire>Function_Resources.Evaluate > 0</Desire></Root>"}}, converters);
    expect(static_cast<bool>(equations), "SAE-12: resource-gated upgrade equation parses");
    if (!equations) return;
    ai::AiData data; data.equations = std::move(equations).value();
    ai::PlanDef plan; plan.ignore_target = true; plan.allow_free_store = false; plan.required_categories = {1};
    ai::TaskForceDef force;
    ai::TeamDef team; team.types = {50}; team.min_count = team.max_count = 1;
    force.teams = {team}; plan.taskforces = {force};
    ai::Engine engine(host, std::move(data), {plan});
    for (const auto player_id : {2U, 3U}) {
        expect(made.value().production_counts(player_id, 20).owned_player == 0,
            "SAE-12: AI has no own resource structure");
        expect(engine.evaluate("Resources", player_id, nullptr) == ai::real(1)
            && engine.evaluate("Desire", player_id, nullptr) == ai::real(1),
            "SAE-12: human's resource enables both allied AI upgrade desires");
        foc::AiPlayer buyer{player_id, "LOCAL", false, true, ""};
        host->players.emplace(player_id, &buyer);
        auto& affiliations = host->setup.content.types.back().affiliations;
        affiliations = std::vector<std::string>{"LOCAL"};
        ai::PlayerAi player; player.player = player_id;
        ai::PotentialPlan potential;
        expect(ai::EngineContractAccess::selection(engine, player, potential, 7)
            && potential.units == std::vector<t::TypeId>{50} && potential.sources == std::vector<std::uint8_t>{2},
            "SAE-12: each AI can select research from the human's shared station");
        affiliations = std::vector<std::string>{"FOREIGN"};
        ai::PotentialPlan foreign;
        expect(!ai::EngineContractAccess::selection(engine, player, foreign, 7),
            "Space skirmish AI skips a foreign upgrade even at a shared station");
        host->setup.perception.campaign_game = true;
        ai::PlayerAi campaign_player; campaign_player.player = player_id;
        ai::PotentialPlan campaign;
        expect(ai::EngineContractAccess::selection(engine, campaign_player, campaign, 7)
            && campaign.units == std::vector<t::TypeId>{50} && campaign.sources == std::vector<std::uint8_t>{2},
            "SAE-14: a campaign battle offers the same production candidates");
        host->players.erase(player_id);
        host->setup.perception.campaign_game = false;
    }
    eawr::sim::InlineExecutor executor;
    expect(made.value().submit({{0, 2, 0}, {1}, t::BuyPayload{50}}).has_value()
        && made.value().step(executor).has_value(), "SAE-12: AI research starts normally");
    refresh();
    expect(!made.value().build_allowed(3, 1, 50), "WPR-33: teammate reserves the research slot");
    expect(made.value().submit({{1, 2, 1}, {}, t::CancelPayload{1, 0}}).has_value()
        && made.value().step(executor).has_value(), "WPR-31: AI cancels research");
    refresh();
    expect(made.value().build_allowed(3, 1, 50), "WPR-33: cancellation releases the team slot");
    expect(made.value().submit({{2, 3, 0}, {1}, t::BuyPayload{50}}).has_value(), "SAE-12: other AI purchases research");
    for (int tick = 0; tick < 12; ++tick) expect(made.value().step(executor).has_value(), "SAE-12: research completes");
    for (const auto& account : made.value().ledgers())
        expect(account.tech_level == (account.player == 4 ? 1U : 2U), "WPR-22: AI research advances the human and both allies only");
    expect(made.value().stage_remove(2).has_value(), "SAE-12: human's last mine is lost");
    expect(engine.evaluate("Resources", 2, nullptr) == Real{} && engine.evaluate("Desire", 2, nullptr) == Real{},
        "SAE-12: enemy mine cannot keep the allied upgrade desire enabled");
    const auto counted = made.value().production_counts(2, 50);
    expect(counted.owned_allies == 1 && counted.owned_player == 0,
        "SAE-12: held research ownership is queryable independently of the buyer");
    expect(made.value().submit({{14, 2, 2}, {1}, t::BuyPayload{20}}).has_value()
        && made.value().step(executor).has_value(), "SAE-12: queue a type used by the resource filter");
    expect(made.value().production_counts(2, 20).queued_allies == 1
        && engine.evaluate("Resources", 2, nullptr) == Real{}, "SAE-12: queue entries are not completed resource structures");
    for (int tick = 0; tick < 52; ++tick) expect(made.value().step(executor).has_value(), "SAE-12: purchase reaches pool");
    expect(made.value().production_counts(2, 20).current_allies == 1
        && made.value().production_counts(2, 20).owned_allies == 0
        && engine.evaluate("Resources", 2, nullptr) == Real{}, "SAE-12: undeployed pool entries are not completed resource structures");

    auto neutral_start = start;
    neutral_start.players.push_back({5, 1, 300, 0});
    neutral_start.units.push_back({4, 20, 5});
    neutral_start.units.push_back({8, 21, 5});
    std::sort(neutral_start.units.begin(), neutral_start.units.end(), [](const auto& a, const auto& b) {
        return a.entity_id < b.entity_id;
    });
    t::CombatTable neutral_rules;
    neutral_rules.pad_neutral_factions = {300};
    auto neutral_world = t::TacticalSession::create(neutral_start, {}, {}, {}, {}, neutral_rules, {}, {}, rules);
    expect(static_cast<bool>(neutral_world), "SAE-12: neutral owner may share an ally's raw team number");
    if (neutral_world) {
        auto& neutral_pads = const_cast<std::map<eawr::sim::EntityId, t::PadState>&>(neutral_world.value().pads());
        neutral_pads.at(6).constructed = 2; neutral_pads.at(7).constructed = 3; neutral_pads.at(8).constructed = 4;
        const foc::AiPlayer neutral_player{5, "NEUTRAL", true, false, ""};
        host->players.emplace(5, &neutral_player);
        host->world = &neutral_world.value();
        host->snapshot = neutral_world.value().snapshot();
        host->view = foc::detail::build_view(neutral_world.value(), *host->snapshot);
        expect(host->neutral(5), "SAE-12: neutral relationship is also bound in the AI host");
        expect(engine.evaluate("Resources", 2, nullptr) == ai::real(1),
            "SAE-12: bound neutral owner is excluded despite its matching team number");
        expect(neutral_world.value().production_counts(5, 20).owned_allies == 0,
            "SAE-12: neutral buyers have no allied resource view");
        expect(neutral_world.value().stage_remove(2).has_value(), "SAE-12: lose the only non-neutral allied mine");
        expect(engine.evaluate("Resources", 2, nullptr) == Real{} && engine.evaluate("Desire", 2, nullptr) == Real{},
            "SAE-12: a neutral same-team mine cannot enable upgrade desires");
    }
}


static void tactical_has_unit() {
    namespace t = eawr::sim::tactical;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        t::TacticalSetup start;
        start.players = {{1, 1, 100, 1}, {2, 1, 100, 1}, {3, 2, 200, 1}, {4, 1, 300, 1}};
        start.units = {{1, 10, 1}, {2, 20, 1}, {3, 20, 2}, {4, 20, 3}, {5, 20, 4}, {6, 21, 2}, {7, 30, 1}, {8, 20, 2}};
        start.units[1].purchase_type = 21;
        start.first_free_entity_id = 9;
        t::EconomyRules rules;
        for (const auto player : {1U, 2U, 3U, 4U}) rules.players.push_back({player, q(1000), 20});
        rules.menus = {{10, 100, {{50, t::BuildKind::unit, t::BuildQueue::units, q(100), 3, 3, 0, true},
                                 {51, t::BuildKind::unit, t::BuildQueue::units, q(100), 30, 30, 0, true}}},
                      {30, 100, {{31, t::BuildKind::structure, t::BuildQueue::units, q(100), 30, 30, 0, true}}}};
        rules.pads.neutral = 4;
        rules.pads.capture = {{30, q(100), q(1), {100, 200, 300}, true, true, true}};
        rules.pads.construction = {{31, 32, q(100), 1, 1}};
        rules.pads.influence = {{10, false}, {20, false}, {30, false}, {31, false}, {32, false}};
        t::DurabilityTable health;
        for (const auto type : {30U, 31U, 32U}) {
            t::DurabilityProfile row; row.type_id = type; row.max_hull = q(300); health.profiles.push_back(row);
        }
        auto made = t::TacticalSession::create(start, {}, health, {}, {}, {}, {}, {}, rules);
        expect(made.has_value(), "PE-34: tactical HasUnit fixture creates");
        if (!made) { std::cerr << made.error().message << '\n'; continue; }
        auto& world = made.value();
        auto host = ai::make_tactical_host(); host->world = &world;
        host->setup.perception.campaign_game = false;
        for (const auto& [type, name] : {std::pair{10U, "FACTORY"}, {20U, "SHIP"}, {21U, "ALLY_ONLY"},
                {30U, "PAD"}, {31U, "UNFINISHED"}, {32U, "BUILDING"}, {50U, "RESERVE"}, {51U, "QUEUED"}}) {
            foc::AiType row; row.type_id = type; row.name = name; host->setup.content.types.push_back(row);
        }
        host->setup.content.types[4].constructed_type = 32;
        for (const auto& type : host->setup.content.types) {
            host->types.emplace(type.type_id, &type); host->types_by_name.emplace(type.name, &type);
        }
        host->setup.players = {{1, "EMPIRE", false, false, ""}, {2, "EMPIRE", false, false, ""},
            {3, "REBEL", false, false, ""}, {4, "NEUTRAL", true, false, ""}};
        for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
        const auto refresh = [&] {
            host->snapshot = world.snapshot(); host->view = foc::detail::build_view(world, *host->snapshot, &executor);
        };
        refresh();
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
        std::string xml = "<Root>";
        const auto equation = [&](std::string_view name, std::string_view parameters) {
            xml += "<" + std::string(name) + ">Variable_Self.HasUnit" + std::string(parameters) + "</" + std::string(name) + ">";
        };
        equation("Owned", "{Parameter_Type=\"SHIP\"}");
        equation("Two", "{Parameter_Type=\"SHIP\", Parameter_Count=2}");
        equation("Three", "{Parameter_Type=\"SHIP\", Parameter_Count=3}");
        equation("Ally", "{Parameter_Type=\"ALLY_ONLY\"}");
        equation("Repeated", "{Parameter_Type=\"SHIP\", Parameter_Type=\"SHIP\", Parameter_Count=2}");
        equation("Multiple", "{Parameter_Type=\"SHIP\", Parameter_Type=\"FACTORY\", Parameter_Count=2, Parameter_Category=0}");
        equation("Unknown", "{Parameter_Type=\"UNKNOWN\"}");
        equation("Mixed", "{Parameter_Type=\"UNKNOWN\", Parameter_Type=\"SHIP\"}");
        equation("Empty", "");
        equation("Zero", "{Parameter_Type=\"UNKNOWN\", Parameter_Count=0}");
        equation("OutOfRange", "{Parameter_Type=\"SHIP\", Parameter_Count=2147483648}");
        equation("BothConstructionTypes", "{Parameter_Type=\"UNFINISHED\", Parameter_Type=\"BUILDING\", Parameter_Count=2}");
        for (const auto& name : {"RESERVE", "QUEUED", "UNFINISHED", "BUILDING"}) {
            equation(name, "{Parameter_Type=\"" + std::string(name) + "\"}");
            equation(std::string(name) + "Complete", "{Parameter_Type=\"" + std::string(name) + "\", Parameter_Only_Consider_Complete=1}");
        }
        xml += "<FailedBranch>0 * Function_Empty.Evaluate</FailedBranch>"
            "<Aggressive_FreeStore_Allowed>(1 - Game.IsCampaignGame) + Game.IsCampaignGame * (1 - Function_Owned.Evaluate)</Aggressive_FreeStore_Allowed></Root>";
        auto parsed = ai::EquationSet::parse({{"hasunit.xml", xml}}, converters);
        expect(parsed.has_value(), "PE-34: synthetic mod-shaped equations parse");
        if (!parsed) continue;
        ai::AiData data; data.equations = std::move(parsed).value();
        ai::Engine engine(host, std::move(data), {});
        const auto value = [&](std::string_view name, t::PlayerId player = 1) {
            const auto* definition = engine.data().equations.find(name);
            ai::AiRandom random;
            return host->ai_world->perception(engine, *definition, ai::Context{player, 3, {}, nullptr}, random);
        };
        expect(value("Owned") == ai::real(1) && value("Two") == Real{} && value("Ally") == Real{},
            "PE-34: active own originals count; ordinary allies and enemies do not");
        expect(value("Repeated") == Real{} && value("Multiple") == ai::real(1) && value("Mixed") == ai::real(1),
            "PE-34: distinct exact types accumulate, duplicate filters do not, category is ignored");
        expect(value("Unknown") == Real{} && !value("Empty") && !value("Owned", 99)
            && value("Zero") == ai::real(1) && !value("FailedBranch") && !value("OutOfRange"),
            "PE-34: unknown type is absent; empty types and invalid player fail");
        expect(value("Aggressive_FreeStore_Allowed") == ai::real(1),
            "PE-34: skirmish mod-shaped equation succeeds even with its multiplied campaign branch");
        host->setup.content.types[1].community_property = true;
        host->setup.content.types[2].community_property = true;
        expect(value("Two") == ai::real(1) && value("Three") == Real{} && value("Ally") == ai::real(1),
            "PE-34: community types count one original per ally/type, excluding enemy and same-team neutral originals");
        expect(world.submit({{0, 1, 0}, {1}, t::BuyPayload{50}}).has_value()
            && world.submit({{0, 1, 1}, {1}, t::BuyPayload{51}}).has_value()
            && world.submit({{0, 1, 2}, {7}, t::PadBuildPayload{31}}).has_value()
            && world.step(executor).has_value(), "PE-34: queue and actual unfinished representation start");
        refresh();
        expect(value("QUEUED") == ai::real(1) && value("QUEUEDComplete") == Real{},
            "PE-34: own queued production counts only without complete-only");
        expect(world.pads().at(7).under_construction != 0 && value("UNFINISHED") == ai::real(1)
            && value("UNFINISHEDComplete") == ai::real(1) && value("BUILDING") == ai::real(1)
            && value("BUILDINGComplete") == Real{},
            "PE-34: exact unfinished original always counts; complete-only disables only its constructed alias");
        expect(value("BothConstructionTypes") == Real{}, "PE-34: one own construction cannot satisfy a count of two");
        for (int frame = 0; frame < 4; ++frame) expect(world.step(executor).has_value(), "PE-34: first queue entry completes");
        refresh();
        expect(value("RESERVE") == ai::real(1) && value("RESERVEComplete") == ai::real(1),
            "PE-34: skirmish reserve counts even with complete-only");
        host->setup.content.types[6].community_property = true;
        expect(value("RESERVE", 2) == Real{} && value("QUEUED", 2) == Real{},
            "PE-34: community property never shares another player's reserves or production queue");
        host->setup.perception.campaign_game = true;
        expect(value("RESERVEComplete") == ai::real(1), "PE-34: reserve query has no inferred campaign-context exclusion");
        host->setup.perception.campaign_game = false;
        for (int frame = 0; frame < 32; ++frame) expect(world.step(executor).has_value(), "PE-34: construction completes");
        refresh();
        expect(value("UNFINISHED") == Real{} && value("BUILDINGComplete") == ai::real(1),
            "PE-34: completed representation replaces the unfinished original");
    }
}

// WAS-07, LC-46..51: a one-slot purchase isolates the room gate from company size and placement.
enum class RoomCase { gain, loss, flight, half_allowed, half_charged };

static std::vector<std::string> land_pool_room(const sim::PartitionExecutor& executor, RoomCase scenario) {
    namespace t = tactical;
    using eawr::land_test::whole;
    using sim::math::Fixed;
    const bool gain = scenario == RoomCase::gain;
    const bool loss = scenario == RoomCase::loss;
    const bool partial = scenario == RoomCase::half_allowed || scenario == RoomCase::half_charged;
    t::TacticalSetup setup;
    t::TacticalContent content;
    setup.domain = content.domain = t::BattleDomain::land;
    setup.players = {{1, 1, 1, t::player_flag_commandable}, {2, 1, 2, t::player_flag_commandable}, {3, 3, 3, 0}};
    setup.units = {{1, 10, 1, {whole(80), whole(80), {}}},
                   {2, 20, gain ? 3U : 2U, {whole(240), whole(240), {}}}};
    // The ally holds or captures the point. In the loss case nobody holds it and it returns to neutral.
    if (!loss) setup.units.push_back({3, 30, 2, {whole(240), whole(260), {}}});
    content.land_terrain = eawr::land_test::make_field(std::vector<std::string>(32, std::string(32, '.'))).terrain;
    content.land.clear_bit = eawr::land_test::clear;
    content.land.contacts = {4096, 1, Fixed::from_ratio(1, 3).value(), whole(1)};
    content.land.point_objects = {10, 20, 30};
    auto& rules = content.land.reinforcement;
    rules.enabled = true;
    rules.use_points = false;
    rules.capacities = {{20, 2}};
    rules.caps = {{1, 1}, {2, 1}};
    rules.delay_frames = 10;
    rules.unload_frames = 1;
    t::LandCompanyBinding company;
    company.type = 50;
    company.company.id = "Company";
    company.company.population_value = 1;
    eawr::units::LandCompanyMember member;
    member.type = "Walker";
    member.kind = eawr::units::LandObjectKind::infantry;
    member.locomotor = "walking";
    member.movement_class = "walker";
    member.max_speed = whole(80);
    company.company.members.push_back(member);
    company.members.push_back({60, {whole(80), whole(120), whole(150), whole(2), whole(1), false,
        eawr::units::LandCollisionGroup::infantry}, 0, {}, {}, {}});
    content.land.companies.push_back(company);
    if (partial) {
        // LC-01/50: one missing creation type leaves exactly one of two registered halves.
        company.type = 51;
        company.company.id = "Partial";
        company.company.members.push_back(member);
        company.members.emplace_back();
        content.land.companies.push_back(company);
        setup.units.push_back({4, 51, 1, {whole(480), whole(480), {}}});
        rules.allow_fraction = Fixed::from_raw(Fixed::scale / 2 - (scenario == RoomCase::half_charged ? 1 : 0));
    }
    content.economy.players = {{1, whole(1000), gain ? 0U : 1U}, {2, whole(1000), 1}};
    content.economy.menus = {{10, 1, {{50, t::BuildKind::unit, t::BuildQueue::units, whole(100), 2, 2, 1, true}}}};
    content.economy.pads.neutral = 3;
    content.economy.pads.capture = {{20, whole(60), whole(1), {1, 2}, false, false, false}};
    auto made = t::TacticalSession::create(setup, content);
    if (!made) { expect(false, "land room: " + made.error().message); return {}; }
    auto& world = made.value();
    expect(world.submit({{0, 1, 1}, {1}, t::BuyPayload{50}})
        && world.submit({{1, 1, 2}, {1}, t::BuyPayload{50}}), "land room: two purchases submitted");
    std::vector<std::string> hashes;
    const auto advance = [&](std::uint64_t frame) {
        while (world.completed_tick() < frame) {
            const auto tick = world.step(executor);
            if (!tick) { expect(false, "land room: " + tick.error().message); return false; }
            hashes.push_back(tick.value().state_sha256);
        }
        return true;
    };
    if (!advance(10)) return {};
    const auto tokens = world.ledgers().front().pool_tokens;
    expect(tokens.size() == 2 && tokens[0] != tokens[1], "land room: two distinct purchases before capture");
    if (tokens.size() != 2) return {};
    auto host = ai::make_tactical_host();
    host->setup.domain = t::BattleDomain::land;
    host->setup.perception.campaign_game = false;
    host->setup.schedule.mode = foc::AiSchedule::Mode::staggered;
    host->world = &world;
    ai::AiData data;
    const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
    data.equations = ai::EquationSet::parse({{"room.xml", "<Root><Room>Variable_Self.UnitSpaceAvailable</Room></Root>"}},
        converters).value();
    ai::PlanDef plan;
    plan.allow_free_store = plan.ignore_target = true;
    auto& team = plan.taskforces.emplace_back().teams.emplace_back();
    team.min_count = team.max_count = 1;
    team.types = {50};
    ai::Engine engine(host, std::move(data), {plan});
    ai::EngineContractAccess::add_player(engine, 1);
    auth::SessionConfig config;
    config.tick_duration = auth::TickDuration{1, 30};
    auto scripts = auth::ScriptScheduler::create(std::move(config), auth::ModuleManifest{});
    if (!scripts) { expect(false, "land room: turn scheduler starts"); return {}; }
    const sim::math::Vec3 point{whole(320), whole(240), {}};
    const auto check = [&](bool open, const std::string& label) {
        host->snapshot = world.snapshot();
        host->view = foc::detail::build_view(world, *host->snapshot);
        const auto& account = host->snapshot->economy().front();
        expect(account.population_cap == (gain ? 0U : 1U) && account.population == (partial ? 1U : 0U),
            label + ": account retains initial cap and rounded object shares");
        const auto admitted = world.reinforcement_point(1, 50, point);
        expect(admitted && admitted.value() == open, label + ": admission at clear point");
        expect(engine.evaluate("Room", 1, nullptr) == ai::real(open ? 1 : 0), label + ": completed room equation");
        ai::EngineContractAccess::turn(engine, 1, [&](ai::PlayerAi& player) {
            expect(engine.evaluate("Room", 1, nullptr) == ai::real(open ? 1 : 0), label + ": staged room equation");
            if (partial || scenario == RoomCase::flight)
                expect(engine.evaluate("Room", 2, nullptr) == ai::real(1), label + ": ally shares capacity only");
            ai::PotentialPlan potential;
            const bool selected = ai::EngineContractAccess::selection(engine, player, potential, 67, 2);
            expect(selected == open && (!open || (potential.sources == std::vector<std::uint8_t>{1}
                && potential.pool_tokens == std::vector<std::uint64_t>{tokens.front()})), label + ": pooled selection");
        });
        expect(ai::EngineContractAccess::commit(engine, scripts.value()).has_value(), label + ": turn commits");
    };
    check(!gain && scenario != RoomCase::half_charged, partial ? "fractional share" : "initial capacity");
    if (gain || loss) {
        if (!advance(32)) return {};
        const auto point_state = world.unit_state(2);
        expect(point_state && point_state->owner == (gain ? 2U : 3U), "land room: point changed hands");
        check(gain, gain ? "allied capture" : "allied loss");
    } else if (scenario == RoomCase::flight) {
        expect(world.submit({{10, 1, 3}, {}, t::ReinforcePayload{50, point, tokens[0]}}).has_value(),
            "land room: first call submitted");
        if (!advance(11)) return {};
        expect(world.land_landings().size() == 1 && world.ledgers().front().pool_tokens == std::vector<std::uint64_t>{tokens[1]},
            "land room: first token in flight and second still available");
        check(false, "pending landing");
        expect(world.submit({{11, 1, 4}, {}, t::ReinforcePayload{50, point, tokens[1]}}).has_value(),
            "land room: second call submitted");
        if (!advance(12)) return {};
        const auto events = world.snapshot()->events();
        expect(std::any_of(events.begin(), events.end(), [](const auto& event) {
            return event.sequence == 4 && event.kind == t::EventKind::order_rejected && event.reason == t::RejectReason::no_population_room;
        }) && world.ledgers().front().pool_tokens == std::vector<std::uint64_t>{tokens[1]},
            "land room: admission refuses the second call without consuming its token");
    }
    return hashes;
}

void completed_purchases_are_available() {
    for (const auto scenario : {RoomCase::gain, RoomCase::loss, RoomCase::flight, RoomCase::half_allowed, RoomCase::half_charged}) {
        const auto expected = land_pool_room(eawr::platform::ThreadWorkerAdapter(1), scenario);
        for (const auto workers : {2U, 4U, 8U})
            expect(land_pool_room(eawr::platform::ThreadWorkerAdapter(workers), scenario) == expected, "land room: worker hashes");
        expect(land_pool_room(eawr::test_support::ReverseOrderExecutor(8), scenario) == expected, "land room: reversed hashes");
    }
    tactical_has_unit();
    namespace t = eawr::sim::tactical;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    t::TacticalSetup start;
    start.players = {{1, 1, 100, t::player_flag_commandable}};
    start.units = {{1, 10, 1}};
    t::EconomyRules rules;
    rules.players = {{1, q(1000), 20}};
    rules.menus = {{10, 100, {{50, t::BuildKind::unit, t::BuildQueue::units, q(100), 3, 3, 1, true},
                            {51, t::BuildKind::unit, t::BuildQueue::units, q(100), 30, 30, 1, true}}}};
    auto made = t::TacticalSession::create(start, {}, {}, {}, {}, {}, {}, {}, rules);
    expect(static_cast<bool>(made), "SAE-03: shared production pool fixture starts");
    if (!made) return;
    auto host = ai::make_tactical_host();
    host->setup.perception.campaign_game = false;
    host->world = &made.value();
    host->snapshot = made.value().snapshot();
    host->view = foc::detail::build_view(made.value(), *host->snapshot);
    foc::AiType factory;
    factory.type_id = 10; factory.star_base = true;
    host->types.emplace(10, &factory);
    ai::PlanDef definition;
    definition.allow_free_store = true;
    definition.ignore_target = true;
    ai::TaskForceDef force;
    ai::TeamDef team;
    team.min_count = team.max_count = 1;
    team.types = {50};
    force.teams = {team};
    definition.taskforces = {force};
    ai::Engine engine(host, {}, {definition});
    auth::SessionConfig config;
    config.tick_duration = auth::TickDuration{1, 30};
    auto scripts = auth::ScriptScheduler::create(std::move(config), auth::ModuleManifest{});
    expect(static_cast<bool>(scripts), "SAE-03: shared production scheduler starts");
    if (!scripts) return;
    auto& player = ai::EngineContractAccess::add_player(engine, 1);
    ai::EngineContractAccess::seed_purchases(engine, player, scripts.value());
    ai::EngineContractAccess::service(engine, player, 1);
    expect(ai::EngineContractAccess::orders(engine) == 2, "SAE-03: both build tasks issue purchases");
    expect(made.value().submit({{0, 1, 0}, {1}, t::BuyPayload{50}}).has_value()
        && made.value().submit({{0, 1, 1}, {1}, t::BuyPayload{51}}).has_value(),
        "SAE-03: purchases enter the ordinary queue");
    eawr::sim::InlineExecutor executor;
    for (int frame = 0; frame < 5; ++frame)
        expect(made.value().step(executor).has_value(), "SAE-03: first purchase completes before the second");
    host->snapshot = made.value().snapshot();
    host->view = foc::detail::build_view(made.value(), *host->snapshot);
    ai::EngineContractAccess::service(engine, player, 6);
    expect(player.tasks.size() == 1 && player.tasks.front().type == 51 && !engine.block(1)->finished,
        "SAE-03: the producing block still waits for its later purchase");
    expect(engine.taskforce(1)->pooled.empty() && player.reserved_pool_tokens.empty()
        && player.reserved_pool.empty(), "SAE-03: new production does not reserve or attach the completed pool entry");
    ai::PotentialPlan potential;
    expect(ai::EngineContractAccess::selection(engine, player, potential, 67, 2)
        && potential.units == std::vector<t::TypeId>{50} && potential.sources == std::vector<std::uint8_t>{1}
        && potential.pool_tokens.size() == 1 && potential.pool_tokens.front() != 0,
        "SAE-03: another goal selects the completed purchase while production remains blocked");
    // SAE-13 (legacy #10310): a campaign battle proposes its pooled reserves the same way (the reserves are the parent mode's).
    host->setup.perception.campaign_game = true;
    ai::PotentialPlan campaign_potential;
    expect(ai::EngineContractAccess::selection(engine, player, campaign_potential, 67, 2)
        && campaign_potential.units == std::vector<t::TypeId>{50} && campaign_potential.sources == std::vector<std::uint8_t>{1}
        && campaign_potential.pool_tokens.size() == 1 && campaign_potential.pool_tokens.front() != 0,
        "SAE-13: a campaign battle goal selects a pooled reserve");
    host->setup.perception.campaign_game = false;
    if (!potential.pool_tokens.empty()) {
        player.reserved_pool_tokens[potential.pool_tokens.front()] = 3;
        ++player.reserved_pool[50];
        expect(!ai::EngineContractAccess::selection(engine, player, potential, 67, 2),
            "SAE-03/11: a subsequently reserved pool entry remains unavailable to another goal");
    }
}


// SAE-13 (legacy #10315): a pooled reserve is taken only while its population fits the open slots together with the
// pooled reserves the same plan has already taken.
void pooled_selection_fits_the_open_slots() {
    namespace t = eawr::sim::tactical;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    const auto selected = [&](const std::uint32_t cap) {
        t::TacticalSetup start;
        start.players = {{1, 1, 100, t::player_flag_commandable}};
        start.units = {{1, 10, 1}};
        t::EconomyRules rules;
        rules.players = {{1, q(1000), cap}};
        rules.menus = {{10, 100, {{50, t::BuildKind::unit, t::BuildQueue::units, q(100), 1, 1, 2, true}}}};
        auto made = t::TacticalSession::create(start, {}, {}, {}, {}, {}, {}, {}, rules);
        expect(static_cast<bool>(made), "SAE-13: room fixture starts");
        std::size_t count = 0;
        if (!made) return count;
        eawr::sim::InlineExecutor executor;
        for (std::uint64_t sequence = 0; sequence < 2; ++sequence)
            expect(made.value().submit({{0, 1, sequence}, {1}, t::BuyPayload{50}}).has_value(), "SAE-13: room fixture buys");
        for (int frame = 0; frame < 6; ++frame) expect(made.value().step(executor).has_value(), "SAE-13: room fixture builds");
        auto host = ai::make_tactical_host();
        host->setup.perception.campaign_game = false;
        host->world = &made.value();
        host->snapshot = made.value().snapshot();
        host->view = foc::detail::build_view(made.value(), *host->snapshot);
        expect(host->snapshot->economy().front().pool.size() == 2, "SAE-13: two units wait in the pool");
        ai::PlanDef definition;
        definition.allow_free_store = definition.ignore_target = true;
        auto& team = definition.taskforces.emplace_back().teams.emplace_back();
        team.min_count = 1;
        team.max_count = 2;
        team.types = {50};
        ai::Engine engine(host, {}, {definition});
        auto& player = ai::EngineContractAccess::add_player(engine, 1);
        ai::PotentialPlan potential;
        if (ai::EngineContractAccess::selection(engine, player, potential, 67, 2)) count = potential.units.size();
        return count;
    };
    expect(selected(4) == 2, "SAE-13: room for both reserves takes both");
    expect(selected(3) == 1, "SAE-13: room for one reserve takes only one");
    expect(selected(1) == 0, "SAE-13: a reserve larger than the open slots is not taken");
}

void reinforcement_work_budget() {
    namespace m = eawr::sim::math;
    const auto q = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    const m::Vec3 requested{q(-1000), q(50), q(8)};
    expect(ai::reinforcement_candidate(requested, 0) == requested, "SAE-10: radius zero tests the requested point");
    const auto first = ai::reinforcement_candidate(requested, 1);
    const auto second = ai::reinforcement_candidate(requested, 2);
    const auto next = ai::reinforcement_candidate(requested, 11);
    expect(first && first->x == q(-1500) && first->y == q(50), "SAE-10: first angle is reverse arrival facing at radius 500");
    expect(first && second && second->x > first->x && second->y < first->y, "SAE-10: second angle rotates positive 36 degrees");
    expect(next && next->x == q(-2000) && next->y == q(50), "SAE-10: next ring adds 500 and restarts its angle");
    expect(ai::reinforcement_candidate(requested, 211).has_value(), "SAE-10: search continues beyond the former 10000-unit cutoff");
    for (std::uint32_t attempt = 0; attempt < 221; ++attempt) {
        const auto candidate = ai::reinforcement_candidate(requested, attempt);
        expect(candidate && candidate->z == requested.z, "SAE-10: candidate geometry preserves the requested plane");
    }
    const std::array bounds{q(-2000), q(-2000), q(2000), q(2000)};
    const auto clamped = ai::reinforcement_candidate(requested, 81, {}, bounds);
    expect(clamped && clamped->x == q(-2000), "SAE-10: candidate clamps to playable bounds");
    const auto rotated = ai::reinforcement_candidate({}, 11, q(90));
    expect(rotated && rotated->x == q(0) && rotated->y == q(-1000), "SAE-10: ring origin follows authored arrival yaw");
}


void duplicate_reinforcement_calls() {
    namespace t = eawr::sim::tactical;
    t::TacticalSetup setup;
    setup.players = {{1, 1, 100, t::player_flag_commandable}};
    t::EconomyRules economy;
    economy.players = {{1, {}, 20}};
    auto made = t::TacticalSession::create(setup, {}, {}, {}, {}, {}, {}, {}, economy);
    expect(static_cast<bool>(made), "SAE-11: duplicate-call fixture starts");
    if (!made) return;
    auto host = ai::make_tactical_host();
    host->world = &made.value();
    host->snapshot = made.value().snapshot();
    host->view = foc::detail::build_view(made.value(), *host->snapshot);
    ai::Engine engine(host, {}, {ai::PlanDef{}});
    auto& player = ai::EngineContractAccess::duplicate_fixture(engine);
    auth::ServiceReport report;
    for (std::uint64_t sequence = 1; sequence <= 2; ++sequence) {
        auth::ScriptCommand call;
        call.issuer = 1;
        call.sequence = sequence;
        call.verb = std::string(ai::verb_ai);
        call.arguments = {auth::Value{std::string("reinforce")},
            auth::Value{auth::Handle{ai::handle_taskforce, 1}}, foc::detail::position_value({})};
        report.commands.push_back(std::move(call));
    }
    expect(static_cast<bool>(engine.after_service(report)), "SAE-11: repeated Reinforce calls are taken");
    const auto* first = engine.block(ai::block_id(1, 1));
    const auto* second = engine.block(ai::block_id(1, 2));
    expect(first != nullptr && first == second && !first->finished,
        "SAE-11: both Lua handles wait on the same unfinished operation");
    const auto& orders = ai::EngineContractAccess::reinforce_service(engine, player, 1);
    expect(orders.size() == 1, "SAE-11: repeated calls emit exactly one request for the reserved purchase");
    if (orders.size() == 1) {
        const auto* token = std::get_if<auth::Handle>(&orders[0].arguments[4].data);
        expect(token != nullptr && token->id == 1, "SAE-11: request carries the first reservation's identity");
    }
    expect(player.reserved_pool_tokens.size() == 2 && engine.taskforce(1)->pooled.size() == 2,
        "SAE-11: submission keeps both reservations until authoritative admission");
    auto view = std::make_shared<foc::detail::WorldView>(*host->view);
    foc::detail::ViewUnit converted;
    converted.id = 50;
    converted.owner = 1;
    converted.type = 99;
    converted.purchase_type = 1;
    converted.purchase_token = 1;
    view->units.push_back(converted);
    host->view = view;
    const auto& next = ai::EngineContractAccess::reinforce_service(engine, player, 2);
    expect(engine.taskforce(1)->units == std::vector<eawr::sim::EntityId>{50}
        && engine.taskforce(1)->pooled.size() == 1 && !player.reserved_pool_tokens.contains(1),
        "SAE-11/WHE-49: a converted hull joins by logical purchase type and releases its exact reservation");
    expect(next.size() == 1 && engine.block(ai::block_id(1, 2)) == first && !first->finished,
        "SAE-11: both callers continue waiting while the second purchase reinforces");
    converted.id = 51;
    converted.purchase_token = 2;
    view->units.push_back(converted);
    const auto& done = ai::EngineContractAccess::reinforce_service(engine, player, 3);
    expect(done.empty() && first->finished && first->result && player.reserved_pool_tokens.empty()
        && engine.taskforce(1)->pooled.empty() && engine.taskforce(1)->units.size() == 2,
        "SAE-11: both handles finish together after each reserved purchase joins once");
}


void taskforce_attachment_waits_for_arrival() {
    namespace t = eawr::sim::tactical;
    namespace m = eawr::sim::math;
    const auto q = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    std::optional<std::uint64_t> baseline;
    for (const bool abandoned : {false, true}) {
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            t::TacticalSetup setup;
            setup.players = {{1, 1, 100, t::player_flag_commandable}};
            setup.units = {{1, 10, 1}};
            t::EconomyRules economy;
            economy.players = {{1, q(1000), 20}};
            economy.menus = {{10, 100, {{1, t::BuildKind::unit, t::BuildQueue::units, q(1), 1, 1, 1, true}}}};
            auto made = t::TacticalSession::create(setup, {}, {}, {}, {}, {}, {}, {}, economy);
            expect(made.has_value(), "EX-13: arrival attachment fixture starts");
            if (!made) continue;
            auto& world = made.value();
            eawr::platform::ThreadWorkerAdapter executor(workers);
            expect(world.submit({{0, 1, 0}, {1}, t::BuyPayload{1}}).has_value(), "EX-13: buy reserved pool entry");
            expect(world.step(executor).has_value() && world.step(executor).has_value(), "EX-13: purchase reaches pool");
            auto host = ai::make_tactical_host();
            host->world = &world;
            host->snapshot = world.snapshot();
            host->view = foc::detail::build_view(world, *host->snapshot);
            foc::AiType type;
            type.type_id = 1;
            type.locomotor = true;
            host->types.emplace(1, &type);
            ai::Engine engine(host, {}, {ai::PlanDef{}});
            auto& player = ai::EngineContractAccess::duplicate_fixture(engine);
            auth::ServiceReport report;
            auth::ScriptCommand call;
            call.issuer = call.sequence = 1;
            call.verb = std::string(ai::verb_ai);
            call.arguments = {auth::Value{std::string("reinforce")},
                auth::Value{auth::Handle{ai::handle_taskforce, 1}}, foc::detail::position_value({})};
            report.commands.push_back(std::move(call));
            expect(engine.after_service(report).has_value(), "EX-13: stage reinforcement block");
            const auto& requests = ai::EngineContractAccess::reinforce_service(engine, player, 2);
            expect(requests.size() == 1, "EX-13: submit one reserved purchase");
            const auto block_id = ai::block_id(1, 1);
            expect(world.submit_reinforcement_search({{world.completed_tick(), 1, 1}, {}, t::ReinforcePayload{1, {}, 1}},
                {block_id, 0}).has_value(), "EX-13: authoritative reinforcement admission retains the reserved purchase token");
            expect(world.step(executor).has_value() && !world.arrivals().empty(), "EX-13: ship exists during hyperspace");
            const auto arrival_tick = world.completed_tick();
            const auto incoming = world.arrivals().begin()->first;
            if (abandoned) {
                auth::SessionConfig config;
                config.tick_duration = auth::TickDuration{1, 30};
                auto scripts = auth::ScriptScheduler::create(std::move(config), auth::ModuleManifest{});
                expect(scripts.has_value(), "EX-13: abandoned-plan scheduler starts");
                if (!scripts) continue;
                ai::EngineContractAccess::abandon(engine, player, scripts.value());
                expect(engine.taskforce(1) == nullptr && player.reserved_pool_tokens.empty(),
                    "EX-13: plan exit releases its reservation while the ship is still incoming");
            }
            while (!world.arrivals().empty() && world.completed_tick() < arrival_tick + t::arrival_frames + 1) {
                host->snapshot = world.snapshot();
                host->view = foc::detail::build_view(world, *host->snapshot);
                const auto& pending = ai::EngineContractAccess::reinforce_service(engine, player,
                    static_cast<std::int64_t>(world.completed_tick()));
                expect(pending.empty(), "EX-13: no duplicate request during hyperspace");
                if (!abandoned) {
                    expect(engine.taskforce(1)->units.empty() && player.reserved_pool_tokens.contains(1),
                        "EX-13: incoming ship stays unattached and reserved");
                    expect(!engine.block(block_id)->finished, "EX-13: block waits while ship is incoming");
                }
                const auto* unit = host->view->find(incoming);
                expect(unit != nullptr && !ai::EngineContractAccess::in_freestore(engine, *unit),
                    "EX-13: incoming ship is unavailable to freestore even after its plan releases the reservation");
                expect(world.step(executor).has_value(), "EX-13: hyperspace advances");
            }
            host->snapshot = world.snapshot();
            host->view = foc::detail::build_view(world, *host->snapshot);
            ai::EngineContractAccess::reinforce_service(engine, player, static_cast<std::int64_t>(world.completed_tick()));
            if (abandoned) {
                const auto* unit = host->view->find(incoming);
                expect(world.arrivals().empty() && unit != nullptr && ai::EngineContractAccess::in_freestore(engine, *unit),
                    "EX-13: unload exposes an abandoned plan's incoming ship to freestore");
            } else {
                expect(world.arrivals().empty() && engine.taskforce(1)->units.size() == 1
                    && !player.reserved_pool_tokens.contains(1) && engine.taskforce(1)->pooled.size() == 1,
                    "EX-13: unload attaches the exact ship once and releases only its reservation");
            }
            if (!baseline) baseline = world.completed_tick();
            else expect(world.completed_tick() == *baseline, "EX-13: attachment tick agrees on 1/2/4/8 workers");
        }
    }
}


void concurrent_reserved_arrivals() {
    namespace t = eawr::sim::tactical;
    t::TacticalSetup setup;
    setup.players = {{1, 1, 100, t::player_flag_commandable}};
    t::EconomyRules economy;
    economy.players = {{1, {}, 20}};
    auto made = t::TacticalSession::create(setup, {}, {}, {}, {}, {}, {}, {}, economy);
    expect(static_cast<bool>(made), "SAE-11: concurrent-arrival fixture starts");
    if (!made) return;
    auto host = ai::make_tactical_host();
    host->world = &made.value();
    host->snapshot = made.value().snapshot();
    auto view = std::make_shared<ai::WorldView>();
    host->view = view;
    foc::AiType type;
    type.type_id = 1;
    type.locomotor = true;
    host->types.emplace(1, &type);
    ai::Engine engine(host, {}, {ai::PlanDef{}});
    auto& player = ai::EngineContractAccess::concurrent_fixture(engine);
    const auto& requested = ai::EngineContractAccess::reinforce_service(engine, player, 1);
    expect(requested.size() == 2, "SAE-11: distinct TaskForces may request independent purchases together");
    // Admission order differs from block order; identical type and ascending entity IDs
    // cannot identify the reserved TaskForce. The admitted purchase token can.
    ai::ViewUnit second;
    second.id = 50;
    second.owner = 1;
    second.type = second.purchase_type = 1;
    second.purchase_token = 3;
    auto first = second;
    first.id = 51;
    first.purchase_token = 1;
    view->units = {second, first};
    expect(!ai::EngineContractAccess::in_freestore(engine, first)
        && !ai::EngineContractAccess::in_freestore(engine, second),
        "SAE-11: admitted purchases remain reserved before their TaskForce attachment service");
    auto unreserved = first;
    unreserved.purchase_token = 999;
    expect(ai::EngineContractAccess::in_freestore(engine, unreserved),
        "SAE-11: a purchase token without a live reservation does not exclude a unit from freestore");
    ai::EngineContractAccess::reinforce_service(engine, player, 2);
    expect(engine.taskforce(1)->units == std::vector<eawr::sim::EntityId>{51}
        && engine.taskforce(2)->units == std::vector<eawr::sim::EntityId>{50},
        "SAE-11: inverted same-type arrivals join their exact reserved TaskForce");
    expect(player.reserved_pool_tokens.size() == 2 && player.reserved_pool_tokens.contains(2)
        && player.reserved_pool_tokens.contains(4),
        "SAE-11: each arrival releases only its own reserved purchase");
}


void reinforcement_service_budget() {
    namespace t = eawr::sim::tactical;
    namespace m = eawr::sim::math;
    const auto q = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    // The blocked-ring and second-angle cases exercise prevention and shared static collision.
    for (const auto radius : {750, 1250}) {
        std::vector<std::string> baseline;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            t::TacticalSetup setup;
            setup.players = {{1, 1, 100, 1}, {2, 2, 200, 1}};
            setup.units = {{1, 10, 1, {q(4000), {}, {}}}, {2, 20, 2},
                {3, 30, 1, {q(-1000), {}, {}}}};
            t::EconomyRules economy;
            economy.players = {{1, q(1000), 20}, {2, {}, 20}};
            economy.menus = {{10, 100, {{1, t::BuildKind::unit, t::BuildQueue::units, q(1), 1, 1, 1, true}}}};
            economy.prevention = {{20, q(radius)}};
            t::MotionTable motion;
            motion.avoidance = t::AvoidanceRules{q(24), q(1), q(100), q(1), q(15), q(1), q(1), q(1), q(1), q(1), q(1),
                3500, 6, 90, 45, q(50)};
            motion.footprints = {{1, t::SpaceLayer::corvette, q(10), q(20), q(20), false},
                {30, t::SpaceLayer::static_object, q(100), q(100), q(100), true}};
            auto made = t::TacticalSession::create(setup, {}, {}, motion, {}, {}, {}, {}, economy);
            expect(static_cast<bool>(made), "SAE-10: ring fixture starts");
            if (!made) continue;
            auto& world = made.value();
            eawr::platform::ThreadWorkerAdapter executor(workers);
            expect(world.submit({{0, 1, 0}, {1}, t::BuyPayload{1}}).has_value(), "SAE-10: ring fixture buys pooled unit");
            expect(world.step(executor).has_value() && world.step(executor).has_value(), "SAE-10: purchase reaches pool before search");
            const auto before_search = world.record().commands.size();
            const auto wallet = world.ledgers().front().credits;
            expect(world.submit_reinforcement_search({{world.completed_tick(), 1, 1}, {}, t::ReinforcePayload{1, {}}}, {7, 0}).has_value(),
                "SAE-10: submit initial whole-ring search");
            const auto first = world.step(executor);
            expect(static_cast<bool>(first), "SAE-10: whole ring executes in one tick");
            if (!first) continue;
            const auto result = world.reinforcement_search_result(1, 7);
            expect(result.has_value(), "SAE-10: ring result returns to execution service");
            if (!result) continue;
            expect(result->predictions == 0, "SAE-10: ring queries materialize no private prediction samples");
            std::vector<std::string> trace{first.value().state_sha256};
            if (radius == 1250) {
                expect(!result->valid && result->candidates == 10 && result->next_attempt == 21,
                    "SAE-10: blocked radius-1000 ring tests all ten angles in one service and advances to 1500");
                expect(std::none_of(first.value().snapshot->events().begin(), first.value().snapshot->events().end(),
                    [](const auto& event) { return event.kind == t::EventKind::order_rejected
                        || event.kind == t::EventKind::order_accepted; }),
                    "SAE-10: a blocked search does not submit an ordinary command");
                expect(world.record().commands.size() == before_search,
                    "SAE-10: a blocked search is not replay-recorded");
                expect(world.ledgers().front().credits == wallet
                    && world.ledgers().front().pool == std::vector<t::TypeId>{1},
                    "SAE-10: a blocked search consumes neither credits nor its pooled unit");
                auto blocked = world.reinforcement_point(1, 1, result->position);
                expect(blocked && !blocked.value(), "WR-22: the shared placement predicate rejects the blocked ring point");
                expect(first.value().reinforcement_rejections_by_check[1] >= 10,
                    "SAE-10: every prevention-blocked angle gets a placement verdict");
                expect(world.submit_reinforcement_search({{world.completed_tick(), 1, 2}, {}, t::ReinforcePayload{1, {}}}, {7, result->next_attempt}).has_value(),
                    "SAE-10: next service submits next ring");
                const auto second = world.step(executor);
                expect(second.has_value(), "SAE-10: next radius executes");
                if (!second) continue;
                const auto free = world.reinforcement_search_result(1, 7);
                expect(free && free->valid && free->candidates == 1 && free->position == *ai::reinforcement_candidate({}, 21),
                    "SAE-10: radius 1500 restarts at reverse facing and admits promptly");
                trace.push_back(second.value().state_sha256);
            } else {
                expect(result->valid && result->candidates == 2 && result->position == *ai::reinforcement_candidate({}, 12),
                    "SAE-10: prevention overlap skips requested/500 points and static first-angle blocker selects second angle at 1000");
                expect(first.value().reinforcement_collision_queries >= 2,
                    "SAE-10: shared collision views check the ring and ordinary command admission");
            }
            const auto replay = world.record();
            const auto bytes = t::write_replay(replay);
            expect(bytes.has_value(), "SAE-10: resolved command uses the existing replay format");
            if (bytes) {
                const auto decoded = t::parse_replay(bytes.value());
                expect(decoded && decoded.value() == replay, "SAE-10: resolved ordinary replay round-trips without search metadata");
            }
            expect(std::holds_alternative<t::ReinforcePayload>(replay.commands.back().payload),
                "SAE-10: record contains the ordinary resolved reinforcement");
            auto replayed = t::TacticalSession::create(setup, {}, {}, motion, {}, {}, {}, {}, economy);
            expect(replayed.has_value(), "SAE-10: replay fixture starts");
            if (replayed) {
                for (const auto& command : replay.commands) expect(replayed.value().submit(command).has_value(), "SAE-10: resolved commands replay");
                for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) expect(replayed.value().step(executor).has_value(), "SAE-10: ordinary replay advances");
                expect(replayed.value().snapshot()->canonical_bytes() == world.snapshot()->canonical_bytes(),
                    "SAE-10: ordinary resolved command replay reproduces the searched world");
            }
            if (workers == 1) baseline = trace;
            else expect(trace == baseline, "SAE-10: ring search and world hashes agree on 1/2/4/8 workers");
            expect(world.submit_reinforcement_search({{world.completed_tick(), 1, 10}, {}, t::ReinforcePayload{1, {}}},
                {9, 21}).has_value(), "SAE-10: no-pool search uses ordinary admission");
            const auto empty_pool = world.step(executor);
            const auto held = world.reinforcement_search_result(1, 9);
            expect(empty_pool && held && held->candidates == 0 && held->next_attempt == 21
                && std::none_of(empty_pool.value().snapshot->events().begin(), empty_pool.value().snapshot->events().end(),
                    [](const auto& event) { return event.kind == t::EventKind::order_rejected
                        || event.kind == t::EventKind::order_accepted; }),
                "SAE-03/10: absent pool entry does no ring work and retains its radius");
        }
    }
}


void reinforcement_gravity_well() {
    namespace t = eawr::sim::tactical;
    namespace m = eawr::sim::math;
    const auto q = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    const auto decimal = [](std::string_view value) { return m::Fixed::from_decimal(value).value(); };
    // SAE-10: two prevention-blocked points from the lone-squadron economy probe.
    // A synthetic neutral well at the origin uses the authored 2200-unit prevention radius.
    const std::array<m::Vec3, 2> points{{{decimal("-795.585"), decimal("-427.722"), {}},
        {decimal("-600.219"), decimal("-887.974"), {}}}};
    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        std::vector<std::string> trace;
        for (const auto& requested : points) {
            t::TacticalSetup setup;
            setup.players = {{1, 1, 100, 1}, {2, 2, 200, 1}};
            setup.units = {{1, 10, 1, {q(4000), {}, {}}}, {2, 20, 2}};
            t::EconomyRules economy;
            economy.players = {{1, q(1000), 20}, {2, {}, 20}};
            economy.menus = {{10, 100, {{1, t::BuildKind::unit, t::BuildQueue::units, q(1), 1, 1, 1, true}}}};
            economy.prevention = {{20, q(2200)}};
            auto made = t::TacticalSession::create(setup, {}, {}, {}, {}, {}, {}, {}, economy);
            expect(made.has_value(), "SAE-10: blocked gravity-well fixture starts");
            if (!made) continue;
            auto& world = made.value();
            eawr::platform::ThreadWorkerAdapter executor(workers);
            expect(world.submit({{0, 1, 0}, {1}, t::BuyPayload{1}}).has_value(), "SAE-10: gravity fixture purchases its pool entry");
            expect(world.step(executor).has_value() && world.step(executor).has_value(), "SAE-10: gravity purchase reaches pool before search");
            auto host = ai::make_tactical_host();
            host->world = &world;
            host->snapshot = world.snapshot();
            host->view = foc::detail::build_view(world, *host->snapshot);
            ai::Engine engine(host, {}, {});
            auto& player = ai::EngineContractAccess::add_player(engine, 1);
            ai::EngineContractAccess::seed_reinforcements(engine, player, 1, true);
            ai::EngineContractAccess::reinforce_at(engine, requested);
            const auto block_token = ai::block_id(ai::first_plan_instance + 1, 17);
            std::uint32_t attempts = 0;
            for (std::int64_t service = 1; service <= 4 && world.arrivals().empty(); ++service) {
                const auto& commands = ai::EngineContractAccess::reinforce_service(engine, player, service);
                expect(commands.size() == 1 && commands.front().arguments.size() == 7,
                    "SAE-10: AI emits one ring request for the blocked pool entry");
                if (commands.empty()) break;
                const auto translated = foc::tactical_ai_detail::translate_order(commands.front());
                expect(translated && translated.value().reinforcement_search
                    && translated.value().reinforcement_search->token == block_token,
                    "SAE-10: command translation preserves the full plan block token");
                if (!translated || !translated.value().reinforcement_search) break;
                const auto tick = world.completed_tick();
                expect(world.submit_reinforcement_search({{tick, 1, static_cast<std::uint64_t>(service)}, {},
                    translated.value().payload}, *translated.value().reinforcement_search).has_value(),
                    "SAE-10: gravity request reaches ordinary command path");
                const auto stepped = world.step(executor);
                expect(stepped.has_value(), "SAE-10: gravity ring advances");
                if (!stepped) break;
                const auto result = world.reinforcement_search_result(1, block_token);
                expect(result && result->candidates <= 10 && result->predictions == 0,
                    "SAE-10: gravity search remains bounded per service with no private predictions");
                if (result) attempts += result->candidates;
                host->snapshot = stepped.value().snapshot;
                host->view = foc::detail::build_view(world, *host->snapshot);
                trace.push_back(stepped.value().state_sha256);
            }
            expect(!world.arrivals().empty() && attempts <= 40,
                "SAE-10: prevention-blocked gravity-well request reinforces within four services");
            for (const auto& command : world.record().commands) {
                if (const auto* reinforce = std::get_if<t::ReinforcePayload>(&command.payload)) {
                    expect(reinforce->position != requested, "SAE-10: blocked gravity request never retries the requested point");
                }
            }
        }
        if (workers == 1) baseline = trace;
        else expect(trace == baseline, "SAE-10: blocked gravity search agrees across 1/2/4/8 workers");
    }
}


void reinforcement_fog_persistence() {
    namespace t = eawr::sim::tactical;
    namespace m = eawr::sim::math;
    const auto q = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    t::TacticalSetup setup;
    setup.players = {{1, 1, 100, 1}};
    setup.units = {{1, 10, 1}};
    t::EconomyRules economy;
    economy.players = {{1, q(1000), 20}};
    economy.menus = {{10, 100, {{1, t::BuildKind::unit, t::BuildQueue::units, q(1), 1, 1, 1, true}}}};
    const t::FogRules fog{q(-12000), q(12000), q(1000), 24, 24};
    auto made = t::TacticalSession::create(setup, {}, {}, {}, fog, {}, {}, {}, economy);
    expect(made.has_value(), "SAE-10: persistent fog fixture starts");
    if (!made) return;
    auto& world = made.value();
    eawr::platform::ThreadWorkerAdapter executor(4);
    expect(world.submit({{0, 1, 0}, {1}, t::BuyPayload{1}}).has_value(), "SAE-10: fog fixture buys its pool entry");
    expect(world.step(executor).has_value() && world.step(executor).has_value(), "SAE-10: fog purchase reaches pool before search");
    std::uint32_t attempt = 0;
    std::uint32_t candidates = 0;
    for (std::uint64_t service = 1; service <= 24; ++service) {
        expect(world.submit_reinforcement_search({{world.completed_tick(), 1, service}, {}, t::ReinforcePayload{1, {}}},
            {8, attempt}).has_value(), "SAE-10: persistent fog submits the next ring");
        expect(world.step(executor).has_value(), "SAE-10: fogged ring executes");
        const auto result = world.reinforcement_search_result(1, 8);
        expect(result && !result->valid && result->candidates == (service == 1 ? 1U : 10U),
            "SAE-10: radius zero checks once; subsequent fogged rings each check ten points");
        if (!result) break;
        attempt = result->next_attempt;
        candidates += result->candidates;
    }
    expect(candidates == 231 && attempt == 231 && world.ledgers().front().pool.size() == 1,
        "SAE-10: failed fog search passes the former distance cutoff and retains the pool entry");
}


// WST-16 (#1905): the AI's queries are stealth-blind, as in the debug build. A real session cloaks
// player 1's frigate; player 2's production nearest query and goal matcher still find it from the
// published view, for an AI and a human requester alike, and only the attack order on it is
// refused (WST-11).
void stealth_blind_queries() {
    namespace t = eawr::sim::tactical;
    namespace math = eawr::sim::math;
    const auto q = [](std::int64_t value) { return math::Fixed::from_integer(value).value(); };
    const auto at = [&](std::int64_t x) { return math::Vec3{q(x), {}, {}}; };
    constexpr t::TypeId frigate = 1, corvette = 2;
    for (const bool requester_ai : {true, false}) for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        t::TacticalSetup start;
        start.seed = 1905;
        start.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 2, t::player_flag_commandable}};
        start.units = {{1, frigate, 1, at(0), math::identity_quat(), {}}, {2, corvette, 2, at(300), math::identity_quat(), {}}};
        t::DurabilityTable health;
        health.rules = {math::Fixed::from_raw(math::Fixed::scale / 5), math::Fixed::from_raw(math::Fixed::scale * 2 / 5),
            math::Fixed::from_raw(math::Fixed::scale / 3)};
        health.profiles = {{frigate, q(1000), q(1), false, {}}, {corvette, q(1000), q(1), false, {}}};
        t::CombatProfile cloaked; cloaked.type_id = frigate; cloaked.max_attack_distance = q(700);
        cloaked.collision = t::CollisionBox{math::Vec3{q(-10), q(-10), q(-10)}, math::Vec3{q(10), q(10), q(10)}};
        t::CombatProfile hunter = cloaked; hunter.type_id = corvette;
        t::CombatTable combat; combat.profiles = {cloaked, hunter};
        t::AbilityProfile cloak;
        cloak.kind = t::AbilityKind::stealth; cloak.expiration_frames = 300; cloak.recharge_frames = 90;
        cloak.gui_activated_ability_name = "Stealth_Probe";
        t::SpecialAbilityProfile handler;
        handler.name = "Stealth_Probe"; handler.kind = t::SpecialAbilityKind::stealth;
        handler.style = t::SpecialActivationStyle::user_input;
        handler.service_interval = t::special_service_interval(t::SpecialAbilityKind::stealth);
        t::UnitAbilityProfile cloaker{frigate, {cloak}, false};
        cloaker.special = {handler};
        t::AbilityTable abilities; abilities.profiles = {cloaker};
        const std::vector<t::SensorProfile> sensors{{frigate, q(2000)}, {corvette, q(2000)}};
        auto made = t::TacticalSession::create(start, sensors, health, {}, std::nullopt, combat, {}, abilities);
        expect(static_cast<bool>(made), "WST-16: stealth fixture starts");
        if (!made) { std::cerr << made.error().message << '\n'; return; }
        auto& session = made.value();
        expect(session.submit({{0, 1, 0}, {1}, t::AbilityPayload{t::AbilityKind::stealth, t::AbilityAction::activate}}).has_value(),
            "WST-16: the cloak command submits");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        // WST-09: hidden once more than 30 frames passed since the switch-on (detection frame 0).
        for (int frame = 0; frame < 40; ++frame) expect(session.step(executor).has_value(), "WST-16: fixture steps");
        auto host = ai::make_tactical_host();
        foc::AiType ship;
        ship.type_id = frigate; ship.name = "PROBE_FRIGATE"; ship.category_bits = 2;
        ship.combat_power = ai::real(1000); ship.max_attack_distance = ai::real(500); ship.locomotor = true;
        ship.unit_ai = true; // FH-20: only UNIT_AI objects are on the list Find_Nearest searches
        auto gun = ship; gun.type_id = corvette; gun.name = "PROBE_CORVETTE";
        host->setup.content.types = {ship, gun};
        host->setup.content.categories.emplace("CORVETTE", 2);
        host->setup.players = {foc::AiPlayer{1, "REBEL", false, false, ""}, foc::AiPlayer{2, "EMPIRE", false, requester_ai, ""}};
        for (const auto& type : host->setup.content.types) {
            host->types.emplace(type.type_id, &type);
            host->types_by_name.emplace(type.name, &type);
        }
        for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
        host->world = &session;
        host->snapshot = session.snapshot();
        host->view = foc::detail::build_view(session, *host->snapshot);
        const auto instances = host->snapshot->instances();
        const auto self = std::find_if(instances.begin(), instances.end(), [](const auto& item) { return item.entity_id == 1; });
        const auto* viewed = host->view->find(1);
        expect(self != instances.end() && self->stealth_invisible && viewed != nullptr
            && !foc::detail::object_fogged(*host->view, *viewed, 2, false),
            "WST-16: the cloaked frigate is stealth-invisible yet unfogged in the AI's published view");
        auth::ModuleManifest manifest;
        expect(manifest.add("NEAR.LUA",
            "function Check(source) Record(Find_Nearest(source, \"Corvette\", source.Get_Owner(), false)) end\n").has_value(),
            "WST-16: nearest fixture loads");
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) { expect(false, "WST-16: nearest scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
        foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
        expect(scripts.value().register_binding("Record", [](auth::BindingContext& context, const auth::ValueList& args) {
            context.issue_command("nearest", args);
            return eawr::core::Result<auth::ValueList>::success({});
        }).has_value(), "WST-16: nearest recorder registers");
        expect(errors.empty() && scripts.value().create_instance(1, "NEAR.LUA").has_value(), "WST-16: nearest instance starts");
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, 1, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
        event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 2}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "WST-16: nearest query submits");
        const auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.empty() && report.value().commands.size() == 1,
            "WST-16: production nearest query runs");
        if (report && report.value().commands.size() == 1) {
            const auto& args = report.value().commands.front().arguments;
            const auto* found = args.empty() ? nullptr : std::get_if<auth::Handle>(&args.front().data);
            expect(found != nullptr && found->id == 1, "WST-16: Find_Nearest still returns the cloaked enemy");
        }
        ai::Engine engine(host, {}, {});
        ai::Target target; target.object = 1;
        expect(ai::EngineContractAccess::matches(engine, 2, {"ENEMY_UNIT"}, target),
            "WST-16: the goal matcher still admits the cloaked enemy");
        expect(session.submit({{session.completed_tick(), 2, 0}, {2}, t::AttackPayload{1}}).has_value(),
            "WST-16: the attack order submits");
        const auto stepped = session.step(executor);
        bool hidden = false;
        if (stepped) for (const auto& item : stepped.value().snapshot->events())
            hidden = hidden || (item.kind == t::EventKind::order_rejected && item.reason == t::RejectReason::target_hidden && item.unit == 2);
        expect(hidden, "WST-11/16: only the attack order on the cloaked enemy is refused");
    }
}


// #1891 (AB-44): the AI's ability verb takes every modelled ability kind and every action, so a
// script's MISSILE_SHIELD and SENSOR_JAMMING (and ION_CANNON_SHOT's command) reach the session;
// unmodelled kinds and out-of-range actions stay malformed.
void ai_ability_bound() {
    namespace math = eawr::sim::math;
    const auto command = [](const std::int64_t unit, const std::int64_t kind, const std::int64_t action) {
        auth::ScriptCommand result;
        result.issuer = 1;
        result.verb = std::string(foc::verb_ability);
        result.arguments = {foc::detail::number(Real(1)), foc::detail::handle(foc::handle_game_object, static_cast<std::uint64_t>(unit)),
            foc::detail::number(Real(static_cast<int>(kind))), foc::detail::number(Real(static_cast<int>(action)))};
        return result;
    };
    for (const auto kind : {tactical::AbilityKind::defend, tactical::AbilityKind::spoiler_lock,
             tactical::AbilityKind::ion_cannon_shot, tactical::AbilityKind::hunt, tactical::AbilityKind::missile_shield,
             tactical::AbilityKind::sensor_jamming, tactical::AbilityKind::laser_defense, tactical::AbilityKind::leech_shields}) {
        for (const auto action : {tactical::AbilityAction::activate, tactical::AbilityAction::autofire_off}) {
            const auto order = foc::tactical_ai_detail::translate_order(command(1, static_cast<std::int64_t>(kind),
                static_cast<std::int64_t>(action)));
            const auto* payload = order ? std::get_if<tactical::AbilityPayload>(&order.value().payload) : nullptr;
            expect(payload != nullptr && payload->ability == kind && payload->action == action,
                "#1891: the AI ability verb carries kind " + std::to_string(static_cast<int>(kind)));
        }
    }
    auto targeted = command(1, 23, 1);
    targeted.arguments.push_back(foc::detail::handle(foc::handle_game_object, 2));
    const auto translated = foc::tactical_ai_detail::translate_order(targeted);
    const auto* payload = translated ? std::get_if<tactical::AbilityPayload>(&translated.value().payload) : nullptr;
    expect(payload && payload->ability == tactical::AbilityKind::leech_shields && payload->target == 2,
        "WLS-04: the hosted AI command carries the shield-leech object target");
    targeted.arguments.back() = foc::detail::number(Real(2));
    expect(!foc::tactical_ai_detail::translate_order(targeted), "WLS-04: a numeric target is malformed");
    for (const auto& [kind, action] : std::vector<std::pair<std::int64_t, std::int64_t>>{
             {0, 1}, {255, 1}, {256, 1}, {-1, 1}, {15, 0}, {15, 5}}) {
        expect(!foc::tactical_ai_detail::translate_order(command(1, kind, action)),
            "#1891: an unmodelled kind or an out-of-range action stays malformed");
    }
    const auto q = [](const std::int64_t value) { return math::Fixed::from_integer(value).value(); };
    tactical::AbilityProfile shield;
    shield.kind = tactical::AbilityKind::missile_shield;
    shield.effective_radius = q(100);
    shield.expiration_frames = 300;
    tactical::AbilityProfile jammer = shield;
    jammer.kind = tactical::AbilityKind::sensor_jamming;
    tactical::AbilityTable abilities;
    abilities.profiles = {{11, {shield}}, {12, {jammer}}};
    tactical::CombatTable combat;
    for (const tactical::TypeId type : {11U, 12U}) {
        tactical::CombatProfile profile;
        profile.type_id = type;
        combat.profiles.push_back(profile);
    }
    tactical::TacticalSetup setup;
    setup.seed = 1891;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    setup.units = {{1, 11, 1, {}, math::identity_quat(), {}}, {2, 12, 1, {q(500), {}, {}}, math::identity_quat(), {}}};
    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto made = tactical::TacticalSession::create(setup, {}, {}, {}, std::nullopt, combat, {}, abilities);
        expect(made.has_value(), "#1891: projectile defence fixture starts");
        if (!made) continue;
        auto& world = made.value();
        std::uint64_t sequence = 0;
        for (const auto& [unit, kind] : std::vector<std::pair<std::int64_t, tactical::AbilityKind>>{
                 {1, tactical::AbilityKind::missile_shield}, {2, tactical::AbilityKind::sensor_jamming}}) {
            const auto order = foc::tactical_ai_detail::translate_order(command(unit, static_cast<std::int64_t>(kind),
                static_cast<std::int64_t>(tactical::AbilityAction::activate)));
            expect(static_cast<bool>(order), "#1891: the AI's projectile defence request translates");
            if (order) expect(world.submit({{0, order.value().issuer, sequence++}, order.value().units, order.value().payload}).has_value(),
                "#1891: the AI's projectile defence request submits");
        }
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (int frame = 0; frame < 3; ++frame) {
            const auto stepped = world.step(executor);
            expect(stepped.has_value(), "#1891: projectile defence fixture steps");
            if (stepped) hashes.push_back(stepped.value().state_sha256);
        }
        const auto shielded = world.ability_state(1);
        const auto jamming = world.ability_state(2);
        expect(shielded && shielded->slots[0].active && jamming && jamming->slots[0].active,
            "#1891: MISSILE_SHIELD and SENSOR_JAMMING switched by the AI are on in the session");
        if (baseline.empty()) baseline = hashes;
        else expect(hashes == baseline, "#1891: AI-switched defences hash alike at 1/2/4/8 workers");
    }
}


void reinforcement_population_wait() {
    namespace t = eawr::sim::tactical;
    namespace m = eawr::sim::math;
    const auto q = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    t::TacticalSetup setup;
    setup.players = {{1, 1, 100, 1}};
    setup.units = {{1, 10, 1}};
    t::EconomyRules economy;
    economy.players = {{1, q(1000), 1}};
    economy.menus = {{10, 100, {{1, t::BuildKind::unit, t::BuildQueue::units, q(1), 1, 1, 1, true}}}};
    auto made = t::TacticalSession::create(setup, {}, {}, {}, {}, {}, {}, {}, economy);
    expect(made.has_value(), "SAE-10: population wait fixture starts");
    if (!made) return;
    auto& world = made.value();
    eawr::platform::ThreadWorkerAdapter executor(2);
    expect(world.submit({{0, 1, 0}, {1}, t::BuyPayload{1}}).has_value(), "SAE-10: buy first pool entry");
    expect(world.submit({{0, 1, 1}, {1}, t::BuyPayload{1}}).has_value(), "SAE-10: buy second pool entry");
    expect(world.step(executor).has_value() && world.step(executor).has_value(), "SAE-10: both pool entries complete");
    expect(world.submit({{2, 1, 2}, {}, t::ReinforcePayload{1, {q(3000), {}, {}}}}).has_value(),
        "SAE-10: reinforce first unit to fill population");
    expect(world.step(executor).has_value(), "SAE-10: population fills");
    expect(world.submit_reinforcement_search({{3, 1, 3}, {}, t::ReinforcePayload{1, {}}}, {10, 21}).has_value(),
        "SAE-10: search waits for population room");
    const auto waiting = world.step(executor);
    const auto result = world.reinforcement_search_result(1, 10);
    expect(waiting && result && result->candidates == 0 && result->next_attempt == 21
        && world.ledgers().front().pool.size() == 1
        && std::none_of(waiting.value().snapshot->events().begin(), waiting.value().snapshot->events().end(),
            [](const auto& event) { return event.kind == t::EventKind::order_rejected
                || event.kind == t::EventKind::order_accepted; }),
        "SAE-03/10: no population room preserves the pool and current ring without placement work");
}

// #1173: a player turn or a script only reads the producers; asking before the barrier prepared them is an error, never
// a fill behind a const read.
void unprepared_producers() {
    const auto whole = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 100, 1}};
    setup.units = {{1, 10, 1}};
    tactical::EconomyRules rules;
    rules.players = {{1, whole(1000), 20}};
    rules.menus = {{10, 100, {{50, tactical::BuildKind::unit, tactical::BuildQueue::units, whole(100), 30, 30, 1, true}}}};
    auto made = tactical::TacticalSession::create(setup, {}, {}, {}, {}, {}, {}, {}, rules);
    if (!made) { expect(false, "#1173: producer fixture starts"); return; }
    auto host = ai::make_tactical_host();
    foc::AiType station;
    station.type_id = 10; station.star_base = true;
    host->types.emplace(10, &station);
    host->world = &made.value();
    host->snapshot = made.value().snapshot();
    host->view = foc::detail::build_view(made.value(), *host->snapshot);
    ai::Engine engine(host, {}, {});
    bool refused = false;
    try { static_cast<void>(engine.producer(1, 50)); } catch (const std::logic_error&) { refused = true; }
    expect(refused && engine.producer_work().entities == 0 && engine.input_counts().producer_prepasses == 0,
        "#1173: a lookup before the barrier's preparation is refused and prepares nothing");
    ai::EngineContractAccess::prepare_producers(engine);
    expect(engine.producer(1, 50) == 1 && engine.producer(1, 50) == 1 && engine.producer_work().candidates == 2
        && engine.input_counts().producer_prepasses == 1, "#1173: prepared lookups only read");
}

} // namespace foc_contract
