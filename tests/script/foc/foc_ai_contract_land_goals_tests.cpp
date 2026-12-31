// The land goal tokens (PE-20a, PE-21a, PE-22a) and the reinforcement-point goal targets (GS-11a) of
// docs/behaviour/foc-tactical-ai.md, on a synthetic land host; and the stock land goal equations of the selected player's
// data on a stock capture-control start (WLAI-13 to WLAI-18 of docs/behaviour/walks/land-ai.md).

#include "foc_ai_contract_fixtures.hpp"
#include "tactical_ai_world.hpp"
#include "tactical_ai_internal.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/script/numeric/decimal.hpp"
#include "eawr/skirmish/ai.hpp"
#include "eawr/skirmish/setup.hpp"
#include "eawr/skirmish/land_content.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../../support/env.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace foc_contract {

namespace {

constexpr tactical::TypeId point_type = 20, pad_type = 21, structure_type = 22, trooper_type = 23;

template<class T> T take(eawr::core::Result<T> value) {
    if (!value) throw std::runtime_error(value.error().code + ": " + value.error().message);
    if constexpr (!std::is_void_v<T>) return std::move(value).value();
}

// Player 1 holds a reinforcement point (20), three ground structures (22) and an infantry trooper (23); player 2 holds the
// fixture's ship (10), a build pad (21) and three ground structures. Land domain, 2000 x 2000.
struct LandWorld : World {
    LandWorld() {
        host->setup.domain = tactical::BattleDomain::land;
        foc::AiType point;
        point.type_id = point_type; point.name = "REINFORCEMENT_POINT"; point.capture_point = true; point.reinforcement_point = true;
        foc::AiType pad;
        pad.type_id = pad_type; pad.name = "PAD"; pad.build_pad = true;
        foc::AiType structure;
        structure.type_id = structure_type; structure.name = "GROUND_STRUCTURE"; structure.unit_ai = true;
        structure.ground_structure = true; structure.category_bits = 4; structure.combat_power = ai::real(100);
        foc::AiType trooper;
        trooper.type_id = trooper_type; trooper.name = "TROOPER"; trooper.unit_ai = true; trooper.locomotor = true;
        trooper.category_bits = 1; trooper.combat_power = ai::real(300);
        for (auto* type : {&point, &pad, &structure, &trooper}) host->setup.content.types.push_back(*type);
        host->setup.content.categories.emplace("STRUCTURE", 4);
        host->setup.content.population_capacities.emplace(point_type, 7);
        host->types.clear(); host->types_by_name.clear();
        for (const foc::AiType& entry : host->setup.content.types) {
            host->types.emplace(entry.type_id, &entry);
            host->types_by_name.emplace(entry.name, &entry);
        }
        const auto add = [&](sim::EntityId id, tactical::TypeId type, tactical::PlayerId owner, std::int64_t x) {
            ai::ViewUnit unit;
            unit.id = id; unit.type = type; unit.owner = owner; unit.visible_to = 3;
            unit.position = {eawr::sim::math::Fixed::from_integer(x).value(), {}, {}};
            view->units.push_back(unit);
        };
        add(20, point_type, 1, -500);
        add(21, pad_type, 2, 500);
        add(22, structure_type, 1, -600); add(23, structure_type, 1, -650); add(24, structure_type, 1, -700);
        add(25, structure_type, 2, 600); add(26, structure_type, 2, 650); add(27, structure_type, 2, 700);
        add(28, trooper_type, 1, -400);
    }
};

ai::AiData equations(const std::string& body) {
    const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return {}; };
    ai::AiData data;
    data.equations = ai::EquationSet::parse({{"land.xml", "<Root>" + body + "</Root>"}}, converters).value();
    return data;
}

