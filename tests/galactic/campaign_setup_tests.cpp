#include <algorithm>
#include <cstdint>
#include <memory>
#include <limits>
#include <span>
#include <vector>
#include <iostream>
#include <cstddef>
#include <exception>
#include <string_view>
#include <stdexcept>
#include <string>
#include <optional>
#include "../support/env.hpp"
#include "../support/process_cpu.hpp"
#include "galactic_support.hpp"
#include "eawr/campaign/setup.hpp"
#include "eawr/campaign/load_notes.hpp"
#include "eawr/campaign/load_setup.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/galactic_world_immediate_host.hpp"
#include "eawr/campaign/story_rewards_live.hpp"
#include "eawr/campaign/control.hpp"
#include "eawr/campaign/story_plots.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/sim/galactic/graph.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "../../apps/viewer/src/galactic/fleet_visibility.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include "../support/temp_dir.hpp"
#include "../../src/script/foc/galactic_ai_actions.hpp"
#include "../../src/sim/galactic/observer_internal.hpp"
#include <map>
#include <tuple>
#include <utility>

namespace {
namespace cp = eawr::campaign;
namespace gc = eawr::sim::galactic;
namespace dg = eawr::data::galactic;
using galactic_test::expect;
using eawr::core::Result;
using Fixed = eawr::sim::math::Fixed;
Fixed f(std::int64_t n) { return Fixed::from_integer(n).value(); }
template <typename T> Result<T> refusal() {
    eawr::core::Diagnostic d; d.code = std::string(gc::diagnostic_codes::invalid_setup);
    d.message = "unimplemented WGS-U08 test provider";
    return Result<T>::failure(std::move(d));
}
dg::GalacticData data() {
    dg::GalacticData d;
    for (const auto& name : {"REBEL", "EMPIRE", "UNDERWORLD", "NEUTRAL"}) {
        dg::Faction faction; faction.name = name; faction.is_neutral = std::string_view(name) == "NEUTRAL";
        d.factions.push_back(faction);
    }
    dg::Planet a; a.name = "A"; a.galactic_position = dg::Position{f(0), f(0), f(0)}; a.behaviors = {"PLANET"};
    dg::Planet b = a; b.name = "B"; b.galactic_position->x = f(4);
    d.planets = {a, b};
    auto art = a; art.name = "Galaxy_Art"; art.behaviors = {"IDLE"};
    d.galaxy_art_objects.push_back(art); // A Planet-typed XML record, classified by the validated loader's WGS-01a boundary.
    dg::TradeRoute route; route.name = "AB"; route.point_a = "A"; route.point_b = "B"; route.hs_speed_factor = f(1);
    d.trade_routes = {route};
    d.constants = {{"MaximumFleetMovementDistance", "10", f(10)}, {"Fiscal_Cycle_Time_In_Secs", "45", f(45)}};
    dg::Campaign c; c.name = "Ordinary"; c.file = "data/xml/campaigns.xml";
    c.locations = {"Galaxy_Art", "A", "B"}; c.planets = {"A", "B"}; c.trade_routes = {"AB"};
    c.home_locations = {{"rebel", "A"}, {"REBEL", "B"}, {"EMPIRE", "Absent"}, {"UNDERWORLD", "B"}};
    c.starting_forces = {{"UNDERWORLD", "B", "Ship"}, {"REBEL", "A", "Ship"}, {"REBEL", "A", "Ship"},
        {"EMPIRE", "A", "Ship"}, {"Absent", "A", "Missing"}};
    c.special_case_production = {{"REBEL", "A", "Ship"}, {"REBEL", "A", "Ship"}};
    c.starting_active_player = "REBEL";
    d.campaigns.push_back(c);
    c.name = "Story"; c.is_story_campaign = true; c.supports_custom_settings = false; d.campaigns.push_back(c);
    c.name = "Tutorial"; c.tutorial = true; d.campaigns.push_back(c);
    c.name = "Multiplayer"; c.is_multiplayer = true; d.campaigns.push_back(c);
    return d;
}
eawr::units::GalacticTypeTable types() {
    eawr::units::GalacticType ship; ship.name = "Ship"; ship.object_class = "SpaceUnit";
    ship.can_hyperspace_without_ability = true; ship.build_requires_initial_placement = true;
    eawr::units::GalacticType base; base.name = "Base"; base.object_class = "StarBase";
    base.can_hyperspace_without_ability = false;
    eawr::units::GalacticTypeTable result; result.types = {ship, base}; return result;
}
cp::CampaignSetupOptions options(gc::PlayerId human = 1) {
    cp::CampaignSetupOptions o; o.seed = 999; o.forced_seed = 42;
    o.players = {{{1, 1, 0}, "REBEL", true}, {{2, 2, 0}, "EMPIRE", true},
        {{3, 3, 0}, "UNDERWORLD", true}, {{4, 4, 0}, "NEUTRAL", true}};
    for (gc::PlayerId id = 1; id <= 3; ++id)
        o.seats.push_back({gc::SeatId{id}, id, id == human ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, id == human ? 1U : 0U});
    o.solo_reference_human = human;
    o.types = {{7, "Ship"}, {8, "Base"}}; return o;
}
cp::CampaignSetupServices services(std::vector<std::string>& trace) {
    cp::CampaignSetupServices s;
    s.location = [&](const auto& location) {
        expect(location.initial_owner == 4 && (!location.planet || location.planet->owner == 4), "locations initially neutral");
        trace.push_back("location:" + location.original_type); return Result<void>::success();
    };
    s.mark_initial_placement = [&](const auto& mark) {
        trace.push_back("mark:" + std::to_string(mark.planet)); return Result<void>::success();
    };
    s.place = [&](const cp::StartingForceRequest& request, const eawr::sim::EntityId next, const auto&) {
        expect(request.target_allegiance == f(1), "target allegiance precedes delegated creation");
        trace.push_back("force:" + std::to_string(request.planet) + ":" + std::to_string(request.owner));
        cp::StartingForcePlacement placement;
        placement.fleets = {{next, request.owner, request.planet, {{next + 1, request.type}}}};
        placement.next_id = next + 2; placement.created = true;
        return Result<cp::StartingForcePlacement>::success(std::move(placement));
    };
    s.unify_human_guard_fleets = [&](const auto planet, const auto player, const auto& setup) {
        trace.push_back("unify:" + std::to_string(planet) + ":" + std::to_string(player));
        return Result<std::vector<gc::Fleet>>::success(setup.fleets);
    };
    s.political_control = [&](const auto& planet, std::span<const cp::StartingAllegiance> targets, const auto& setup) {
        expect(setup.fleets.size() == 4, "all authored forces exist before political initialization");
        expect(!targets.empty() && targets.front().target == f(1), "political service receives typed target amounts");
        trace.push_back("control:" + std::to_string(planet.id));
        // The test service chooses independently of force-record order: A's final record is
        // Empire, yet A's owner is Rebel. Real control arithmetic belongs to its own provider.
        return Result<gc::PlayerId>::success(planet.id == 1 ? 1 : 3);
    };
    s.credit_cap = [&](const auto& player, const auto& setup) {
        expect(setup.planets[0].owner == 1 && setup.planets[1].owner == 3, "credit caps follow complete control pass");
        trace.push_back("cap:" + std::to_string(player.player_id)); return Result<Fixed>::success(f(100));
    };
    s.home = [&](const auto& home) {
        trace.push_back("home:" + std::to_string(home.player)); return Result<void>::success();
    };
    s.assign_tech = [](const cp::CampaignTech& request, const auto&) {
        return Result<std::int64_t>::success(request.requested_current);
    };
    return s;
}
cp::CampaignSetupPlan plan(std::string_view name = "Ordinary", gc::PlayerId human = 1) {
    return cp::plan_campaign_setup(data(), types(), name, options(human)).value();
}
void load_resource_guards() {
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        std::vector<std::string> trace;
        auto providers = services(trace);
        providers.object_budget = 3; // Two planets and their route consume the budget.
        std::size_t placements{};
        const auto place = providers.place;
        providers.place = [&, place](const auto& request, auto next, const auto& setup) {
            ++placements; return place(request, next, setup);
        };
        providers.political_control = [](const auto&, std::span<const cp::StartingAllegiance> targets, const auto&) {
            expect(!targets.empty(), "skipped placement retains the authored political target");
            return Result<gc::PlayerId>::success(targets.empty() ? 4U : targets.front().player);
        };
        providers.credit_cap = [](const auto&, const auto& setup) {
            expect(setup.planets.front().owner == 1 && setup.planets.back().owner == 3,
                "a capped force pass leaves every planet bound to an existing faction");
            return Result<Fixed>::success(f(100));
        };
        auto root = cp::CampaignRoot::create(plan(), providers);
        if (!root) std::cerr << root.error().message << '\n';
        expect(bool(root), "object cap degrades complete placements instead of aborting the campaign");
        if (!root) continue;
        const auto& setup = root.value().game()->galaxy().setup();
        expect(placements == 1 && setup.fleets.empty() && setup.players.size() == 4,
            "first over-budget request is omitted and later requests never allocate or drop factions");
        expect(root.value().game()->galaxy().next_entity_id() == plan().first_free_entity_id(),
            "omitted placement does not consume the stable allocator frontier");
        const auto notes = root.value().load_notes();
        expect(std::any_of(notes.begin(), notes.end(), [](const auto& note) {
            return note.code == "EAWR-LOAD-1033" && note.classification == eawr::core::LoadCategory::unknown_degrade
                && note.action == eawr::core::LoadAction::skipped_placement;
        }), "placement cap reaches the root-owned C note snapshot");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        static_cast<void>(root.value().game()->step(executor).value());
        const auto hash = root.value().game()->state_sha256();
        if (reference.empty()) reference = hash; else expect(hash == reference, "capped campaign steps equally on 1/2/4/8 workers");
    }
    auto unsupported = plan().galaxy();
    unsupported.players.clear();
    for (gc::PlayerId id = 1; id <= gc::galactic_max_players + 1; ++id) unsupported.players.push_back({id, id, 0});
    const auto refused = gc::validate_setup(unsupported);
    expect(!refused && refused.error().message.find("#4286") != std::string::npos
        && refused.error().message.find(std::to_string(gc::galactic_max_players)) != std::string::npos,
        "player-count implementation limit remains explicit and names its follow-up");

