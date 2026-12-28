#include <variant>
#include "../support/env.hpp"
#include "../support/result.hpp"
#include "../support/temp_dir.hpp"
#include "galactic_support.hpp"
#include "eawr/sim/galactic/income.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/galactic/production.hpp"
#include "eawr/campaign/ai_selection_content.hpp"
#include "eawr/campaign/setup.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/vfs/vfs.hpp"
#include "ability_ruins_support.hpp"
#include "restore_patch.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <iostream>
#include <limits>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

using eawr::testing::take;

namespace {
using namespace galactic_test;
using eawr::sim::math::Fixed;
namespace gc = eawr::sim::galactic;

Fixed f(std::int64_t n) { return take(Fixed::from_integer(n)); }

Fixed d(std::string_view n) { return take(Fixed::from_decimal(n)); }
gc::GalacticSetup setup() {
    gc::SyntheticGalaxyOptions options; options.players = 2; options.planets = 4;
    options.fleets_per_player = 1; options.members_per_fleet = 1; options.debug_commands = true;
    auto s = gc::synthetic_galaxy(options);
    s.rules.fiscal_cycle_frames = 3; s.rules.maximum_fleet_movement_distance = f(10000);
    s.fleet_control = gc::FleetControlSetup{{}, {{1000, false, true, false}}, {}};
    s.player_economy = gc::PlayerEconomySetup{{{1, f(1000), f(10000), 2, 5}, {2, f(1000), f(10000), 2, 5}}};
    s.fiscal = gc::FiscalSetup{f(2500), {{1, true, f(1)}, {2, true, f(1)}}, {}};
    s.production.emplace(); s.production->maximum_human_queue = 5;
    for (gc::PlayerId player = 1; player <= 2; ++player)
        s.production->players.push_back({player, true, false, true, f(100), {}, {}, {}, {}, {}});
    s.income.emplace();
    gc::EconomicType planet; planet.type = 900;
    planet.reductions = {{2000, 1, d("0.2"), false, true}, {2000, 1, d("0.25"), true, true}};
    gc::EconomicType hero; hero.type = 1000; hero.mining = gc::PlanetIncomeAbility{f(2), {}, d("1.5")};
    hero.gambling = gc::GamblingIncomeAbility{d("0.8"), d("-0.2"), d("0.6"), 9};
    hero.reductions = {{2000, 1, d("0.4"), true, false}, {2000, 2, d("0.1"), true, false}};
    s.income->types = {planet, hero}; s.income->sources = {{1, 900, 1, 1, true, true}};
    for (const auto& row : s.planets) {
        s.fiscal->planets.push_back({row.id, f(10)});
        s.income->planets.push_back({row.id, row.id == 1, false, false});
        gc::PlanetProduction p; p.planet = row.id; p.target_owner = row.owner; p.starbase_owner = row.owner;
        p.enabled = true; p.surface_accessible = true; p.ground_slots = 5; p.space_slots = 5; p.maximum_ground_forces = 100;
        gc::ProductionOffer offer; offer.type = 2000; offer.price = f(100); offer.seconds = f(10);
        offer.kind = gc::ProductionKind::structure; offer.affiliated = true; offer.direct_build_allowed = true;
        p.offers.push_back(offer); s.production->planets.push_back(p);
        s.income->offers.push_back({row.id, 2000, f(100), f(10)});
    }
    return s;
}
gc::GameCommand buy(std::uint64_t tick, std::uint64_t sequence) {
    return {{tick, {1}, sequence}, gc::ProductionCommand{1, 2000, gc::ProductionAction::buy, gc::ProductionDomain::ground, 0, {}}};
}
// WGEP-10: exercise authored profiles through live gathering, not only the formula.
void authored_mining_lifecycle(gc::EconomicType profile, bool space_unit,
    Fixed colony_bonus, Fixed ordinary_bonus = {}) {
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto config = setup();
        profile.type = space_unit ? 1000 : 2000;
        config.income->types = {profile}; config.income->sources.clear();
        if (space_unit) config.fleets.resize(1);
        else {
            config.fleets.clear();
            config.production->planets[0].objects = {{60000, 2000, 1, {},
                gc::ProductionDomain::ground, gc::ProductionKind::structure}};
        }
        auto game = take(gc::GalacticSession::create(config));
        const auto actual = [&](std::size_t index) {
            const auto& rows = game.snapshot()->economy_input_generation()->income;
            expect(rows && rows->size() == config.planets.size(), "authored mining publishes all planet totals");
            return rows ? rows->at(index).second : Fixed{};
        };
        const auto colony_total = take(eawr::sim::math::add(f(10), colony_bonus));
        expect(actual(0) == colony_total, "authored mining profile reaches the current mining-colony planet");
        std::vector<std::string> hashes;
        take(game.submit(owner(0, {1}, 1, 1, 2)));
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(actual(0) == f(10), "ownership loss removes the nonplanet source's bonus");
        take(game.submit(owner(1, {1}, 2, 1, 1)));
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(actual(0) == colony_total, "ownership gain restores the same authored source exactly once");
        if (space_unit) {
            take(game.submit(orbit(2, {1}, 3, config.fleets.front().id, 3)));
            hashes.push_back(take(game.step(pool)).state_hash.get());
            expect(actual(0) == f(10) && actual(2) == take(eawr::sim::math::add(f(10), ordinary_bonus)),
                "SpaceUnit mining follows its current planet and destination colony flag");
            const auto retained = game.snapshot();
            const std::vector<eawr::sim::EntityId> losses{config.fleets.front().members.front().id};
            take(game.apply_battle_losses(losses));
            expect(actual(2) == f(10), "destroying the SpaceUnit removes its unique income source");
            expect(retained->economy_input_generation()->income->at(2).second
                == take(eawr::sim::math::add(f(10), ordinary_bonus)), "previous publication retains the former source amount");
            hashes.push_back(take(game.step(pool)).state_hash.get());
        }
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "authored mining ownership and location lifecycle is equal on 1/2/4/8 workers");
    }
}
void mod_space_mining() {
    const auto root = std::filesystem::temp_directory_path() / ("eawr-mod-mining-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{root};
    std::filesystem::create_directories(root / "XML");
    const auto write = [&](std::string_view name, std::string_view text) { std::ofstream(root / "XML" / name) << text; };
    write("GameObjectFiles.xml", "<Game_Object_Files><File>Mod_Income.xml</File></Game_Object_Files>");
    write("HardpointDataFiles.xml", "<Hard_Point_Files/>"); write("FactionFiles.xml", "<Faction_Files/>");
    write("CampaignFiles.xml", "<Campaign_Files/>"); write("SFXEventFiles.xml", "<SFXEvent_Files/>");
    write("TradeRouteFiles.xml", "<Trade_Route_Files/>");
    write("Mod_Income.xml", R"xml(<Types><SpaceUnit Name="Mod_Income_Ship"><Abilities SubObjectList="Yes">
      <Planet_Income_Bonus_Ability Name="Mod_Income"><Percentage_Income_Modifier>0.375</Percentage_Income_Modifier>
      <Absolute_Income_Modifier>1.5</Absolute_Income_Modifier><Additional_Multiplier_On_Mining_Colonies>1.25</Additional_Multiplier_On_Mining_Colonies>
      <Initially_Enabled>Yes</Initially_Enabled><Activation_Style>Galactic_Automatic</Activation_Style>
      </Planet_Income_Bonus_Ability></Abilities></SpaceUnit>
      <SpaceUnit Name="Mod_Inherited_Income"><Variant_Of_Existing_Type>Mod_Income_Ship</Variant_Of_Existing_Type></SpaceUnit></Types>)xml");
    const std::array mounts{eawr::vfs::MountSpec{"mod", root, "data", {}}};
    const auto filesystem = take(eawr::vfs::Vfs::mount(mounts));
    const auto catalog = take(eawr::data::load_catalog(filesystem, eawr::data::Profile::foc));
    const auto economics = eawr::units::galactic_economic_table(catalog.catalog);
    const auto types = eawr::units::galactic_type_table(catalog.catalog);
    for (const auto name : {"Mod_Income_Ship", "Mod_Inherited_Income"}) {
        const auto at = std::find_if(economics.types.begin(), economics.types.end(),
            [name](const auto& row) { return row.name == name; });
        expect(at != economics.types.end() && at->object_class == "SpaceUnit", "mod SpaceUnit and inherited profile load");
        if (at == economics.types.end()) continue;
        const auto profile = take(eawr::campaign::prepare_economic_type(*at, 1000, {}, types, {}));
        authored_mining_lifecycle(profile, true, d("6.5625"), d("5.25"));
    }
}
void math_rules() {
    expect(take(gc::mining_income_bonus(f(100), f(2), {}, false, d("1.5"))) == f(200), "WGEP-10 two is plus 200 percent");
    expect(take(gc::mining_income_bonus(f(100), f(2), f(10), true, d("1.5"))) == f(315), "colony multiplies the whole bonus");
    {   // CGS-16: setup no longer span-limits authored mining values, so every step that consumes them reports overflow as an error, never wraps.
        const auto huge = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
        const auto tiny = Fixed::from_raw(std::numeric_limits<std::int64_t>::min());
        expect(!gc::mining_income_bonus(f(100), huge, {}, false, f(1)), "an extreme percentage overflows the product with an error");
        expect(!gc::mining_income_bonus(huge, f(1), huge, false, f(1)), "an extreme absolute overflows the sum with an error");
        expect(!gc::mining_income_bonus({}, {}, tiny, true, tiny), "an extreme colony multiplier overflows with an error");
        expect(static_cast<bool>(gc::mining_income_bonus(f(100), f(1), f(-70000), true, f(1))), "an upkeep of -70000 computes");
    }
    const std::vector<gc::ProductionReduction> a{{1, 1, d("0.2")}, {2, 2, d("0.1")}};
    const std::vector<gc::ProductionReduction> b{{3, 1, d("0.4")}};
    expect(take(gc::production_reduction_multiplier(a, b, true)) == d("0.5"), "global/local category maximum then sum");
    const std::vector<gc::ProductionReduction> large{{1, 1, f(2)}};
    expect(take(gc::production_reduction_multiplier(large, {}, true)) == take(eawr::sim::math::subtract(f(1), d("0.999999"))), "price clamp only");
    expect(take(gc::production_reduction_multiplier(large, {}, false)) == f(-1), "time remains negative");
    gc::GamblingIncomeAbility gambling{f(1), d("-0.2"), d("0.6"), 900};
    expect(take(gc::gambling_income_sample(f(100), gambling, 0, 32767)) == take(eawr::sim::math::multiply(f(100), d("0.6"))), "signed winning endpoint");
    expect(take(gc::gambling_income_sample(f(100), gambling, 32767, 0)) == take(eawr::sim::math::multiply(f(100), d("-0.2"))), "chance equality loses");
    expect(!gc::gambling_income_sample(f(100), gambling, 32768, 0), "out of range synchronized sample rejected");
}
// WGEP-05/10/11, WGCH-143: live orbital sources can read a ruined planet;
// the ruins action's separate termination of existing sources is unchanged.
// #6680 GIB-01/02: the published breakdown rows name every mechanism and sum to the planet's actual income.
using IncomeLine = gc::PlanetIncomeForecast::Line;
Fixed breakdown_sum(const std::vector<IncomeLine>& rows) {
    Fixed sum;
    for (const auto& row : rows) sum = take(eawr::sim::math::add(sum, row.income));
    return sum;
}
bool has_row(const std::vector<IncomeLine>& rows, IncomeLine::Kind kind) {
    return std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.kind == kind; });
}
// #10028 / WGEP-168: an object authoring several Planet_Income_Bonus_Ability blocks keeps every one as its own income
// source, in authored order; the sources sum and each has its own published row. The blocks below are the Alliance at War
// mining facility (income bonus, then a -5 upkeep) and Zann palace (upkeep, then income bonus) shapes.
void several_mining_blocks_per_object() {
    const auto root = std::filesystem::temp_directory_path() / ("eawr-mod-mining-blocks-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{root};
    std::filesystem::create_directories(root / "XML");
    const auto write = [&](std::string_view name, std::string_view text) { std::ofstream(root / "XML" / name) << text; };
    write("GameObjectFiles.xml", "<Game_Object_Files><File>Mod_Blocks.xml</File></Game_Object_Files>");
    write("HardpointDataFiles.xml", "<Hard_Point_Files/>"); write("FactionFiles.xml", "<Faction_Files/>");
    write("CampaignFiles.xml", "<Campaign_Files/>"); write("SFXEventFiles.xml", "<SFXEvent_Files/>");
    write("TradeRouteFiles.xml", "<Trade_Route_Files/>");
    write("Mod_Blocks.xml", R"xml(<Types>
      <SpecialStructure Name="Mod_Mining_Facility"><Abilities SubObjectList="Yes">
        <Planet_Income_Bonus_Ability Name="Mod_Mining_Income_Bonus">
          <Specific_Mod_Source_Text>TEXT_ECONOMY_MINING_FACILITIES</Specific_Mod_Source_Text>
          <Percentage_Income_Modifier>3</Percentage_Income_Modifier><Absolute_Income_Modifier>0</Absolute_Income_Modifier>
          <Additional_Multiplier_On_Mining_Colonies>2.0</Additional_Multiplier_On_Mining_Colonies>
        </Planet_Income_Bonus_Ability>
        <Planet_Income_Bonus_Ability Name="Mod_Mining_Upkeep">
          <Specific_Mod_Source_Text>TEXT_ECONOMY_GROUND_MINING_FACILITY_UPKEEP</Specific_Mod_Source_Text>
          <Percentage_Income_Modifier>0</Percentage_Income_Modifier><Absolute_Income_Modifier>-5</Absolute_Income_Modifier>
        </Planet_Income_Bonus_Ability>
      </Abilities></SpecialStructure>
      <SpecialStructure Name="Mod_Palace"><Abilities SubObjectList="Yes">
        <Planet_Income_Bonus_Ability Name="Mod_Palace_Upkeep">
          <Percentage_Income_Modifier>0</Percentage_Income_Modifier><Absolute_Income_Modifier>-25</Absolute_Income_Modifier>
        </Planet_Income_Bonus_Ability>
        <Planet_Income_Bonus_Ability Name="Mod_Palace_Income_Bonus">
          <Percentage_Income_Modifier>7</Percentage_Income_Modifier><Absolute_Income_Modifier>0</Absolute_Income_Modifier>
          <Additional_Multiplier_On_Mining_Colonies>1</Additional_Multiplier_On_Mining_Colonies>
        </Planet_Income_Bonus_Ability>
        <Planet_Income_Bonus_Ability Name="Mod_Palace_Upkeep">
          <Percentage_Income_Modifier>0</Percentage_Income_Modifier><Absolute_Income_Modifier>-30</Absolute_Income_Modifier>
        </Planet_Income_Bonus_Ability>
      </Abilities></SpecialStructure></Types>)xml");
    const std::array mounts{eawr::vfs::MountSpec{"mod", root, "data", {}}};
    const auto filesystem = take(eawr::vfs::Vfs::mount(mounts));
    const auto catalog = take(eawr::data::load_catalog(filesystem, eawr::data::Profile::foc));
    const auto economics = eawr::units::galactic_economic_table(catalog.catalog);
    const auto types = eawr::units::galactic_type_table(catalog.catalog);
    const auto load = [&](std::string_view name) {
        const auto at = std::find_if(economics.types.begin(), economics.types.end(), [&](const auto& row) { return row.name == name; });
        expect(at != economics.types.end(), "the structure with several income blocks loads");
        return take(eawr::campaign::prepare_economic_type(*at, 1000, {}, types, {}));
    };
    const auto facility = load("Mod_Mining_Facility");
    expect(facility.mining == std::optional(gc::PlanetIncomeAbility{f(3), {}, f(2)}) && facility.mining_ability == 0
        && facility.more_mining == std::vector<gc::EconomicMining>{{1, gc::PlanetIncomeAbility{{}, f(-5), f(1)}}},
        "the mining facility keeps its income bonus and its upkeep as two blocks (the upkeep no longer overwrites the bonus)");
    // A repeated block name rewrites that block in place (WGEP-168), so the palace keeps three authored names as two blocks.
    const auto palace = load("Mod_Palace");
    expect(palace.mining == std::optional(gc::PlanetIncomeAbility{{}, f(-30), f(1)}) && palace.mining_ability == 0
        && palace.more_mining == std::vector<gc::EconomicMining>{{1, gc::PlanetIncomeAbility{f(7), {}, f(1)}}},
        "a repeated block name replaces its block in place and the blocks keep their authored positions");

    // The sum and the per-block rows, on a plain and a mining-colony planet.
    for (const bool colony : {false, true}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter pool(workers);
            auto config = ability_fixture::ruins_setup(false);
            const auto planet = config.planets[0].id;
            config.rules.fiscal_cycle_frames = 100000;
            config.economy_corruption->planets[0].corruption = gc::corruption_fixture::Type::none;
            config.economy_corruption->planets[0].siphon = {};
            config.control->planets[0].destroyed = true;
            config.control->planets[0].surface_accessible = false;
            config.ability_host->ruined_income[0].credits = f(100);
            config.observer->human_observers = {config.planets[0].owner}; config.observer->solo_reference_human = config.planets[0].owner;
            const auto intelligence = gc::bit(gc::Intelligence::income_breakdown);
            for (auto& row : config.observer->players) row.default_intelligence = intelligence;
            for (auto& row : config.observer->records) row.mask = intelligence;
            config.income.emplace();
            auto source = facility; source.type = ability_fixture::orbital_type;
            config.income->types = {source};
            for (const auto& row : config.planets) config.income->planets.push_back({row.id, row.id == planet && colony, false, false});
            auto game = take(eawr::campaign::GameSession::create(config));
            // 300% of 100 plus 0, doubled on a mining colony; the upkeep is a separate -5 whose multiplier is 1.
            const auto bonus = colony ? f(600) : f(300);
            const auto upkeep = f(-5);
            const auto& forecast = game.galaxy().snapshot()->economy_forecast()->planets[0];
            gc::PlanetIncomeForecast::Modifier income_row{source.type, bonus}, upkeep_row{source.type, upkeep};
            upkeep_row.ability = 1;
            expect(forecast.modifiers == std::optional(std::vector<gc::PlanetIncomeForecast::Modifier>{income_row, upkeep_row}),
                "the forecast publishes the income bonus and the upkeep as separate modifiers");
            take(game.step(pool)); // the breakdown rows are published with the first step's snapshot
            const auto& stepped = game.galaxy().snapshot()->economy_forecast()->planets[0];
            const auto source_rows = [&] {
                std::vector<gc::PlanetIncomeForecast::Line> out;
                if (stepped.breakdown) for (const auto& row : *stepped.breakdown) if (row.kind == gc::PlanetIncomeForecast::Line::Kind::source) out.push_back(row);
                return out;
            }();
            expect(source_rows.size() == 2 && source_rows[0].ability == 0 && source_rows[0].income == bonus
                && source_rows[1].ability == 1 && source_rows[1].income == upkeep,
                "the breakdown lists one source row per block, each with its own position");
            expect(stepped.breakdown && stepped.actual && breakdown_sum(*stepped.breakdown) == *stepped.actual
                && !has_row(*stepped.breakdown, gc::PlanetIncomeForecast::Line::Kind::other), "the rows sum to the planet's income with no remainder");
            expect(stepped.actual == std::optional(take(eawr::sim::math::add(f(100), take(eawr::sim::math::add(bonus, upkeep))))),
                "the planet's income is its base plus the income bonus plus the upkeep");
            auto inputs = *config.income; inputs.planets[0].destroyed = true;
            inputs.sources = {{ability_fixture::orbital_structure, source.type, planet, config.planets[0].owner, false, true}};
            expect(take(gc::planet_income_bonus(inputs, planet, f(100))) == take(eawr::sim::math::add(bonus, upkeep)),
                "the standalone reader sums the blocks of one object");
            const auto identities = eawr::checkpoint::game_identities(config);
            const auto saved = take(eawr::checkpoint::save_game_checkpoint(game, identities));
            auto loaded = take(eawr::checkpoint::load_game_checkpoint(saved, identities, {}, pool));
            expect(take(eawr::checkpoint::save_game_checkpoint(loaded.session, identities)) == saved, "the several blocks restore from a checkpoint");
            std::vector<std::string> hashes;
            for (int i = 0; i < 3; ++i) hashes.push_back(take(game.step(pool)).state_hash.get());
            expect(take(loaded.session.step(pool)).state_hash.get() == hashes.front(), "the restored session continues with the same hash");
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "several income blocks are equal on 1/2/4/8 workers");
        }
    }
}
void income_breakdown_rows() {
    using Kind = IncomeLine::Kind;
    // Every contribution mechanism at once: base 40 x black market 1.5, bonus 25, alignment 40 x 0.5 x 0.5,
    // political 40 x (1.25 - 1), trade 40 x 0.5.
    const auto row = take(gc::planet_income_contribution(f(40), d("1.5"), f(25), d("0.5"), {}, d("0.5"), {}, d("1.25"), d("0.5")));
    expect(row.total == f(125), "the synthetic contribution totals 125");
    const std::vector<IncomeLine> sources{{Kind::source, 7, f(15)}, {Kind::gambling, 8, f(5)}};
    const auto rows = gc::income_breakdown_rows(row, f(40), sources);
    expect(rows && *rows == std::vector<IncomeLine>{{Kind::base, 0, f(40)}, {Kind::black_market, 0, f(20)},
            {Kind::source, 7, f(15)}, {Kind::gambling, 8, f(5)}, {Kind::alignment, 0, f(10)}, {Kind::political, 0, f(10)},
            {Kind::trade, 0, f(20)}, {Kind::other, 0, f(5)}},
        "each mechanism is its own row; the bonus the sources leave unexplained is an Other row");
    expect(rows && breakdown_sum(*rows) == row.total, "the rows sum to the planet's income");
    const std::vector<IncomeLine> exact{{Kind::source, 7, f(15)}, {Kind::source, 7, f(10)}};
    const auto explained = gc::income_breakdown_rows(row, f(40), exact);
    expect(explained && !has_row(*explained, Kind::other) && breakdown_sum(*explained) == row.total,
        "fully explained income has no Other row");
    auto penalty = take(gc::planet_income_contribution(f(40), d("1"), {}, {}, d("0.5"), {}, d("0.5"), {}, {}));
    const auto negative = gc::income_breakdown_rows(penalty, f(40), {});
    expect(negative && !has_row(*negative, Kind::black_market) && (*negative)[1] == IncomeLine{Kind::alignment, 0, f(-10)}
            && breakdown_sum(*negative) == penalty.total, "an alignment penalty is a negative row; no black market row at 1x");
    penalty.blocked = true; penalty.total = {};
    expect(gc::income_breakdown_rows(penalty, f(40), sources) == std::optional(std::vector<IncomeLine>{{Kind::blocked, 0, {}}}),
        "a blocked planet is one zero Blocked row");
}