const std::string land_tokens =
    "<Control>Game.IsLandControlGame</Control>"
    "<Setup>Game.IsSetupPhase</Setup>"
    "<Capacity>Variable_Target.AdditionalPopulationCapacity</Capacity>"
    "<Landed>Variable_Self.LandedForceUnnormalized</Landed>"
    "<Friendly>Variable_Self.FriendlyForceUnnormalized</Friendly>"
    "<LandedStructures>Variable_Self.LandedForceUnnormalized {Parameter_Category = 4}</LandedStructures>"
    "<FriendlyStructures>Variable_Self.FriendlyForceUnnormalized {Parameter_Category = 4}</FriendlyStructures>"
    "<EnemyLanded>Variable_Enemy.LandedForceUnnormalized</EnemyLanded>"
    "<Base>Variable_Self.BaseLevel</Base>"
    "<MayLose>(Variable_Self.HasUnit {Parameter_Type = \"Reinforcement_Point\"} == 0) * Game.IsLandControlGame</MayLose>"
    "<Hold>20.0 * Game.IsLandControlGame + 5.0 * Game.IsCampaignGame * Variable_Self.IsDefender * Variable_Target.AdditionalPopulationCapacity</Hold>";

struct LandEngine {
    LandWorld world;
    std::unique_ptr<ai::Engine> engine;
    explicit LandEngine(const std::string& body = land_tokens) {
        engine = std::make_unique<ai::Engine>(world.host, equations(body), std::vector<ai::PlanDef>{});
        world.host->engine = engine.get();
        for (const tactical::PlayerId id : {1U, 2U}) {
            auto& player = ai::EngineContractAccess::add_player(*engine, id);
            player.enemy_chosen = true;
            player.enemy = 3 - id;
        }
        ai::EngineContractAccess::grid(*engine).partition({-1000, 1000, 1000, -1000}, 5, 5, engine->data().constants);
        ai::EngineContractAccess::grid(*engine).service(*world.view, *world.host, 0);
    }
    std::optional<Real> eval(std::string_view name, tactical::PlayerId player, const ai::Target* target = nullptr) const {
        return engine->evaluate(name, player, target);
    }
};

ai::Target object_target(std::uint64_t id, sim::EntityId object) {
    ai::Target target; target.id = id; target.object = object; target.name = "OBJECT_" + std::to_string(object);
    return target;
}

void land_control_game() {
    LandEngine skirmish;
    skirmish.world.host->setup.perception.campaign_game = false;
    expect(skirmish.eval("Control", 1) == ai::real(0), "PE-20a: a land skirmish without control point domination is no control game");
    expect(skirmish.eval("Setup", 1) == ai::real(0), "PE-20a: IsSetupPhase is available and 0 (no hosted battle has a setup phase)");
    const auto point = object_target(1, 20);
    expect(skirmish.eval("Hold", 1, &point) == ai::real(0), "WLAI-15: Should_Hold_Position's control term is 0 outside a control game");
    skirmish.world.host->setup.perception.land_control_game = true;
    expect(skirmish.eval("Control", 1) == ai::real(1), "PE-20a: the capture-control-points game reads 1");
    expect(skirmish.eval("Hold", 1, &point) == ai::real(20), "WLAI-15: Should_Hold_Position's control term is 20 in a control game");
    expect(skirmish.eval("MayLose", 1) == ai::real(0), "WLAI-18: a player that holds a reinforcement point may not lose the control game");
    expect(skirmish.eval("MayLose", 2) == ai::real(1), "WLAI-18: a player without a reinforcement point may lose the control game");
}

void population_capacity() {
    LandEngine land;
    const auto point = object_target(1, 20);
    const auto pad = object_target(2, 21);
    expect(land.eval("Capacity", 1, &point) == ai::real(7), "PE-22a: a target reads its type's authored Additional_Population_Capacity");
    expect(land.eval("Capacity", 1, &pad) == ai::real(0), "PE-22a: a type the rules give no capacity reads 0");
    land.world.host->setup.perception.campaign_game = true;
    land.world.host->setup.perception.campaign_defender = 1;
    expect(land.eval("Hold", 1, &point) == ai::real(35), "WLAI-15: a campaign defender's Should_Hold_Position weighs the target's capacity");
    expect(land.eval("Hold", 2, &point) == ai::real(0), "WLAI-15: the campaign attacker's capacity term is 0");
}