    auto fiscal = plan().galaxy(); fiscal.rules.fiscal_cycle_frames = 1;
    fiscal.player_economy.emplace(); fiscal.fiscal.emplace();
    const auto maximum = std::numeric_limits<std::int64_t>::max();
    fiscal.fiscal->credit_cap_per_planet = Fixed::from_raw(maximum);
    for (const auto& player : fiscal.players) {
        fiscal.player_economy->players.push_back({player.player_id, {}, Fixed::from_raw(maximum), 0, 0});
        fiscal.fiscal->players.push_back({player.player_id, true, Fixed::from_raw(maximum)});
    }
    for (const auto& planet : fiscal.planets) fiscal.fiscal->planets.push_back({planet.id, Fixed::from_raw(maximum)});
    eawr::core::LoadNoteBuffer notes; eawr::core::LoadNoteCollector collector;
    expect(!gc::validate_setup(fiscal), "unbounded fiscal fixture exceeds current representation");
    cp::normalize_campaign_fiscal(*fiscal.fiscal, fiscal.planets.size(), notes, "FiscalFixture");
    expect(bool(gc::validate_setup(fiscal)), "fiscal sum, cap and difficulty products normalize before strict validation");
    const auto effective = *fiscal.fiscal;
    cp::normalize_campaign_fiscal(*fiscal.fiscal, fiscal.planets.size(), notes, "FiscalFixture");
    expect(*fiscal.fiscal == effective, "fiscal normalization is idempotent");
    auto game = gc::GalacticSession::create(fiscal);
    expect(bool(game), "saturated fiscal setup reaches a real session");
    if (game) {
        eawr::sim::InlineExecutor executor;
        const auto initial_cycle = game.value().clock().fiscal_cycle;
        for (unsigned i = 0; i < 3 && game.value().clock().fiscal_cycle == initial_cycle; ++i) {
            const auto advanced = game.value().step(executor);
            expect(bool(advanced), "saturated fiscal setup completes its first fiscal payment");
            if (!advanced) break;
        }
        expect(game.value().clock().fiscal_cycle == initial_cycle + 1, "repaired fiscal data is consumed by the fiscal service");
    }
    collector.merge(notes); const auto snapshot = collector.snapshot();
    for (const auto* code : {"EAWR-LOAD-1020", "EAWR-LOAD-1021", "EAWR-LOAD-1022"})
        expect(std::any_of(snapshot.begin(), snapshot.end(), [&](const auto& note) { return note.code == code; }),
            "every fiscal degradation family emits a load note");
    auto large = data(); auto& selected = large.campaigns.front();
    selected.planets.clear(); selected.locations.clear(); selected.trade_routes.clear();
    selected.starting_forces.clear(); selected.special_case_production.clear(); selected.home_locations.clear();
    large.planets.clear();
    for (std::size_t i = 0; i < 4097; ++i) {
        dg::Planet planet; planet.name = "P" + std::to_string(i); planet.behaviors = {"PLANET"};
        planet.galactic_position = dg::Position{f(static_cast<std::int64_t>(i) * 100), {}, {}};
        selected.planets.push_back(planet.name); selected.locations.push_back(planet.name);
        large.planets.push_back(std::move(planet));
    }
    const auto capped = cp::plan_campaign_setup(large, types(), "Ordinary", options());
    expect(bool(capped), "graph resource cap runs before graph construction can abort");
    if (capped) expect(capped.value().galaxy().planets.size() == 4096 && capped.value().locations().size() == 4096
        && std::any_of(capped.value().load_notes().begin(), capped.value().load_notes().end(),
            [](const auto& note) { return note.code == "EAWR-LOAD-1036"; }),
        "graph cap retains source prefix and publishes a plan-owned C note");
}
void numeric_campaign_load() {
    struct Tree {
        std::filesystem::path root = std::filesystem::temp_directory_path() /
            ("eawr-numeric-campaign-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        ~Tree() { eawr::testing::remove_temp_directory(root); }
    } tree;
    std::filesystem::create_directories(tree.root / "XML");
    const auto write = [&](const char* name, const std::string_view xml) { std::ofstream out(tree.root / "XML" / name); out << xml; };
    write("GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    write("FactionFiles.xml", "<Faction_Files><File>Factions.xml</File></Faction_Files>");
    write("CampaignFiles.xml", "<Campaign_Files><File>Campaigns.xml</File></Campaign_Files>");
    write("HardpointDataFiles.xml", "<Hard_Point_Files/>");
    write("SFXEventFiles.xml", "<SFXEvent_Files/>");
    write("TradeRouteFiles.xml", "<Trade_Route_Files/>");
    write("Objects.xml", R"xml(<Types><Planet Name="Place"><Behavior>PLANET</Behavior><Galactic_Position>0,0,0</Galactic_Position>
        <Additional_Population_Capacity>2.9</Additional_Population_Capacity></Planet>
        <SpaceUnit Name="NumericShip"><Behavior>DUMMY_STARSHIP</Behavior><Hyperspace_Speed>1</Hyperspace_Speed>
        <Squadron_Capacity>-1.9</Squadron_Capacity><Tech_Level>text</Tech_Level>
        <Build_Advances_Tech_Level>-1</Build_Advances_Tech_Level></SpaceUnit>
        <UpgradeObject Name="TechUpgrade"><Tech_Level>7</Tech_Level></UpgradeObject></Types>)xml");
    write("Factions.xml", R"xml(<Factions><Faction Name="Side"><Is_Playable>Yes</Is_Playable>
        <Base_Population_Capacity>2.9</Base_Population_Capacity></Faction>
        <Faction Name="Neutral"><Is_Neutral>Yes</Is_Neutral></Faction></Factions>)xml");
    write("Campaigns.xml", R"xml(<Campaigns><Campaign Name="Numeric"><Locations>Place</Locations>
        <Sort_Order>2.9</Sort_Order><Starting_Forces>Side, Place, NumericShip</Starting_Forces></Campaign></Campaigns>)xml");
    write("GameConstants.xml", "<GameConstants><MaximumFleetMovementDistance>10</MaximumFleetMovementDistance>"
        "<Fiscal_Cycle_Time_In_Secs>1</Fiscal_Cycle_Time_In_Secs><AutoResolveDisplayTime>text</AutoResolveDisplayTime></GameConstants>");
    const std::vector<eawr::vfs::MountSpec> mounts{{"numeric", tree.root, "data", {}}};
    const auto files = eawr::vfs::Vfs::mount(mounts).value();
    const auto catalog = eawr::data::load_catalog(files, eawr::data::Profile::foc).value();
    const auto loaded = dg::load_galactic_data(files, catalog.catalog).value();
    const auto parsed = eawr::units::galactic_type_table(catalog.catalog);
    const auto* upgrade = parsed.find("TechUpgrade");
    expect(upgrade && upgrade->tech_level == 7, "authored logical upgrade tech reaches the galactic type table");
    if (upgrade) {
        cp::ProductionPreparation factors;
        factors.price_multiplier = f(1); factors.corruption_price_multiplier = f(1); factors.tech_purchase_multiplier = f(1);
        factors.time_multiplier = f(1); factors.base_tech_multiplier = f(1); factors.ai_time_multiplier = f(1);
        factors.corruption_time_multiplier = f(1); factors.factory_count = 1;
        const auto offer = cp::prepare_production_offer(*upgrade, {}, factors);
        expect(offer && offer.value().tech == 7, "galactic production offer consumes the upgrade's authored tech level");
    }
    cp::CampaignSetupOptions opts;
    opts.players = {{{1, 1, 0}, "Side", true}, {{2, 2, 0}, "Neutral", true}};
    opts.types = {{1, "NumericShip"}};
    const auto planned = cp::plan_campaign_setup(loaded, parsed, "Numeric", opts);
    if (!planned) std::cerr << planned.error().message << '\n';
    expect(static_cast<bool>(planned), "LSA-01/02/03/04/07/08/42 synthetic numeric fixture reaches campaign setup");
    if (planned) expect(planned.value().original_type(1)->squadron_capacity == 4294967295LL
        && planned.value().original_type(1)->build_advances_tech_level == 4294967295LL,
        "campaign retains wrapped unsigned authoring rather than defaulting or rejecting");
}
// #12702: a campaign with `count` planets and a planet ability with `count` applicable and excluded unit types.
// Returns the processor milliseconds of one load, from the files to the campaign plan and the compiled ability, without
// the planet graph: that measures every pair of planets, whatever the length of the list, and has its own planet limit.
// One measurement covers all `repeats`, so a short load stays far above the 16 ms steps of the Windows process clock.
double long_authored_lists(const std::size_t count, const std::size_t repeats) {
    struct Tree {
        std::filesystem::path root = std::filesystem::temp_directory_path() /
            ("eawr-long-lists-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        ~Tree() { eawr::testing::remove_temp_directory(root); }
    } tree;
    std::filesystem::create_directories(tree.root / "XML");
    const auto write = [&](const char* name, const std::string_view xml) { std::ofstream out(tree.root / "XML" / name); out << xml; };
    std::vector<std::string> planets, units;
    std::string planet_list, unit_list, excluded_list, objects = "<Types>";
    for (std::size_t i = 0; i < count; ++i) {
        planets.push_back("Long_List_Planet_" + std::to_string(10000 + i));
        units.push_back("Long_List_Unit_" + std::to_string(10000 + i));
        planet_list += planets.back() + ", ";
        unit_list += units.back() + ", ";
        if (i + 1 < count) excluded_list += units.back() + ", ";
        objects += "<Planet Name=\"" + planets.back() + "\"><Behavior>PLANET</Behavior><Galactic_Position>" + std::to_string(i)
            + ",0,0</Galactic_Position></Planet><SpaceUnit Name=\"" + units.back()
            + "\"><CategoryMask>Capital</CategoryMask><Build_Cost_Credits>10</Build_Cost_Credits></SpaceUnit>";
    }
    objects += "<Planet Name=\"Source\"><Behavior>PLANET</Behavior><Abilities>"
        "<Reduce_Production_Price_Ability Name=\"Price\"><Applicable_Unit_Types>" + unit_list + "</Applicable_Unit_Types>"
        "<Price_Reduction_Percentage>0.25</Price_Reduction_Percentage></Reduce_Production_Price_Ability>"
        "<Reduce_Production_Time_Ability Name=\"Time\"><Applicable_Unit_Categories>Capital</Applicable_Unit_Categories>"
        "<Excluded_Unit_Types>" + excluded_list + "</Excluded_Unit_Types>"
        "<Time_Reduction_Percentage>0.25</Time_Reduction_Percentage></Reduce_Production_Time_Ability></Abilities></Planet></Types>";
    expect(planet_list.size() > 10000 && unit_list.size() > 10000 && excluded_list.size() > 10000,
        "every authored list is longer than 10,000 characters");
    write("GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    write("FactionFiles.xml", "<Faction_Files><File>Factions.xml</File></Faction_Files>");
    write("CampaignFiles.xml", "<Campaign_Files><File>Campaigns.xml</File></Campaign_Files>");
    write("HardpointDataFiles.xml", "<Hard_Point_Files/>");
    write("SFXEventFiles.xml", "<SFXEvent_Files/>");
    write("TradeRouteFiles.xml", "<Trade_Route_Files/>");
    write("Objects.xml", objects);
    write("Factions.xml", R"xml(<Factions><Faction Name="Side"><Is_Playable>Yes</Is_Playable></Faction>
        <Faction Name="Neutral"><Is_Neutral>Yes</Is_Neutral></Faction></Factions>)xml");
    write("Campaigns.xml", "<Campaigns><Campaign Name=\"Long\"><Locations>" + planet_list + "</Locations></Campaign></Campaigns>");
    write("GameConstants.xml", "<GameConstants/>");

    std::vector<cp::EconomicTypeBinding> bindings;
    for (std::size_t i = 0; i < count; ++i) bindings.push_back({units[i], i + 1});
    const auto load = [&] {
        const std::vector<eawr::vfs::MountSpec> mounts{{"long", tree.root, "data", {}}};
        const auto files = eawr::vfs::Vfs::mount(mounts).value();
        const auto catalog = eawr::data::load_catalog(files, eawr::data::Profile::foc).value();
        auto loaded = dg::load_galactic_data(files, catalog.catalog).value();
        const auto parsed = eawr::units::galactic_type_table(catalog.catalog);
        const auto economics = eawr::units::galactic_economic_table(catalog.catalog);
        cp::CampaignSetupOptions opts;
        opts.players = {{{1, 1, 0}, "Side", true}, {{2, 2, 0}, "Neutral", true}};
        auto planned = cp::plan_campaign_setup(loaded, parsed, "Long", opts);
        cp::EconomicTargetContext targets(parsed, bindings);
        const auto found = std::find_if(economics.types.begin(), economics.types.end(), [](const auto& row) { return row.name == "Source"; });
        if (found == economics.types.end() || found->reductions.size() != 2) throw std::runtime_error("long unit list abilities did not load");
        auto compiled = cp::prepare_economic_type(*found, count + 1, {}, targets);
        return std::tuple(std::move(loaded), std::move(planned), *found, std::move(compiled));
    };
    std::optional<decltype(load())> last;
    const auto load_start = eawr::testing::process_cpu_ms();
    for (std::size_t i = 0; i < repeats; ++i) last.emplace(load());
    const auto load_ms = eawr::testing::process_cpu_ms() - load_start;
    const auto& [loaded, planned, source, compiled] = *last;

    const auto* campaign = loaded.campaign("Long");
    expect(campaign && campaign->locations == planets && campaign->planets == planets, "a long Locations list keeps every planet in order");
    expect(static_cast<bool>(planned), "a campaign with a long Locations list plans");
    if (planned) {
        const auto& locations = planned.value().locations();
        expect(planned.value().galaxy().planets.size() == count && locations.size() == count, "the plan keeps every long-list planet");
        bool same = locations.size() == count;
        for (std::size_t i = 0; same && i < count; ++i) same = locations[i].original_type == planets[i] && locations[i].planet;
        expect(same, "every long-list location resolves to its planet");
    }
    expect(source.reductions[0].included_types == units, "a long Applicable_Unit_Types list keeps every type");
    expect(source.reductions[1].excluded_types == std::vector<std::string>(units.begin(), units.end() - 1),
        "a long Excluded_Unit_Types list keeps every type");
    expect(static_cast<bool>(compiled), "the long-list abilities compile");
    if (compiled) {
        const auto& rows = compiled.value().reductions;
        expect(std::count_if(rows.begin(), rows.end(), [](const auto& row) { return row.price; }) == static_cast<std::ptrdiff_t>(count),
            "every applicable unit type gets its price reduction");
        expect(std::count_if(rows.begin(), rows.end(), [](const auto& row) { return !row.price; }) == 1
            && std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return !row.price && row.type == count; }),
            "only the one type missing from the exclusions gets the time reduction");
    }
    if (!planned) throw std::runtime_error("the long-list campaign did not plan");
    const auto& galaxy = planned.value().galaxy();
    bool graphs = true;
    const auto graph_start = eawr::testing::process_cpu_ms();
    for (std::size_t i = 0; i < repeats; ++i)
        graphs = graphs && gc::PlanetGraph::build(galaxy.planets, galaxy.routes, *galaxy.rules.maximum_fleet_movement_distance).has_value();
    const auto graph_ms = eawr::testing::process_cpu_ms() - graph_start;
    expect(graphs, "the planet graph of a long list builds");
    std::cout << "long lists " << count << " x" << repeats << ": load " << load_ms << " ms, of which planet graph " << graph_ms << " ms\n";
    return (load_ms - graph_ms) / static_cast<double>(repeats);
}
void long_lists_load_whole() {
    // Eight times the entries takes about eight times as long; a scan of the list per entry took over forty times.
    // Processor time, the best of three runs and a limit between the two keep a busy machine from failing this.
    const auto best = [](const std::size_t count, const std::size_t repeats) {
        return std::min({long_authored_lists(count, repeats), long_authored_lists(count, repeats), long_authored_lists(count, repeats)});
    };
    const auto small = best(500, 16), large = best(4000, 1);
    std::cout << "long lists: 500 entries " << small << " ms, 4000 entries " << large << " ms, ratio " << large / small << '\n';
    expect(large < small * 20, "long lists load in linear time");
}
// #12702: the message for a cap that is too high names the tag, the value, the planets and the highest value allowed.
void credit_cap_message() {
    constexpr std::size_t planets = 800;
    auto large = data(); auto& campaign = large.campaigns.front();
    campaign.planets.clear(); campaign.locations.clear(); campaign.trade_routes.clear();
    campaign.starting_forces.clear(); campaign.special_case_production.clear(); campaign.home_locations.clear();
    large.planets.clear();
    for (std::size_t i = 0; i < planets; ++i) {
        dg::Planet planet; planet.name = "P" + std::to_string(i); planet.behaviors = {"PLANET"};
        planet.galactic_position = dg::Position{f(static_cast<std::int64_t>(i)), {}, {}};
        campaign.planets.push_back(planet.name); campaign.locations.push_back(planet.name);
        large.planets.push_back(std::move(planet));
    }
    auto opts = options();
    opts.fiscal_players = std::vector<gc::FiscalPlayer>{{1, true, f(1)}, {2, true, f(1)}, {3, true, f(1)}, {4, false, f(1)}};
    const auto cap_note = [](const cp::CampaignSetupPlan& plan) -> const eawr::core::LoadNote* {
        for (const auto& note : plan.load_notes()) if (note.code == "EAWR-LOAD-1021") return &note;
        return nullptr;
    };
    large.constants.push_back({"Credit_Cap_Per_Planet", "100000000", f(100'000'000)});
    const auto fits = cp::plan_campaign_setup(large, types(), "Ordinary", opts);
    expect(fits && fits.value().fiscal()->credit_cap_per_planet == f(100'000'000) && !cap_note(fits.value()),
        "a cap of 100 million on 800 planets is used as authored");
    large.constants.back() = {"Credit_Cap_Per_Planet", "1000000000", f(1'000'000'000)};
    const auto highest = std::to_string(std::numeric_limits<std::int64_t>::max() / static_cast<std::int64_t>(planets) / Fixed::scale);
    const auto names_all = [&](const std::string_view text) {
        for (const std::string& part : {std::string("Credit_Cap_Per_Planet"), std::string("1000000000"), std::string("800 planets"), highest})
            if (text.find(part) == std::string_view::npos) return false;
        return true;
    };
    const auto lowered = cp::plan_campaign_setup(large, types(), "Ordinary", opts);
    expect(static_cast<bool>(lowered), "a cap that is too high is lowered, not refused");
    if (!lowered) return;
    const auto* note = cap_note(lowered.value());
    expect(note && note->tag == "Credit_Cap_Per_Planet" && note->authored_value == "1000000000"
        && note->effective_value.starts_with(highest) && names_all(note->message),
        "the load note names the tag, the value, the planets and the highest value allowed");
    // A setup that does not come from the campaign loader is still refused, with the same facts.
    auto direct = lowered.value().galaxy();
    direct.fiscal = lowered.value().fiscal();
    direct.fiscal->credit_cap_per_planet = f(1'000'000'000);
    direct.player_economy.emplace();
    for (const auto& player : direct.players) direct.player_economy->players.push_back({player.player_id, {}, {}, 0, 0});
    const auto refused = gc::validate_setup(direct);
    expect(!refused && names_all(refused.error().message), "the refusal names the tag, the value, the planets and the highest value allowed");
}
// #8687: a type that production never offers is booked to the layer and file that define it, not to the stock game.
void unoffered_types_name_their_layer() {
    struct Tree {
        std::filesystem::path root = std::filesystem::temp_directory_path() /
            ("eawr-unoffered-types-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        ~Tree() { eawr::testing::remove_temp_directory(root); }
    } tree;
    const auto write = [&](const char* layer, const char* name, const std::string_view xml) {
        std::filesystem::create_directories(tree.root / layer / "XML");
        std::ofstream out(tree.root / layer / "XML" / name); out << xml;
    };
    write("stock", "GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    write("stock", "FactionFiles.xml", "<Faction_Files/>");
    write("stock", "CampaignFiles.xml", "<Campaign_Files/>");
    write("stock", "HardpointDataFiles.xml", "<Hard_Point_Files/>");
    write("stock", "SFXEventFiles.xml", "<SFXEvent_Files/>");
    write("stock", "Objects.xml", R"xml(<Types><SpaceUnit Name="StockShip"><Behavior>DUMMY_STARSHIP</Behavior>
        <Build_Tab_Space_Units>Yes</Build_Tab_Space_Units></SpaceUnit></Types>)xml");
    write("mod", "GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File><File>ModObjects.xml</File></Game_Object_Files>");
    write("mod", "ModObjects.xml", R"xml(<Types>
        <SpaceUnit Name="ModShip"><Behavior>DUMMY_STARSHIP</Behavior><Build_Tab_Space_Units>Yes</Build_Tab_Space_Units></SpaceUnit>
        <SpaceUnit Name="ModVariant"><Variant_Of_Existing_Type>StockShip</Variant_Of_Existing_Type></SpaceUnit></Types>)xml");
    const std::vector<eawr::vfs::MountSpec> mounts{{"mod", tree.root / "mod", "data", {}}, {"stock", tree.root / "stock", "data", {}}};
    const auto files = eawr::vfs::Vfs::mount(mounts).value();
    const auto loaded = eawr::data::load_catalog(files, eawr::data::Profile::foc).value();
    const auto types = eawr::units::galactic_type_table(loaded.catalog);
    eawr::core::LoadNoteBuffer buffer;
    for (const auto* name : {"StockShip", "ModShip", "ModVariant"}) {
        const auto* type = types.find(name);
        const auto resolved = loaded.catalog.resolve(name, eawr::data::Category::game_object);
        const auto* tab = resolved ? resolved.value().value("Build_Tab_Space_Units") : nullptr;
        expect(type && tab, "the unoffered-type fixture loads its three types with a build tab");
        if (type && tab) cp::campaign_unoffered_type_note(&buffer, loaded.catalog, *type, tab->value, "Build_Cost_Credits is below 1");
    }
    eawr::core::LoadNoteCollector collector;
    collector.merge(buffer);
    const auto notes = collector.snapshot();
    const auto booked = [&](const std::string_view object, const std::string_view layer, const std::string_view file) {
        return std::count_if(notes.begin(), notes.end(), [&](const auto& note) {
            return note.code == "EAWR-LOAD-1240" && note.object == object && note.layer.mod_id == layer && note.file == file
                && note.line && note.action == eawr::core::LoadAction::skipped_object; }) == 1;
    };
    expect(notes.size() == 3, "one note per unoffered type");
    expect(booked("StockShip", "stock", "data/xml/objects.xml"), "a stock type is booked to the stock file");
    expect(booked("ModShip", "mod", "data/xml/modobjects.xml"), "a mod type is booked to the mod file");
    expect(booked("ModVariant", "mod", "data/xml/modobjects.xml"),
        "a mod variant that inherits its build tab from stock is booked to the mod file that defines it");
    eawr::core::degradation::reset_for_tests();
    eawr::core::degradation::SessionInfo session;
    session.mods = {"1125571106"}; session.mod_layers = {"mod"};
    eawr::core::degradation::begin_session(std::move(session));
    eawr::core::degradation::record_load_notes(notes);
    std::uint64_t mod_rows{}, stock_rows{};
    for (const auto& row : eawr::core::degradation::snapshot().classes) if (row.code == "EAWR-LOAD-1240")
        (row.source == "1125571106" ? mod_rows : stock_rows) += row.objects;
    expect(mod_rows == 2 && stock_rows == 1, "the degradation ledger counts the mod's skipped types under the mod");
    eawr::core::degradation::reset_for_tests();
}
void signed_loader_campaign() {
    expect(gc::observer_detail::nearby({}, {f(4), {}, {}}, f(-5))
        && !gc::observer_detail::nearby({}, {f(5), {}, {}}, f(-5)),
        "WGUI-04 negative observer range uses magnitude and retains strict squared-distance boundary");
    const auto directory = std::filesystem::temp_directory_path() /
        ("eawr-signed-campaign-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(directory / "XML");
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{directory};
    const auto write = [&](std::string_view file, std::string_view xml) { std::ofstream out(directory / "XML" / file); out << xml; };
    write("GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    write("HardpointDataFiles.xml", "<Hard_Point_Files/>");
    write("FactionFiles.xml", "<Faction_Files/>"); write("CampaignFiles.xml", "<Campaign_Files/>");
    write("SFXEventFiles.xml", "<SFXEvent_Files/>");
    write("Objects.xml", R"xml(<Types>
      <SpaceUnit Name="Ship"><Hyperspace_Speed>-2</Hyperspace_Speed><Build_Cost_Credits>-1</Build_Cost_Credits><Build_Time_Seconds>-1</Build_Time_Seconds><Build_Requires_Initial_Placement>Yes</Build_Requires_Initial_Placement></SpaceUnit>
      <StarBase Name="Base"><Hyperspace_Speed>0</Hyperspace_Speed></StarBase>
    </Types>)xml");
    const std::vector mounts{eawr::vfs::MountSpec{"fixture", directory, "data", {}}};
    const auto filesystem = eawr::vfs::Vfs::mount(mounts).value();
    const auto catalog = eawr::data::load_catalog(filesystem, eawr::data::Profile::foc).value();
    const auto loaded_types = eawr::units::galactic_type_table(catalog.catalog);
    auto signed_data = data();
    signed_data.constants.front().number = f(-1);
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto planned = cp::plan_campaign_setup(signed_data, loaded_types, "Ordinary", options()).value();
        expect(planned.original_type(7)->build_cost_credits == f(-1)
            && planned.original_type(7)->build_time_seconds == f(4294967295LL), "retail values survive XML loader and campaign planning");
        std::vector<std::string> trace;
        auto campaign = cp::CampaignRoot::create(planned, services(trace)).value();
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        static_cast<void>(campaign.game()->step(executor).value());
        const auto hash = campaign.game()->state_sha256();
        if (reference.empty()) reference = hash;
        else expect(hash == reference, "signed XML fixture loads and steps the campaign equally on 1/2/4/8 workers");
    }
}

void full_initial_control() {
    std::vector<std::string> trace;
    auto live = services(trace);
    live.political_control = {};
    live.initial_political_control = [](const auto&, const auto& setup) {
        gc::PoliticalControlSetup presence;
        presence.change_seconds = f(7); presence.max_ground_forces = 10;
        for (const auto& player : setup.players)
            presence.players.push_back({player.player_id, player.player_id == 4, player.player_id != 4, player.faction_id});
        for (const auto& a : presence.players) for (const auto& b : presence.players)
            presence.relations.push_back({a.player, b.player, a.player == b.player});
        presence.types = {{7, 1, false, false}};
        for (const auto& planet : setup.planets) {
            gc::ControlPlanet row; row.planet = planet.id; row.type = 100 + planet.id;
            row.surface_accessible = true; row.ground_base = {planet.id == 1 ? 1U : 3U, 2};
            presence.planets.push_back(row);
        }
        for (const auto& route : setup.routes) presence.routes.push_back({route.id, f(1)});
        return cp::prepare_initial_control(setup, std::move(presence));
    };
    live.credit_cap = [&](const auto& player, const auto& setup) {
        expect(setup.control && setup.control->state[0].current_player == 1 && setup.control->state[1].current_player == 3,
            "complete initial control is retained before credit caps");
        expect(setup.planets[0].owner == 1 && setup.planets[1].owner == 3, "owners commit before credit caps");
        return Result<Fixed>::success(f(player.player_id * 100));
    };
    auto root = cp::CampaignRoot::create(plan(), live);
    expect(bool(root), "CampaignRoot accepts full initial control without an owner-only hook");
    if (root) {
        const auto& setup = root.value().game()->galaxy().setup();
        expect(setup.control && setup.control->state[0].current == f(2) && setup.control->state[0].target == f(2),
            "root retains CGS-02 current/target state without trade");
        expect(root.value().game()->galaxy().snapshot()->control()->state == setup.control->state,
            "session construction preserves root initial state");
    }
    const auto valid = live.initial_political_control;
    live.initial_political_control = [valid](const auto& p, const auto& setup) {
        auto result = valid(p, setup); result.value().state.front().target = f(4); return result;
    };
    expect(!cp::CampaignRoot::create(plan(), live), "partial current/target initialization refuses");
}
void victory_authoring_contracts() {
    auto d = data();
    d.campaigns[0].human_victory_conditions = {"gAlAcTiC_CrEdItS_Accrued", "Galactic_Credits_Accrued"};
    d.campaigns[0].ai_victory_conditions = {"Galactic_Cycles_Elapsed"};
    d.campaigns[0].human_victory_credit_target = 17;
    d.campaigns[0].ai_victory_cycle_limit = 60;
    auto opts = options(2); // starting faction is still REBEL, although a different seat is human.
    auto p = cp::plan_campaign_setup(d, types(), "Ordinary", opts).value();
    const auto& s = *p.galaxy().victory;
    expect(s.installed[0].player == 1 && s.installed[0].kind == gc::VictoryKind::credits
        && s.installed[1].kind == gc::VictoryKind::credits && s.installed[0].parameters.credits == 17,
        "WGS-15 starting faction chooses human list independently of human flag and retains duplicates");
    expect(s.installed[4].player == 2 && s.installed[4].kind == gc::VictoryKind::cycles
        && s.installed[4].parameters.cycles == 60, "WGS-16 nonstarting human-controlled faction chooses AI authored parameters");
    opts.mode = cp::CampaignSetupMode::multiplayer;
    p = cp::plan_campaign_setup(d, types(), "Ordinary", opts).value();
    expect(p.galaxy().victory->installed[5].kind == gc::VictoryKind::credits,
        "WGS-15 multiplayer uses human list for every nonneutral faction");
    d.campaigns[0].human_victory_conditions = {"Galactic_All_Planets_Controlled", "Galactic_Opponent_Controls_No_Planets",
        "Galactic_Credits_Accrued", "Galactic_Percentage_Control", "Galactic_Conquer_Enemy_Homeworld_And_Leader",
        "Galactic_Kill_Enemy_Leader", "Galactic_Control_Named_Planets", "Galactic_Cycles_Elapsed",
        "Galactic_Super_Weapon_Destruction", "Galactic_Super_Weapon_Destroys_Last_Enemy_Planet",
        "Galactic_Super_Weapon_Kills_Enemy_Leader"};
    const auto complete = cp::plan_campaign_setup(d, types(), "Ordinary", opts);
    expect(static_cast<bool>(complete), "WGS-83 every sourced authored victory enum is accepted by campaign setup");
    if (complete) expect(complete.value().galaxy().victory->installed[10].kind == gc::VictoryKind::superweapon_kill_leader,
        "WGS-83 authored order reaches the last event condition before defaults");
}
// WGS-08/WGS-20, WBF-35: in single player only a faction with an AI_Player_Control row has a controller. A non-human
// playable faction without one (an allied side the campaign never assigns) is neither human nor AI-controlled, so the
// opponent-controls-no-planets rule must not give it the AI-owner exemption.
void victory_ai_control_follows_campaign_assignment() {
    auto d = data();
    dg::FactionName assigned; assigned.faction = "empire"; assigned.name = "BasicEmpire";
    d.campaigns[0].ai_player_control = {assigned};
    auto opts = options(1); // REBEL human, EMPIRE assigned an AI, UNDERWORLD an AI seat with no assignment
    auto p = cp::plan_campaign_setup(d, types(), "Ordinary", opts).value();
    const auto& players = p.galaxy().victory->context.players;
    const auto find = [&](gc::PlayerId id) { return std::find_if(players.begin(), players.end(), [&](const auto& row) { return row.player == id; }); };
    expect(find(1) != players.end() && !find(1)->ai && find(1)->human, "the human seat is not AI-controlled");
    expect(find(2) != players.end() && find(2)->ai, "a faction with an AI_Player_Control row is AI-controlled (single player)");
    expect(find(3) != players.end() && !find(3)->ai && !find(3)->human,
        "a single-player AI seat without an AI_Player_Control row has no controller");
    opts.mode = cp::CampaignSetupMode::multiplayer;
    p = cp::plan_campaign_setup(d, types(), "Ordinary", opts).value();
    const auto& mp = p.galaxy().victory->context.players;
    const auto mp3 = std::find_if(mp.begin(), mp.end(), [](const auto& row) { return row.player == 3; });
    expect(mp3 != mp.end() && mp3->ai, "multiplayer keeps the seat kind (its AI comes from Basic_AI, GCMP-AI-01)");
}
// WGS-15/16: every authored Human_/AI_Victory_* parameter tag reaches the installed conditions of its own side: the human list's
// parameters from the Human_* tags, the AI list's from the AI_* tags; an unauthored galactic control defaults to the whole galaxy.
void victory_parameter_tags() {
    auto d = data();
    d.campaigns[0].human_victory_conditions = {"Galactic_Credits_Accrued"};
    d.campaigns[0].ai_victory_conditions = {"Galactic_Credits_Accrued"};
    d.campaigns[0].human_victory_credit_target = 17; d.campaigns[0].ai_victory_credit_target = 19;
    d.campaigns[0].human_victory_cycle_limit = 23; d.campaigns[0].ai_victory_cycle_limit = 29;
    d.campaigns[0].human_victory_galactic_control = Fixed::from_raw(Fixed::scale / 4);
    d.campaigns[0].human_victory_faction_names = {"EMPIRE"}; d.campaigns[0].ai_victory_faction_names = {"REBEL"};
    d.campaigns[0].human_victory_leader_names = {"LeaderA"}; d.campaigns[0].ai_victory_leader_names = {"LeaderB"};
    const auto p = cp::plan_campaign_setup(d, types(), "Ordinary", options(2)).value();
    const auto& rows = p.galaxy().victory->installed;
    const auto side = [&](const gc::PlayerId player) {
        const auto at = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.player == player; });
        return at == rows.end() ? gc::VictoryParameters{} : at->parameters;
    };
    gc::VictoryParameters human, ai;
    human.credits = 17; human.cycles = 23; human.control_fraction = Fixed::from_raw(Fixed::scale / 4);
    human.factions = {"EMPIRE"}; human.leaders = {"LeaderA"};
    ai.credits = 19; ai.cycles = 29; ai.factions = {"REBEL"}; ai.leaders = {"LeaderB"}; // no AI_Victory_Galactic_Control: the whole galaxy
    expect(side(1) == human, "the starting faction's conditions carry exactly the Human_Victory_* parameter tags");
    expect(side(2) == ai, "the other factions' conditions carry exactly the AI_Victory_* parameter tags");
}
void campaign_rules_flavour() {
    auto d = data();
    d.factions[0].multiplayer_campaign_heroes = {"Ship"};
    d.campaigns[0].human_victory_conditions = {"Galactic_Credits_Accrued"};
    d.campaigns[0].ai_victory_conditions = {"Galactic_Cycles_Elapsed"};
    d.campaigns[0].human_victory_credit_target = 100000;
    d.campaigns[0].ai_victory_cycle_limit = 100000;
    auto opts = options();
    const auto solo = cp::plan_campaign_setup(d, types(), "Ordinary", opts).value();
    expect(solo.rules_flavour() == cp::CampaignRulesFlavour::single_player, "solo transport defaults to SP rules");
    opts.mode = cp::CampaignSetupMode::multiplayer;
    const auto legacy_mp = cp::plan_campaign_setup(d, types(), "Ordinary", opts).value();
    expect(legacy_mp.rules_flavour() == cp::CampaignRulesFlavour::multiplayer && legacy_mp.multiplayer_heroes().size() == 1,
        "existing MP transport defaults to MP rules and MP heroes");
    opts.rules_flavour = cp::CampaignRulesFlavour::multiplayer;
    const auto explicit_mp = cp::plan_campaign_setup(d, types(), "Ordinary", opts).value();
    expect(explicit_mp.galaxy().campaign_identity == legacy_mp.galaxy().campaign_identity,
        "explicit and default MP rules have identical identity");
    opts.rules_flavour = cp::CampaignRulesFlavour::single_player;
    const auto coop = cp::plan_campaign_setup(d, types(), "Ordinary", opts).value();
    expect(coop.mode() == cp::CampaignSetupMode::multiplayer && coop.multiplayer_heroes().empty(),
        "SP rules in networked transport suppress the extra MP hero pass");
    expect(!coop.solo_reference_human(), "networked SP rules never acquire a per-peer solo reference");
    expect(coop.galaxy().victory->installed == solo.galaxy().victory->installed
        && coop.galaxy().victory->context.multiplayer == false,
        "networked SP rules install the authored SP human/AI victory lists and predicates");
    expect(coop.galaxy().campaign_identity != legacy_mp.galaxy().campaign_identity
        && coop.galaxy().campaign_identity != solo.galaxy().campaign_identity,
        "identity binds both rules flavour and transport independently");
    {
        // WST-D1: only a multiplayer game whose setup opted in, and only when no loaded event carries the flag.
        auto story = options();
        story.mode = cp::CampaignSetupMode::multiplayer;
        story.untagged_story_events = true;
        const auto opted = cp::plan_campaign_setup(d, types(), "Ordinary", story).value();
        expect(opted.galaxy().untagged_story_events && !legacy_mp.galaxy().untagged_story_events, "WST-D1 the story-event rule is off by default");
        cp::StoryPlots plots;
        eawr::sim::galactic::story::SubPlotDef sub; sub.name = "Plain.xml";
        sub.events.emplace_back(); sub.events.back().name = "PLAIN";
        plots.subplots.push_back(sub);
        expect(cp::untagged_story_events_fire(opted, plots), "WST-D1 an opted-in multiplayer game with no flagged event runs untagged events");
        expect(!cp::untagged_story_events_fire(legacy_mp, plots), "WST-D1 without the opt-in the original rule holds");
        auto local = options(); local.untagged_story_events = true;
        expect(!cp::untagged_story_events_fire(cp::plan_campaign_setup(d, types(), "Ordinary", local).value(), plots),
            "WST-D1 a single-player game never reads it");
        plots.subplots.front().events.emplace_back(); plots.subplots.front().events.back().multiplayer = true;
        expect(!cp::untagged_story_events_fire(opted, plots), "WST-D1 a stack that ships a flagged event keeps the original rule");
    }
    opts.rules_flavour = static_cast<cp::CampaignRulesFlavour>(99);
    expect(!cp::plan_campaign_setup(d, types(), "Ordinary", opts), "invalid rules flavour refuses setup");
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = cp::GameSession::create(coop.galaxy()).value();
        expect(game.galaxy().multiplayer() && game.galaxy().snapshot()->multiplayer(),
            "networked SP rules preserve transport in the session and published view");
        auto observer_setup = coop.galaxy(); observer_setup.interactive_seat = gc::SeatId{1};
        expect(cp::GameSession::create(observer_setup).value().state_sha256() == game.state_sha256(),
            "networked SP setup removes the per-seat observer before simulation construction");
        auto local_setup = coop.galaxy(); local_setup.networked_transport = false;
        auto local_game = cp::GameSession::create(local_setup).value();
        expect(!local_game.galaxy().multiplayer() && !local_game.galaxy().snapshot()->multiplayer()
            && local_game.state_sha256() != game.state_sha256(),
            "transport alone changes canonical identity while SP victory rules stay the same");
        auto voting_game = cp::GameSession::create(coop.galaxy()).value();
        expect(bool(voting_game.configure_multiplayer_votes(30)), "networked SP rules retain transport-gated voting setup");
        const auto before_observer = game.state_sha256();
        game.set_interactive_seat(gc::SeatId{1}).value();
        expect(game.state_sha256() == before_observer, "networked SP observer choice stays outside canonical policy");
        const auto identities = eawr::checkpoint::game_identities(coop.galaxy());
        const auto bytes = eawr::checkpoint::save_game_checkpoint(game, identities).value();
        auto restored = eawr::checkpoint::load_game_checkpoint(bytes, identities, {}, executor).value();
        const auto mp_identities = eawr::checkpoint::game_identities(legacy_mp.galaxy());
        expect(!eawr::checkpoint::load_game_checkpoint(bytes, mp_identities, {}, executor),
            "checkpoint cannot resume with another rules flavour");
        auto old_identities = identities; --old_identities.rules_version;
        expect(!eawr::checkpoint::load_game_checkpoint(bytes, old_identities, {}, executor),
            "checkpoint rules domain refuses an older build");
        const std::vector<gc::GameCommand> saves{
            {{0, gc::SeatId{1}, 1}, gc::SaveRequest{1, true, false, false}},
            {{0, gc::SeatId{1}, 2}, gc::SaveRequest{2, false, true, false}},
            {{0, gc::SeatId{1}, 3}, gc::SaveRequest{3, false, false, false}}};
        for (const auto& save : saves) { static_cast<void>(game.submit(save).value()); static_cast<void>(restored.session.submit(save).value()); }
        std::string hashes;
        for (unsigned tick = 0; tick < 35; ++tick) {
            const auto stepped = game.step(executor).value();
            expect(restored.session.step(executor).value().state_hash.get() == stepped.state_hash.get(),
                "networked SP checkpoint continuation equals uninterrupted run");
            if (tick == 0) {
                const auto& events = stepped.save_events;
                expect(std::count_if(events.begin(), events.end(), [](const auto& event) { return event.kind == gc::GalacticEventKind::save_rejected; }) == 2
                    && std::count_if(events.begin(), events.end(), [](const auto& event) { return event.kind == gc::GalacticEventKind::save_requested; }) == 1,
                    "WGS-33 networked SP rules reject quick/auto saves and admit ordinary saves");
            }
            hashes += stepped.state_hash.get();
        }
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "networked SP rules give equal per-tick hashes on 1/2/4/8 workers");
        auto replay_bytes = gc::write_replay(game.record()).value();
        auto replay = cp::GameSession::from_replay(gc::parse_replay(replay_bytes).value()).value();
        for (unsigned tick = 0; tick < 35; ++tick) static_cast<void>(replay.step(executor).value());
        expect(replay.state_sha256() == game.state_sha256(), "networked SP replay preserves setup flavour identity");
        replay_bytes[12] = static_cast<std::uint8_t>(gc::galactic_rules_version - 1);
        expect(!gc::parse_replay(replay_bytes), "replay refuses the old galactic rules domain");
    }
}
void planning() {
    auto input = data(); auto opts = options();
    const auto built = cp::plan_campaign_setup(input, types(), "ordinary", opts);
    expect(static_cast<bool>(built), "selected campaign resolves case insensitively"); if (!built) return;
    const auto& p = built.value();
    expect(p.galaxy().seed == 42 && p.first_free_entity_id() == 4 && !p.galaxy().debug_commands, "new root owns seed/frontier and disables debug inputs");
    expect(p.locations().size() == 3 && !p.locations()[0].planet && p.galaxy().planets.size() == 2, "galaxy art is a location, never a conquerable planet");
    expect(p.forces().size() == 4 && p.forces()[0].planet == 1 && p.forces()[3].planet == 2,
        "planet traversal precedes authored force traversal and skips missing owners");
    expect(p.initial_placements().size() == 1, "required special placement is marked only once per original type");
    auto omitted = types(); omitted.types[0].can_hyperspace_without_ability.reset();
    const auto unresolved = cp::plan_campaign_setup(data(), omitted, "Ordinary", options());
    expect(unresolved && unresolved.value().diagnostics().empty()
        && unresolved.value().galaxy().fleet_control->types.front().can_hyperspace_without_ability,
        "WGM-100 chain omission resolves to true after inheritance");
    auto unused = types(); unused.types[1].can_hyperspace_without_ability.reset();
    const auto unaffected = cp::plan_campaign_setup(data(), unused, "Ordinary", options());
    expect(unaffected && unaffected.value().diagnostics().empty() && unaffected.value().galaxy().fleet_control->types.size() == 1,
        "unused bound types do not participate in trait checks");
    if (unresolved) {
        std::vector<std::string> resolved_trace;
        expect(static_cast<bool>(cp::CampaignRoot::create(unresolved.value(), services(resolved_trace))),
            "live creation uses the sourced omitted movement default");
    }
    auto explicit_false = types(); explicit_false.types[0].can_hyperspace_without_ability = false;
    const auto immobile = cp::plan_campaign_setup(data(), explicit_false, "Ordinary", options());
    expect(immobile && !immobile.value().galaxy().fleet_control->types.front().can_hyperspace_without_ability,
        "explicit false movement flag remains false");
    auto bad_art = data(); bad_art.campaigns[0].planets.insert(bad_art.campaigns[0].planets.begin(), "Galaxy_Art");
    expect(!cp::plan_campaign_setup(bad_art, types(), "Ordinary", options()), "Planet-typed IDLE art cannot be admitted as a campaign planet");
    auto defaults = types(); defaults.types[0].build_requires_initial_placement.reset();
    const auto missing_placement = cp::plan_campaign_setup(data(), defaults, "Ordinary", options());
    expect(missing_placement && missing_placement.value().initial_placements().empty()
        && missing_placement.value().forces().size() == p.forces().size(),
        "WGS-72 omission skips special marking without suppressing starting forces");
    expect(p.homes()[0].planet == 1 && p.homes()[1].original_type == "Absent" && !p.homes()[1].planet
        && p.homes()[3].original_type.empty(), "first faction home match; missing context has no replacement");
    input.campaigns[0].starting_forces.clear(); opts.seed = 0;
    expect(p.forces().size() == 4 && p.galaxy().seed == 42, "plan owns immutable copies of loader and option inputs");
    expect(!cp::plan_campaign_setup(data(), types(), "Unknown", options()), "unknown definition refuses");
    opts = options(); opts.seat_control.emplace();
    const auto single_player_control = cp::plan_campaign_setup(data(), types(), "Ordinary", opts);
    expect(!single_player_control && single_player_control.error().message == "campaign setup: seat control requires multiplayer mode",
        "single-player mode refuses multiplayer seat control before constructing a plan");
    opts = options(); opts.mode = cp::CampaignSetupMode::multiplayer;
    expect(bool(cp::plan_campaign_setup(data(), types(), "Ordinary", opts)),
        "multiplayer campaign authoring callers can still plan without seat control");
    opts = options(); opts.players.back().active = false;
    expect(!cp::plan_campaign_setup(data(), types(), "Ordinary", opts), "inactive neutral refuses");
    {
        // #6812 / CGS-24: a mod's further neutral factions are players too; the first neutral binding is the root neutral.
        auto modded = data();
        for (const char* name : {"NEUTRAL_TEAM_1", "NEUTRAL_TEAM_2"}) {
            dg::Faction team; team.name = name; team.is_neutral = true; modded.factions.push_back(team);
        }
        opts = options();
        opts.players.push_back({{5, 5, 0}, "NEUTRAL_TEAM_1", true});
        opts.players.push_back({{6, 6, 0}, "NEUTRAL_TEAM_2", false});
        const auto many = cp::plan_campaign_setup(modded, types(), "Ordinary", opts);
        expect(bool(many) && many.value().galaxy().players.size() == 6, "several neutral factions are all bound as players");
        if (many) {
            const auto owned_by_root = std::count_if(many.value().galaxy().planets.begin(), many.value().galaxy().planets.end(),
                [](const auto& planet) { return planet.owner == 4; });
            const auto owned_by_extra = std::count_if(many.value().galaxy().planets.begin(), many.value().galaxy().planets.end(),
                [](const auto& planet) { return planet.owner == 5 || planet.owner == 6; });
            expect(owned_by_root > 0 && owned_by_extra == 0, "the first neutral owns the unowned planets; extra neutrals own nothing");
        }
        // The root is the first neutral binding: if it is inactive the start refuses, whatever follows it.
        opts = options(); opts.players.back().active = false;
        opts.players.push_back({{5, 5, 0}, "NEUTRAL_TEAM_1", true});
        expect(!cp::plan_campaign_setup(modded, types(), "Ordinary", opts), "an inactive first neutral still refuses");
        // No neutral player: nothing can own the unowned planets.
        opts = options(); opts.players.pop_back();
        expect(!cp::plan_campaign_setup(modded, types(), "Ordinary", opts), "no neutral player refuses");
    }
    opts = options(); opts.types.push_back({9, "ship"});
    expect(!cp::plan_campaign_setup(data(), types(), "Ordinary", opts), "original type cannot get a second identity");
    opts = options(); opts.players[1].player.faction_id = opts.players[0].player.faction_id;
    expect(!cp::plan_campaign_setup(data(), types(), "Ordinary", opts), "different factions cannot alias their recorded identity");
    opts = options(); opts.seats[0].active = false;
    const auto disconnected = cp::plan_campaign_setup(data(), types(), "Ordinary", opts).value();
    expect(disconnected.forces()[0].human, "an inactive reconnectable human seat does not turn its owner into AI");
    opts = options(); opts.players[2].active = false; opts.seats[2].active = false;
    auto inactive = cp::plan_campaign_setup(data(), types(), "Ordinary", opts);
    expect(inactive && inactive.value().forces().size() == 3, "inactive force owner skipped");
    opts.seats[2].active = true;
    expect(!cp::plan_campaign_setup(data(), types(), "Ordinary", opts), "active seat cannot bind an inactive player");
    opts = options(); opts.forced_seed.reset();
    expect(cp::plan_campaign_setup(data(), types(), "Ordinary", opts).value().galaxy().seed == 999, "seed without override stays authored session input");
    expect(p.galaxy().campaign_identity != plan("Story").galaxy().campaign_identity, "selected campaign joins root identity");
    expect(p.galaxy().campaign_identity != inactive.value().galaxy().campaign_identity, "active owner selection joins root identity");
    input = data(); input.constants.pop_back();
    const auto no_fiscal = cp::plan_campaign_setup(input, types(), "Ordinary", options());
    expect(no_fiscal && no_fiscal.value().galaxy().rules.fiscal_cycle_frames == 1800, "an omitted fiscal cycle keeps the code default");
}
void pause_policy_defaults() {
    const auto make = [](const cp::CampaignSetupOptions& opts) {
        return cp::plan_campaign_setup(data(), types(), "Ordinary", opts).value();
    };
    auto opts = options();
    const auto single = make(opts);
    expect(single.galaxy().fleet_control->pause == gc::PausePolicy::admit_all(), "single-player pause policy defaults to admit");
    opts.mode = cp::CampaignSetupMode::multiplayer;
    expect(make(opts).galaxy().fleet_control->pause == gc::PausePolicy{}, "unspecified multiplayer pause policy defaults to refuse");
    opts.seat_control.emplace();
    opts.seat_control->teams = {{1, {1}, false}};
    opts.seat_control->controllers = {{1, gc::FactionControl::human, gc::FactionControl::ai, {}, {}}, {2, gc::FactionControl::ai, gc::FactionControl::ai, {}, {}},
        {3, gc::FactionControl::ai, gc::FactionControl::ai, {}, {}}, {4, gc::FactionControl::ai, gc::FactionControl::ai, {}, {}}};
    const auto coop = make(opts);
    expect(coop.galaxy().fleet_control->pause == gc::PausePolicy::admit_all(), "one-team co-op pause policy defaults to admit");
    opts.seats[1].kind = gc::SeatKind::human; opts.seats[1].human_side_id = 2;
    opts.seat_control->teams.push_back({2, {2}, false});
    opts.seat_control->controllers[1].kind = gc::FactionControl::human;
    const auto versus = make(opts);
    expect(versus.galaxy().fleet_control->pause == gc::PausePolicy{}, "versus pause policy defaults to refuse");
    for (auto scenario : {options(), opts}) {
        const auto implicit = make(scenario);
        scenario.pause_policy = implicit.galaxy().fleet_control->pause;
        const auto explicit_default = make(scenario);
        expect(explicit_default.galaxy().fleet_control->pause == implicit.galaxy().fleet_control->pause
            && explicit_default.galaxy().campaign_identity != implicit.galaxy().campaign_identity,
            "explicit policy seals an identity contribution even when it equals the mode default");
        for (const auto policy : {gc::PausePolicy{gc::PausedAdmission::admit, gc::PausedAdmission::refuse, gc::PausedAdmission::refuse},
                 gc::PausePolicy{gc::PausedAdmission::refuse, gc::PausedAdmission::admit, gc::PausedAdmission::refuse},
                 gc::PausePolicy{gc::PausedAdmission::refuse, gc::PausedAdmission::refuse, gc::PausedAdmission::admit}}) {
            scenario.pause_policy = policy;
            const auto changed = make(scenario);
            expect(changed.galaxy().fleet_control->pause == policy
                && changed.galaxy().campaign_identity != explicit_default.galaxy().campaign_identity,
                "explicit per-kind override applies and joins the campaign identity");
        }
        scenario.pause_policy.reset();
        expect(make(scenario).galaxy().campaign_identity == implicit.galaxy().campaign_identity,
            "absent policy keeps the implicit campaign identity without an explicit-policy contribution");
    }
}
void order_and_parity() {
    std::vector<std::string> trace;
    auto root = cp::CampaignRoot::create(plan(), services(trace)).value();
    const std::vector<std::string> expected{"location:Galaxy_Art", "location:A", "location:B", "mark:1",
        "force:1:1", "unify:1:1", "force:1:1", "unify:1:1", "force:1:2", "force:2:3",
        "control:1", "control:2", "cap:1", "cap:2", "cap:3", "cap:4", "home:1", "home:2", "home:3", "home:4"};
    expect(trace == expected, "neutral locations, per-planet forces/guards, all control, caps and homes have separate ordered passes");
    expect(root.credit_caps().size() == 4 && root.game()->galaxy().next_entity_id() == 12, "root retains cap receipts and one shared identity frontier");
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        trace.clear(); auto running = cp::CampaignRoot::create(plan(), services(trace)).value();
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (int tick = 0; tick < 12; ++tick) {
            running.game()->scramble_storage_for_testing(); hashes.push_back(running.game()->step(executor).value().state_hash.get());
        }
        if (workers == 1) reference = hashes; else expect(hashes == reference, "authored setup state has 1/2/4/8 parity");
        const auto bytes = gc::write_replay(running.game()->record()).value();
        auto replay = cp::GameSession::from_replay(gc::parse_replay(bytes).value()).value();
        for (const auto& hash : hashes) expect(replay.step(executor).value().state_hash.get() == hash, "authored roster/control/identity replays under every worker count");
        const auto identities = eawr::checkpoint::game_identities(running.game()->galaxy().setup());
        const auto saved = eawr::checkpoint::save_game_checkpoint(*running.game(), identities).value();
        auto loaded = eawr::checkpoint::load_game_checkpoint(saved, identities, {}, executor);
        expect(loaded && loaded.value().session.state_sha256() == running.game()->state_sha256(), "created GameSession uses existing checkpoint composition");
    }
    for (const auto human : {1U, 2U, 3U}) for (const auto name : {"Ordinary", "Story", "Tutorial", "Multiplayer"}) {
        trace.clear(); auto variant = cp::CampaignRoot::create(plan(name, human), services(trace));
        expect(static_cast<bool>(variant), "three human-faction variants and ordinary/story/tutorial/multiplayer plans start");
        if (variant) expect(variant.value().game()->galaxy().setup().seats[human - 1].kind == gc::SeatKind::human, "selected human faction retains its seat");
    }
    root.stop_root(); root.stop_root();
    expect(!root.game() && !root.plan() && root.credit_caps().empty(), "final root stop clears owned galaxy and setup context, idempotently");
}
void observer_start() {
    auto faction = data().factions[0]; faction.minimum_visible_base_level = 7; faction.benefits_from_corruption = true;
    gc::ObserverPlayer explicit_player; explicit_player.minimum_visible_base_level = 2;
    const auto sourced_player = cp::prepare_observer_player(faction, explicit_player);
    expect(sourced_player.minimum_visible_base_level == 7 && sourced_player.benefits_from_corruption
        && sourced_player.default_intelligence == 17 && !sourced_player.canonical_empire,
        "observer adapter applies faction threshold/benefit and canonical default without enum ordinal");
    auto metadata_planet = data().planets[0]; metadata_planet.planet_starbase_stealth = false;
    metadata_planet.planet_groundbase_stealth = true;
    gc::ObserverPlanet explicit_planet; explicit_planet.space_stealth = true;
    const auto sourced_planet = cp::prepare_observer_planet(metadata_planet, explicit_planet);
    expect(!sourced_planet.space_stealth && sourced_planet.ground_stealth, "independent authored stealth flags override explicit producer values");
    auto opts = options(); opts.solo_reference_human = 1;
    const auto selected = cp::plan_campaign_setup(data(), types(), "Ordinary", opts).value();
    std::vector<std::string> trace;
    auto live = services(trace);
    live.observer = [](const auto& context, const auto& setup) {
        expect(context.solo_reference_human() == gc::PlayerId{1} && setup.player_economy.has_value(), "observer install follows authored setup and economy");
        gc::ObserverSetup observer; observer.reveal_delay_seconds = f(1); observer.automatic_reveal_range = f(10);
        const auto metadata = data();
        for (std::size_t i = 0; i < setup.players.size(); ++i) {
            gc::ObserverPlayer player; player.player = setup.players[i].player_id;
            player.ai = player.player != 1; player.minimum_visible_base_level = 3; player.allies = {player.player};
            observer.players.push_back(cp::prepare_observer_player(metadata.factions[i], player));
        }
        for (std::size_t i = 0; i < setup.planets.size(); ++i) {
            const auto& source = setup.planets[i];
            gc::ObserverPlanet planet; planet.planet = source.id;
            planet.allegiance = planet.target_owner = planet.current_owner = planet.current_controller = source.owner;
            planet.political_control = f(1); planet.automatic_reveal = true;
            observer.planets.push_back(cp::prepare_observer_planet(metadata.planets[i], planet));
        }
        observer.types = {{7, false, false, false}}; // explicit action/runtime traits
        return Result<gc::ObserverSetup>::success(std::move(observer));
    };
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto root = cp::CampaignRoot::create(selected, live).value();
        const auto initial = root.game()->galaxy().snapshot();
        expect(initial->observer() && initial->observations().size() == 8, "real campaign publishes complete per-player observations at tick zero");
        expect(initial->observations()[0].discovered && !initial->observations()[1].discovered,
            "WGS-06 startup reveals only the first authored matching local home, without topology expansion");
        expect(initial->observer()->records[0].apparent_owner == -1 && initial->observer()->records[0].mask != 0,
            "WGUI-99 home receives explicit clear and recomputation");
        for (std::size_t i = 1; i < initial->observer()->records.size(); ++i) {
            const auto& row = initial->observer()->records[i];
            expect(!row.discovered && row.reveal_counter == 0 && row.mask == 0 && row.apparent_owner == 0,
                "nonhome records retain fresh constructor values, including AI records");
        }
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto identities = eawr::checkpoint::game_identities(root.game()->galaxy().setup());
        const auto save = eawr::checkpoint::save_game_checkpoint(*root.game(), identities).value();
        auto restored = eawr::checkpoint::load_game_checkpoint(save, identities, {}, executor).value();
        expect(restored.session.galaxy().snapshot()->sha256() == initial->sha256(), "tick-zero observer checkpoint round trip");
        std::vector<std::string> hashes;
        for (int i = 0; i < 5; ++i) {
            const auto tick = root.game()->step(executor).value(); hashes.push_back(tick.state_hash.get());
            expect(restored.session.step(executor).value().state_hash.get() == hashes.back(), "observer startup checkpoint continuation");
        }
        if (workers == 1) reference = hashes; else expect(hashes == reference, "observer startup 1/2/4/8 equality");
        auto replay = cp::GameSession::from_replay(gc::parse_replay(gc::write_replay(root.game()->record()).value()).value()).value();
        expect(replay.galaxy().snapshot()->sha256() == initial->sha256(), "replay starts from installed observer state");
        for (const auto& hash : hashes) expect(replay.step(executor).value().state_hash.get() == hash, "observer start replay continuation");
    }
    auto no_home_data = data(); no_home_data.campaigns[0].home_locations.erase(no_home_data.campaigns[0].home_locations.begin(),
        no_home_data.campaigns[0].home_locations.begin() + 2);
    const auto no_home = cp::plan_campaign_setup(no_home_data, types(), "Ordinary", opts).value();
    auto missing = cp::CampaignRoot::create(no_home, live).value();
    expect(std::none_of(missing.game()->galaxy().snapshot()->observations().begin(), missing.game()->galaxy().snapshot()->observations().end(),
        [](const auto& row) { return row.discovered; }), "missing home never invents a replacement or startup flood");
    auto no_humans = options(); no_humans.solo_reference_human.reset();
    for (auto& seat : no_humans.seats) { seat.kind = gc::SeatKind::ai; seat.human_side_id = 0; }
    const auto no_human_plan = cp::plan_campaign_setup(data(), types(), "Ordinary", no_humans).value();
    expect(!cp::CampaignRoot::create(no_human_plan, live), "observer provider requires a canonical human roster");
    auto retained = live;
    retained.observer = [live](const auto& context, const auto& setup) {
        auto result = live.observer(context, setup); result.value().records.push_back({}); return result;
    };
    expect(!cp::CampaignRoot::create(selected, retained), "startup rejects retained or fabricated observer records");
    auto sourced_rules = data();
    sourced_rules.constants.push_back({"Planet_Reveal_Delay_Time", "0.5", Fixed::from_decimal("0.5").value()});
    sourced_rules.campaigns[0].planet_auto_reveal = false;
    const auto sourced_plan = cp::plan_campaign_setup(sourced_rules, types(), "Ordinary", opts).value();
    const auto sourced_root = cp::CampaignRoot::create(sourced_plan, live).value();
    const auto& installed = *sourced_root.game()->galaxy().setup().observer;
    expect(installed.reveal_delay_seconds == Fixed::from_decimal("0.5").value() && installed.automatic_reveal_range == f(10)
        && std::none_of(installed.planets.begin(), installed.planets.end(), [](const auto& planet) { return planet.automatic_reveal; }),
        "authored delay, movement range and explicit false auto-reveal override provider rule inputs");
}
void layout_observer() {
    auto authored = data(); authored.constants.push_back({"Planet_Reveal_Delay_Time", "0.5", Fixed::from_decimal("0.5").value()});
    authored.campaigns[0].planet_auto_reveal = false;
    const auto selected = cp::plan_campaign_setup(authored, types(), "Ordinary", options()).value();
    auto layout = selected.galaxy();
    expect(static_cast<bool>(cp::initialize_layout_observer(authored, selected, 1, layout)), "neutral layout installs sourced preview observers");
    const auto game = gc::GalacticSession::create(layout).value();
    expect(game.snapshot()->observations()[0].discovered && !game.snapshot()->observations()[1].discovered,
        "preview publishes the actual authored local home while force/control initialization is pending");
    expect(game.snapshot()->observations()[0].known_owner == gc::PlayerId{4} && game.snapshot()->fleets().empty(),
        "preview observer reports real neutral-layout owner, never starting-force inferred ownership");
    auto invalid_layout = selected.galaxy(); invalid_layout.fleets = {{10, 1, 1, {{11, 7}}}};
    expect(!cp::initialize_layout_observer(authored, selected, 1, invalid_layout) && !invalid_layout.observer,
        "layout producer refuses already placed forces atomically without inventing runtime traits");
    invalid_layout = selected.galaxy();
    expect(!cp::initialize_layout_observer(authored, selected, 99, invalid_layout), "unknown preview local observer refused");
    const auto absent_rules = plan(); invalid_layout = absent_rules.galaxy();
    expect(!cp::initialize_layout_observer(data(), absent_rules, 1, invalid_layout), "missing authored preview rules refuse instead of guessing");
    authored.campaigns[0].planet_auto_reveal.reset();
    const auto default_policy = cp::plan_campaign_setup(authored, types(), "Ordinary", options()).value();
    expect(default_policy.observer_auto_reveal() == true, "GOBS-01 missing campaign auto-reveal retains the verified enabled constructor default");
}
void provider_refusals() {
    auto nested_types = types();
    const auto nested_plan = cp::plan_campaign_setup(data(), nested_types, "Ordinary", options()).value();
    std::vector<std::string> nested_trace;
    auto nested_services = services(nested_trace);
    nested_services.place = [](const cp::StartingForceRequest& request, const auto next, const auto&) {
        return Result<cp::StartingForcePlacement>::success({{{next, request.owner, request.planet, {{next + 1, request.type}, {next + 2, 8}}}}, {}, next + 3, true, {}, {}, {}, {}, {}, 0, {}, {}, false, {}, 0, {}});
    };
    const auto nested_root = cp::CampaignRoot::create(nested_plan, nested_services);
    expect(nested_root && nested_root.value().game()->galaxy().setup().fleet_control->types.size() == 2,
        "provider-expanded bound child types resolve verified traits at live placement");
    nested_types.types[1].can_hyperspace_without_ability.reset();
    const auto unresolved_child_plan = cp::plan_campaign_setup(data(), nested_types, "Ordinary", options()).value();
    expect(unresolved_child_plan.diagnostics().empty(), "unused unresolved child is not checked during planning");
    const auto unresolved_child = cp::CampaignRoot::create(unresolved_child_plan, nested_services);
    expect(unresolved_child && unresolved_child.value().game()->galaxy().setup().fleet_control->types.back().can_hyperspace_without_ability,
        "provider-expanded child also receives WGM-100's shared default");
    std::vector<std::string> trace;
    auto absent = services(trace); absent.place = {};
    auto missing = cp::CampaignRoot::create(plan(), absent);
    expect(!missing && missing.error().message.find("WGS-U08") != std::string::npos && trace.empty(), "missing placement refuses before staged work");
    auto bad = services(trace);
    bad.place = [](const auto&, const auto, const auto&) { return refusal<cp::StartingForcePlacement>(); };
    expect(!cp::CampaignRoot::create(plan(), bad), "unimplemented nested production provider refuses instead of losing force");
    bad = services(trace);
    bad.place = [](const auto& request, const auto next, const auto&) {
        return Result<cp::StartingForcePlacement>::success({{{next, request.owner, request.planet, {{next, request.type}}}}, {}, next + 2, true, {}, {}, {}, {}, {}, 0, {}, {}, false, {}, 0, {}});
    };
    expect(!cp::CampaignRoot::create(plan(), bad), "provider cannot alias fleet/member IDs");
    bad = services(trace);
    bad.political_control = [](const auto&, auto, const auto&) { return Result<gc::PlayerId>::success(900); };
    expect(!cp::CampaignRoot::create(plan(), bad), "control provider cannot assign nonexistent player");
    bad = services(trace);
    bad.unify_human_guard_fleets = [](auto, auto, const auto&) { return Result<std::vector<gc::Fleet>>::success({}); };
    expect(!cp::CampaignRoot::create(plan(), bad), "guard unification cannot discard persistent units");
    bad = services(trace);
    bad.credit_cap = [](const auto&, const auto&) { return refusal<Fixed>(); };
    expect(!cp::CampaignRoot::create(plan(), bad), "credit-cap refusal publishes no root");
}
void retained_parent() {
    namespace tactical = eawr::sim::tactical;
    namespace auth = eawr::script::authoritative;
    std::vector<std::string> trace; auto root = cp::CampaignRoot::create(plan(), services(trace)).value();
    auth::SessionConfig script_config; script_config.seed = 42; script_config.galactic_clock = true;
    auth::ModuleManifest modules;
    expect(static_cast<bool>(modules.add("Root.lua", "RootMarker = 991\nCount = 0\nfunction Main() while true do Count = Count + 1 coroutine.yield(true) end end\nCreate_Thread('Main')\n")), "root global script admitted");
    auto story = auth::ScriptScheduler::create(script_config, std::move(modules)).value();
    expect(static_cast<bool>(story.create_instance(1, "Root.lua")), "root Lua globals created once");
    expect(static_cast<bool>(root.game()->install_galactic_scripts(auth::ScriptScheduler::create(script_config, {}).value(), std::move(story))),
        "root owns galactic script host");
    const auto* script_host = root.game()->galactic_scripts();
    const auto* context = root.plan(); const auto seed = root.game()->galaxy().setup().seed; const auto call_count = trace.size();
    const auto economy = root.game()->galaxy().setup().player_economy;
    cp::ConflictRecord conflict; conflict.id = root.game()->galaxy().next_entity_id(); conflict.planet = 1;
    conflict.invader = 1; conflict.defender = 2;
    conflict.tactical.content_identity = root.game()->galaxy().setup().content_identity;
    conflict.tactical.first_free_entity_id = conflict.id + 1;
    conflict.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
    for (const auto& fleet : root.game()->galaxy().setup().fleets) {
        if (fleet.owner > 2 || std::any_of(conflict.forces.begin(), conflict.forces.end(), [&](const auto& row) { return row.owner == fleet.owner; })) continue;
        const auto member = fleet.members.front(); conflict.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
        tactical::UnitState unit; unit.entity_id = member.id; unit.type_id = member.type; unit.owner = fleet.owner;
        conflict.tactical.units.push_back(unit);
    }
    conflict.seats = {{gc::SeatId{1}, 1}, {gc::SeatId{2}, 2}};
    tactical::TacticalContent content;
    tactical::DurabilityProfile durability; durability.type_id = 7; durability.max_hull = f(100); content.durability.profiles.push_back(durability);
    content.victory.condition = tactical::VictoryCondition::all_enemy_units_destroyed; content.victory.contenders = {1, 2};
    content.victory.controlled_players = {1, 2}; content.victory.humans = {1}; content.victory.relevant_types = {7}; content.victory.countdown_frames = 2;
    auto staged = root.game()->stage_battle(conflict, content, eawr::campaign::ScriptRequirement::none);
    expect(static_cast<bool>(staged), "authored root stages ordinary child"); if (!staged) return;
    const eawr::sim::InlineExecutor executor;
    static_cast<void>(root.game()->step(executor).value());
    const auto frozen = root.game()->galaxy().clock().galactic_frame;
    const auto frozen_scripts = root.game()->save_galactic_scripts().value().value();
    tactical::TacticalReplay wrapper; wrapper.setup.players = conflict.tactical.players; wrapper.final_tick_count = 1;
    wrapper.commands = {{{0, 1, 1}, {conflict.forces.back().id}, tactical::DamagePayload{f(1000)}}};
    const auto bytes = tactical::write_replay(wrapper).value();
    const auto header = static_cast<std::size_t>(bytes[10]) | (static_cast<std::size_t>(bytes[11]) << 8U);
    const auto start = header + wrapper.setup.players.size() * 24 + 4;
    gc::TacticalLayerCommand input{conflict.id, bytes[start + 20], {bytes.begin() + static_cast<std::ptrdiff_t>(start), bytes.end()}};
    expect(static_cast<bool>(root.game()->submit({{1, gc::SeatId{1}, 1}, input})), "child action submitted through seat envelope");
    while (root.game()->mode() == cp::SessionMode::battle && root.game()->completed_tick() < 12) {
        static_cast<void>(root.game()->step(executor).value());
        expect(root.game()->galaxy().clock().galactic_frame == frozen, "child retains frozen galaxy");
        const auto scripts = root.game()->save_galactic_scripts().value().value();
        expect(root.game()->galactic_scripts() == script_host && scripts.ai == frozen_scripts.ai && scripts.story == frozen_scripts.story,
            "child stop/return retains the same root host and Lua globals without script reinitialization");
    }
    expect(root.game()->mode() == cp::SessionMode::galaxy && root.plan() == context && trace.size() == call_count
        && root.game()->galaxy().setup().seed == seed, "child return keeps root context/seed and invokes no campaign setup pass");
    expect(root.game()->galaxy().next_entity_id() > conflict.id, "child allocator reconciles without resetting root frontier");
    expect(root.game()->galaxy().setup().player_economy == economy, "child return retains committed root credits/tech/caps");
    root.stop_root(); expect(!root.game() && !root.plan(), "root teardown after child return releases retained parent");
}

std::optional<std::string> game_root() {
    return eawr::testing::game_root();
}
void installed() {
    const auto root = game_root();
    if (!root) { eawr::testing::skip_installed("SKIPPED: stock campaign setup needs EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}}) {
        auto mount = eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data");
        expect(static_cast<bool>(mount), "stock manifest mount"); if (!mount) return;
        mounts.push_back(std::move(mount).value().mount);
    }
    const auto filesystem_owner = std::make_shared<const eawr::vfs::Vfs>(eawr::vfs::Vfs::mount(mounts).value());
    const auto& filesystem = *filesystem_owner;
    const auto catalog = eawr::data::load_catalog(filesystem, eawr::data::Profile::foc).value();
    const auto loaded = dg::load_galactic_data(filesystem, catalog.catalog).value();
    expect(!loaded.planets.empty() && std::all_of(loaded.planets.begin(), loaded.planets.end(),
        [](const auto& planet) { return planet.planet_credit_value.has_value(); }),
        "stock planetary behavior records retain validated Planet_Credit_Value for WGUI-13 basic display income");
    const auto table = eawr::units::galactic_type_table(catalog.catalog);
    cp::CampaignSetupOptions opts; opts.seed = 42;
    for (const auto& faction : loaded.factions) {
        const auto id = static_cast<gc::PlayerId>(opts.players.size() + 1);
        opts.players.push_back({{id, id, 0}, faction.name, true});
        if (!faction.is_neutral.value_or(false)) opts.seats.push_back({gc::SeatId{id}, id, gc::SeatKind::ai, id - 1, true, 0});
    }
    for (const auto& type : table.types) opts.types.push_back({opts.types.size() + 1, type.name});
    std::size_t count{};
    std::optional<gc::GalacticSetup> largest_observer_layout;
    bool stock_live_creation_checked{};
    for (const auto& campaign : loaded.campaigns) {
        if (campaign.planets.empty()) continue;
        const auto graph = cp::build_campaign_galaxy(loaded, table, campaign, opts.players.back().player.player_id, 1);
        expect(static_cast<bool>(graph), "stock campaign graph " + campaign.name);
        if (graph) {
            expect(graph.value().planets.size() == campaign.planets.size(), "stock graph contains only qualified planets");
            expect(graph.value().routes.size() == campaign.trade_routes.size(), "stock graph retains authored routes");
            for (const auto& name : graph.value().names)
                expect(!loaded.galaxy_art_object(name.name), "stock art has no graph identity or political owner");
        }
        expect(loaded.galaxy_art_object("Galaxy_Core_Art_Model") && !loaded.planet("Galaxy_Core_Art_Model"),
            "stock backdrop remains classified as art");
        const auto built = cp::plan_campaign_setup(loaded, table, campaign.name, opts);
        expect(static_cast<bool>(built), "stock authored setup plan " + campaign.name);
        if (!built) { std::cerr << eawr::core::format_diagnostic(built.error()) << '\n'; continue; }
        ++count;
        auto observer_layout = built.value().galaxy();
        const auto installed_observer = cp::initialize_layout_observer(loaded, built.value(), opts.players.front().player.player_id, observer_layout);
        expect(static_cast<bool>(installed_observer), "stock campaign preview installs sourced observer layout " + campaign.name);
        if (installed_observer && (!largest_observer_layout || observer_layout.planets.size() > largest_observer_layout->planets.size()))
            largest_observer_layout = std::move(observer_layout);
        expect(built.value().diagnostics().empty(), "sourced stock defaults leave no unresolved movement diagnostics");
        for (const auto& force : built.value().forces()) {
            const auto resolved = built.value().resolve_fleet_type(force.type);
            const auto* original = table.find(force.original_type);
            expect(resolved && original && resolved.value().can_hyperspace_without_ability
                == original->can_hyperspace_without_ability.value_or(true),
                "stock traits use inherited/authored values before WGM-100 default");
        }
        if (!stock_live_creation_checked && !built.value().forces().empty()) {
            cp::CampaignSetupServices live;
            live.location = [](const auto&) { return Result<void>::success(); };
            live.mark_initial_placement = [](const auto&) { return Result<void>::success(); };
            // Test representation only: production scene/ground/company dispatch remains WGS-U08.
            live.place = [](const cp::StartingForceRequest& request, const auto next, const auto&) {
                return Result<cp::StartingForcePlacement>::success({{{next, request.owner, request.planet, {{next + 1, request.type}}}}, {}, next + 2, true, {}, {}, {}, {}, {}, 0, {}, {}, false, {}, 0, {}});
            };
            live.unify_human_guard_fleets = [](const auto, const auto, const auto& setup) {
                return Result<std::vector<gc::Fleet>>::success(setup.fleets);
            };
            live.political_control = [](const auto& planet, auto, const auto&) { return Result<gc::PlayerId>::success(planet.owner); };
            live.credit_cap = [](const auto&, const auto&) { return Result<Fixed>::success(f(0)); };
            live.home = [](const auto&) { return Result<void>::success(); };
            live.assign_tech = [](const auto& request, const auto&) { return Result<std::int64_t>::success(request.requested_current); };
            const auto created = cp::CampaignRoot::create(built.value(), live);
            expect(static_cast<bool>(created), "stock campaign creates live with sourced defaults and explicit test services");
            if (created) {
                expect(created.value().game()->galaxy().setup().fleets.size() == built.value().forces().size(),
                    "every stock authored force reaches live placement");
                std::cout << "stock live creation: " << campaign.name << '\n';
            } else std::cerr << eawr::core::format_diagnostic(created.error()) << '\n';
            stock_live_creation_checked = true;
        }
        expect(built.value().locations().size() == campaign.locations.size(), "every authored scene/planet location retained");
        expect(built.value().galaxy().planets.size() == campaign.planets.size(), "only qualified planetary locations become owned planets");
        for (const auto& location : built.value().locations()) if (loaded.galaxy_art_object(location.original_type))
            expect(!location.planet, "stock Planet-typed backdrop has no planetary identity or control owner");
        expect(loaded.galaxy_art_object("Galaxy_Core_Art_Model") && !loaded.planet("Galaxy_Core_Art_Model"),
            "stock core backdrop is classified as art by the sourced loader boundary");
        expect(built.value().galaxy().routes.size() == campaign.trade_routes.size(), "stock authored routes retained");
        std::cout << "stock setup " << campaign.name << ": locations=" << built.value().locations().size()
                  << " forces=" << built.value().forces().size() << " homes=" << built.value().homes().size() << '\n';
    }
    expect(count >= 30, "stock ordinary/story/tutorial/multiplayer campaign coverage");
    expect(stock_live_creation_checked, "stock live creation exercised with authored starting forces");
    const auto live_plan = cp::plan_live_campaign_setup(filesystem, loaded, table,
        "Sandbox_Equal_Footing_Underworld", opts, "Normal_Default");
    expect(static_cast<bool>(live_plan), "stock preview prepares live fiscal state");
    if (!live_plan) { std::cerr << eawr::core::format_diagnostic(live_plan.error()) << '\n'; return; }
    const auto texts = eawr::data::ui::load_language_text_database(filesystem, "english");
    expect(static_cast<bool>(texts), "stock text database loads for player names");
    if (texts) for (const auto& binding : live_plan.value().player_bindings()) {
        const auto* faction = loaded.faction(binding.faction);
        if (!faction || faction->text_id.empty()) continue;
        const auto* text = texts.value().find(faction->text_id);
        expect(binding.display_name == (text ? eawr::data::ui::to_utf8(text->value) : faction->text_id),
            "default player name comes from the faction's display text");
    }
    auto named_options = opts;
    named_options.players.front().display_name = "Agreed player";
    const auto named_plan = cp::plan_live_campaign_setup(filesystem, loaded, table,
        "Sandbox_Equal_Footing_Underworld", named_options, "Normal_Default");
    expect(named_plan && named_plan.value().player_bindings().front().display_name == "Agreed player"
        && named_plan.value().galaxy().campaign_identity == live_plan.value().galaxy().campaign_identity,
        "an agreed name wins over faction text without changing save identity");
    auto setup = live_plan.value().galaxy();
    {
        auto preview_options = opts;
        const auto local_binding = std::find_if(preview_options.players.begin(), preview_options.players.end(),
            [&](const auto& binding) { return loaded.faction(binding.faction) == loaded.faction("UNDERWORLD"); });
        expect(local_binding != preview_options.players.end(), "stock preview binds the authored starting faction");
        if (local_binding == preview_options.players.end()) return;
        preview_options.solo_reference_human = local_binding->player.player_id;
        for (auto& seat : preview_options.seats) if (seat.player == *preview_options.solo_reference_human)
            seat = {seat.seat_id, seat.player, gc::SeatKind::human, 0, true, 1};
        const auto prepared = eawr::platform::PreparedLiveCampaign::create(filesystem_owner, catalog.catalog,
            loaded, table, "Sandbox_Equal_Footing_Underworld", preview_options, "Normal_Default");
        expect(static_cast<bool>(prepared), "stock preview creates the production live campaign");
        if (!prepared) { std::cerr << eawr::core::format_diagnostic(prepared.error()) << '\n'; return; }
        const auto publication = prepared.value()->snapshot();
        expect(publication->observer().has_value(), "stock preview publishes the local observer");
        if (publication->observer()) {
            const auto local = publication->observer()->solo_reference_human;
            const auto sight = eawr::viewer::galactic::live_fleet_visibility(*publication);
            const auto fleets = gc::observed_fleets(*publication, local, {}, 8, sight);
            std::size_t home_fleets{};
            for (const auto& home : prepared.value()->plan().homes()) {
                if (home.player != local || !home.planet) continue;
                for (const auto& fleet : publication->fleets()) {
                    if (fleet.owner != local || fleet.orbit != *home.planet) continue;
                    ++home_fleets;
                    // WGEP-40: every local fleet of a slot shares one card, which
                    // names the first fleet; the others are held by its groups.
                    expect(std::any_of(fleets.cards.begin(), fleets.cards.end(),
                        [&](const auto& card) { return card.local && gc::holds_fleet(card, fleet.id); }),
                        "live stock home fleet has a selectable observer-local card");
                }
            }
            expect(home_fleets > 0, "stock preview exercises local home fleets through live current sight");
            std::cout << "stock live home fleet cards: " << home_fleets << '\n';
            // WGUI-72 (#3079): a live group shows its representative's original
            // type, so an orbiting company is its company, not its transport.
            std::size_t remapped{};
            for (const auto& card : fleets.cards) for (const auto& group : card.groups) {
                if (!card.local || !group.representative) continue;
                const auto record = std::find_if(publication->actor_records().begin(), publication->actor_records().end(),
                    [&](const auto& row) { return row.id == *group.representative; });
                if (record == publication->actor_records().end() || !record->original_type) continue;
                expect(group.type == record->original_type, "live fleet group uses the representative's original type");
                remapped += record->original_type != record->current_type;
            }
            std::cout << "stock live fleet groups shown by a differing original type: " << remapped << '\n';
        }
    }
    const auto recipient = std::find_if(setup.fiscal->players.begin(), setup.fiscal->players.end(),
        [](const auto& player) { return player.earns_planet_income; });
    expect(recipient != setup.fiscal->players.end(), "stock preview has a playable fiscal recipient");
    if (recipient == setup.fiscal->players.end()) return;
    const auto index = static_cast<std::size_t>(recipient - setup.fiscal->players.begin());
    // Explicit test control provider: production live ownership is a separate WGS-U08 service.
    const auto ownership_provider = [&](const auto&) { return recipient->player; };
    Fixed income;
    for (auto& planet : setup.planets) planet.owner = ownership_provider(planet);
    expect(setup.fiscal->contributions.has_value(), "stock fiscal contribution profiles are authored");
    if (!setup.fiscal->contributions) return;
    const auto& authored = *setup.fiscal->contributions;
    // WGEP-09: this explicit all-one-owner fixture makes every admitted route
    // allied. Independently fold positive factors by endpoint before multiplying.
    std::map<gc::PlanetId, Fixed> route_factors;
    for (const auto& planet : setup.planets) route_factors.emplace(planet.id, Fixed{});
    for (std::size_t route = 0; route < setup.routes.size(); ++route) {
        const auto factor = authored.routes[route].factor;
        if (factor.raw() <= 0) continue;
        for (const auto endpoint : {setup.routes[route].from, setup.routes[route].to})
            route_factors.at(endpoint) = eawr::sim::math::add(route_factors.at(endpoint), factor).value();
    }
    const auto player_alignment = authored.factions[index].alignment;
    for (std::size_t planet = 0; planet < setup.fiscal->planets.size(); ++planet) {
        const auto& basic = setup.fiscal->planets[planet];
        const auto& profile = authored.planets[planet];
        auto amount = basic.credits;
        // WGEP-07: no alignment contribution for a neutral faction or planet.
        if (player_alignment != gc::IncomeAlignment::neutral && profile.alignment != gc::IncomeAlignment::neutral) {
            const bool matching = player_alignment == profile.alignment;
            const auto strength = eawr::sim::math::multiply(basic.credits, profile.strength).value();
            const auto alignment = eawr::sim::math::multiply(strength,
                matching ? authored.maximum_alignment_bonus : authored.maximum_alignment_penalty).value();
            amount = matching ? eawr::sim::math::add(amount, alignment).value()
                : eawr::sim::math::subtract(amount, alignment).value();
        }
        const auto trade = eawr::sim::math::multiply(basic.credits, route_factors.at(basic.planet)).value();
        amount = eawr::sim::math::add(amount, trade).value();
        // No bonus producers in this layout; political/corruption writers keep
        // their documented zero/one defaults. Do not call the shared provider.
        income = eawr::sim::math::add(income, amount).value();
    }
    const auto initial = setup.player_economy->players[index].credits;
    const auto cap = eawr::sim::math::multiply(f(static_cast<std::int64_t>(setup.planets.size())), setup.fiscal->credit_cap_per_planet).value();
    setup.player_economy->players[index].credit_cap = cap;
    const auto expected = std::min(cap, eawr::sim::math::add(initial,
        eawr::sim::math::multiply(income, recipient->positive_credit_multiplier).value()).value());
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto live = cp::GameSession::create(setup).value();
        expect(live.galaxy().clock().fiscal_cycle == 1, "stock preview begins at fiscal cycle one");
        const auto ids = eawr::checkpoint::game_identities(setup);
        const auto checkpoint = eawr::checkpoint::save_game_checkpoint(live, ids).value();
        auto restored = eawr::checkpoint::load_game_checkpoint(checkpoint, ids, {}, executor).value();
        expect(restored.session.state_sha256() == live.state_sha256(), "stock fiscal tick-zero checkpoint restores");
        for (std::uint32_t tick = 0; tick <= setup.rules.fiscal_cycle_frames; ++tick) {
            static_cast<void>(live.step(executor).value());
            static_cast<void>(restored.session.step(executor).value());
        }
        expect(expected != initial && live.galaxy().snapshot()->player_economy()->players[index].credits == expected,
            "stock first income tick pays authored base, alignment and trade with selected difficulty and cap");
        expect(restored.session.state_sha256() == live.state_sha256(), "stock fiscal checkpoint continuation equals uninterrupted run");
        if (reference.empty()) reference = live.state_sha256();
        else expect(live.state_sha256() == reference, "stock fiscal 1/2/4/8 equality");
        std::cout << "stock live fiscal: workers=" << workers << " cycle=1 first payment verified, tick-zero restore verified\n";
    }
    if (largest_observer_layout) {
        const auto& layout = *largest_observer_layout;
        constexpr std::size_t iterations = 2000;
        std::size_t rows{};
        const auto begin = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < iterations; ++i)
            rows += gc::observed_planets(*layout.observer, layout.fleets, {}).size();
        const auto end = std::chrono::steady_clock::now();
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(end - begin).count();
        auto session = gc::GalacticSession::create(layout).value();
        const eawr::platform::ThreadWorkerAdapter benchmark_executor(1);
        const auto step_begin = std::chrono::steady_clock::now();
        std::uint64_t rebuilt_records{}, clean_publications{};
        for (std::size_t i = 0; i < iterations; ++i) {
            const auto tick = session.step(benchmark_executor).value();
            rebuilt_records += tick.work.observer_projection_records;
            clean_publications += tick.work.observer_projection_records == 0;
        }
        expect(rebuilt_records <= layout.observer->records.size(), "stock idle layout rebuilds at most one projection while discovery settles");
        expect(clean_publications >= iterations - 1, "stock idle layout shares observations on all subsequent publications");
        const auto step_us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - step_begin).count();
        std::cout << "observer projection benchmark: planets=" << layout.planets.size() << " players=" << layout.players.size()
                  << " iterations=" << iterations << " rows=" << rows << " rebuilt_records=" << rebuilt_records
                  << " clean_publications=" << clean_publications << " projection_us=" << us << " step_us=" << step_us << '\n';
    }
}
gc::GalacticSetup story_reward_config() {
    auto config = gc::synthetic_galaxy({7, 4, 2, 1, 1, false});
    config.debug_commands = false;
    config.player_economy = gc::PlayerEconomySetup{{{1, f(0), f(100), 2, 5}, {2, f(0), f(100), 2, 5}}};
    config.production = gc::ProductionSetup{5, {{1, true, false, true, f(50), f(0), {}, {}, {}, {}},
        {2, true, false, true, f(50), f(0), {}, {}, {}, {}}}, {}, {}, {}};
    config.rules.maximum_fleet_movement_distance = f(10000);
    config.rules.fiscal_cycle_frames = 3;
    config.fleet_control = gc::FleetControlSetup{{}, {{1000, false, true, false}}, {}};
    config.fiscal = gc::FiscalSetup{f(2500), {{1, true, f(1)}, {2, true, f(1)}}, {}};
    for (const auto& planet : config.planets) {
        config.fiscal->planets.push_back({planet.id, f(10)});
        gc::PlanetProduction production; production.planet = planet.id;
        production.target_owner = 1; production.starbase_owner = 1; production.ground_occupier = 1;
        config.production->planets.push_back(production);
    }
    return config;
}
// #10793: a story SET_TECH_LEVEL (and SET_MAX_TECH_LEVEL) past the supported level is declined with a note in the trail;
// the campaign runs on with the account as it was.
void story_tech_limit() {
    namespace story = gc::story;
    const auto config = story_reward_config();
    for (const auto workers : {1U, 8U}) {
        auto created = cp::GameSession::create(config);
        if (!created) std::cerr << created.error().message << '\n';
        expect(bool(created), "the story tech campaign is created");
        if (!created) return;
        auto game = std::move(created).value();
        story::SubPlotDef plot; plot.name = "tech.xml"; plot.owner = 1;
        for (const auto* reward : {"SET_TECH_LEVEL", "SET_MAX_TECH_LEVEL"}) {
            story::EventDef event; event.name = reward; event.type = "STORY_CLICK_GUI"; event.params[0] = {"tech"};
            event.reward_type = reward; event.reward_params[0] = {"Rebel"}; event.reward_params[1] = {"6"};
            plot.events.push_back(std::move(event));
        }
        expect(bool(game.install_story({}, {{1, "tech.xml"}}, {plot})), "the tech story installs");
        expect(bool(cp::bind_story_rewards(game, plan(), data())), "the stock reward provider binds");
        expect(bool(game.submit({{0, {1}, 1}, gc::GuiClick{"tech"}})), "the story click is accepted");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (int i = 0; i < 10; ++i) {
            const auto step = game.step(executor);
            if (!step) std::cerr << step.error().message << '\n';
            expect(bool(step), "a story tech level past the maximum never stops the session");
            if (!step) return;
        }
        const auto account = game.galaxy().snapshot()->player_economy()->players.front();
        expect(account.current_tech == 2 && account.maximum_tech == 5, "both rewards are declined and change nothing");
    }
}
// #13477: whether a script's technology call has a journal entry is the answer of the check that its live write makes: none for a type that
// the provider or the production registry does not know, and a faction without an active player or an account. A level past the supported ones
// has one: a script's level is held at the player's maximum (#13530).
void script_technology_without_an_entry() {
    using Call = gc::GalacticSession::ScriptTechnologyCall;
    auto config = story_reward_config();
    config.production->technology_types = {{7, 0, false, false, {1}}}; // the plan's Ship; its Base is not in the registry
    auto created = cp::GameSession::create(config);
    expect(bool(created), "the campaign of the technology calls is created"); if (!created) return;
    auto game = std::move(created).value();
    auto chosen = options(); chosen.players[2].active = chosen.seats[2].active = false; // the Underworld has no active player
    const auto setup = cp::plan_campaign_setup(data(), types(), "Ordinary", chosen);
    expect(bool(setup), "a plan with an inactive player is made"); if (!setup) return;
    expect(bool(cp::bind_story_rewards(game, setup.value(), data())), "the stock reward provider binds");
    gc::GalacticSession* world{};
    expect(bool(game.configure_native_replay_owners([&](auto& owner) { world = &owner; return Result<void>::success(); })) && world, "the galaxy is reached");
    if (!world) return;
    expect(bool(world->script_technology_rule()), "the provider binds the rule of a script's technology calls"); if (!world->script_technology_rule()) return;
    struct Row { Call call; std::optional<gc::PlayerId> writes; const char* what; };
    for (const auto& row : {
             Row{{"SET_TECH_LEVEL", 1, "Rebel", "3"}, 1, "a supported level"}, Row{{"SET_TECH_LEVEL", 1, "Rebel", "6"}, 1, "a level past the supported ones"},
             Row{{"SET_TECH_LEVEL", 2, "Empire", "3"}, 2, "another player's level"}, Row{{"SET_TECH_LEVEL", 3, "Underworld", "3"}, {}, "an inactive player"},
             Row{{"SET_TECH_LEVEL", 4, "Neutral", "3"}, {}, "a player without an account"}, Row{{"SET_TECH_LEVEL", 1, "Absent", "3"}, {}, "an unknown faction"},
             Row{{"LOCK_TECH", 1, "Ship", ""}, 1, "a registered type"}, Row{{"UNLOCK_TECH", 2, "Ship", ""}, 2, "a registered type, unlocked"},
             Row{{"LOCK_TECH", 1, "Base", ""}, {}, "a type outside the production registry"}, Row{{"UNLOCK_TECH", 1, "Base", ""}, {}, "one outside it, unlocked"},
             Row{{"LOCK_TECH", 1, "Nowhere", ""}, {}, "a type that the provider does not know"}, Row{{"LOCK_TECH", 4, "Ship", ""}, {}, "a type lock of a player without an account"}}) {
        const auto before = world->canonical_state_bytes();
        expect(world->script_technology_rule()(*world, row.call) == row.writes, std::string("#13477: who is written by ") + row.what);
        expect(world->canonical_state_bytes() == before && world->native_effects().empty(), std::string("#13477: asking writes nothing: ") + row.what);
    }
    // #13530: the level that such a call leaves, for the reads after it.
    const auto snapshot = world->snapshot();
    const auto left = [&](const char* faction, const char* level) {
        return cp::script_technology_level(*world, *snapshot, {"SET_TECH_LEVEL", 1, faction, level});
    };
    const auto within = left("Rebel", "3"), above = left("Rebel", "6"), other = left("Empire", "4");
    expect(within && within->player == 1 && within->level == 3 && other && other->player == 2 && other->level == 4, "#13530: a level is the named player's");
    expect(above && above->player == 1 && above->level == 5, "#13530: a level above the maximum is held there");
    expect(!left("Absent", "3") && !left("Neutral", "3") && !cp::script_technology_level(*world, *snapshot, {"LOCK_TECH", 1, "Ship", ""}),
        "#13530: a declined call and a type lock leave no level");
}
// #13530: a story script reads its own level and payment on the next line, and its level is held at the maximum, which only the story's
// SET_TECH_LEVEL raises first. The stock reward provider writes all of it. Live against a replay with the same scripts, for recordings
// with and without the writers of their entries, on 1, 2, 4 and 8 workers.
void script_reads_its_own_level_and_payment() {
    namespace story = gc::story;
    namespace auth = eawr::script::authoritative;
    using Number = eawr::script::numeric::LuaNumber;
    auto config = story_reward_config();
    for (auto& row : config.player_economy->players) { row.credits = f(10); row.credit_cap = f(1000000); row.maximum_tech = 3; }
    const auto root = std::filesystem::temp_directory_path() / ("eawr-script-level-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Clean {
        std::filesystem::path path;
        ~Clean() { eawr::testing::remove_temp_directory(path); }
    } clean{root};
    std::filesystem::create_directories(root / "scripts" / "story");
    std::ofstream(root / "scripts" / "story" / "Level.lua", std::ios::binary)
        << "Pumps = 0\nStart = 0\nLowered = 0\nHeld = 0\nOther = 0\nPaid = 0\nNext = 0\nRaised = 0\nfunction Story_Event_Trigger(name) end\n"
           "function main()\n    while true do\n        Pumps = Pumps + 1\n        local me = Find_Player(\"Rebel\")\n"
           "        if Pumps == 3 then\n            Start = me.Get_Tech_Level()\n            me.Set_Tech_Level(1)\n            Lowered = me.Get_Tech_Level()\n"
           "            me.Set_Tech_Level(4)\n            Held = me.Get_Tech_Level()\n            Other = Find_Player(\"Empire\").Get_Tech_Level()\n"
           "            local before = me.Get_Credits()\n            me.Give_Money(7)\n            Paid = me.Get_Credits() - before\n"
           "        elseif Pumps == 4 then\n            Next = me.Get_Tech_Level()\n            Story_Event(\"Raise\")\n"
           "        elseif Pumps == 5 then\n            Raised = me.Get_Tech_Level()\n        end\n"
           "        coroutine.yield(true)\n    end\nend\n";
    story::SubPlotDef plot; plot.name = "Level.xml"; plot.script = "Level"; plot.owner = 1;
    story::EventDef event; event.name = "RAISE"; event.type = "STORY_AI_NOTIFICATION"; event.params[1] = {"Raise"};
    event.reward_type = "SET_TECH_LEVEL"; event.reward_params[0] = {"Rebel"}; event.reward_params[1] = {"4"};
    plot.events = {event};
    const std::vector<story::SubPlotDef> plots{plot};
    eawr::vfs::MountSpec mount; mount.layer_id = "script-level"; mount.data_root = root;
    const auto files = eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount});
    expect(bool(files), "the level script mounts"); if (!files) return;
    const auto content = cp::GalacticStoryScripts::load(files.value(), plots);
    expect(bool(content), "the level script loads"); if (!content) return;
    for (const bool marked : {false, true}) {
        std::string reference;
        std::optional<gc::GalacticReplay> tape;
        for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool replaying : {false, true}) {
            const std::string where = std::string("#13530 a script's own level and payment") + (marked ? ", with its writers" : "")
                + (replaying ? ", in a replay, " : ", live, ") + std::to_string(workers) + " workers: ";
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto created = replaying ? cp::GameSession::from_replay(*tape) : cp::GameSession::create(config);
            expect(bool(created), where + "the campaign is created"); if (!created) return;
            auto game = std::move(created).value();
            cp::GalacticStoryPlayers players;
            players.factions = {"Rebel", "Empire"};
            players.players = {{1, "Rebel"}, {2, "Empire"}};
            auth::SessionConfig scheduler;
            scheduler.seed = config.seed; scheduler.galactic_clock = true; scheduler.tick_duration = {1, 30};
            const auto link = std::make_shared<cp::GalacticStoryLink>();
            const auto read_world = std::make_shared<const gc::GalacticSession*>(nullptr);
            auto scripts = cp::create_galactic_story_scheduler(*content.value(), scheduler, false, players,
                [read_world] { return *read_world ? cp::galactic_world_as_found(**read_world) : nullptr; }, {}, link);
            auto idle = auth::ScriptScheduler::create(scheduler, {});
            expect(scripts && idle, where + "the script host is created"); if (!scripts || !idle) return;
            std::vector<std::string> notes;
            expect(cp::start_galactic_story_scripts(scripts.value(), *content.value(), notes) && notes.empty(), where + "the script starts");
            game.set_story_identities({}, {{1, "REBEL"}, {2, "EMPIRE"}}, {});
            story::Config names; names.factions = {{"REBEL", 1}, {"EMPIRE", 2}};
            expect(game.install_story(names, {{1, "plot.xml"}}, plots)
                && game.install_galactic_scripts(std::move(idle).value(), std::move(scripts).value()), where + "the story installs");
            game.bind_story_scripts(content.value());
            expect(bool(cp::bind_story_rewards(game, plan(), data())), where + "the stock reward provider binds");
            auto& world = game.galactic_scripts()->parent_world();
            *read_world = &world;
            if (replaying) eawr::script::foc::galactic_ai::NativeActions::bind_economic_replay_owners(world);
            cp::GalacticWorldImmediateRules rules; rules.credit_multipliers = {{1, f(1)}, {2, f(1)}};
            expect(game.galactic_scripts()->story_scheduler().set_immediate_effect_host(
                cp::make_galactic_world_immediate_host(world, std::move(rules), 32), 4) && game.connect_story_link(link), where + "the script host is bound");
            const auto steps = replaying ? tape->final_tick_count : 8U;
            for (std::uint64_t at = 0; at < steps; ++at) {
                const auto stepped = game.step(executor);
                expect(bool(stepped), where + "the session goes on" + (stepped ? "" : ": " + stepped.error().message)); if (!stepped) return;
                for (const auto& row : stepped.value().diagnostics)
                    expect(row.message.find("story script ") == std::string::npos && row.message.find("not applied") == std::string::npos, where + row.message);
            }
            std::string read;
            for (const std::string name : {"Start", "Lowered", "Held", "Other", "Paid", "Next", "Raised"}) {
                const auto value = game.galactic_scripts()->story_scheduler().read_global(content.value()->entries().front().instance, name);
                const auto* number = value && value.value() ? std::get_if<Number>(&value.value()->data) : nullptr;
                read += name + "=" + (number ? std::to_string(static_cast<int>(*number)) : "nothing") + " ";
            }
            expect(read == "Start=2 Lowered=1 Held=3 Other=2 Paid=7 Next=3 Raised=4 ", where + "the script reads " + read);
            const auto snapshot = game.galaxy().snapshot();
            const auto& account = snapshot->player_economy()->players.front();
            expect(account.current_tech == 4 && account.maximum_tech == 4, where + "only the reward raises the maximum");
            if (!replaying) tape = game.record();
            if (!marked) tape->native_authors.clear();
            expect(game.galaxy().native_effects().size() == tape->native_effects.size(), where + "no call writes a second entry");
            const auto state = game.state_sha256() + game.story_engine()->digest();
            if (reference.empty()) reference = state;
            expect(state == reference, where + "the galaxy and the plots of the live game on one worker");
        }
    }
}
// WST-20/41 (#12408): the original gives a reward inside its event. The level a story sets therefore reaches the events that are
// alive then, and what they trigger runs at once; an event that the reward's own event wakes, or that event armed again, waits
// for the next change. A replay repeats a step's world effects before the story runs and still tells them at the same moments.
// Equal on 1/2/4/8 workers, after a load and in a replay.
void story_tech_reaches_only_live_events() {
    namespace story = gc::story;
    namespace ck = eawr::checkpoint;
    constexpr const char* file = "tech.xml";
    const auto config = story_reward_config();
    story::SubPlotDef plot; plot.name = file; plot.owner = 1;
    const auto add = [&](const char* name, const char* type, const char* first, const char* sets) -> story::EventDef& {
        story::EventDef event; event.name = name; event.type = type; event.params[0] = {first};
        if (sets) { event.reward_type = "SET_TECH_LEVEL"; event.reward_params[0] = {"Rebel"}; event.reward_params[1] = {sets}; }
        plot.events.push_back(std::move(event)); return plot.events.back();
    };
    add("GO", "STORY_CLICK_GUI", "GO", "3");
    add("AFTER_GO", "STORY_TECH_LEVEL", "3", nullptr).prereqs = {{"GO"}};
    add("ARMED", "STORY_TECH_LEVEL", "3", "4");
    // Level 4, the one ARMED sets: at 3 it would still hear GO's level, whose walk reaches it after ARMED has woken it.
    add("AFTER_ARMED", "STORY_TECH_LEVEL", "4", nullptr).prereqs = {{"ARMED"}};
    add("AGAIN", "STORY_TECH_LEVEL", "4", "4").perpetual = true;
    add("LATER", "STORY_CLICK_GUI", "LATER", "4");
    const auto configure = [&](cp::GameSession& game) -> Result<void> {
        if (auto installed = game.install_story({}, {{1, file}}, {plot}); !installed) return installed;
        return cp::bind_story_rewards(game, ::plan(), data());
    };
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto created = cp::GameSession::create(config);
        expect(bool(created), "the story tech campaign is created"); if (!created) return;
        auto game = std::move(created).value();
        expect(bool(configure(game)), "the tech story and its rewards install");
        std::uint64_t sequence{};
        const auto step = [&](cp::GameSession& owner, const char* click) {
            if (click) expect(bool(owner.submit({{owner.completed_tick(), {1}, ++sequence}, gc::GuiClick{click}})), "the story click is accepted");
            const auto stepped = owner.step(executor);
            if (!stepped) std::cerr << stepped.error().message << '\n';
            expect(bool(stepped), "the story tech step completes");
            std::string trail;
            if (stepped) for (const auto& row : stepped.value().story_triggers) trail += row.event + ":" + row.outcome + ";";
            return trail;
        };
        const auto fired = [&](const cp::GameSession& owner, const char* name) { return owner.story_engine()->triggered(file, name); };
        const auto live = [](const cp::GameSession& owner) { return owner.state_sha256() + owner.story_engine()->digest(); };
        // The recording so far, stepped to its end: the same events in the same order, and nothing given a second time.
        const auto replays = [&](const cp::GameSession& source, const std::string& expected, const std::string& what) {
            const auto recording = source.record();
            auto copy = cp::GameSession::from_replay(recording);
            expect(copy && bool(configure(copy.value())), what + " rebuilds"); if (!copy) return;
            std::string replayed;
            while (copy.value().completed_tick() < recording.final_tick_count) {
                const auto stepped = copy.value().step(executor);
                if (!stepped) std::cerr << what << ": " << stepped.error().message << '\n';
                expect(bool(stepped), what + " steps"); if (!stepped) return;
                for (const auto& row : stepped.value().story_triggers) replayed += row.event + ";";
            }
            if (replayed != expected) std::cerr << what << " triggers " << replayed << '\n';
            expect(replayed == expected, what + " triggers the same events in the same order");
            expect(copy.value().galaxy().native_effects().size() == source.galaxy().native_effects().size(), what + " adds nothing to the journal");
            expect(!copy.value().galaxy().replaying_native_effects() && live(copy.value()) == live(source), what + " ends in the live state");
        };
        { // GO in the first step: the plots start from the level before its reward, also in a replay, which has already repeated it.
            auto early = cp::GameSession::create(config);
            expect(early && bool(configure(early.value())), "the first-step story installs"); if (!early) return;
            const auto trail = step(early.value(), "GO");
            if (trail != "AGAIN:applied;ARMED:applied;GO:applied;") std::cerr << "first step triggers " << trail << '\n';
            expect(trail == "AGAIN:applied;ARMED:applied;GO:applied;" && !fired(early.value(), "AFTER_GO") && !fired(early.value(), "AFTER_ARMED"),
                "a reward of the first step reaches the events alive then");
            replays(early.value(), "AGAIN;ARMED;GO;", "a recording of the first step");
            expect(step(early.value(), nullptr).empty(), "the step after it triggers nothing");
            replays(early.value(), "AGAIN;ARMED;GO;", "a recording that goes on after a first-step reward");
            sequence = 0;
        }
        expect(step(game, nullptr).empty(), "the starting level triggers nothing");
        const auto first = step(game, "GO");
        if (first != "AGAIN:applied;ARMED:applied;GO:applied;") std::cerr << "story tech triggers " << first << '\n';
        expect(first == "AGAIN:applied;ARMED:applied;GO:applied;", "each new level triggers the armed events inside the reward that set it");
        expect(!fired(game, "AFTER_GO") && !fired(game, "AFTER_ARMED"), "a level a reward sets does not reach the event that reward's event wakes");
        replays(game, "AGAIN;ARMED;GO;", "a recording that ends on GO");

        const auto identities = ck::game_identities(config);
        ck::GameLoadOptions options; options.script_requirement = cp::ScriptRequirement::none; options.configure_session = configure;
        const auto saved = ck::save_game_checkpoint(game, identities);
        expect(bool(saved), "the story tech campaign saves"); if (!saved) return;
        auto loaded = ck::load_game_checkpoint(saved.value(), identities, options, executor);
        if (!loaded) std::cerr << loaded.error().message << '\n';
        expect(bool(loaded), "the story tech save loads"); if (!loaded) return;
        const auto finish = [&](cp::GameSession& owner) {
            const auto trail = step(owner, "LATER");
            if (&owner == &game) replays(owner, "AGAIN;ARMED;GO;AGAIN;LATER;", "a recording that ends on LATER");
            return trail + step(owner, nullptr);
        };
        const auto before = sequence;
        const auto last = finish(game);
        expect(last == "AGAIN:applied;LATER:applied;", "the next change reaches the perpetual event once");
        expect(fired(game, "AFTER_GO") && fired(game, "AFTER_ARMED"), "and the events that the earlier rewards woke");
        sequence = before;
        expect(finish(loaded.value().session) == last && live(loaded.value().session) == live(game), "the loaded campaign tells the same levels");

        const auto later = ck::save_game_checkpoint(game, identities);
        expect(bool(later), "the finished story tech campaign saves"); if (!later) return;
        auto rebuilt = ck::replay_game_checkpoint_for_testing(later.value(), identities, options, executor);
        if (!rebuilt) std::cerr << rebuilt.error().message << '\n';
        expect(rebuilt && live(rebuilt.value().session) == live(game), "a save rebuilt from its journal tells the levels at the same moments");
        const auto recording = game.record();
        auto copy = cp::GameSession::from_replay(recording);
        expect(copy && bool(configure(copy.value())), "the story tech recording rebuilds"); if (!copy) return;
        std::string replayed;
        while (copy.value().completed_tick() < recording.final_tick_count) {
            const auto stepped = copy.value().step(executor);
            if (!stepped) std::cerr << stepped.error().message << '\n';
            expect(bool(stepped), "the story tech recording steps"); if (!stepped) return;
            for (const auto& row : stepped.value().story_triggers) replayed += row.event + ";";
            if (copy.value().completed_tick() == 2)
                expect(!fired(copy.value(), "AFTER_GO") && !fired(copy.value(), "AFTER_ARMED"), "the replay holds a reward's level back from the events it wakes");
        }
        if (replayed != "AGAIN;ARMED;GO;AGAIN;LATER;") std::cerr << "replayed story tech triggers " << replayed << '\n';
        expect(replayed == "AGAIN;ARMED;GO;AGAIN;LATER;" && live(copy.value()) == live(game), "the replay triggers the same events in the same order");
        const auto result = first + last + live(game);
        if (workers == 1U) reference = result;
        expect(result == reference, "story tech levels are equal on 1/2/4/8 workers");
    }
}
// WST-20/33: a CREDITS reward is told inside the reward: the armed event hears it, an event that waits for the paying one hears the
// next payment only. A replay, which applies the journaled payment before the step's story service, tells the plots the same. Also
// when the recording ends with the paying step.
void story_credits_replay() {
    namespace story = gc::story;
    auto config = gc::synthetic_galaxy({7, 4, 2, 1, 1, false});
    config.player_economy = gc::PlayerEconomySetup{{{1, f(250), f(10000), 2, 5}, {2, f(250), f(10000), 2, 5}}};
    config.rules.maximum_fleet_movement_distance = f(10000);
    config.rules.fiscal_cycle_frames = 1000;
    config.fleet_control = gc::FleetControlSetup{{}, {{1000, false, true, false}}, {}};
    config.fiscal = gc::FiscalSetup{f(2500), {{1, true, f(1)}, {2, true, f(1)}}, {}};
    for (const auto& planet : config.planets) config.fiscal->planets.push_back({planet.id, f(10)});
    const eawr::platform::ThreadWorkerAdapter executor(2U);
    const auto bind = [](cp::GameSession& game) {
        story::SubPlotDef plot; plot.name = "pay.xml"; plot.owner = 1;
        const auto add = [&](const char* name, const char* type, std::vector<std::string> first, const char* after, const char* pays) {
            story::EventDef event; event.name = name; event.type = type; event.params[0] = std::move(first);
            if (after) event.prereqs = {{after}};
            event.reward_type = "CREDITS"; event.reward_params[0] = {pays};
            plot.events.push_back(std::move(event));
        };
        add("PAY", "STORY_ELAPSED", {"1"}, nullptr, "100");
        add("RICH", "STORY_ACCUMULATE", {"300"}, nullptr, "7"); // its own payment is told inside PAY's, so LATE does not hear that either
        add("LATE", "STORY_ACCUMULATE", {"300"}, "PAY", "5");
        add("AGAIN", "STORY_ELAPSED", {"2"}, nullptr, "10");
        return bool(game.install_story({}, {{1, "pay.xml"}}, {plot})) && bool(cp::bind_story_rewards(game, plan(), data()));
    };
    std::size_t paid_at{};
    for (const bool ends_with_payment : {false, true}) {
        auto created = cp::GameSession::create(config);
        expect(created && bind(created.value()), "the paying story installs"); if (!created) return;
        auto game = std::move(created).value();
        std::vector<std::pair<std::string, std::string>> live;
        const auto run = [&](cp::GameSession& session) {
            const auto step = session.step(executor);
            if (!step) std::cerr << step.error().message << '\n';
            expect(bool(step), "the paying story's step completes");
            std::string fired; if (step) for (const auto& row : step.value().story_triggers) fired += row.event + ' ';
            return std::pair{fired, session.state_sha256()};
        };
        const std::size_t steps = ends_with_payment ? paid_at + 1 : 75;
        std::string order;
        for (std::size_t i = 0; i < steps; ++i) {
            live.push_back(run(game));
            order += live.back().first;
            if (live.back().first == "RICH PAY ") paid_at = i;
        }
        if (order != "RICH PAY LATE AGAIN " && !ends_with_payment) std::cerr << "payments in order " << order << '\n';
        expect(order == (ends_with_payment ? "RICH PAY " : "RICH PAY LATE AGAIN "),
            "WST-20 the armed event hears the payment inside its reward, the event the payer wakes hears only the next one");
        expect(paid_at && game.galaxy().snapshot()->player_economy()->players.front().credits == f(ends_with_payment ? 357 : 372),
            "every reward pays once");
        auto copy = cp::GameSession::from_replay(game.record());
        expect(copy && bind(copy.value()), "the recording rebuilds with the reward owner"); if (!copy) return;
        for (std::size_t i = 0; i < steps; ++i) {
            const auto again = run(copy.value());
            if (again == live[i]) continue;
            std::cerr << "step " << i << " of " << steps << ": '" << again.first << "' for '" << live[i].first << "'\n";
            expect(false, "the replay repeats the story step"); break;
        }
    }
}
// LSA-48: a SET_TECH_LEVEL level is an integer field held at 0 from below, a CREDITS amount a float field.
void story_reward_numbers() {
    namespace story = gc::story;
    auto config = story_reward_config();
    for (auto& row : config.player_economy->players) row.credit_cap = f(1000000); // no payment is cut
    struct Row { const char* reward; const char* text; std::int64_t tech; Fixed credits; };
    const Row rows[] = {{"SET_TECH_LEVEL", "3.7", 3, f(0)}, {"SET_TECH_LEVEL", "-2", 0, f(0)}, {"SET_TECH_LEVEL", "4th", 4, f(0)},
        {"SET_TECH_LEVEL", "three", 0, f(0)}, {"CREDITS", "2.5", 2, Fixed::from_raw(5 * Fixed::scale / 2)}, {"CREDITS", "7 credits", 2, f(7)},
        {"CREDITS", "some", 2, f(0)}, {"CREDITS", "1e30", 2, f(0)}};
    for (const auto& row : rows) {
        const auto paid = [&](const bool with_reward) {
            auto game = cp::GameSession::create(config).value();
            story::SubPlotDef plot; plot.name = "pay.xml"; plot.owner = 1;
            story::EventDef event; event.name = "PAY"; event.type = "STORY_CLICK_GUI"; event.params[0] = {"pay"};
            const bool tech = std::string_view(row.reward) == "SET_TECH_LEVEL";
            event.reward_type = row.reward; event.reward_params[0] = {tech ? "Rebel" : row.text};
            if (tech) event.reward_params[1] = {row.text};
            plot.events.push_back(std::move(event));
            expect(bool(game.install_story({}, {{1, "pay.xml"}}, {plot})), "the reward story installs");
            expect(bool(cp::bind_story_rewards(game, plan(), data())), "the stock reward provider binds");
            if (with_reward) expect(bool(game.submit({{0, {1}, 1}, gc::GuiClick{"pay"}})), "the story click is accepted");
            const eawr::sim::InlineExecutor executor;
            for (int i = 0; i < 10; ++i) expect(bool(game.step(executor)), "an odd reward number never stops the session");
            return game.galaxy().snapshot()->player_economy()->players.front();
        };
        const auto before = paid(false), after = paid(true);
        const std::string label = std::string(row.reward) + " '" + row.text + "'";
        expect(after.current_tech == row.tech, "LSA-48: tech level after " + label);
        expect(after.credits.raw() - before.credits.raw() == row.credits.raw(), "LSA-48: credits paid by " + label);
    }
}
} // namespace
int case_galactic_campaign_setup_tests(int argc, const char* const[]) try {
    if (argc > 1) installed(); else { load_resource_guards(); numeric_campaign_load(); long_lists_load_whole(); credit_cap_message(); unoffered_types_name_their_layer(); signed_loader_campaign(); full_initial_control(); victory_authoring_contracts(); victory_parameter_tags(); victory_ai_control_follows_campaign_assignment(); campaign_rules_flavour(); planning(); pause_policy_defaults(); order_and_parity(); observer_start(); layout_observer(); provider_refusals(); retained_parent(); story_tech_limit(); script_technology_without_an_entry(); script_reads_its_own_level_and_payment(); story_tech_reaches_only_live_events(); story_credits_replay(); story_reward_numbers(); }
    return galactic_test::failures == 0 ? 0 : 1;
} catch (const std::exception& error) {
    std::cerr << "FAIL: uncaught: " << error.what() << '\n';
    return 1;
}