void ruined_income_readers() {
    for (const auto base : {7, 0}) for (const bool live_ruin : {false, true}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter pool(workers);
            auto config = ability_fixture::ruins_setup(false);
            const auto planet = config.planets[0].id;
            config.rules.fiscal_cycle_frames = 100000;
            config.economy_corruption->planets[0].corruption = gc::corruption_fixture::Type::none;
            config.economy_corruption->planets[0].siphon = {};
            config.control->planets[0].destroyed = !live_ruin;
            config.control->planets[0].surface_accessible = false;
            config.ability_host->ruined_income[0].credits = f(base);
            // WGUI-13: this contract observes the complete income breakdown.
            config.observer->human_observers = {config.planets[0].owner}; config.observer->solo_reference_human = config.planets[0].owner;
            const auto intelligence = gc::bit(gc::Intelligence::income_breakdown);
            for (auto& row : config.observer->players) row.default_intelligence = intelligence;
            for (auto& row : config.observer->records) row.mask = intelligence;
            config.income.emplace();
            gc::EconomicType source; source.type = ability_fixture::orbital_type;
            source.mining = gc::PlanetIncomeAbility{f(2), f(3), d("1.5")};
            source.gambling = gc::GamblingIncomeAbility{f(1), d("-0.2"), d("0.6"), 1};
            config.income->types = {source};
            for (const auto& row : config.planets)
                config.income->planets.push_back({row.id, row.id == planet, false, false});
            if (live_ruin) {
                // Keep only an orbital income source: no land-loss callback is needed.
                config.control->planets[0].landed.clear();
                config.movement->contents.clear();
                std::erase_if(config.census->objects, [](const auto& row) {
                    return row.id == ability_fixture::transport || row.id == ability_fixture::hero;
                });
                std::erase_if(config.production->planets[0].objects, [](const auto& row) {
                    return row.domain == gc::ProductionDomain::ground;
                });
                config.observer->planets[0].landed_transports.clear();
                for (auto& row : config.observer->records) row.sources.clear();
            }
            auto game = take(gc::GalacticSession::create(config));
            if (live_ruin) {
                const auto& warm = game.snapshot()->economy_forecast()->planets[0];
                const auto ordinary = take(gc::mining_income_bonus(f(100), f(2), f(3), true, d("1.5")));
                expect(warm.basic == f(100) && warm.modifiers == std::optional(
                    std::vector<gc::PlanetIncomeForecast::Modifier>{{source.type, ordinary}}),
                    "intact income breakdown warms the publication cache");
                expect(take(game.request_planet_ruins(planet)), "live ruins applies without ground income source losses");
            }
            const auto mining = take(gc::mining_income_bonus(f(base), f(2), f(3), true, d("1.5")));
            const auto& first = game.snapshot()->economy_forecast()->planets[0];
            expect(first.basic == f(base), "ruined forecast selects the authored base, including zero");
            expect(first.modifiers == std::optional(std::vector<gc::PlanetIncomeForecast::Modifier>{{source.type, mining}}),
                "ruined mining publication uses the authored base and colony multiplier");
            auto inputs = *config.income; inputs.planets[0].destroyed = true;
            inputs.sources = {{ability_fixture::orbital_structure, source.type, planet, config.planets[0].owner, false, true}};
            expect(take(gc::planet_income_bonus(inputs, planet, f(base))) == mining,
                "standalone mining reader accepts a ruined current planet");
            bool sampled = false;
            std::vector<std::string> hashes;
            for (int i = 0; i < 4; ++i) {
                const auto sample_frame = game.clock().galactic_frame;
                const auto result = take(game.step(pool)); hashes.push_back(result.state_hash.get());
                for (const auto& event : game.snapshot()->events()) {
                    if (event.kind != gc::GalacticEventKind::gambling_income_sampled) continue;
                    sampled = true;
                    eawr::sim::tactical::CombatRandom random(config.seed, sample_frame,
                        ability_fixture::orbital_structure, 0xfffe000dU); // existing WGEP-76 sample slot
                    const auto win = random.uniform(0, 32767), factor = random.uniform(0, 32767);
                    const auto expected = take(gc::gambling_income_sample(f(base), *source.gambling, win, factor));
                    expect(event.value == static_cast<std::uint64_t>(expected.raw()), "ruined gambling samples use destroyed base with synchronized draws");
                    const auto& forecast = game.snapshot()->economy_forecast()->planets[0];
                    const auto total = take(eawr::sim::math::add(take(eawr::sim::math::add(f(base), mining)), expected));
                    expect(forecast.actual == total, "ruined forecast retains base, mining and gambling contributions");
                    // #6680 GIB-01/02: the same publication names the base, the mining source and the gambling sample.
                    expect(forecast.breakdown && forecast.actual && breakdown_sum(*forecast.breakdown) == *forecast.actual,
                        "the breakdown rows sum to the ruined planet's income");
                    if (forecast.breakdown) {
                        const auto& rows = *forecast.breakdown;
                        expect(std::find(rows.begin(), rows.end(), IncomeLine{IncomeLine::Kind::base, 0, f(base)}) != rows.end(),
                            "the ruined base has its own row");
                        expect(has_row(rows, IncomeLine::Kind::source), "the mining source has its own row");
                        // A zero gambling sample adds nothing and is not a row (the bonus sums only nonzero samples).
                        expect(has_row(rows, IncomeLine::Kind::gambling) == (expected.raw() != 0),
                            "a nonzero gambling sample has its own row");
                        expect(!has_row(rows, IncomeLine::Kind::other), "no unexplained remainder");
                    }
                    const auto published = game.snapshot();
                    const auto& economy = *published->economy_forecast();
                    const auto owners = published->planets();
                    Fixed owned;
                    for (const auto& planet_row : economy.planets) {
                        const auto owner = std::find_if(owners.begin(), owners.end(),
                            [&](const auto& value) { return value.id == planet_row.planet; });
                        if (owner == owners.end() || owner->owner != economy.player) continue;
                        expect(bool(planet_row.breakdown), "every owned planet publishes its rows");
                        if (planet_row.breakdown) owned = take(eawr::sim::math::add(owned, breakdown_sum(*planet_row.breakdown)));
                    }
                    expect(owned == take(eawr::sim::math::subtract(economy.gross_total, economy.corruption.value_or(Fixed{}))),
                        "the owned planets' rows add up to the faction's next income before corruption");
                }
            }
            expect(sampled, "live gambling source samples on a ruined planet");
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "ruined income is equal on 1/2/4/8 workers");
        }
    }
}
void nested_sources() {
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto config = setup();
        const auto fleet = config.fleets[0].id;
        const auto container = config.fleets[0].members[0].id;
        const eawr::sim::EntityId inner = 900000, hero = 900001, companion = 900002;
        config.fleets[0].members[0].type = 1100;
        config.fleets[0].members.push_back({companion, 1000});
        config.fleet_control->types.push_back({1100, false, true, false});
        config.movement.emplace(); auto& movement = *config.movement;
        movement.mode_modifier = f(1);
        movement.types = {{1000, f(2), f(100), 0, true, false, false, false},
            {1100, {}, {}, 0, false, false, true, false}};
        movement.contents = {{container, {{inner, 1100}}}, {inner, {{hero, 1000}}}};
        for (const auto& player : config.players) {
            movement.players.push_back({player.player_id, f(1), f(1), false});
            for (const auto& planet : config.planets)
                movement.access.push_back({player.player_id, planet.id, true, false});
        }
        for (const auto& planet : config.planets) movement.planets.push_back({planet.id, {}, false});
        config.census.emplace(); auto& census = *config.census;
        census.types = {{900, {}, 0}, {1000, {}, 0}, {1100, {}, 0}, {2000, {}, 0}};
        census.players = {{1, 100, false, {}}, {2, 100, false, {}}};
        for (const auto& row : config.fleets) for (const auto& member : row.members)
            census.objects.push_back({member.id, member.type, row.owner, row.orbit, row.id,
                false, false, member.type});
        census.objects.push_back({inner, 1100, 1, 1, container, false, false, 1100});
        census.objects.push_back({hero, 1000, 1, 1, inner, false, false, 1000});
        for (auto& actor : census.objects) {
            actor.combat_role = actor.original_type == 1100 ? gc::ActorCombatRole::fleet : gc::ActorCombatRole::ordinary;
            actor.abilities.present = true; actor.garrison = false;
        }
        std::sort(census.objects.begin(), census.objects.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        config.observer.emplace(); auto& observer = *config.observer;
        observer.human_observers = {1}; observer.solo_reference_human = 1;
        const auto intelligence = gc::bit(gc::Intelligence::income_breakdown);
        for (const auto& player : config.players) observer.players.push_back({player.player_id, false, false, intelligence});
        for (const auto& planet : config.planets) {
            gc::ObserverPlanet row; row.planet = planet.id;
            row.allegiance = row.target_owner = row.current_owner = row.current_controller = planet.owner;
            observer.planets.push_back(row);
        }
        observer.types = {{1000}, {1100}};
        for (const auto& player : config.players) for (const auto& planet : config.planets) {
            gc::ObserverRecord record; record.player = player.player_id; record.planet = planet.id;
            record.discovered = true; record.mask = intelligence; observer.records.push_back(record);
        }
        config.income->types[1].gambling.reset();
        config.income->sources.push_back({hero, 1000, 1, 1, false, true});
        // WGEP-175: the fleet's transport stands for company type 950, which authors its own bonus; only the transport's
        // current type registers.
        config.census->types.insert(config.census->types.begin() + 1, {950, {}, 0, {1100}, true, 1100});
        for (auto& actor : config.census->objects) if (actor.id == container) actor.original_type = 950;
        // A company binds only to a type with the transport movement role.
        for (auto& type : config.movement->types) if (type.type == 1100) { type.transport = true; type.fleet_container = false; type.hyperspace_speed = f(2); }
        auto company_profile = config.income->types[1]; company_profile.type = 950;
        config.income->types.insert(config.income->types.begin() + 1, company_profile);
        auto invalid = config; invalid.income->sources.back().planet = 3;
        expect(!gc::GalacticSession::create(invalid), "nested income binding rejects a location different from its live parent");
        auto game = take(eawr::campaign::GameSession::create(config));
        std::vector<std::string> hashes;
        const auto step = [&] { hashes.push_back(take(game.step(pool)).state_hash.get()); };
        const auto bonus = [&](gc::PlanetId planet) {
            const auto* forecast = game.galaxy().snapshot()->economy_forecast();
            const auto& rows = forecast->planets[planet - 1].modifiers;
            expect(rows.has_value(), "nested source breakdown is available");
            return rows ? std::count_if(rows->begin(), rows->end(), [](const auto& row) { return row.source_type == 1000; }) : 0;
        };
        expect(bonus(1) == 2, "carried hero and direct companion each contribute exactly once");
        const auto company_rows = [&] {
            const auto& rows = game.galaxy().snapshot()->economy_forecast()->planets[0].modifiers;
            return rows ? std::count_if(rows->begin(), rows->end(), [](const auto& row) { return row.source_type == 950; }) : 0;
        };
        expect(company_rows() == 0, "the company type a transport stands for registers no bonus");
        take(game.submit(buy(0, 1))); step();
        expect(game.galaxy().snapshot()->production()->planets[0].queues[0][0].price == f(50),
            "nested discount uses category winners alongside the planet discount");
        take(game.submit({{1, {1}, 2}, gc::RemoveFleetMembers{fleet, {container}}})); step();
        expect(bonus(1) == 2, "detaching a team retains its nested income source");
        take(game.submit({{2, {1}, 3}, gc::AddFleetMembers{fleet, {container}}})); step();
        expect(bonus(1) == 2, "reattaching does not duplicate the nested source");
        step(); // GFD-04: the synthetic window is due before the fourth turn's timer advance.
        expect(game.galaxy().snapshot()->player_economy()->players[0].credits == f(1030),
            "fiscal payment includes both nested and direct mining income from the forecast");
        take(game.submit(orbit(4, {1}, 4, fleet, 3))); step();
        expect(bonus(1) == 0 && bonus(3) == 2, "nested sources follow the team to another owned planet");
        take(game.submit(buy(5, 5))); step();
        expect(game.galaxy().snapshot()->production()->planets[0].queues[0][0].price == f(50)
            && game.galaxy().snapshot()->production()->planets[0].queues[0][1].price == f(75),
            "departure changes new prices while existing queue entries retain their purchase price");
        take(game.submit({{6, {1}, 6}, gc::MoveFleet{fleet, {3, 4, 1}, {}}})); step();
        expect(bonus(1) == 0 && bonus(3) == 0, "nested and direct economic actors contribute nowhere in transit");
        const auto identities = eawr::checkpoint::game_identities(config);
        auto restored = take(eawr::checkpoint::load_game_checkpoint(
            take(eawr::checkpoint::save_game_checkpoint(game, identities)), identities, {}, pool));
        expect(*restored.session.galaxy().snapshot()->economy_forecast()
            == *game.galaxy().snapshot()->economy_forecast(), "checkpoint restores nested forecast exactly");
        auto loss_session = take(gc::GalacticSession::from_replay(game.recording().commands));
        for (int tick = 0; tick < 7; ++tick) (void)take(loss_session.step(pool));
        const std::vector<eawr::sim::EntityId> dead{hero};
        take(loss_session.apply_battle_losses(dead));
        take(loss_session.submit(orbit(7, {1}, 7, fleet, 1)));
        hashes.push_back(take(loss_session.step(pool)).state_hash.get());
        const auto& remaining = loss_session.snapshot()->economy_forecast()->planets[0].modifiers;
        expect(remaining && remaining->size() == 1 && remaining->front().source_type == 1000,
            "loss removes a nested actor without reviving it when the surviving team returns");
        take(game.submit(orbit(7, {1}, 7, fleet, 1)));
        take(restored.session.submit(orbit(7, {1}, 7, fleet, 1)));
        const auto next = take(game.step(pool)); hashes.push_back(next.state_hash.get());
        expect(bonus(1) == 2, "checkpoint continuation returns both surviving economic sources");
        expect(take(restored.session.step(pool)).state_hash.get() == next.state_hash.get(),
            "nested-source checkpoint continues equally after transit");
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "nested income and price lifecycle is equal on 1/2/4/8 workers");
    }
}
// WGEP-54/74: Galaxy_Wide selects the player ledger only for a planet source.
// Nonplanet sources retain their local footprint and share its category winners.
void nonplanet_galaxy_wide_time() {
    for (const bool structure : {false, true}) for (const bool galaxy_wide : {false, true}) {
        std::string reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto config = setup();
            eawr::units::GalacticType target; target.name = "Product"; target.affiliation = {"Side"};
            target.category_mask = {"Vehicle"};
            eawr::units::GalacticTypeTable types; types.types.push_back(target);
            eawr::units::GalacticEconomicType source;
            source.object_class = structure ? "SpecialStructure" : "HeroUnit";
            eawr::units::GalacticReductionAbility stronger;
            stronger.galaxy_wide = galaxy_wide; stronger.category = 1;
            stronger.reduction = d("0.5"); stronger.included_categories = {"Vehicle"};
            auto independent = stronger; independent.category = 2; independent.reduction = d("0.125");
            source.reductions = {stronger, independent};
            const auto source_type = structure ? gc::TypeId{2001} : gc::TypeId{1000};
            const std::vector<eawr::campaign::EconomicTypeBinding> bindings{{"Product", 2000}};
            auto profile = take(eawr::campaign::prepare_economic_type(source, source_type, "Side", types, bindings));
            auto negative = source; negative.reductions[1].category = -1; // LSA-24: a negative key groups like any other
            const auto keyed = take(eawr::campaign::prepare_economic_type(negative, source_type, "Side", types, bindings));
            expect(keyed.reductions.size() == 2 && keyed.reductions[0].category == 1
                && keyed.reductions[1].category == 0xffffffffU, "a negative stacking category stays a category of its own");
            config.income->types[0].reductions = {{2000, 1, d("0.25"), false, true}};
            config.income->types[1] = profile;
            if (structure) {
                config.fleets.clear();
                config.production->planets[0].objects = {{60000, source_type, 1, {},
                    gc::ProductionDomain::ground, gc::ProductionKind::structure}};
            } else config.fleets.resize(1);
            eawr::platform::ThreadWorkerAdapter pool(workers);
            auto game = take(gc::GalacticSession::create(config));
            // Use the live source roster, rather than assuming profile authoring activated it.
            const auto& inputs = game.snapshot()->income()->inputs;
            const auto gathered = gc::production_reduction_sources(inputs, config.planets);
            expect(gathered.size() == 3, "planet and nonplanet time sources reach the live reducer");
            for (const auto& planet : config.planets) {
                const auto factor = planet.id == 1 ? d("0.375") : planet.owner == 1 ? d("0.75") : f(1);
                expect(take(gc::income_production_multiplier(gathered, planet.id, planet.owner, 2000, false)) == factor,
                    "nonplanet Galaxy_Wide stays local; shared categories take max, distinct categories sum");
                expect(take(gc::income_production_multiplier(gathered, planet.id, planet.owner, 2000, true)) == f(1),
                    "time reductions leave price unchanged");
            }
            take(game.submit(buy(0, 1))); (void)take(game.step(pool));
            const auto& entry = game.snapshot()->production()->planets[0].queues[0].front();
            expect(entry.full_seconds == d("3.75") && entry.price == f(100),
                "admitted production uses the local and global category winners");
            const auto hash = game.state_sha256();
            if (reference.empty()) reference = hash;
            else expect(reference == hash, "nonplanet time footprint and stacking equal on 1/2/4/8 workers");
        }
    }
}
// WGEP-180: validation forces galactic automatic activation on an enabled price/time reduction and caps the price percentage at 1.
void reduction_validation() {
    eawr::units::GalacticType target; target.name = "Product"; target.category_mask = {"Vehicle"}; target.build_cost_credits = f(100);
    eawr::units::GalacticTypeTable types; types.types.push_back(target);
    const std::vector<eawr::campaign::EconomicTypeBinding> bindings{{"Product", 2000}};
    eawr::units::GalacticEconomicType source; source.object_class = "Planet";
    eawr::units::GalacticReductionAbility ability;
    ability.galaxy_wide = false; ability.category = 1; ability.included_categories = {"Vehicle"};
    const auto prepare = [&](bool price, Fixed percentage, const char* style, bool enabled = true) {
        ability.price = price; ability.reduction = percentage; ability.activation_style = style; ability.initially_enabled = enabled;
        source.reductions = {ability};
        return eawr::campaign::prepare_economic_type(source, 1000, "Side", types, bindings);
    };
    for (const bool price : {true, false}) {
        for (const auto* style : {"Galactic_Automatic", "GLOBAL_AUTOMATIC", "User_Input", "Ground_Activated", "SPACE_AUTOMATIC", "Invalid"}) {
            const auto profile = take(prepare(price, d("0.25"), style));
            expect(profile.reductions.size() == 1 && profile.reductions[0].price == price && profile.reductions[0].reduction == d("0.25"),
                "every known activation style is forced to galactic automatic");
        }
        expect(take(prepare(price, d("0.25"), "User_Input", false)).reductions.empty(), "a disabled reduction still has no effect");
        expect(!prepare(price, d("0.25"), "Not_A_Style"), "an unknown activation style is still refused");
        for (const int malformed : {0, 1, 2, 3}) {
            auto broken = source; auto& row = broken.reductions[0]; row.initially_enabled = true;
            if (malformed == 0) row.category.reset(); else if (malformed == 1) row.category = std::int64_t{1} << 40;
            else if (malformed == 2) row.reduction.reset(); else row.galaxy_wide.reset();
            row.activation_style = "User_Input";
            const auto forced = eawr::campaign::prepare_economic_type(broken, 1000, "Side", types, bindings);
            expect(forced && forced.value().reductions.empty(), "a forced reduction with a malformed value has no effect and does not refuse the campaign");
            row.activation_style = "Galactic_Automatic";
            expect(!eawr::campaign::prepare_economic_type(broken, 1000, "Side", types, bindings), "an automatic reduction with a malformed value still refuses");
        }
        expect(take(prepare(price, d("-0.5"), "User_Input")).reductions.at(0).reduction == d("-0.5"), "a negative percentage stays a penalty");
    }
    expect(take(prepare(true, f(1), "Galactic_Automatic")).reductions.at(0).reduction == f(1), "a price percentage of 1 stays 1");
    expect(take(prepare(true, d("1.5"), "Galactic_Automatic")).reductions.at(0).reduction == f(1), "a price percentage above 1 becomes 1");
}
void lifecycle_and_queues() {
    eawr::sim::InlineExecutor serial;
    auto config = setup();
    auto game = take(gc::GalacticSession::create(config));
    expect(game.snapshot()->income()->gambling.size() == 2, "initial live sources registered");
    for (const auto& row : game.snapshot()->income()->gambling)
        expect(row.scheduled && row.deadline <= 9 && row.income == Fixed{}, "inclusive first phase retained without activation sample");
    take(game.submit(buy(0, 1)));
    (void)take(game.step(serial));
    const auto entry = game.snapshot()->production()->planets[0].queues[0][0];
    const auto seconds = take(eawr::sim::math::multiply(f(10), take(eawr::sim::math::subtract(f(1), d("0.2")))));
    expect(entry.price == f(50) && entry.full_seconds == seconds, "local and global reductions applied at admission");
    const auto fleet = config.fleets[0].id;
    take(game.submit(orbit(1, {1}, 2, fleet, 3)));
    (void)take(game.step(serial));
    take(game.submit(buy(2, 3))); (void)take(game.step(serial));
    const auto& queue = game.snapshot()->production()->planets[0].queues[0];
    expect(queue[0].price == entry.price && queue[0].full_seconds == entry.full_seconds, "WGEP-44 retained entry values after moving hero");
    expect(queue[1].price == f(75), "moved hero stops contributing at old location");
    auto inputs = *config.income;
    auto owners = config.planets;
    owners[0].owner = 2;
    expect(take(gc::income_production_multiplier(inputs, owners, 2, 1, 2000, true)) == f(1), "capture removes old global recipient");
    expect(take(gc::income_production_multiplier(inputs, owners, 2, 2, 2000, true)) == d("0.75"), "capture rebinds global source");
    inputs.planets[0].intimidation = true;
    expect(take(gc::income_production_multiplier(inputs, owners, 2, 2, 2000, true)) == f(1), "intimidation rejects global application");
    inputs.planets[0].intimidation = false; inputs.planets[0].destroyed = true;
    expect(take(gc::income_production_multiplier(inputs, owners, 2, 2, 2000, true)) == f(1), "destroyed source rejected");
    inputs.planets[0].destroyed = false; inputs.types[0].reductions[1].galaxy_wide = false;
    expect(take(gc::income_production_multiplier(inputs, owners, 1, 2, 2000, true)) == d("0.75"), "local planet source retained on capture");
    // #3003: one gathered source list serves every planet/player/price query unchanged.
    inputs.planets[1].intimidation = true;
    const auto gathered = gc::production_reduction_sources(inputs, owners);
    for (const auto planet : {gc::PlanetId{1}, gc::PlanetId{2}}) for (const auto who : {gc::PlayerId{1}, gc::PlayerId{2}})
        for (const bool price : {true, false})
            expect(take(gc::income_production_multiplier(gathered, planet, who, 2000, price))
                == take(gc::income_production_multiplier(inputs, owners, planet, who, 2000, price)), "gathered reductions equal per-query reductions");
    // The AI can-advance-tech query prepares offers against one gathered list; both overloads give the same offer.
    const auto& authored = config.production->planets[0].offers[0];
    for (const auto planet : {gc::PlanetId{1}, gc::PlanetId{2}}) for (const auto who : {gc::PlayerId{1}, gc::PlayerId{2}}) {
        const auto per_offer = take(gc::prepared_production_offer(authored, &inputs, owners, planet, who, nullptr));
        const auto shared = take(gc::prepared_production_offer(authored, &inputs, gathered, planet, who, nullptr));
        expect(per_offer.price == shared.price && per_offer.seconds == shared.seconds, "prepared offer equals with gathered reductions");
    }
    // Negative control: a reduction list from before a source change must not be reused.
    auto changed = inputs;
    for (auto& source : changed.sources) source.enabled = false;
    bool stale_differs = false;
    for (const auto planet : {gc::PlanetId{1}, gc::PlanetId{2}}) for (const auto who : {gc::PlayerId{1}, gc::PlayerId{2}}) {
        const auto fresh = take(gc::prepared_production_offer(authored, &changed, owners, planet, who, nullptr));
        const auto stale = take(gc::prepared_production_offer(authored, &changed, gathered, planet, who, nullptr));
        stale_differs = stale_differs || fresh.price != stale.price || fresh.seconds != stale.seconds;
    }
    expect(stale_differs, "source changes invalidate any previously gathered reductions");
    config = setup(); config.income->types[1].gambling.reset();
    auto mine = take(gc::GalacticSession::create(config));
    for (int i = 0; i < 4; ++i) (void)take(mine.step(serial));
    expect(mine.snapshot()->player_economy()->players[0].credits == f(1050), "basic plus 30 mining bonus plus other owned planet income");
    config = setup(); config.planets[0].owner = 2;
    config.income->types[1].gambling->chance = f(1);
    auto foreign = take(gc::GalacticSession::create(config));
    bool sampled = false;
    for (int i = 0; i < 20; ++i) {
        const auto tick = take(foreign.step(serial)); (void)tick;
        for (const auto& event : foreign.snapshot()->events())
            sampled = sampled || (event.kind == gc::GalacticEventKind::gambling_income_sampled
                && event.subject == config.fleets[0].members[0].id);
    }
    expect(sampled, "WGEP-76 gambling service uses current planet without a source-owner gate");
    config = setup();
    auto captured = take(gc::GalacticSession::create(config));
    const auto source_id = config.fleets[0].members[0].id;
    const auto contribution = [&] {
        const auto& rows = captured.snapshot()->income()->gambling;
        return *std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.source == source_id; });
    };
    for (int i = 0; i < 30 && contribution().income.raw() == 0; ++i) (void)take(captured.step(serial));
    expect(contribution().income.raw() != 0, "gambling contribution installed before capture");
    const auto deadline = contribution().deadline;
    take(captured.submit(owner(captured.completed_tick(), {1}, 1, 1, 2)));
    (void)take(captured.step(serial));
    expect(contribution().income.raw() == 0 && contribution().deadline == deadline,
        "WGEP-77 capture removes old contribution without activation roll or deadline reset");
    while (captured.clock().galactic_frame <= deadline) (void)take(captured.step(serial));
    expect(contribution().deadline > deadline, "WGEP-76 next due service still runs on the source current planet");
    auto invalid = setup(); invalid.income->planets.pop_back(); expect(!gc::validate_setup(invalid), "incomplete economic planet table refused");
    invalid = setup(); invalid.income->sources.push_back({invalid.fleets[0].members[0].id, 900, 1, 1, false, true});
    expect(!gc::validate_setup(invalid), "declared nonplanet profile must match its owning lifecycle identity");
    config = setup(); config.income->types[1].gambling->interval_frames = 0;
    auto disabled = take(gc::GalacticSession::create(config));
    for (const auto& row : disabled.snapshot()->income()->gambling)
        expect(!row.scheduled && row.deadline == std::numeric_limits<std::uint32_t>::max(), "missing service entry is unsigned maximum, never due zero");
    config = setup();
    config.income->offers[0].price = d("201.5");
    auto fractional = take(gc::GalacticSession::create(config)); take(fractional.submit(buy(0, 1)));
    (void)take(fractional.step(serial));
    expect(fractional.snapshot()->production()->planets[0].queues[0][0].price == f(101), "discount precedes a single price rounding step");
    config = setup(); config.income->types[0].reductions.clear();
    config.income->types[1].mining.reset(); config.income->types[1].gambling.reset(); config.income->types[1].reductions.clear();
    gc::EconomicType built; built.type = 2000; built.mining = gc::PlanetIncomeAbility{f(2), {}, d("1.5")};
    config.income->types.push_back(built);
    config.income->offers[0].seconds = d("0.1"); config.production->planets[0].offers[0].seconds = d("0.1");
    auto placed = take(gc::GalacticSession::create(config)); take(placed.submit(buy(0, 1)));
    for (int i = 0; i < 4; ++i) (void)take(placed.step(serial));
    expect(placed.snapshot()->player_economy()->players[0].credits == f(950), "GFD-08 completion attaches mining source before same-frame fiscal read");
}
// The shared lookup context (one binding index, one category selection per ability) answers exactly as the plain call:
// several players, several abilities, mixed-case names, a duplicate binding name (the first one wins) and a second type
// through the same context.
void shared_target_context_matches_plain_calls() {
    eawr::units::GalacticTypeTable types;
    const auto add = [&](const char* name, std::vector<std::string> categories, std::vector<std::string> affiliation) {
        eawr::units::GalacticType type; type.name = name; type.category_mask = std::move(categories);
        type.affiliation = std::move(affiliation); type.build_cost_credits = f(100); types.types.push_back(type);
    };
    add("Alpha", {"Vehicle"}, {"Side"}); add("Beta", {"Vehicle", "Hero"}, {"Other"}); add("Gamma", {"Capital"}, {"Side", "Other"});
    add("Delta", {"Vehicle"}, {}); add("Epsilon", {"All"}, {"Third"});
    eawr::units::GalacticEconomicType first, second;
    first.name = "SourceOne"; first.object_class = "HeroUnit"; second.name = "SourceTwo"; second.object_class = "Planet";
    eawr::units::GalacticReductionAbility ability; ability.price = true; ability.galaxy_wide = false;
    ability.category = 1; ability.reduction = d("0.2"); ability.included_categories = {"vehicle"};
    first.reductions.push_back(ability);
    ability.price = false; ability.included_categories = {"All"}; ability.excluded_categories = {"Hero"}; ability.excluded_types = {"gamma"};
    ability.included_types = {"EPSILON", "Missing"}; first.reductions.push_back(ability);
    ability.price = true; ability.included_categories = {"Capital"}; ability.excluded_categories.clear(); ability.excluded_types.clear();
    ability.included_types.clear(); second.reductions.push_back(ability);
    const std::vector<eawr::campaign::EconomicTypeBinding> bindings{{"ALPHA", 2000}, {"beta", 2001}, {"Gamma", 2002}, {"alpha", 2009},
        {"Delta", 2003}, {"epsilon", 2004}};
    eawr::campaign::EconomicTargetContext shared(types, bindings);
    for (const auto* source : {&first, &second, &first}) for (const char* faction : {"Side", "OTHER", "third", "", "Unknown"}) for (const auto owner : {1, 2}) {
        const auto plain = take(eawr::campaign::prepare_economic_type(*source, 1000, faction, types, bindings, owner));
        const auto reused = take(eawr::campaign::prepare_economic_type(*source, 1000, faction, shared, owner));
        expect(plain.reductions == reused.reductions, "a shared target context selects exactly the plain call's targets");
        expect(plain.technology_price_reduction == reused.technology_price_reduction, "a shared target context keeps the other fields");
    }
    // The same over the caller's own rows, in any call order; a name finds its first type, whatever its case.
    std::vector<const eawr::units::GalacticType*> rows;
    for (const auto& type : types.types) rows.push_back(&type);
    eawr::campaign::EconomicTargetContext pointed(rows, bindings);
    for (const char* faction : {"OTHER", "Side", "", "third"}) for (const auto* source : {&first, &second}) {
        const auto plain = take(eawr::campaign::prepare_economic_type(*source, 1000, faction, types, bindings, 1));
        expect(plain.reductions == take(eawr::campaign::prepare_economic_type(*source, 1000, faction, pointed, 1)).reductions,
            "a target context over the caller's rows selects exactly the plain call's targets");
    }
    for (const auto* name : {"EPSILON", "alpha", "Gamma", "Missing"})
        expect(pointed.target(name) == types.find(name), "a target name finds the table's first type of that name");
    // The first binding of a name wins, in either spelling of its case.
    const auto picked = take(eawr::campaign::prepare_economic_type(first, 1000, "Side", shared, 1));
    expect(!picked.reductions.empty() && std::any_of(picked.reductions.begin(), picked.reductions.end(), [](const auto& row) { return row.type == 2000; })
        && std::none_of(picked.reductions.begin(), picked.reductions.end(), [](const auto& row) { return row.type == 2009; }),
        "a duplicate binding name resolves to the first binding");
    const std::vector<eawr::campaign::EconomicTypeBinding> partial{{"Alpha", 2000}};
    eawr::campaign::EconomicTargetContext missing(types, partial);
    expect(!eawr::campaign::prepare_economic_type(first, 1000, "Side", missing), "a target with no binding refuses through the context too");
}
// WGEP-73/74: one original source type can have different owner-filtered targets.
void owner_qualified_reductions() {
    eawr::units::GalacticTypeTable types;
    for (const auto& name : {"Own", "Foreign", "Explicit"}) {
        eawr::units::GalacticType type; type.name = name; type.category_mask = {"Vehicle"};
        type.affiliation = {std::string(name) == "Own" ? "Side" : "Other"};
        type.build_cost_credits = f(100); types.types.push_back(type);
    }
    eawr::units::GalacticEconomicType source; source.object_class = "HeroUnit";
    eawr::units::GalacticReductionAbility ability; ability.price = true; ability.galaxy_wide = false;
    ability.category = 1; ability.reduction = d("0.2"); ability.included_categories = {"Vehicle"};
    ability.excluded_types = {"Explicit"}; ability.included_types = {"Explicit"}; source.reductions = {ability};
    ability.price = false; source.reductions.push_back(ability);
    const std::vector<eawr::campaign::EconomicTypeBinding> bindings{{"Own", 2000}, {"Foreign", 2001}, {"Explicit", 2002}};
    auto profile = take(eawr::campaign::prepare_economic_type(source, 1000, "Side", types, bindings, 1));
    const auto other = take(eawr::campaign::prepare_economic_type(source, 1000, "Other", types, bindings, 2));
    profile.reductions.insert(profile.reductions.end(), other.reductions.begin(), other.reductions.end());
    std::sort(profile.reductions.begin(), profile.reductions.end(), [](const auto& a, const auto& b) {
        return std::tuple{a.type, a.price, a.category, a.galaxy_wide, a.source_owner}
            < std::tuple{b.type, b.price, b.category, b.galaxy_wide, b.source_owner};
    });
    const auto factor = take(eawr::sim::math::subtract(f(1), d("0.2")));
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto config = setup(); config.income->types = {profile}; config.income->sources.clear();
        auto game = take(gc::GalacticSession::create(config));
        const auto check = [&](const gc::IncomeSetup& income, std::span<const gc::Planet> planets) {
            for (const auto& fleet : config.fleets) for (const bool price : {false, true}) {
                const bool first = fleet.owner == 1;
                expect(take(gc::income_production_multiplier(income, planets, fleet.orbit, fleet.owner, 2000, price))
                    == (first ? factor : f(1)), "same source type filters Side targets per live owner");
                expect(take(gc::income_production_multiplier(income, planets, fleet.orbit, fleet.owner, 2001, price))
                    == (first ? f(1) : factor), "same source type filters Other targets per live owner");
                expect(take(gc::income_production_multiplier(income, planets, fleet.orbit, fleet.owner, 2002, price))
                    == factor, "explicit targets bypass affiliation and exclusion for either owner");
            }
        };
        check(game.snapshot()->income()->inputs, game.snapshot()->planets());
        auto fresh = take(gc::GalacticSession::create(config));
        take(fresh.load_checkpoint_state(take(game.save_checkpoint_state())));
        check(fresh.snapshot()->income()->inputs, fresh.snapshot()->planets());
        expect(fresh.state_sha256() == game.state_sha256(), "owner-qualified rows round trip through checkpoint fields");
        auto decoded = take(gc::GalacticSession::from_replay(game.record()));
        check(decoded.snapshot()->income()->inputs, decoded.snapshot()->planets());
        expect(decoded.state_sha256() == game.state_sha256(), "owner-qualified rows round trip through replay income encoding");
        auto late_config = setup(); auto late_profile = profile; late_profile.type = 2000;
        late_config.income->types = {late_profile}; late_config.income->sources.clear();
        late_config.income->offers[0].seconds = d("0.1");
        late_config.production->planets[0].offers[0].seconds = d("0.1");
        auto late = take(gc::GalacticSession::create(late_config));
        expect(late.snapshot()->income()->inputs.sources.empty(), "future produced source is absent at startup");
        take(late.submit(buy(0, 1)));
        for (int tick = 0; tick < 5; ++tick) (void)take(late.step(pool));
        expect(!late.snapshot()->income()->inputs.sources.empty(), "completed production attaches a late economic source");
        expect(take(gc::income_production_multiplier(late.snapshot()->income()->inputs, late.snapshot()->planets(), 1, 1, 2000, true)) == factor
            && take(gc::income_production_multiplier(late.snapshot()->income()->inputs, late.snapshot()->planets(), 1, 1, 2001, true)) == f(1),
            "late-produced source retains its owner's category selection");
        const auto hash = take(game.step(pool)).state_hash.get() + late.state_sha256();
        if (reference.empty()) reference.push_back(hash); else expect(reference.front() == hash, "owner-qualified source hashes equal on 1/2/4/8");
    }
    // A profile may have no source at startup. Later lifecycle insertion must use
    // that particular owner's rows, rather than a union of source affiliations.
    auto absent = setup(); absent.income->types = {profile}; absent.income->sources.clear();
    const auto& fleet = absent.fleets.back();
    expect(take(gc::income_production_multiplier(*absent.income, absent.planets, fleet.orbit, fleet.owner, 2000, true)) == f(1),
        "uninstantiated authored source has no reduction");
    absent.income->sources.push_back({fleet.members.front().id, 1000, fleet.orbit, fleet.owner, false, true});
    expect(take(gc::income_production_multiplier(*absent.income, absent.planets, fleet.orbit, fleet.owner, 2000, true)) == f(1)
        && take(gc::income_production_multiplier(*absent.income, absent.planets, fleet.orbit, fleet.owner, 2001, true)) == factor,
        "late source selects its owner instead of all factions in its authored affiliation");
    std::cout << "WGEP-73/74 owner-qualified reductions exercised: same-type owners, late production, "
        "explicit bypass, replay/checkpoint and workers 1/2/4/8\n";
}
void filters() {
    eawr::units::GalacticTypeTable types;
    for (const auto& name : {"Own", "Foreign", "Explicit", "Zero"}) {
        eawr::units::GalacticType type; type.name = name; type.category_mask = {"Vehicle"};
        type.affiliation = {std::string(name) == "Own" ? "Side" : "Other"};
        type.build_cost_credits = std::string(name) == "Zero" ? Fixed{} : f(100); types.types.push_back(type);
    }
    eawr::units::GalacticEconomicType source; source.object_class = "HeroUnit";
    eawr::units::GalacticReductionAbility ability; ability.price = true; ability.galaxy_wide = false;
    ability.category = 1; ability.reduction = d("0.2"); ability.included_categories = {"Vehicle"};
    ability.excluded_types = {"Explicit"}; ability.included_types = {"Explicit", "Zero"}; source.reductions = {ability};
    const std::vector<eawr::campaign::EconomicTypeBinding> bindings{{"Own", 1}, {"Foreign", 2}, {"Explicit", 3}, {"Zero", 4}};
    auto profile = take(eawr::campaign::prepare_economic_type(source, 900, "Side", types, bindings));
    expect(profile.reductions.size() == 2 && profile.reductions[0].type == 1 && profile.reductions[1].type == 3,
        "WGEP-73 category affiliation and explicit append bypass; zero-price guard");
    auto all = source; all.reductions[0].included_categories = {"All"};
    types.types[0].category_mask = {"Corvette"};
    expect(take(eawr::campaign::prepare_economic_type(all, 900, "Side", types, bindings)).reductions == profile.reductions,
        "authored All includes category-specific owned types while retaining affiliation and explicit-type gates");
    all.reductions[0].excluded_categories = {"aLl"};
    const auto excluded_all = take(eawr::campaign::prepare_economic_type(all, 900, "Side", types, bindings));
    expect(excluded_all.reductions.size() == 1 && excluded_all.reductions[0].type == 3,
        "excluded All rejects category matches but explicit types still append separately");
    types.types[0].category_mask.clear(); all.reductions[0].excluded_categories.clear();
    expect(take(eawr::campaign::prepare_economic_type(all, 900, "Side", types, bindings)).reductions.size() == 1,
        "full category mask does not intersect an empty type mask");
    types.types[0].category_mask = {"All"};
    expect(take(eawr::campaign::prepare_economic_type(source, 900, "Side", types, bindings)).reductions == profile.reductions,
        "an authored full type mask intersects a specific included category");
    types.types[0].category_mask = {"Vehicle"};
    source.object_class = "Planet";
    expect(take(eawr::campaign::prepare_economic_type(source, 900, "Side", types, bindings)).reductions.size() == 3,
        "planet category selection bypasses affiliation");
    auto greater = source.reductions[0]; greater.reduction = d("0.4");
    auto global = greater; global.galaxy_wide = true;
    source.reductions.push_back(greater); source.reductions.push_back(global);
    const auto combined = take(eawr::campaign::prepare_economic_type(source, 900, "Side", types, bindings));
    expect(combined.reductions.size() == 6 && combined.reductions[0].reduction == d("0.4")
        && !combined.reductions[0].galaxy_wide && combined.reductions[1].galaxy_wide,
        "same-category duplicates retain maximum and distinct local/global footprints");
    auto admitted = setup(); admitted.income->types[0] = combined; take(gc::validate_income(admitted));
    {   // CGS-16: a modded absolute income modifier beyond the old +-65536 setup span (upkeep of -70000) is admitted; checked arithmetic owns overflow.
        auto upkeep = combined; upkeep.mining = gc::PlanetIncomeAbility{{}, f(-70000), f(1)};
        auto wide = setup(); wide.income->types[0] = upkeep;
        expect(static_cast<bool>(gc::validate_income(wide)), "a mining absolute modifier of -70000 is not refused at setup");
        upkeep.mining = gc::PlanetIncomeAbility{{}, f(5), d("-1")};
        wide.income->types[0] = upkeep;
        expect(!gc::validate_income(wide), "a negative mining colony multiplier still refuses");
        // CGS-27: absurd authored data refuses at the start, never as an income error mid-match.
        upkeep.mining = gc::PlanetIncomeAbility{{}, f(1 << 25), f(1)};
        wide.income->types[0] = upkeep;
        expect(!gc::validate_income(wide), "a mining absolute modifier beyond 2^24 credits refuses at setup");
        upkeep.mining = gc::PlanetIncomeAbility{f(1 << 11), {}, f(1)};
        wide.income->types[0] = upkeep;
        expect(!gc::validate_income(wide), "a mining percentage beyond 2^10 refuses at setup");
        upkeep.mining = gc::PlanetIncomeAbility{f(1 << 10), f(-70000), f(1 << 10)};
        wide.income->types[0] = upkeep;
        expect(static_cast<bool>(gc::validate_income(wide)), "values at the span edge are admitted against ordinary base income");
        wide.fiscal->planets[0].credits = Fixed::from_raw(std::int64_t{1} << 60);
        expect(!gc::validate_income(wide), "a span-edge ability that would overflow against a huge base income refuses at setup");
    }
    source.reductions.resize(1);
    source.reductions[0].price = false;
    expect(take(eawr::campaign::prepare_economic_type(source, 900, "Side", types, bindings)).reductions.size() == 4,
        "local time selection has no positive-price guard");
    for (const bool price : {false, true}) for (const bool galaxy_wide : {false, true}) {
        auto missing = source;
        missing.reductions[0].price = price; missing.reductions[0].galaxy_wide = galaxy_wide;
        missing.reductions[0].included_types = {"Missing_Before", "Explicit", "Missing_After", "Explicit"};
        const auto resolved = take(eawr::campaign::prepare_economic_type(missing, 900, "Side", types, bindings));
        expect(resolved.reductions.size() == (price ? 3U : 4U),
            "CGS-21 missing explicit targets preserve category targets and deduplicated known entries");
        missing.reductions[0].included_categories.clear();
        missing.reductions[0].included_types = {"Missing_Before", "Missing_After"};
        expect(take(eawr::campaign::prepare_economic_type(missing, 900, "Side", types, bindings)).reductions.empty(),
            "CGS-21 all-null target selection has no effect and does not refuse");
        missing.reductions.push_back(source.reductions[0]);
        expect(!take(eawr::campaign::prepare_economic_type(missing, 900, "Side", types, bindings)).reductions.empty(),
            "CGS-21 an empty ability does not suppress a later valid ability");
        missing.reductions[0].reduction.reset();
        expect(!eawr::campaign::prepare_economic_type(missing, 900, "Side", types, bindings),
            "malformed consumed percentages still refuse even with no resolved targets");
    }
    auto absent_identity = bindings; absent_identity.pop_back();
    expect(!eawr::campaign::prepare_economic_type(source, 900, "Side", types, absent_identity),
        "a known economic target requires its canonical identity even without a price");
    source.reductions[0].initially_enabled = false;
    expect(take(eawr::campaign::prepare_economic_type(source, 900, "Side", types, bindings)).reductions.empty(),
        "WGEP-93 disabled reduction does not apply at fresh startup");
    source.reductions[0].initially_enabled = true; source.reductions[0].activation_style = "User_Input";
    expect(!take(eawr::campaign::prepare_economic_type(source, 900, "Side", types, bindings)).reductions.empty(),
        "WGEP-180 an authored manual reduction is forced to automatic");
    source.reductions[0].activation_style = "unknown";
    expect(!eawr::campaign::prepare_economic_type(source, 900, "Side", types, bindings), "unknown reduction activation refuses");
    source.reductions[0].activation_style = "Galactic_Automatic"; source.reductions[0].initially_enabled.reset();
    expect(!eawr::campaign::prepare_economic_type(source, 900, "Side", types, bindings), "malformed enabled flag refuses");
}
void replay_checkpoint() {
    auto config = setup();
    const auto replay = gc::GalacticReplay{config, 30, {buy(0, 1), orbit(4, {1}, 2, config.fleets[0].id, 3)}};
    const auto bytes = take(gc::write_replay(replay));
    expect(take(gc::parse_replay(bytes)) == replay, "income replay extension round trip");
    for (std::size_t n = 0; n < bytes.size(); n += 53) expect(!gc::parse_replay(std::span(bytes).first(n)), "truncated income tables refused");
    {
        // The income block of an earlier encoding (version byte 2) is named as an older build's, not a corrupt extension. The
        // block is found by its tag (13), a length that fits and the current version byte 3.
        bool named = false;
        for (std::size_t at = 0; at + 7 < bytes.size() && !named; ++at) {
            if (bytes[at] != 13 || bytes[at + 1] != 0 || bytes[at + 6] != 3) continue;
            auto older = bytes; older[at + 6] = 2;
            const auto parsed = gc::parse_replay(older);
            named = !parsed && parsed.error().message.find("written by an older build") != std::string::npos;
        }
        expect(named, "an income block of version 2 is refused as written by an older build");
    }
    std::vector<std::string> hashes;
    for (std::size_t workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers, eawr::platform::ThreadWorkerAdapter::Dispatch::always_pool);
        auto game = take(eawr::campaign::GameSession::create(config));
        for (const auto& command : replay.commands) take(game.submit(command));
        for (std::size_t i = 0; i < 30; ++i) {
            auto result = take(game.step(pool));
            if (workers == 1) hashes.push_back(result.state_hash.get());
            else expect(result.state_hash.get() == hashes[i], "income source phase 1/2/4/8 equality");
            if (i == 2) {
                const auto identities = eawr::checkpoint::game_identities(config);
                const auto saved = take(eawr::checkpoint::save_game_checkpoint(game, identities));
                auto restored = take(eawr::checkpoint::load_game_checkpoint(saved, identities, {}, pool));
                expect(take(eawr::checkpoint::save_game_checkpoint(restored.session, identities)) == saved, "pending gambling deadline checkpoint round trip");
                game = std::move(restored.session);
            }
        }
    }
}
// Planet reductions must reach the same published card and accepted queue values.
// Use arbitrary planet/type identities so this contract also covers mod authoring.
std::string planet_reduction_card(const gc::EconomicReduction& reduction, std::size_t workers) {
    auto config = setup();
    config.income->types.resize(1);
    const auto& row = reduction;
    // Preserve the profile's target binding through publication and admission.
    for (auto& planet : config.production->planets)
        for (auto& offer : planet.offers.mutable_rows()) offer.type = row.type;
    for (auto& offer : config.income->offers.mutable_rows()) offer.type = row.type;
    config.income->types[0].reductions = {row};
    config.income->sources[0].owner = config.planets[0].owner;
    config.observer.emplace(); auto& observer = *config.observer;
    observer.human_observers = {1}; observer.solo_reference_human = 1;
    observer.players = {{1, false, false, 0, 1, {}}, {2, true, false, 0, 1, {}}};
    observer.types = {{1000, false, false, false}};
    for (const auto& planet : config.planets) {
        gc::ObserverPlanet facts; facts.planet = planet.id;
        facts.allegiance = facts.target_owner = facts.current_owner = facts.current_controller = planet.owner;
        observer.planets.push_back(facts);
        for (const auto& player : config.players)
            observer.records.push_back({player.player_id, planet.id, true, 0, 0, 0, {}});
    }
    std::sort(observer.records.begin(), observer.records.end(), [](const auto& a, const auto& b) {
        return std::pair{a.player, a.planet} < std::pair{b.player, b.planet};
    });
    const std::vector<gc::ProductionReduction> reductions{{1, row.category, row.reduction}};
    const auto factor = take(gc::production_reduction_multiplier(reductions, {}, row.price));
    const auto raw_price = row.price ? take(eawr::sim::math::multiply(f(100), factor)) : f(100);
    const auto price = raw_price > Fixed{} && raw_price < f(1) ? f(1)
        : f(take(eawr::sim::math::add(raw_price, d("0.5"))).trunc_to_integer());
    const auto seconds = row.price ? f(10) : take(eawr::sim::math::multiply(f(10), factor));
    eawr::platform::ThreadWorkerAdapter pool(workers);
    auto game = take(eawr::campaign::GameSession::create(config));
    const auto cards = game.galaxy().snapshot()->production_offers();
    const auto card = std::find_if(cards.begin(), cards.end(), [&](const auto& offer) {
        return offer.planet == 1 && offer.type == row.type;
    });
    expect(card != cards.end() && card->price == price && card->seconds == seconds,
        "planet reduction is visible on the live production card");
    // A global bonus must also reach another same-owner producer, while a local
    // bonus must leave its base price/time alone.
    const auto other = std::find_if(cards.begin(), cards.end(), [&](const auto& offer) {
        return offer.type == row.type && offer.planet != 1 && config.planets[offer.planet - 1].owner == 1;
    });
    expect(other != cards.end() && other->price == (row.galaxy_wide ? price : f(100))
        && other->seconds == (row.galaxy_wide ? seconds : f(10)), "planet card local/global footprint");
    auto purchase = buy(0, 1);
    std::get<gc::ProductionCommand>(purchase.payload).type = row.type;
    take(game.submit(purchase)); (void)take(game.step(pool));
    const auto& queue = game.galaxy().snapshot()->production()->planets[0].queues[0];
    expect(!queue.empty() && queue[0].type == row.type && queue[0].price == price && queue[0].full_seconds == seconds,
        "accepted queue uses exactly the published planet reduction price/time");
    return game.state_sha256();
}
void planet_reduction_cards() {
    for (const auto& row : std::vector<gc::EconomicReduction>{{2000, 9, d("0.2"), true, true},
            {2000, 9, d("0.99999"), true, false}, {2000, 9, d("-0.15"), false, false},
            {2000, 9, d("0.25"), false, true}}) {
        std::string reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const auto hash = planet_reduction_card(row, workers);
            if (reference.empty()) reference = hash;
            else expect(hash == reference, "planet reduction cards and purchase state equal on 1/2/4/8 workers");
        }
    }
}
gc::EconomicType technology_profile(std::string_view percentage) {
    eawr::units::GalacticEconomicType source; source.name = "Renamed_Research_Planet"; source.object_class = "Planet";
    eawr::units::GalacticTechnologyPriceAbility ability; ability.name = "Authored_Discount"; ability.reduction = d(percentage);
    source.technology_prices = {ability};
    return take(eawr::campaign::prepare_economic_type(source, 900, {}, {}, {}));
}
gc::GalacticSetup technology_setup(const gc::EconomicType& profile, gc::ProductionOffer research = {}) {
    auto config = setup(); config.rules.fiscal_cycle_frames = 100000;
    config.fiscal->credit_cap_per_planet = f(10000000);
    config.fleet_control->types.push_back({2000, false, true, false});
    config.income->types = {profile}; config.income->sources = {{1, profile.type, 1, 1, true, true}};
    if (!research.type) {
        research.type = 3000; research.price = f(100); research.seconds = f(10);
        research.kind = gc::ProductionKind::technology; research.tech = 2; research.target_tech = 3;
        research.domain = gc::ProductionDomain::ground; research.affiliated = research.direct_build_allowed = true;
    }
    for (auto& account : config.player_economy->players) {
        account.credits = f(1000000); account.credit_cap = f(10000000); account.current_tech = research.tech;
    }
    auto& economy = config.economy_corruption.emplace(); economy.factor_min = economy.factor_max = f(1);
    for (const auto& player : config.players) {
        gc::CorruptionEconomyPlayer row; row.player = player.player_id; row.faction = row.player * 10;
        row.human = row.playable = true; economy.players.push_back(row);
    }
    config.observer.emplace(); auto& observer = *config.observer; observer.human_observers = {1}; observer.solo_reference_human = 1;
    observer.players = {{1, false, false, 0, 1, {}}, {2, true, false, 0, 1, {}}};
    observer.types = {{1000, false, false, false}};
    for (auto& location : config.production->planets) {
        location.ground_level = std::max<std::int64_t>(1, research.required_ground_level);
        location.space_level = research.required_space_level;
        location.maximum_space_level = std::max(location.maximum_space_level, location.space_level);
        location.offers[0].kind = gc::ProductionKind::unit;
        location.offers[0].domain = gc::ProductionDomain::space;
        location.offers.push_back(research);
        config.income->offers.push_back({location.planet, research.type, research.price, research.seconds});
        economy.planets.push_back({location.planet});
        gc::ObserverPlanet facts; facts.planet = location.planet;
        facts.allegiance = facts.target_owner = facts.current_owner = facts.current_controller = location.target_owner;
        observer.planets.push_back(facts);
    }
    for (const auto& player : config.players) for (const auto& planet : config.planets)
        observer.records.push_back({player.player_id, planet.id, true, 0, 0, 0, {}});
    std::sort(config.income->offers.mutable_rows().begin(), config.income->offers.mutable_rows().end(), [](const auto& a, const auto& b) {
        return std::pair{a.planet, a.type} < std::pair{b.planet, b.type};
    });
    return config;
}
std::string technology_price_card(const gc::EconomicType& profile, std::size_t workers, gc::ProductionOffer research = {}) {
    auto config = technology_setup(profile, research);
    const auto& original = config.production->planets[0].offers[1];
    const auto factor = take(eawr::sim::math::subtract(f(1), *profile.technology_price_reduction));
    const auto raw = take(eawr::sim::math::multiply(original.price, factor));
    const auto expected = raw > Fixed{} && raw < f(1) ? f(1) : f(take(eawr::sim::math::add(raw, d("0.5"))).trunc_to_integer());
    eawr::platform::ThreadWorkerAdapter pool(workers);
    auto game = take(eawr::campaign::GameSession::create(config));
    const auto cards = game.galaxy().snapshot()->production_offers();
    const auto card = std::find_if(cards.begin(), cards.end(), [&](const auto& row) { return row.planet == 1 && row.type == original.type; });
    expect(card != cards.end() && card->price == expected, "authored planet source changes a real published research offer");
    expect(card != cards.end() && card->admission == gc::ProductionAdmission::allowed,
        "authored research offer is eligible at its exact current technology level");
    const auto ordinary = std::find_if(cards.begin(), cards.end(), [](const auto& row) { return row.planet == 1 && row.type == 2000; });
    expect(ordinary != cards.end() && ordinary->price == f(100), "technology source leaves ordinary production price unchanged");
    auto purchase = buy(0, 1); std::get<gc::ProductionCommand>(purchase.payload).type = original.type;
    take(game.submit(purchase)); (void)take(game.step(pool));
    const auto& queue = game.galaxy().snapshot()->production()->planets[0].queues[0];
    expect(!queue.empty() && queue[0].type == original.type && queue[0].price == expected
        && game.galaxy().snapshot()->player_economy()->players[0].credits == take(eawr::sim::math::subtract(f(1000000), expected)),
        "actual paid research price and retained queue equal the published offer");
    return game.state_sha256();
}
void technology_price_planets() {
    const auto profile = technology_profile("0.37");
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        std::vector<std::string> hashes{technology_price_card(profile, workers)};
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto config = technology_setup(profile);
        auto game = take(eawr::campaign::GameSession::create(config));
        const auto factor = take(eawr::sim::math::subtract(f(1), d("0.37")));
        expect(game.galaxy().economy_corruption()->players[0].tech_purchase_multiplier == factor, "initial owner registers authored source automatically");
        take(game.submit({{0, {1}, 1}, gc::DebugSetPlanetOwner{1, 2}})); (void)take(game.step(pool));
        const auto& captured = game.galaxy().economy_corruption()->players;
        expect(captured[0].technology_price_modifiers.empty() && captured[0].tech_purchase_multiplier == f(1)
            && captured[1].technology_price_modifiers.size() == 1 && captured[1].tech_purchase_multiplier == factor,
            "capture removes old recipient and installs source on the current owner");
        const auto identities = eawr::checkpoint::game_identities(config);
        const auto saved = take(eawr::checkpoint::save_game_checkpoint(game, identities));
        auto loaded = take(eawr::checkpoint::load_game_checkpoint(saved, identities, {}, pool));
        expect(take(eawr::checkpoint::save_game_checkpoint(loaded.session, identities)) == saved, "authored profile and capture reconstruct checkpoint exactly");
        for (auto* session : {&game, &loaded.session}) {
            take(session->submit({{1, {1}, 2}, gc::DebugSetPlanetOwner{1, 2}}));
            take(session->submit({{2, {1}, 3}, gc::DebugSetPlanetOwner{1, 1}}));
        }
        for (int tick = 1; tick < 4; ++tick) {
            hashes.push_back(take(game.step(pool)).state_hash.get());
            expect(take(loaded.session.step(pool)).state_hash.get() == hashes.back(), "checkpoint continuation and source replacement agree");
        }
        expect(game.galaxy().economy_corruption()->players[0].technology_price_modifiers.size() == 1
            && game.galaxy().economy_corruption()->players[0].tech_purchase_multiplier == factor,
            "duplicate refresh and recapture never compound the same planet source");
        auto market_config = technology_setup(profile);
        market_config.economy_corruption->players[0].benefits = true;
        market_config.economy_corruption->planets[1].corruption = gc::corruption_fixture::Type::black_market;
        market_config.economy_corruption->items = {{50, 20, 1, 1, f(100), f(40), f(1)}};
        gc::BlackMarketBuyer buyer; buyer.buyer = 10000; buyer.owner = 1;
        buyer.opposing_planet = buyer.causes_despawn = true;
        buyer.absence_min = buyer.absence_max = {f(1), f(1), f(1), f(1), f(1)};
        market_config.economy_corruption->buyers = {buyer};
        auto market = take(eawr::campaign::GameSession::create(market_config));
        take(market.submit({{0, {1}, 1}, gc::PrepareBlackMarket{10000, 2}})); (void)take(market.step(pool));
        const auto market_price = market.galaxy().economy_corruption()->menus.front().offers.front().price;
        expect(market_price == take(eawr::sim::math::multiply(f(100), factor)), "ordinary black market consumes the authored planet's same technology ledger");
        take(market.submit({{1, {1}, 2}, gc::DebugSetPlanetOwner{1, 2}}));
        take(market.submit({{1, {1}, 3}, gc::BuyBlackMarket{10000, 0}})); (void)take(market.step(pool));
        expect(market.galaxy().snapshot()->player_economy()->players[0].credits == take(eawr::sim::math::subtract(f(1000000), market_price)),
            "prepared market purchase retains its exact copied price after bonus recipient changes");
        hashes.push_back(market.state_sha256());
        market_config.economy_corruption->tutorial = true;
        auto tutorial = take(gc::GalacticSession::create(market_config));
        take(tutorial.submit({{0, {1}, 1}, gc::PrepareBlackMarket{10000, 2}})); (void)take(tutorial.step(pool));
        expect(tutorial.economy_corruption()->menus.front().offers.front().price == f(40), "tutorial market route retains its sourced technology-factor bypass");
        auto stacked = technology_setup(profile); stacked.income->sources.push_back({3, profile.type, 3, 1, true, true});
        auto two = take(gc::GalacticSession::create(stacked));
        expect(two.economy_corruption()->players[0].tech_purchase_multiplier == take(eawr::sim::math::subtract(f(1), take(eawr::sim::math::add(d("0.37"), d("0.37"))))),
            "different planet object identities add independently");
        auto intimidated = technology_setup(profile); intimidated.economy_corruption->planets[0].corruption = gc::corruption_fixture::Type::intimidation;
        auto suppressed = take(gc::GalacticSession::create(intimidated));
        expect(suppressed.economy_corruption()->players[0].tech_purchase_multiplier == f(1), "initial intimidation suppresses ordinary registration");
        take(suppressed.submit({{0, {1}, 1}, gc::DebugSetPlanetOwner{1, 2}})); (void)take(suppressed.step(pool));
        expect(suppressed.economy_corruption()->players[1].tech_purchase_multiplier == factor, "sourced ownership callback directly registers even under intimidation");
        auto absent = technology_setup(profile); absent.income->sources[0].enabled = false;
        expect(take(gc::GalacticSession::create(absent)).economy_corruption()->players[0].tech_purchase_multiplier == f(1), "disabled source contributes nothing");
        absent = technology_setup(profile); absent.economy_corruption->planets[0].destroyed = true;
        expect(take(gc::GalacticSession::create(absent)).economy_corruption()->players[0].tech_purchase_multiplier == f(1), "destroyed planet never registers");
        absent = technology_setup(profile); absent.income->types[0].type = config.fleets[0].members[0].type;
        absent.income->sources[0] = {config.fleets[0].members[0].id, config.fleets[0].members[0].type, 1, 1, false, true};
        const auto refused = gc::GalacticSession::create(absent);
        expect(!refused && refused.error().code == gc::diagnostic_codes::invalid_setup
            && refused.error().message.starts_with("invalid galactic economic profiles or source bindings (source "),
            "the economic binding validator refuses a traveling planetary technology source");
        absent.income->types[0].technology_price_reduction.reset();
        expect(static_cast<bool>(gc::GalacticSession::create(absent)),
            "the same bound traveling source is valid when it has no planetary technology ability");
        // #10254: the refusal says which condition failed, so a mod's report names its cause.
        const auto reason = [&](auto&& change) {
            auto broken = absent; change(broken.income->sources[0]);
            const auto result = gc::GalacticSession::create(broken);
            return result ? std::string("accepted") : result.error().message;
        };
        const auto says = [](const std::string& message, std::string_view text) { return message.find(text) != std::string::npos; };
        expect(says(refused.error().message, "a technology price reduction on an object that is not a planet"),
            "the traveling technology source is refused with its reason");
        expect(says(reason([](auto& row) { row.type = 4999; }), "its type has no income profile"), "a source of a type without a profile says so");
        expect(says(reason([](auto& row) { row.planet = 4999; }), "planet 4999 has no income row"), "a source at an unknown planet names it");
        expect(says(reason([](auto& row) { row.planet_source = true; }), "a planet source whose id is not planet 1"), "a misbound planet source says so");
        expect(says(reason([](auto& row) { row.id = 999999; }), "it is not a live object of the start"), "a source without a live object says so");
        expect(says(reason([](auto& row) { row.owner = 2; }), "the live object has type " + std::to_string(absent.income->sources[0].type)
            + ", planet 1 and owner 1, not type " + std::to_string(absent.income->sources[0].type) + ", planet 1 and owner 2"),
            "a source that differs from its live object names both sides");
        auto outsider = technology_setup(profile); outsider.income->sources[0].owner = 77;
        const auto unlisted = gc::GalacticSession::create(outsider);
        expect(!unlisted && says(unlisted.error().message, "owner 77 is not a campaign player"), "a source of an unknown owner names the owner");
        hashes.push_back(suppressed.state_sha256()); hashes.push_back(two.state_sha256());
        if (baseline.empty()) baseline = hashes; else expect(hashes == baseline, "technology planet offers, lifecycle and replay hashes equal on 1/2/4/8 workers");
    }
    eawr::units::GalacticEconomicType authored; authored.object_class = "Planet";
    eawr::units::GalacticTechnologyPriceAbility ability; ability.reduction = f(2); ability.activation_style = "User_Input";
    authored.technology_prices = {ability};
    expect(take(eawr::campaign::prepare_economic_type(authored, 900, {}, {}, {})).technology_price_reduction == f(1), "specific validation forces automatic activation and clamps high authored percentage");
    authored.technology_prices[0].initially_enabled = false;
    expect(!take(eawr::campaign::prepare_economic_type(authored, 900, {}, {}, {})).technology_price_reduction, "disabled authored ability has no live profile");
    authored.technology_prices[0].initially_enabled = true; authored.technology_prices[0].reduction.reset();
    expect(!eawr::campaign::prepare_economic_type(authored, 900, {}, {}, {}), "malformed percentage refuses setup");
    (void)technology_price_card(technology_profile("-0.25"), 1);
}
// WGEP-170/175: termination removes the retained source and a qualified callback appends it again.
void planet_income_ruins_lifecycle() {
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto config = ability_fixture::ruins_setup(false);
        config.debug_commands = true;
        config.rules.fiscal_cycle_frames = 3;
        config.economy_corruption->planets[0].corruption = gc::corruption_fixture::Type::none;
        config.economy_corruption->planets[0].siphon = {};
        config.control->planets[0].landed.clear();
        config.movement->contents.clear();
        std::erase_if(config.census->objects, [](const auto& row) {
            return row.id == ability_fixture::transport || row.id == ability_fixture::hero;
        });
        config.observer->planets[0].landed_transports.clear();
        for (auto& row : config.observer->records) row.sources.clear();
        gc::EconomicType profile; profile.type = 3000;
        profile.mining = gc::PlanetIncomeAbility{f(2), f(3), d("1.5")};
        config.income.emplace(); config.income->types = {profile};
        const auto planet = config.planets[0].id;
        config.income->sources = {{planet, profile.type, planet, config.planets[0].owner, true, true}};
        for (const auto& row : config.planets) config.income->planets.push_back({row.id});
        std::vector<std::string> hashes;
        for (const bool destroy : {false, true}) {
            auto game = take(eawr::campaign::GameSession::create(config));
            auto absent_config = config; absent_config.income->sources[0].enabled = false;
            auto absent = take(eawr::campaign::GameSession::create(absent_config));
            const auto has_source = [&](const auto& session) {
                const auto& order = session.galaxy().snapshot()->income()->modifier_order;
                return std::any_of(order.begin(), order.end(), [&](const auto& row) {
                    return row.planet == planet && row.source == planet
                        && row.kind == static_cast<std::uint8_t>(gc::PlanetIncomeForecast::Line::Kind::source);
                });
            };
            expect(has_source(game), "planet mining registers in the income ledger");
            auto destroyed_config = config;
            destroyed_config.income->planets[0].destroyed = true;
            auto initially_destroyed = take(eawr::campaign::GameSession::create(destroyed_config));
            expect(!has_source(initially_destroyed), "destroyed planetary data prevents initial registration");
            expect(take(game.request_planet_ruins(planet, destroy)), "planet income ruins applies");
            expect(take(absent.request_planet_ruins(planet, destroy)), "disabled-source comparison ruins applies");
            expect(!has_source(game), "ruins immediately removes the planet income ledger row");
            const auto ids = eawr::checkpoint::game_identities(config);
            const auto saved = take(eawr::checkpoint::save_game_checkpoint(game, ids));
            auto loaded = take(eawr::checkpoint::load_game_checkpoint(saved, ids, {}, pool));
            expect(!has_source(loaded.session), "checkpoint restores the terminated ledger");
            expect(take(eawr::checkpoint::save_game_checkpoint(loaded.session, ids)) == saved, "termination checkpoint is canonical");
            for (int tick = 0; tick < 4; ++tick) {
                hashes.push_back(take(game.step(pool)).state_hash.get());
                expect(take(loaded.session.step(pool)).state_hash.get() == hashes.back(), "terminated income survives continuation");
                (void)take(absent.step(pool));
            }
            expect(!has_source(game), "idle income services do not recreate a terminated source");
            expect(game.galaxy().snapshot()->player_economy()->players[0].credits
                == absent.galaxy().snapshot()->player_economy()->players[0].credits,
                "the retired source pays no income");
            auto replay = take(eawr::campaign::GameSession::from_replay(game.recording().commands));
            for (int tick = 0; tick < 4; ++tick) (void)take(replay.step(pool));
            expect(replay.state_sha256() == game.state_sha256() && !has_source(replay),
                "the ruins journal reproduces the retired source on replay");
            for (auto* session : {&game, &loaded.session})
                take(session->submit({{4, {1}, 1}, gc::DebugSetPlanetOwner{planet, 2}}));
            hashes.push_back(take(game.step(pool)).state_hash.get());
            expect(take(loaded.session.step(pool)).state_hash.get() == hashes.back(), "callback after restore is deterministic");
            expect(has_source(game) == !destroy, "ownership callback reactivates only a non-destroyed planet");
        }
        if (baseline.empty()) baseline = hashes;
        else expect(hashes == baseline, "income ruins and reactivation agree on 1/2/4/8 workers");
    }
}
void technology_price_callbacks() {
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto config = ability_fixture::ruins_setup(false);
        config.economy_corruption->planets[0].corruption = gc::corruption_fixture::Type::none;
        auto profile = technology_profile("0.37"); profile.type = 3000;
        config.income.emplace(); config.income->types = {profile};
        config.income->sources = {{config.planets[0].id, profile.type, config.planets[0].id, 1, true, true}};
        for (const auto& planet : config.planets) config.income->planets.push_back({planet.id});
        const auto factor = take(eawr::sim::math::subtract(f(1), d("0.37")));
        auto world = take(gc::GalacticSession::create(config));
        expect(world.economy_corruption()->players[0].tech_purchase_multiplier == factor, "initial source registers alongside live control and corruption");
        expect(take(world.begin_corruption(config.planets[0].id, gc::corruption_fixture::Type::intimidation, Fixed{})), "intimidation transition admitted");
        std::vector<std::string> hashes;
        for (int i = 0; i < 3; ++i) hashes.push_back(take(world.step(pool)).state_hash.get());
        expect(world.economy_corruption()->players[0].technology_price_modifiers.empty(), "live intimidation callback removes the source");
        expect(take(world.begin_corruption(config.planets[0].id, gc::corruption_fixture::Type::none, Fixed{})), "intimidation removal admitted");
        const auto removal_end = world.ability_state()->transitions[0].transition.end;
        while (world.clock().galactic_frame <= removal_end)
            hashes.push_back(take(world.step(pool)).state_hash.get());
        expect(world.economy_corruption()->players[0].tech_purchase_multiplier == factor, "live corruption removal callback restores the source once");
        for (const bool destroy : {false, true}) {
            auto game = take(eawr::campaign::GameSession::create(config));
            const auto original = game.galaxy().snapshot();
            expect(take(game.request_planet_ruins(config.planets[0].id, destroy)), "ruins source cleanup admitted");
            expect(game.galaxy().economy_corruption()->players[0].technology_price_modifiers.empty()
                && game.galaxy().economy_corruption()->players[0].tech_purchase_multiplier == f(1)
                && original->economy_corruption()->players[0].tech_purchase_multiplier == factor,
                "full destruction and no-flag ruins remove technology sources without mutating older snapshots");
            const auto identities = eawr::checkpoint::game_identities(config);
            const auto saved = take(eawr::checkpoint::save_game_checkpoint(game, identities));
            auto loaded = take(eawr::checkpoint::load_game_checkpoint(saved, identities, {}, pool));
            expect(take(eawr::checkpoint::save_game_checkpoint(loaded.session, identities)) == saved, "native ruins journal restores removed planet technology source");
            hashes.push_back(take(game.step(pool)).state_hash.get());
            expect(take(loaded.session.step(pool)).state_hash.get() == hashes.back(), "ruins continuation keeps source removed");
        }
        if (baseline.empty()) baseline = hashes; else expect(hashes == baseline, "technology corruption and ruins callbacks equal on 1/2/4/8 workers");
    }
}
void installed_data() {
    std::string root = eawr::testing::game_root().value_or("");
    if (root.empty()) return;
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(take(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(root) / folder / "Data")).mount);
    auto filesystem = take(eawr::vfs::Vfs::mount(mounts));
    const auto catalog = take(eawr::data::load_catalog(filesystem, eawr::data::Profile::foc));
    const auto economy = eawr::units::galactic_economic_table(catalog.catalog);
    const auto mine = std::find_if(economy.types.begin(), economy.types.end(), [](const auto& row) { return row.name == "Empire_Ground_Mining_Facility"; });
    expect(mine != economy.types.end() && mine->mining_blocks.size() == 1 && mine->mining_blocks[0].percentage == f(2)
        && mine->mining_blocks[0].multiplier == d("1.5"), "stock mining authored values retained");
    const auto arena = std::find_if(economy.types.begin(), economy.types.end(), [](const auto& row) { return row.gambling; });
    expect(arena != economy.types.end() && arena->gambling_chance == d("0.8") && arena->gambling_interval == f(30), "stock gambling authored values retained");
    const auto hypori = std::find_if(economy.types.begin(), economy.types.end(), [](const auto& row) { return row.name == "Hypori"; });
    expect(hypori != economy.types.end() && !hypori->reductions.empty() && hypori->reductions[0].galaxy_wide == true, "planet global reductions loaded separately from tactical types");
    expect(hypori != economy.types.end() && hypori->reductions[0].initially_enabled == true
        && hypori->reductions[0].activation_style == "Galactic_Automatic", "WGEP-93 stock omitted activation uses specific constructor defaults");
    const auto types = eawr::units::galactic_type_table(catalog.catalog);
    if (mine != economy.types.end()) {
        const auto profile = take(eawr::campaign::prepare_economic_type(*mine, 2000, {}, types, {}));
        authored_mining_lifecycle(profile, false, f(30));
        std::cout << "stock authored mining ownership lifecycle ran on 1/2/4/8 workers\n";
    }
    std::vector<eawr::campaign::EconomicTypeBinding> bindings;
    for (const auto& type : types.types) bindings.push_back({type.name, static_cast<gc::TypeId>(bindings.size() + 1)});
    const auto maw = std::find_if(economy.types.begin(), economy.types.end(), [](const auto& row) { return row.name == "The_Maw"; });
    expect(maw != economy.types.end() && maw->technology_prices.size() == 1
        && maw->technology_prices[0].reduction == d("0.15"), "installed The_Maw retains authored technology percentage");
    if (maw != economy.types.end()) {
        const auto profile = take(eawr::campaign::prepare_economic_type(*maw, 900, {}, types, bindings));
        const auto* research = types.find("DS_Primary_Hyperdrive");
        expect(research && research->build_cost_credits && research->build_time_seconds && research->build_advances_tech_level,
            "installed research binds real authored cost, duration and technology advancement");
        if (research && research->build_advances_tech_level) {
            gc::ProductionOffer admission; admission.type = 3000; admission.kind = gc::ProductionKind::technology;
            admission.affiliated = admission.direct_build_allowed = true; admission.target_tech = *research->build_advances_tech_level;
            eawr::campaign::ProductionPreparation quantities;
            quantities.price_multiplier = quantities.time_multiplier = quantities.tech_purchase_multiplier = f(1);
            quantities.corruption_price_multiplier = quantities.corruption_time_multiplier = f(1);
            quantities.base_tech_multiplier = quantities.ai_time_multiplier = f(1); quantities.factory_count = 1;
            const auto offer = take(eawr::campaign::prepare_production_offer(*research, admission, quantities));
            (void)technology_price_card(profile, 1, offer);
            std::cout << "The_Maw installed authored research card/debit ran: DS_Primary_Hyperdrive base="
                << offer.price.trunc_to_integer() << " reduction=0.15\n";
        }
    }
    std::size_t prices = 0, times = 0;
    bool kuat_card = false, category_price_card = false;
    for (const auto& planet : economy.types) {
        if (planet.object_class != "Planet") continue;
        for (const auto& ability : planet.reductions) {
            auto single = planet; single.reductions = {ability};
            const auto profile = take(eawr::campaign::prepare_economic_type(single, 900, {}, types, bindings));
            expect(!profile.reductions.empty(), "stock planet reduction resolves at least one target: " + planet.name);
            ability.price ? ++prices : ++times;
            for (const auto& name : ability.included_types) {
                const auto binding = std::find_if(bindings.begin(), bindings.end(), [&](const auto& value) { return value.name == name; });
                expect(binding != bindings.end() && std::any_of(profile.reductions.begin(), profile.reductions.end(),
                    [&](const auto& row) { return row.type == binding->type; }), "every stock explicit reduction target resolves: " + planet.name + "/" + name);
            }
            for (const auto& name : ability.excluded_types) {
                const auto binding = std::find_if(bindings.begin(), bindings.end(), [&](const auto& value) { return value.name == name; });
                expect(binding != bindings.end() && std::none_of(profile.reductions.begin(), profile.reductions.end(),
                    [&](const auto& row) { return row.type == binding->type; }), "stock category exclusions do not get a reduction: " + planet.name + "/" + name);
            }
            if (!ability.included_categories.empty()) for (const auto& target : types.types) {
                const bool matches = std::any_of(ability.included_categories.begin(), ability.included_categories.end(), [&](const auto& category) {
                    return std::find(target.category_mask.begin(), target.category_mask.end(), category) != target.category_mask.end();
                });
                if (!matches || std::find(ability.excluded_types.begin(), ability.excluded_types.end(), target.name) != ability.excluded_types.end()
                    || (ability.price && target.build_cost_credits.value_or(Fixed{}) <= Fixed{})) continue;
                const auto binding = std::find_if(bindings.begin(), bindings.end(), [&](const auto& value) { return value.name == target.name; });
                expect(binding != bindings.end() && std::any_of(profile.reductions.begin(), profile.reductions.end(),
                    [&](const auto& row) { return row.type == binding->type; }), "no stock category-selected target is omitted: " + planet.name + "/" + target.name);
            }
            for (const auto& row : profile.reductions) {
                expect(row.price == ability.price && row.reduction == ability.reduction && row.category == ability.category
                    && row.galaxy_wide == ability.galaxy_wide, "stock reduction preserves authored application values: " + planet.name);
                if (!ability.included_categories.empty()) {
                    const auto& target = types.types[static_cast<std::size_t>(row.type - 1)];
                    expect(std::any_of(ability.included_categories.begin(), ability.included_categories.end(), [&](const auto& category) {
                        return std::find(target.category_mask.begin(), target.category_mask.end(), category) != target.category_mask.end();
                    }), "every stock category-selected target has the authored category: " + planet.name + "/" + target.name);
                }
                (void)planet_reduction_card(row, 1);
                const auto target = std::find_if(bindings.begin(), bindings.end(), [&](const auto& binding) {
                    return binding.type == row.type;
                });
                expect(target != bindings.end(), "live card retains a resolved stock target binding");
                if (planet.name == "Kuat" && target->name == "Star_Destroyer") {
                    expect(row.price && row.galaxy_wide && row.reduction == d("0.2"),
                        "Kuat publishes and queues its stock Star_Destroyer target at 80 credits from a 100-credit base");
                    kuat_card = true;
                }
                if (row.price && !ability.included_categories.empty()) category_price_card = true;
            }
        }
    }
    expect(prices == 21 && times == 4, "all 25 stock planet price/time ability records exercised");
    expect(kuat_card && category_price_card, "stock explicit and category price targets reach live cards and queues");
    std::cout << "income installed_data ran: mining, gambling and planet-global reduction contracts\n";
}
void publication_cache() {
    auto config = setup();
    config.income->types[1].gambling.reset();
    config.observer.emplace();
    auto& observer = *config.observer;
    observer.human_observers = {1}; observer.solo_reference_human = 1;
    // This source-publication fixture needs breakdown knowledge even after capture.
    // Discovery alone does not admit an income breakdown (WGUI-13).
    const auto intelligence = gc::bit(gc::Intelligence::income_breakdown);
    for (const auto& player : config.players) observer.players.push_back({player.player_id, false, false, intelligence});
    for (const auto& planet : config.planets) {
        gc::ObserverPlanet row; row.planet = planet.id;
        row.allegiance = row.target_owner = row.current_owner = row.current_controller = planet.owner;
        observer.planets.push_back(row);
    }
    observer.types.push_back({1000});
    for (const auto& player : config.players) for (const auto& planet : config.planets) {
        gc::ObserverRecord record; record.player = player.player_id; record.planet = planet.id;
        record.discovered = true; record.mask = intelligence;
        observer.records.push_back(record);
    }
    std::vector<gc::EconomyForecast> reference;
    std::vector<std::string> reference_hashes;
    std::optional<gc::EconomyForecast> completed_reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        auto game = take(gc::GalacticSession::create(config));
        std::size_t evidence_index = 0;
        const auto facts = [&]() -> const gc::EconomyForecast& { return *game.snapshot()->economy_forecast(); };
        const auto modifiers = [&](const gc::PlanetId id) {
            const auto& rows = facts().planets;
            return std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.planet == id; })->modifiers;
        };
        const auto record = [&]() {
            const auto hash = game.state_sha256();
            if (workers == 1) { reference.push_back(facts()); reference_hashes.push_back(hash); }
            else {
                expect(facts() == reference[evidence_index], "income publication exact page facts on 1/2/4/8");
                expect(hash == reference_hashes[evidence_index], "income publication state hash on 1/2/4/8");
            }
            ++evidence_index;
        };
        expect(modifiers(1) == std::optional(std::vector<gc::PlanetIncomeForecast::Modifier>{{1000, f(30)}}),
            "mining colony publication retains source amount before rounding");
        record();
        const auto before = facts(); const auto state = game.state_sha256();
        for (int i = 0; i < 3; ++i) take(game.apply_session_controls({}));
        expect(facts() == before && game.state_sha256() == state, "unchanged barriers reuse exact facts without state mutation");
        auto step = take(game.step(pool));
        expect(step.work.income_sources_gathered == 0 && step.work.income_modifier_rebuilds == 0,
            "unchanged income publication performs no source gather or modifier rebuild");
        take(game.submit(owner(game.completed_tick(), {1}, 1, 1, 2)));
        step = take(game.step(pool));
        expect(step.work.income_sources_gathered > 0 && step.work.income_modifier_rebuilds == 1,
            "ownership commit invalidates the income cache once");
        expect(modifiers(1) && modifiers(1)->empty(), "captured planet removes foreign mining source but stays known empty");
        record();
        take(game.submit(orbit(game.completed_tick(), {1}, 2, config.fleets[0].id, 3)));
        step = take(game.step(pool));
        expect(modifiers(3) == std::optional(std::vector<gc::PlanetIncomeForecast::Modifier>{{1000, f(20)}}),
            "moving a mining source updates its destination breakdown");
        record();
        const auto old_snapshot = game.snapshot();
        const std::vector<eawr::sim::EntityId> dead{config.fleets[0].members[0].id};
        take(game.apply_battle_losses(dead));
        expect(modifiers(3) && modifiers(3)->empty(), "battle-return deletion invalidates before publication");
        expect(old_snapshot->economy_forecast()->planets[2].modifiers
            && old_snapshot->economy_forecast()->planets[2].modifiers->size() == 1,
            "retained old snapshot owns its original modifier values");
        record();
        step = take(game.step(pool));
        expect(step.work.income_sources_gathered == 0 && step.work.income_modifier_rebuilds == 0,
            "post-return unchanged frame reuses the rebuilt cache");
        auto built_config = config;
        built_config.income->types[1].gambling = gc::GamblingIncomeAbility{f(1), {}, f(1), 1};
        gc::EconomicType structure; structure.type = 2000;
        structure.mining = gc::PlanetIncomeAbility{{}, f(5), f(1)};
        built_config.income->types.push_back(structure);
        for (auto& planet : built_config.production->planets) planet.offers[0].seconds = d("0.1");
        for (auto& offer : built_config.income->offers.mutable_rows()) offer.seconds = d("0.1");
        auto built = take(gc::GalacticSession::create(built_config));
        for (int tick = 0; tick < 3; ++tick) (void)take(built.step(pool)); // refresh base before the later source
        bool notified = false;
        built.set_native_production_outcome_handler([&](const gc::GalacticSession::NativeProductionOutcome& result) {
            if (!result.completed) return;
            notified = true;
            // GFD-A05/07: the callback follows the world commit. A publication here
            // must already see the created source, before the ordinary final snapshot.
            (void)take(built.add_credits(1, {}, f(1)));
            const auto& modifiers_at_commit = built.snapshot()->economy_forecast()->planets[0].modifiers;
            expect(modifiers_at_commit && modifiers_at_commit->size() == 2
                && modifiers_at_commit->back() == gc::PlanetIncomeForecast::Modifier{2000, f(5)},
                "completion callback publication sees the newly committed economic source");
        });
        take(built.submit(buy(built.completed_tick(), 1)));
        bool completed = false;
        for (int tick = 0; tick < 8 && !completed; ++tick) {
            const auto produced = take(built.step(pool));
            completed = !built.snapshot()->production()->planets[0].objects.empty();
            if (completed) expect(produced.work.income_sources_gathered > 0
                && produced.work.income_modifier_rebuilds == 1, "production completion invalidates before publication");
        }
        expect(completed && notified, "economic structure completes and notifies in bounded synthetic fixture");
        expect(built.snapshot()->economy_forecast()->planets[0].modifiers
            == std::optional(std::vector<gc::PlanetIncomeForecast::Modifier>{{1000, f(30)}, {2000, f(5)}}),
            "new economic structure is added to the retained source breakdown");
        const auto ordered = [&]() {
            std::vector<std::pair<IncomeLine::Kind, gc::TypeId>> result;
            for (const auto& line : *built.snapshot()->economy_forecast()->planets[0].breakdown)
                if (line.kind == IncomeLine::Kind::base || line.kind == IncomeLine::Kind::source)
                    result.emplace_back(line.kind, line.source_type);
            return result;
        };
        const std::vector expected_order{std::pair{IncomeLine::Kind::source, gc::TypeId{1000}},
            std::pair{IncomeLine::Kind::base, gc::TypeId{}}, std::pair{IncomeLine::Kind::source, gc::TypeId{2000}}};
        expect(ordered() == expected_order, "later source appends after the existing source and refreshed base");
        const auto saved_order = take(built.save_checkpoint_state());
        auto restored_order = take(gc::GalacticSession::create(built_config));
        take(restored_order.load_checkpoint_state(saved_order));
        expect(restored_order.snapshot()->economy_forecast()->planets[0].breakdown
            == built.snapshot()->economy_forecast()->planets[0].breakdown, "checkpoint retains modifier order");
        if (!completed_reference) completed_reference = *built.snapshot()->economy_forecast();
        else expect(*built.snapshot()->economy_forecast() == *completed_reference,
            "production page facts are exact on 1/2/4/8");
        const auto unchanged = take(built.step(pool));
        expect(unchanged.work.income_sources_gathered == 0 && unchanged.work.income_modifier_rebuilds == 0,
            "completed structure does not cause repeated source gathers");
        std::optional<std::pair<std::size_t, Fixed>> first_sample;
        bool updated = false;
        for (int tick = 0; tick < 30 && !updated; ++tick) {
            (void)take(built.step(pool));
            const auto& lines = *built.snapshot()->economy_forecast()->planets[0].breakdown;
            const auto at = std::find_if(lines.begin(), lines.end(), [](const auto& line) {
                return line.kind == IncomeLine::Kind::gambling && line.income.raw() != 0;
            });
            if (at == lines.end()) continue;
            const auto index = static_cast<std::size_t>(at - lines.begin());
            if (!first_sample) first_sample = std::pair{index, at->income};
            else if (at->income != first_sample->second) {
                expect(index == first_sample->first, "a changed gambling value keeps its insertion position");
                updated = true;
            }
        }
        expect(updated, "gambling sampled two distinct nonzero values in the bounded fixture");
        take(built.submit(orbit(built.completed_tick(), {1}, 2, built_config.fleets[0].id, 3)));
        take(built.submit(orbit(built.completed_tick(), {1}, 3, built_config.fleets[0].id, 1)));
        (void)take(built.step(pool));
        expect(ordered() == std::vector<std::pair<IncomeLine::Kind, gc::TypeId>>{
            {IncomeLine::Kind::base, 0}, {IncomeLine::Kind::source, 2000}, {IncomeLine::Kind::source, 1000}},
            "same-tick departure and return retains both lifecycle commits");
        take(built.submit(orbit(built.completed_tick(), {1}, 4, built_config.fleets[0].id, 3)));
        (void)take(built.step(pool));
        expect(ordered() == std::vector<std::pair<IncomeLine::Kind, gc::TypeId>>{
            {IncomeLine::Kind::base, 0}, {IncomeLine::Kind::source, 2000}},
            "departure removes the mining source identity");
        take(built.submit(orbit(built.completed_tick(), {1}, 5, built_config.fleets[0].id, 1)));
        (void)take(built.step(pool));
        expect(ordered() == std::vector<std::pair<IncomeLine::Kind, gc::TypeId>>{
            {IncomeLine::Kind::base, 0}, {IncomeLine::Kind::source, 2000}, {IncomeLine::Kind::source, 1000}},
            "returning source appends after the retained entries");
    }
}
void political_income_retention() {
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto config = setup(); config.income->types.clear(); config.income->sources.clear();
        config.fiscal->players[1].earns_planet_income = false;
        config.control.emplace(); auto& control = *config.control;
        control.change_seconds = f(7); control.max_ground_forces = 10;
        control.players = {{1, false, true, 1}, {2, true, false, 2}};
        control.relations = {{1, 1, true}, {1, 2, false}, {2, 1, false}, {2, 2, true}};
        control.types = {{1000, 0, false, false}};
        config.fiscal->contributions.emplace(); auto& rules = *config.fiscal->contributions;
        rules.political_curve = {{}, {f(2), d("0.5")}, {f(5), f(1)}};
        rules.factions = {{1, gc::IncomeAlignment::neutral}, {2, gc::IncomeAlignment::neutral}};
        for (const auto& planet : config.planets) {
            gc::ControlPlanet row; row.planet = planet.id; row.type = 900;
            row.ground_base = {planet.owner, 2}; control.planets.push_back(row);
            gc::PlanetControl state; state.planet = planet.id; state.initialized = true;
            state.current_player = state.target_player = planet.owner; state.current = state.target = f(2);
            state.political_income = f(-7); control.state.push_back(state);
            rules.planets.push_back({planet.id, gc::IncomeAlignment::neutral, {}});
        }
        for (const auto& route : config.routes) {
            control.routes.push_back({route.id, {}}); rules.routes.push_back({route.id, {}});
        }
        auto game = take(eawr::campaign::GameSession::create(config));
        std::vector<std::string> hashes;
        for (int tick = 0; tick < 2; ++tick) hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().snapshot()->control()->state[0].political_income == f(-7),
            "pure publication leaves the stored political source unchanged before collection");
        const auto identities = eawr::checkpoint::game_identities(config);
        auto restored = take(eawr::checkpoint::load_game_checkpoint(
            take(eawr::checkpoint::save_game_checkpoint(game, identities)), identities, {}, pool));
        bool collected = false;
        for (int tick = 0; tick < 4; ++tick) {
            const auto value = take(game.step(pool)); hashes.push_back(value.state_hash.get());
            expect(take(restored.session.step(pool)).state_hash.get() == value.state_hash.get(),
                "political source checkpoint continues equally across collection");
            collected |= value.galaxy_work.fiscal_cycles != 0;
        }
        expect(collected && game.galaxy().snapshot()->control()->state[0].political_income == f(-5),
            "WGEP-08 positive curve replaces the retained source using unmultiplied basic income");
        expect(game.galaxy().snapshot()->control()->state[1].political_income == f(-7),
            "WGEP-75 neutral owner retains its prior source");
        auto zero = config; zero.fiscal->contributions->political_curve[1].y = {};
        auto retained = take(gc::GalacticSession::create(zero));
        for (int tick = 0; tick < 5; ++tick) (void)take(retained.step(pool));
        expect(retained.snapshot()->control()->state[0].political_income == f(-7),
            "nonpositive curve returns retain the old source instead of deleting it");
        auto unit_curve = config; unit_curve.fiscal->contributions->political_curve[1].y = f(1);
        auto removed = take(gc::GalacticSession::create(unit_curve));
        for (int tick = 0; tick < 5; ++tick) (void)take(removed.step(pool));
        expect(removed.snapshot()->control()->state[0].political_income == Fixed{},
            "positive curve producing zero contribution removes the prior source");
        if (reference.empty()) reference = hashes; else expect(hashes == reference, "political income is deterministic on 1/2/4/8 workers");
    }
}
void add_landed_control(gc::GalacticSetup& config) {
    const auto source = config.fleets[0].members[0];
    config.fleets.erase(config.fleets.begin());
    config.control.emplace();
    auto& control = *config.control;
    control.change_seconds = f(7); control.max_ground_forces = 10;
    for (const auto& player : config.players)
        control.players.push_back({player.player_id, player.player_id == 2, player.player_id == 1, player.faction_id});
    for (const auto& a : config.players) for (const auto& b : config.players)
        control.relations.push_back({a.player_id, b.player_id, a.player_id == b.player_id});
    control.types = {{1000, 0, false, true}};
    for (const auto& planet : config.planets) {
        gc::ControlPlanet row; row.planet = planet.id; row.type = 900; row.surface_accessible = true;
        control.planets.push_back(row);
    }
    for (const auto& route : config.routes) control.routes.push_back({route.id, f(1)});
    control.planets[0].landed = {{source.id, source.type, 1}};
}
void land_return_publication() {
    auto config = setup();
    config.income->types[1].gambling.reset();
    config.observer.emplace();
    config.observer->human_observers = {1}; config.observer->solo_reference_human = 1;
    const auto intelligence = gc::bit(gc::Intelligence::income_breakdown);
    for (const auto& player : config.players) config.observer->players.push_back({player.player_id, false, false, intelligence});
    for (const auto& planet : config.planets) {
        gc::ObserverPlanet row; row.planet = planet.id;
        row.allegiance = row.target_owner = row.current_owner = row.current_controller = planet.owner;
        config.observer->planets.push_back(row);
    }
    config.observer->types.push_back({1000});
    for (const auto& player : config.players) for (const auto& planet : config.planets) {
        gc::ObserverRecord record; record.player = player.player_id; record.planet = planet.id;
        record.discovered = true; record.mask = intelligence;
        config.observer->records.push_back(record);
    }
    add_landed_control(config);
    std::optional<gc::EconomyForecast> reference;
    std::string reference_hash;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        auto game = take(gc::GalacticSession::create(config));
        (void)take(game.step(pool));
        expect(game.snapshot()->economy_forecast()->planets[0].modifiers
            == std::optional(std::vector<gc::PlanetIncomeForecast::Modifier>{{1000, f(30)}}),
            "land-return fixture warms the defender's landed mining source");
        bool notified = false;
        game.set_control_effects_handler([&](auto, auto) {
            notified = true;
            (void)take(game.add_credits(1, {}, f(1)));
            const auto& facts = *game.snapshot()->economy_forecast();
            expect(facts.planets[0].modifiers && facts.planets[0].modifiers->empty(),
                "land-return callback publication excludes the removed defender source");
            if (!reference) { reference = facts; reference_hash = game.state_sha256(); }
            else {
                expect(facts == *reference, "land-return callback exact page facts on 1/2/4/8");
                expect(game.state_sha256() == reference_hash, "land-return callback state hash on 1/2/4/8");
            }
            return eawr::core::Result<void>::success();
        });
        gc::ControlBattleReturn returned; returned.planet = 1;
        returned.invader = returned.winner = 2; returned.defender = 1; returned.land = true;
        take(game.apply_control_battle(returned));
        expect(notified, "land victory invokes the control callback");
    }
}
// The production reduction sources kept between ticks and the stored income inputs must follow every input they read:
// a session that kept them and a fresh restore of it (which recomputes everything) publish the same offers and hash after
// a source moves, a planet changes owner and credits change.
void income_memos_follow_inputs() {
    eawr::sim::InlineExecutor serial;
    auto config = setup();
    config.observer.emplace(); auto& observer = *config.observer;
    observer.human_observers = {1}; observer.solo_reference_human = 1;
    observer.players = {{1, false, false, 0, 1, {}}, {2, true, false, 0, 1, {}}};
    observer.types = {{1000, false, false, false}};
    for (const auto& planet : config.planets) {
        gc::ObserverPlanet facts; facts.planet = planet.id;
        facts.allegiance = facts.target_owner = facts.current_owner = facts.current_controller = planet.owner;
        observer.planets.push_back(facts);
        for (const auto& player : config.players)
            observer.records.push_back({player.player_id, planet.id, true, 0, 0, 0, {}});
    }
    std::sort(observer.records.begin(), observer.records.end(), [](const auto& a, const auto& b) {
        return std::pair{a.player, a.planet} < std::pair{b.player, b.planet};
    });
    auto game = take(gc::GalacticSession::create(config));
    game.set_hash_verification(true); // kept results are recomputed and refused when they differ (a saved stale one would also restore)
    const auto fleet = config.fleets[0].id;
    std::vector<std::vector<gc::ObservedProductionOffer>> seen;
    const auto compare = [&](const char* when) {
        const auto saved = take(game.save_checkpoint_state());
        auto fresh = take(gc::GalacticSession::create(config));
        fresh.set_hash_verification(true);
        if (const auto loaded = fresh.load_checkpoint_state(saved); !loaded) throw std::runtime_error(loaded.error().message);
        const auto cards = game.snapshot()->production_offers();
        const auto restored = fresh.snapshot()->production_offers();
        expect(!cards.empty() && std::ranges::equal(cards, restored), when);
        expect(game.cached_state_hash().get() == fresh.cached_state_hash().get(), when);
        seen.emplace_back(cards.begin(), cards.end());
    };
    std::uint64_t sequence{};
    const auto step = [&] { (void)take(game.step(serial)); };
    step(); compare("idle tick keeps the published offers");
    step(); compare("a second idle tick keeps them");
    take(game.submit(orbit(game.completed_tick(), {1}, ++sequence, fleet, 3))); step();
    compare("an income source moving to another planet reaches the offers");
    take(game.submit(owner(game.completed_tick(), {1}, ++sequence, 1, 2))); step();
    compare("a planet changing owner reaches the offers");
    step(); compare("the tick after an ownership change");
    take(game.submit(owner(game.completed_tick(), {1}, ++sequence, 1, 1))); step();
    compare("the planet returning to its owner reaches the offers");
    take(game.submit(buy(game.completed_tick(), ++sequence))); step();
    compare("a purchase changes credits without changing the offers' sources");
    take(game.submit(orbit(game.completed_tick(), {1}, ++sequence, fleet, 1))); step();
    compare("the source returning reaches the offers");
    std::size_t distinct{};
    for (std::size_t i = 0; i < seen.size(); ++i) {
        bool repeated = false;
        for (std::size_t j = 0; j < i && !repeated; ++j) repeated = std::ranges::equal(seen[i], seen[j]);
        if (!repeated) ++distinct;
    }
    expect(distinct >= 3, "the scenario really changes the published offers");
}
} // namespace
// #3003: the gathered query's inline category buffer keeps the general per-category maximum,
// with repeated categories and past the buffer's size.
void gathered_reduction_categories() {
    std::vector<gc::Planet> planets(1); planets[0].id = 1; planets[0].owner = 1;
    for (const std::uint32_t rows : {6U, 12U, 20U}) {
        gc::IncomeSetup income; income.planets = {{1, false, false, false}};
        gc::EconomicType type; type.type = 900;
        std::vector<gc::ProductionReduction> expected;
        for (std::uint32_t row = 0; row < rows; ++row) {
            const auto category = (row * 7) % 10; // out of order; categories repeat from the 11th row
            const auto value = Fixed::from_raw(Fixed::scale / 1000 * static_cast<std::int64_t>((row * 13) % 17 + 1));
            type.reductions.push_back({2000, category, value, true, false});
            expected.push_back({1, category, value});
        }
        income.types = {type}; income.sources = {{1, 900, 1, 1, false, true}};
        for (const bool price : {true, false})
            expect(take(gc::income_production_multiplier(income, planets, 1, 1, 2000, price))
                == take(gc::production_reduction_multiplier(price ? expected : std::vector<gc::ProductionReduction>{}, {}, price)),
                "gathered category maximum equals the general reduction multiplier");
    }
}
namespace {
void malformed_control_restore() {
    auto config = setup();
    config.income.reset();
    config.production.reset();
    config.fiscal.reset();
    add_landed_control(config);
    auto probe = take(gc::GalacticSession::create(config));
    // Construction fills the initially empty state table.
    const std::optional<gc::PoliticalControlSetup> control = *probe.snapshot()->control();
    expect(restore_message_after(config, control, [](auto&) {}).empty(), "unchanged control restores");
    expect(restore_message_after(config, control, [](auto& t) { t->relations[1].allied = true; }).empty(),
        "a changed stance between different players restores");
    const auto control_case = [&](const char* phrase, const char* label, auto mutate) {
        expect_refusal(restore_message_after(config, control, mutate), phrase, label);
    };
    control_case("service tables differ", "missing control is refused", [](auto& t) { t.reset(); });
    control_case("control roster differs", "short control state is refused", [](auto& t) { t->state.resize(1); });
    control_case("control roster differs", "empty live control state is refused", [](auto& t) { t->state.clear(); });
    control_case("control roster differs", "extra control state is refused", [](auto& t) { t->state.emplace_back(); });
    control_case("control roster differs", "reordered control state is refused", [](auto& t) { std::swap(t->state[0], t->state[1]); });
    control_case("control roster differs", "short control planets are refused", [](auto& t) { t->planets.pop_back(); });
    control_case("control roster differs", "unknown control planet is refused", [](auto& t) { t->planets.back().planet = 99; });
    control_case("control roster differs", "short control players are refused", [](auto& t) { t->players.pop_back(); });
    control_case("control roster differs", "unknown control player is refused", [](auto& t) { t->players.back().player = 99; });
    control_case("control routes differ", "missing control routes are refused", [](auto& t) { t->routes.clear(); });
    control_case("control relations differ", "short relation table is refused", [](auto& t) { t->relations.pop_back(); });
    control_case("control relations differ", "unknown relation player is refused", [](auto& t) { t->relations.back().other = 99; });
    control_case("control relations differ", "self hostility is refused", [](auto& t) { t->relations[0].allied = false; });
    control_case("unknown control player", "unknown current owner is refused", [](auto& t) { t->state[0].current_player = 99; });
    control_case("unknown control player", "unknown landed owner is refused", [](auto& t) { t->planets[0].landed[0].owner = 99; });
}
// Restore refuses service tables that the lookups cannot read: each case writes one violation into an
// otherwise valid checkpoint and expects its own cause, so a refusal for another reason cannot satisfy it.
void malformed_service_restore() {
    const auto config = setup();
    auto probe = take(gc::GalacticSession::create(config));
    const std::optional<gc::IncomeState> income = *probe.snapshot()->income();
    const std::optional<gc::ProductionSetup> production = probe.snapshot()->production();
    constexpr auto never = std::numeric_limits<std::uint64_t>::max();
    const auto& economy = config.player_economy;
    expect(restore_message_after(config, economy, [](auto&) {}).empty(), "unchanged player economy restores");
    const auto economy_case = [&](const char* phrase, const char* label, auto mutate) {
        expect_refusal(restore_message_after(config, economy, mutate), phrase, label);
    };
    economy_case("service tables differ", "missing economy is refused", [](auto& t) { t.reset(); });
    economy_case("economy roster differs", "short ledger is refused", [](auto& t) { t->players.pop_back(); });
    economy_case("economy roster differs", "empty ledger is refused", [](auto& t) { t->players.clear(); });
    economy_case("economy roster differs", "extra credit row is refused", [](auto& t) { t->players.emplace_back(); });
    economy_case("economy roster differs", "unknown account holder is refused", [](auto& t) { t->players.back().player = 99; });
    economy_case("economy roster differs", "reordered accounts are refused", [](auto& t) { std::swap(t->players[0], t->players[1]); });
    economy_case("negative fiscal credit cap", "negative fiscal cap is refused", [](auto& t) { t->players.back().credit_cap = f(-1); });
    expect(restore_message_after(config, income, [](auto&) {}).empty(), "unchanged income table restores");
    expect(restore_message_after(config, production, [](auto&) {}).empty(), "unchanged production table restores");
    const auto income_case = [&](const char* phrase, const char* label, auto mutate) {
        expect_refusal(restore_message_after(config, income, mutate), phrase, label);
    };
    const auto production_case = [&](const char* phrase, const char* label, auto mutate) {
        expect_refusal(restore_message_after(config, production, mutate), phrase, label);
    };
    income_case("gambling income rows are unordered", "gambling rows out of source order are refused", [](auto& t) {
        t->gambling = {{5, 1, 0, {}, false, 0}, {3, 1, 0, {}, false, 0}}; });
    income_case("gambling income row has no source", "gambling row without a source is refused", [](auto& t) {
        t->gambling = {{0, 1, 0, {}, false, 0}}; });
    income_case("income blockers are unordered", "blockers out of (planet, source) order are refused", [&](auto& t) {
        t->blockers = {{2, 1, 0, never}, {1, 1, 0, never}}; });
    income_case("income blockers are unordered", "duplicate blocker rows are refused", [&](auto& t) {
        t->blockers = {{1, 4, 0, never}, {1, 4, 0, never}}; });
    income_case("no source, no planet", "blocker on an unknown planet is refused", [&](auto& t) { t->blockers = {{99, 1, 0, never}}; });
    income_case("reversed frame range", "blocker expiring before it began is refused", [](auto& t) { t->blockers = {{1, 1, 10, 5}}; });
    income_case("blocker expiry differs", "blocker rows with a stale expiry scalar are refused", [](auto& t) { t->blockers = {{1, 1, 0, 100}}; });
    income_case("income profiles differ", "income profiles that differ from setup are refused", [](auto& t) { t->inputs.types.mutable_rows().pop_back(); });
    income_case("income offer basis differs", "income offer basis that differs from setup is refused", [](auto& t) { t->inputs.offers.mutable_rows().pop_back(); });
    income_case("income sources are unordered", "income sources out of order are refused", [](auto& t) {
        t->inputs.sources.push_back(t->inputs.sources.front()); });
    income_case("no identity, profile or owner", "income source with an unknown profile is refused", [](auto& t) {
        t->inputs.sources.back().type = 777; });
    production_case("queue limit differs", "production queue limit that differs from setup is refused", [](auto& t) { ++t->maximum_human_queue; });
    production_case("technology registry differs", "technology registry that differs from setup is refused", [](auto& t) {
        t->technology_types.push_back({5, 1, false, false, {}}); });
    production_case("fleet blocker declarations differ", "fleet blocker table that setup lacks is refused", [](auto& t) {
        t->fleet_blockers.emplace(); });
    production_case("payment or population policy differs", "player human flag that differs from setup is refused", [](auto& t) {
        t->players[0].human = !t->players[0].human; });
    production_case("payment or population policy differs", "pay-as-you-go flag that differs from setup is refused", [](auto& t) {
        t->players[0].pay_as_you_go = !t->players[0].pay_as_you_go; });
    production_case("census or lock table", "unordered census counts are refused", [](auto& t) {
        t->players[0].counts = {{5, 0, 0}, {3, 0, 0}}; });
    production_case("offers differ from setup", "production offers that differ from setup are refused", [&](auto& t) {
        t->planets[0].offers.front().price = f(101); });
    production_case("gates are out of range", "planet gate beyond the level range is refused", [](auto& t) { t->planets[0].ground_level = 9; });
    production_case("objects are unordered", "unordered production objects are refused", [](auto& t) {
        gc::ProductionObject a{}, b{}; a.id = 9; a.type = 1; a.owner = 1; b.id = 8; b.type = 1; b.owner = 1;
        t->planets[0].objects = {a, b}; });
    production_case("object identity or cost", "production object without a type is refused", [](auto& t) {
        gc::ProductionObject a{}; a.id = 9; a.owner = 1; t->planets[0].objects = {a}; });
    production_case("queue entry is invalid", "queue entry of an unlisted builder is refused", [](auto& t) {
        gc::ProductionEntry entry{}; entry.type = 2000; entry.builder = 99; t->planets[0].queues[0].push_back(entry); });
}
// WGEP-10: a unit at a planet its owner does not own counts for the planet's owner; an
// ownership change ends the old owner's units until they leave and arrive again.
void foreign_unit_income() {
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto config = setup();
        config.rules.fiscal_cycle_frames = 100000;
        gc::EconomicType upkeep; upkeep.type = 1000; upkeep.mining = gc::PlanetIncomeAbility{{}, f(-3), f(1)};
        config.income->types = {upkeep}; config.income->sources.clear();
        const auto fleet = config.fleets[1].id;
        expect(config.fleets[1].owner == 2 && config.planets[0].owner == 1, "the second fleet belongs to the other player");
        config.fleets.erase(config.fleets.begin());
        config.fleets[0].orbit = config.planets[1].id;
        auto game = take(gc::GalacticSession::create(config));
        std::vector<std::string> hashes;
        const auto step = [&](const gc::GameCommand& command) {
            take(game.submit(command));
            hashes.push_back(take(game.step(pool)).state_hash.get());
        };
        const auto actual = [&] { return game.snapshot()->economy_input_generation()->income->at(0).second; };
        expect(actual() == f(10), "the foreign fleet starts elsewhere");
        step(orbit(0, {2}, 1, fleet, 1));
        expect(actual() == f(7), "the planet's owner pays the foreign unit's upkeep");
        step(owner(1, {1}, 2, 1, 2));
        expect(actual() == f(7), "the new owner's unit counts for its owner");
        step(owner(2, {1}, 3, 1, 1));
        expect(actual() == f(10), "losing the planet ends the old owner's unit although it stays");
        const auto identities = eawr::checkpoint::game_identities(config);
        eawr::campaign::GameSession campaign = take(eawr::campaign::GameSession::create(config));
        for (const auto& command : {orbit(0, {2}, 1, fleet, 1), owner(1, {1}, 2, 1, 2), owner(2, {1}, 3, 1, 1)}) {
            take(campaign.submit(command)); take(campaign.step(pool));
        }
        const auto saved = take(eawr::checkpoint::save_game_checkpoint(campaign, identities));
        auto loaded = take(eawr::checkpoint::load_game_checkpoint(saved, identities, {}, pool));
        expect(take(eawr::checkpoint::save_game_checkpoint(loaded.session, identities)) == saved,
            "a withdrawn source restores from a checkpoint");
        step(orbit(3, {2}, 4, fleet, 3));
        step(orbit(4, {2}, 5, fleet, 1));
        expect(actual() == f(7), "the unit counts again after it leaves and arrives");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "foreign unit income is equal on 1/2/4/8 workers");
    }
}
// WGUI-13/192: another owner's planet publishes its rows only to a viewer who knows the breakdown; a faction that benefits
// from a corruption there always gets its own share.
void foreign_planet_publication() {
    for (const bool spied : {false, true}) {
        auto config = ability_fixture::ruins_setup(false);
        const auto planet = config.planets[0].id;
        const auto viewer = config.observer->human_observers.front();
        expect(config.planets[0].owner != viewer, "the fixture's first planet is foreign to the viewer");
        config.economy_corruption->planets[0].siphon = {};
        const auto piracy = static_cast<std::size_t>(gc::corruption_fixture::Type::piracy);
        config.economy_corruption->income_factors[piracy] = d("0.5");
        const auto mask = spied ? gc::bit(gc::Intelligence::income_breakdown) : gc::IntelligenceMask{};
        for (auto& row : config.observer->players) {
            row.default_intelligence = mask;
            row.benefits_from_corruption = row.player == viewer;
        }
        for (auto& row : config.observer->records) row.mask = mask;
        auto game = take(gc::GalacticSession::create(config));
        const auto& rows = game.snapshot()->economy_forecast()->planets;
        const auto row = std::find_if(rows.begin(), rows.end(), [&](const auto& value) { return value.planet == planet; });
        expect(row != rows.end() && row->actual.has_value() == spied && row->breakdown.has_value() == spied,
            "a foreign planet's income and rows need the viewer's own knowledge");
        expect(row != rows.end() && row->corruption_cut && row->corruption_cut->raw() > 0,
            "the viewer's corruption share is published with or without that knowledge");
    }
}
// WGEP-176/177/179: the planets whose income a human player is shown are calculated from the start of the campaign, so
// base income and trade stand after the start placements and before every source that comes later.
void shown_income_registers_before_later_sources() {
    using Kind = IncomeLine::Kind;
    using Order = std::vector<std::pair<Kind, eawr::sim::EntityId>>;
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto config = setup();
        config.rules.fiscal_cycle_frames = 60;
        gc::EconomicType gambling; gambling.type = 900; gambling.gambling = gc::GamblingIncomeAbility{f(1), {}, f(1), 9};
        gc::EconomicType visitor; visitor.type = 1000; visitor.mining = gc::PlanetIncomeAbility{f(1), {}, f(1)};
        gc::EconomicType tax; tax.type = 2000; tax.mining = gc::PlanetIncomeAbility{{}, f(-4), f(1)};
        config.income->types = {gambling, visitor, tax};
        config.production->planets[0].objects = {{60000, 2000, 1, {},
            gc::ProductionDomain::ground, gc::ProductionKind::structure}};
        config.fleets[0].orbit = 3;
        const auto hero = config.fleets[0].members[0].id;
        // Planets 1 and 3 of player 1 share a paying trade route.
        config.routes.back().from = 3; config.routes.back().to = 1;
        config.fiscal->contributions.emplace(); auto& rules = *config.fiscal->contributions;
        rules.political_curve = {{}, {f(5), f(1)}};
        rules.factions = {{1, gc::IncomeAlignment::neutral}, {2, gc::IncomeAlignment::neutral}};
        for (const auto& planet : config.planets) rules.planets.push_back({planet.id, gc::IncomeAlignment::neutral, {}});
        for (const auto& route : config.routes) rules.routes.push_back({route.id, {}});
        rules.routes.back().factor = d("0.5");
        config.observer.emplace(); auto& observer = *config.observer;
        observer.human_observers = {1}; observer.solo_reference_human = 1;
        for (const auto& player : config.players) observer.players.push_back({player.player_id, false, false, {}});
        for (const auto& planet : config.planets) {
            gc::ObserverPlanet row; row.planet = planet.id;
            row.allegiance = row.target_owner = row.current_owner = row.current_controller = planet.owner;
            observer.planets.push_back(row);
        }
        observer.types.push_back({1000});
        for (const auto& player : config.players) for (const auto& planet : config.planets) {
            gc::ObserverRecord record; record.player = player.player_id; record.planet = planet.id; record.discovered = true;
            if (planet.owner == player.player_id) record.mask = gc::owner_intelligence;
            else if (player.player_id == 1 && planet.id == 4) record.mask = gc::bit(gc::Intelligence::income); // a spied planet
            observer.records.push_back(record);
        }
        auto game = take(gc::GalacticSession::create(config));
        const auto order = [](const gc::GalacticSession& session, gc::PlanetId planet) {
            Order out;
            for (const auto& row : session.snapshot()->income()->modifier_order)
                if (row.planet == planet) out.emplace_back(static_cast<Kind>(row.kind), row.source);
            return out;
        };
        Order expected{{Kind::source, 60000}, {Kind::base, 0}, {Kind::trade, 0}};
        expect(order(game, 1) == expected, "a new campaign has the start structure, then base income and trade");
        expect(order(game, 4) == Order{{Kind::base, 0}}, "a foreign planet whose income the player knows is calculated too");
        Order foreign{{Kind::source, config.fleets[1].members[0].id}}; // player 2's own hero stands there from the start
        expect(order(game, 2) == foreign, "a foreign planet with unknown income has only its source before its owner's payment");

        std::vector<std::string> hashes;
        take(game.submit(orbit(0, {1}, 1, config.fleets[0].id, 1)));
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expected.emplace_back(Kind::source, hero);
        expect(order(game, 1) == expected, "a hero who arrives before the first payment stands after base income and trade");

        auto restored = take(gc::GalacticSession::create(config));
        take(restored.load_checkpoint_state(take(game.save_checkpoint_state())));
        expect(order(restored, 1) == expected, "a save keeps the order");
        const auto step = [&] {
            hashes.push_back(take(game.step(pool)).state_hash.get());
            expect(take(restored.step(pool)).state_hash.get() == hashes.back(), "the loaded campaign continues equally");
        };
        for (int tick = 0; tick < 10; ++tick) step();
        expect(game.clock().fiscal_cycle == 1, "no payment happened yet");
        expected.emplace_back(Kind::gambling, eawr::sim::EntityId{1});
        expect(order(game, 1) == expected, "the planet's first winnings come last");
        std::vector<Kind> shown;
        for (const auto& line : *game.snapshot()->economy_forecast()->planets[0].breakdown) shown.push_back(line.kind);
        const std::vector<Kind> listed{Kind::source, Kind::base, Kind::trade, Kind::source, Kind::gambling};
        std::erase_if(shown, [&](Kind kind) { return std::find(listed.begin(), listed.end(), kind) == listed.end(); });
        expect(shown == listed, "the published rows stand in that order");

        const auto change_owner = [&](std::uint64_t sequence, gc::PlayerId player) {
            for (auto* session : {&game, &restored})
                take(session->submit(owner(session->completed_tick(), {1}, sequence, 3, player)));
            step();
        };
        change_owner(2, 2);
        std::erase(expected, std::pair{Kind::trade, eawr::sim::EntityId{}});
        expect(order(game, 1) == expected, "a lost trade partner removes the trade entry without waiting for a payment");
        change_owner(3, 1);
        expected.emplace_back(Kind::trade, eawr::sim::EntityId{});
        expect(order(game, 1) == expected, "trade that comes back is a new entry at the end");
        expect(order(game, 2) == foreign, "the foreign planet is still not calculated");
        while (game.clock().fiscal_cycle == 1 && game.completed_tick() < 70) step();
        foreign.emplace_back(Kind::base, eawr::sim::EntityId{});
        expect(order(game, 1) == expected && order(game, 2) == foreign,
            "the payment keeps the entries and calculates every earning planet");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "the income order is equal on 1/2/4/8 workers");
    }
}
// LSA-49: the galactic AI and auto-resolve read a terrain effectiveness cell through this one function.
void terrain_effectiveness_cells() {
    for (const auto& [text, expected] : {std::pair{"1.25", d("1.25")}, std::pair{" 0.5 junk", d("0.5")}, std::pair{"text", d("0")},
            std::pair{"-1", d("0")}, std::pair{"0", d("0")}, std::pair{"", d("0")}})
        expect(eawr::campaign::terrain_effectiveness(text) == expected, std::string("LSA-49: terrain cell '") + text + "'");
}
} // namespace
int case_galactic_income_tests() {
    try { terrain_effectiveness_cells(); income_breakdown_rows(); mod_space_mining(); several_mining_blocks_per_object(); malformed_service_restore(); malformed_control_restore(); math_rules(); shared_target_context_matches_plain_calls(); owner_qualified_reductions(); filters(); planet_reduction_cards(); technology_price_planets(); technology_price_callbacks(); planet_income_ruins_lifecycle(); lifecycle_and_queues(); replay_checkpoint(); installed_data(); publication_cache(); political_income_retention(); land_return_publication();
        gathered_reduction_categories(); reduction_validation(); nonplanet_galaxy_wide_time(); nested_sources(); ruined_income_readers(); income_memos_follow_inputs(); foreign_unit_income(); foreign_planet_publication();
        shown_income_registers_before_later_sources(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return failures ? 1 : 0;
}