void landed_force() {
    LandEngine land;
    const auto landed = land.eval("Landed", 1);
    expect(landed.has_value() && landed == land.eval("Friendly", 1),
        "PE-21a: a land player's LandedForceUnnormalized is its side force (the landing-transport seam adds 0)");
    expect(landed == ai::real(600), "PE-21a: the side force sums the grid's companies (three structures and a trooper)");
    expect(land.eval("LandedStructures", 1) == land.eval("FriendlyStructures", 1) && land.eval("LandedStructures", 1) == ai::real(300),
        "PE-21a: a category narrows the landed force as it narrows the friendly force");
    expect(land.eval("EnemyLanded", 1) == land.eval("Landed", 2), "PE-21a: Variable_Enemy reads the enemy's landed force");
    land.world.host->setup.domain = tactical::BattleDomain::space;
    expect(!land.eval("Landed", 1).has_value(), "PE-21a: LandedForceUnnormalized stays unavailable in space");
}

void base_level() {
    LandEngine land;
    land.world.host->setup.perception.campaign_game = false;
    expect(land.eval("Base", 1) == ai::real(3), "PE-21a: a skirmish land BaseLevel counts the player's own ground structures");
    for (sim::EntityId id = 30; id < 34; ++id) {
        ai::ViewUnit unit = land.world.view->units.back();
        unit.id = id; unit.type = structure_type; unit.owner = 1;
        land.world.view->units.push_back(unit);
    }
    ai::EngineContractAccess::grid(*land.engine).service(*land.world.view, *land.world.host, 1);
    expect(land.eval("Base", 1) == ai::real(5), "PE-21a: a land BaseLevel is at most 5");
    expect(land.eval("Base", 2) == ai::real(3), "PE-21a: another player's ground structures do not count");
    land.world.host->setup.perception.campaign_game = true;
    land.world.host->setup.perception.base_level = 2;
    expect(land.eval("Base", 1) == ai::real(2), "PE-21a: a campaign land BaseLevel is the conflict planet's");
}

void reinforcement_point_targets() {
    LandEngine land;
    const auto point = object_target(1, 20);
    const auto pad = object_target(2, 21);
    const auto structure = object_target(3, 25);
    const auto& engine = *land.engine;
    using Flags = std::set<std::string>;
    expect(ai::EngineContractAccess::matches(engine, 1, Flags{"FRIENDLY_REINFORCEMENT_POINT"}, point),
        "GS-11a: an owned reinforcement point is a friendly reinforcement point target");
    expect(!ai::EngineContractAccess::matches(engine, 1, Flags{"FRIENDLY_STRUCTURE"}, point),
        "GS-11a: a reinforcement point is no structure target");
    expect(ai::EngineContractAccess::matches(engine, 2, Flags{"ENEMY_REINFORCEMENT_POINT"}, point),
        "GS-11a: another player's reinforcement point is an enemy reinforcement point target");
    expect(ai::EngineContractAccess::matches(engine, 1, Flags{"ENEMY_BUILD_PAD"}, pad)
            && !ai::EngineContractAccess::matches(engine, 1, Flags{"ENEMY_REINFORCEMENT_POINT"}, pad),
        "GS-11a: a build pad stays a build pad target");
    expect(ai::EngineContractAccess::matches(engine, 1, Flags{"ENEMY_STRUCTURE"}, structure),
        "GS-11a: an object without a reinforcement radius stays a structure target");
}

// A stock capture-control land start: slot 1 the AI faction under test, slot 2 a human seat of the next lobby faction. The
// pieces stay where they are built: the inputs point at the tables, the land start at both.
struct StockStart {
    eawr::skirmish::Fixture fixture;
    eawr::units::UnitTables tables;
    eawr::skirmish::LandStartInputs inputs;
    eawr::skirmish::LandStart land;
};

std::unique_ptr<StockStart> stock_start(const eawr::vfs::Vfs& files, const eawr::data::Catalog& catalog, const std::string& map,
    const std::string& ai_faction, const std::string& human_faction) {
    namespace sk = eawr::skirmish;
    auto start = std::make_unique<StockStart>();
    auto& fixture = start->fixture;
    fixture.map = map; fixture.seed = 3210;
    fixture.slots = {{1, ai_faction, 0, false, {}}, {2, human_faction, 1, true, {}}};
    fixture.victory_condition = tactical::VictoryCondition::control_point_domination;
    eawr::units::UnitTables empty;
    const auto discovered = sk::read_land_start_inputs(fixture, files, catalog, empty);
    if (!discovered) return nullptr;
    fixture.map_sha256 = discovered.value().common.map_sha256;
    fixture.match = discovered.value().common.match_defaults;
    fixture.match->pre_built_base = true;
    std::set<std::string> requested;
    for (const auto& slot : fixture.slots)
        for (const auto& row : discovered.value().factions)
            if (row.faction == slot.faction) requested.insert(row.forces.begin(), row.forces.end());
    if (requested.empty()) return nullptr;
    eawr::units::LoadInput load;
    load.domain = tactical::BattleDomain::land; load.catalog = &catalog; load.filesystem = &files;
    load.types.assign(requested.begin(), requested.end());
    start->tables = take(eawr::units::load_unit_tables(load));
    for (const auto& company : start->tables.land_companies)
        for (const auto& member : company.members) requested.insert(member.type);
    load.types.assign(requested.begin(), requested.end());
    start->tables = take(eawr::units::load_unit_tables(load));
    auto inputs = sk::read_land_start_inputs(fixture, files, catalog, start->tables);
    if (!inputs) return nullptr;
    start->inputs = std::move(inputs).value();
    const auto gates = take(sk::authored_land_content_inputs(start->tables));
    auto land = sk::build_land_start(fixture, start->inputs, gates);
    if (!land || land.value().start.victory_condition != tactical::VictoryCondition::control_point_domination) return nullptr;
    start->land = std::move(land).value();
    return start;
}

// The goal system of one stock start: its AI setup, the start's world, the authored data of the selected players. Player 1
// is the AI under test, player 2 its enemy.
struct StockGoals {
    std::shared_ptr<ai::Host> host = std::make_shared<ai::Host>();
    std::unique_ptr<tactical::TacticalSession> world;
    std::unique_ptr<ai::Engine> engine;
    std::vector<sim::EntityId> points; // the start's reinforcement points, in view order
    StockGoals(const eawr::vfs::Vfs& files, const StockStart& start) {
        host->setup = eawr::skirmish::land_ai_setup(start.land, start.inputs, start.tables);
        take(eawr::skirmish::enable_goal_system(files, host->setup));
        for (const foc::AiType& type : host->setup.content.types) {
            host->types.emplace(type.type_id, &type);
            host->types_by_name.emplace(type.name, &type);
        }
        for (const foc::AiPlayer& player : host->setup.players) host->players.emplace(player.player, &player);
        world = std::make_unique<tactical::TacticalSession>(take(tactical::TacticalSession::create(start.land.start.setup, start.land.content)));
        host->world = world.get();
        host->snapshot = world->snapshot();
        auto view = std::make_shared<ai::WorldView>(*foc::detail::build_view(*world, *host->snapshot));
        for (const auto& unit : view->units)
            if (const auto* type = host->type(unit.type); type != nullptr && type->reinforcement_point) points.push_back(unit.id);
        // The AI under test holds the first reinforcement point; the rest stay as the start placed them.
        if (!points.empty())
            for (auto& unit : view->units) if (unit.id == points.front()) unit.owner = 1;
        host->view = view;
        host->ai_world = std::make_shared<ai::TacticalWorld>(*host);
        auto data = take(ai::load_ai_data(host->setup.xml, foc::tactical_ai_detail::converters(host)));
        engine = std::make_unique<ai::Engine>(host, std::move(data), std::vector<ai::PlanDef>{});
        host->engine = engine.get();
        for (const tactical::PlayerId id : {1U, 2U}) {
            auto& player = ai::EngineContractAccess::add_player(*engine, id);
            player.enemy_chosen = true;
            player.enemy = 3 - id;
        }
        if (host->setup.bounds)
            ai::EngineContractAccess::grid(*engine).partition(*host->setup.bounds, 8, 8, engine->data().constants);
        ai::EngineContractAccess::grid(*engine).service(*host->view, *host, 0);
    }
    std::optional<Real> eval(std::string_view name, tactical::PlayerId player, const ai::Target* target = nullptr) const {
        return engine->evaluate(name, player, target);
    }
    // The player type's land goal functions in authored order, as the first service builds them (GS-02).
    std::vector<std::pair<std::string, std::string>> land_functions(tactical::PlayerId id) const {
        std::vector<std::pair<std::string, std::string>> out;
        const auto found = host->players.find(id);
        if (found == host->players.end()) return out;
        const auto type = engine->data().players.find(foc::detail::upper(found->second->player_type));
        if (type == engine->data().players.end()) return out;
        for (const auto& set : type->second.function_sets) {
            const auto functions = engine->data().function_sets.find(set);
            if (functions == engine->data().function_sets.end()) continue;
            for (const auto& function : functions->second) {
                const auto goal = engine->data().goals.find(function.goal);
                if (goal != engine->data().goals.end() && goal->second.mode == host->ai_world->goal_mode())
                    out.emplace_back(function.goal, function.function);
            }
        }
        return out;
    }
};

void stock_faction(const eawr::vfs::Vfs& files, const StockStart& start) {
    const std::string label = start.fixture.slots[0].faction + " on " + start.fixture.map + ": ";
    StockGoals goals(files, start);
    expect(goals.host->setup.perception.land_control_game, label + "PE-20a: the control point domination start is a land control game");
    expect(!goals.points.empty(), label + "GS-11a: the start's reinforcement points have AI type rows");
    if (goals.points.empty()) return;
    const auto point = object_target(1, goals.points.front());

    // WLAI-18: May_Lose_Land_Control_Game reads the held reinforcement point by its type name.
    expect(goals.eval("May_Lose_Land_Control_Game", 1) == ai::real(0),
        label + "WLAI-18: the AI that holds a reinforcement point may not lose the control game (HasUnit sees the map object)");
    expect(goals.eval("May_Lose_Land_Control_Game", 2) == ai::real(1),
        label + "WLAI-18: the side without a reinforcement point may lose the control game");
    expect(goals.eval("Allowed_As_Defender_Land", 1) == ai::real(1), label + "WLAI-13: a skirmish side is always allowed as defender");

    // WLAI-15: Should_Hold_Position on the held point: 20 for the control game, plus the refinery term.
    const auto refineries = goals.eval("Num_Refineries", 1);
    const auto hold = goals.eval("Should_Hold_Position", 1, &point);
    expect(hold.has_value(), label + "WLAI-15: Should_Hold_Position is available on land");
    if (refineries && !(ai::real(1) < *refineries))
        expect(hold == ai::real(20), label + "WLAI-15: Should_Hold_Position is 20 in a control game before a second refinery");
    else
        expect(hold && !(*hold < ai::real(20)), label + "WLAI-15: Should_Hold_Position is at least 20 in a control game");
    expect(goals.eval("Should_Secure_Victory_Control_Point", 1, &point) == ai::real(30),
        label + "WLAI-18: securing a victory point the AI need not fear for is worth 30");
    expect(goals.eval("Should_Secure_Victory_Control_Point", 2, &point) == ai::real(60),
        label + "WLAI-18: the side that may lose the control game wants a victory point twice as much");

    // WLAI-15: the escorted secure goal is the plain one times 1.5 wherever the plain one is available.
    for (const sim::EntityId object : goals.points) {
        const auto target = object_target(2, object);
        const auto plain = goals.eval("Need_To_Secure_Contestable_Land", 1, &target);
        const auto escorted = goals.eval("Need_To_Secure_Contestable_Escorted_Land", 1, &target);
        expect(plain.has_value() == escorted.has_value(), label + "WLAI-15: both secure equations read the same tokens");
        if (plain && escorted) expect(*escorted == ai::to_single(*plain * (ai::real(3) / ai::real(2))),
            label + "WLAI-15: Need_To_Secure_Contestable_Escorted_Land is 1.5 times the plain one");
    }

    // A plain skirmish: the control terms fall away.
    goals.host->setup.perception.land_control_game = false;
    expect(goals.eval("May_Lose_Land_Control_Game", 2) == ai::real(0), label + "WLAI-18: outside a control game no side may lose it");
    if (refineries && !(ai::real(1) < *refineries))
        expect(goals.eval("Should_Hold_Position", 1, &point) == ai::real(0),
            label + "WLAI-15: Should_Hold_Position is 0 in a plain skirmish before a second refinery");
    goals.host->setup.perception.land_control_game = true;

    // WLAI-13..18 (GS-02): the land goals in authored order, each with its equation, and their values on the held point.
    const auto functions = goals.land_functions(1);
    expect(!functions.empty(), label + "GS-02: the AI player's function sets name land goals");
    for (const auto& [goal, function] : functions) {
        expect(goals.engine->data().equations.find(function) != nullptr, label + "GS-02: land goal " + goal + " has its equation " + function);
        const auto value = goals.eval(function, 1, &point);
        std::cout << label << goal << " / " << function << " = "
                  << (value ? eawr::script::numeric::decimal::format_lua_number(value->repr) : std::string("unavailable")) << '\n';
    }

    // WTA-46/47: the player type's land adjustment per level, and IsDifficulty reads the lobby level.
    auto& setup_player = *std::find_if(goals.host->setup.players.begin(), goals.host->setup.players.end(),
        [](const foc::AiPlayer& row) { return row.player == 1; });
    const auto* type = &goals.engine->data().players.at(foc::detail::upper(setup_player.player_type));
    const auto easy = ai::resolve_difficulty(goals.engine->data(), type, "EASY");
    const auto normal = ai::resolve_difficulty(goals.engine->data(), type, "NORMAL");
    const auto hard = ai::resolve_difficulty(goals.engine->data(), type, "HARD");
    expect(ai::mode_contrast_multiplier(easy, tactical::BattleDomain::land) < ai::mode_contrast_multiplier(normal, tactical::BattleDomain::land)
            && ai::mode_contrast_multiplier(normal, tactical::BattleDomain::land) < ai::mode_contrast_multiplier(hard, tactical::BattleDomain::land),
        label + "WTA-46: the land contrast rises from Easy to Hard");
    expect(normal.land_goal_cycle_sleep < easy.land_goal_cycle_sleep, label + "WTA-46: Easy sleeps longer between land goal cycles");
    for (const auto level : {tactical::AiLevel::easy, tactical::AiLevel::normal, tactical::AiLevel::hard}) {
        setup_player.difficulty = level;
        const auto want = goals.eval("Want_More_Resource_Structures_Land", 1);
        expect(want == ai::real(1), label + "WLAI-15: Want_More_Resource_Structures_Land is 1 at every level before two refineries");
    }
}

} // namespace

void installed_land_goals() {
    const auto root = eawr::testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) { std::cout << "SKIPPED: no game data\n"; return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(eawr::vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto files = take(eawr::vfs::Vfs::mount(mounts));
    const auto loaded = take(eawr::data::load_catalog(files, eawr::data::Profile::foc));
    const auto maps = take(eawr::skirmish::land_setup_maps(files, loaded.catalog));
    std::vector<std::string> lobby;
    for (const auto& entry : eawr::skirmish::setup_factions(loaded.catalog)) lobby.push_back(entry.name);
    expect(lobby.size() >= 2, "the catalog has two playable lobby factions");
    // Every lobby faction as the AI, each on the first two-player land map (path order) whose control point domination start
    // builds for it.
    for (std::size_t ai_slot = 0; ai_slot < lobby.size(); ++ai_slot) {
        std::unique_ptr<StockStart> start;
        for (const auto& map : maps) {
            if (!map.unavailable.empty() || map.metadata.capacity != 2) continue;
            start = stock_start(files, loaded.catalog, map.path, lobby[ai_slot], lobby[(ai_slot + 1) % lobby.size()]);
            if (start) break;
        }
        expect(start != nullptr, lobby[ai_slot] + ": a stock two-player land map starts a control point domination game");
        if (start) stock_faction(files, *start);
    }
}

void land_goal_contracts() {
    land_control_game();
    population_capacity();
    landed_force();
    base_level();
    reinforcement_point_targets();
}

} // namespace foc_contract
