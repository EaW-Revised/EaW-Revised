#include <cstddef>
#include <cstdint>
#include <exception>
#include <ios>
#include <iostream>
#include <string_view>
#include <vector>
#include "../support/temp_dir.hpp"
#include "../support/env.hpp"
#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "workshop_mod_folder.hpp"

#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/campaign/mp_lobby_catalog.hpp"
#include "eawr/campaign/setup.hpp"
#include "eawr/data/galactic/galactic_data.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/platform/agreed_campaign.hpp"
#include "eawr/platform/campaign_end_provider.hpp"
#include "eawr/platform/campaign_scoring.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/galactic/victory.hpp"
#include "eawr/units/galactic_types.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

// GHUD-S61 / WGP-97..103: the campaign scoring ledger (saved sim counters) and the provider that
// mounts the authored scoring module at the campaign end.
namespace {
using namespace galactic_test;
namespace platform = eawr::platform;
namespace cpn = eawr::campaign;
namespace auth = eawr::script::authoritative;
namespace fs = std::filesystem;
using eawr::sim::math::Fixed;

using eawr::testing::result_code_colon_value::take;

Fixed f(std::int64_t n) { return take(Fixed::from_integer(n)); }

struct Tree {
    fs::path root = fs::temp_directory_path()
        / ("eawr-scoring-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Tree() { fs::create_directories(root); }
    ~Tree() { eawr::testing::remove_temp_directory(root); }
};
void write(const fs::path& path, const std::string_view value) {
    fs::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary);
    stream.write(value.data(), static_cast<std::streamsize>(value.size()));
}

// A test-authored module with the stock handler names and control IDs. Its equations are the
// qualified WGP-100/101 definitions in the test's own words: the point of these cases is that the
// mounted module, not engine code, produces the numbers.
constexpr std::string_view scoring_module = R"LUA(
function Base_Definitions()
    Builds = {}
    Deaths = {}
    KillPower = {}
    LostPower = {}
    Sacked = {}
    Lost = {}
    Quit = {}
    PlanetTypeName = ""
end
function main() end
function Game_Mode_Starting_Event(mode, map) Mode = mode end
function Player_Quit_Event(player) Quit[player.Get_ID()] = true end
function Galactic_Production_End_Event(planet, object)
    local owner = planet.Get_Owner().Get_ID()
    Builds[owner] = (Builds[owner] or 0) + 1
    PlanetTypeName = planet.Get_Type().Get_Name()
end
function Galactic_Unit_Destroyed_Event(object, killer)
    local owner = object.Get_Owner().Get_ID()
    local power = object.Get_Game_Scoring_Type().Get_Combat_Rating()
    local by = killer.Get_ID()
    Deaths[owner] = (Deaths[owner] or 0) + 1
    KillPower[by] = (KillPower[by] or 0) + power
    LostPower[owner] = (LostPower[owner] or 0) + power
end
function Galactic_Planet_Faction_Change(planet, newplayer, oldplayer)
    local n, o = newplayer.Get_ID(), oldplayer.Get_ID()
    Sacked[n] = (Sacked[n] or 0) + 1
    Lost[o] = (Lost[o] or 0) + 1
end
function Get_Game_Stat_For_Control_ID(player, control, for_tactical)
    if for_tactical then return "TEXT_TITLE_TACTICAL" end
    local pid = player.Get_ID()
    if control == "IDC_MILITARY_EFFICIENCY_STATIC" then
        local b, d = Builds[pid] or 0, Deaths[pid] or 0
        if b == 0 then
            if d == 0 then return 0 end
            return -1
        end
        return (b - d) / b
    elseif control == "IDC_KILL_EFFICIENCY_STATIC" then
        local k, l = KillPower[pid] or 0, LostPower[pid] or 0
        if k == 0 then return 0 end
        if l == 0 then return k end
        return k / l
    elseif control == "IDC_CONQUEST_EFFICIENCY_STATIC" then
        local s, l = Sacked[pid] or 0, Lost[pid] or 0
        if s == 0 then return 0 end
        if l == 0 then return s end
        return s / l
    elseif StringCompare(control, "idc_title_static") and not StringCompare(control) then
        if Quit[pid] then return "TEXT_TITLE_QUIT" end
        return "TEXT_TITLE_" .. player.Get_Faction_Name() .. "_" .. PlanetTypeName
    end
    return nil
end
)LUA";

constexpr std::string_view objects_xml = R"xml(<Objects>
<SpaceUnit Name="Test_Frigate"><AI_Combat_Power>10</AI_Combat_Power><Score_Cost_Credits>100</Score_Cost_Credits>
<Build_Cost_Credits>200</Build_Cost_Credits></SpaceUnit>
<SpaceUnit Name="Test_Cruiser"><AI_Combat_Power>30</AI_Combat_Power><Score_Cost_Credits>300</Score_Cost_Credits>
<Build_Cost_Credits>900</Build_Cost_Credits></SpaceUnit>
</Objects>)xml";

struct Mounted {
    Tree tree;
    std::shared_ptr<const eawr::vfs::Vfs> files;
    std::shared_ptr<const eawr::data::Catalog> catalog;
    platform::CampaignScoringSource source;
};
std::unique_ptr<Mounted> mount(std::string_view module_text, std::string_view constants,
    const std::map<std::string, std::string>& extra_scripts = {}) {
    auto out = std::make_unique<Mounted>();
    const auto& root = out->tree.root;
    for (const auto& [name, body] : std::map<std::string, std::string>{
             {"GameObjectFiles", "<Game_Object_Files><File>objects.xml</File></Game_Object_Files>"},
             {"HardpointDataFiles", "<Hard_Point_Files><File>hardpoints.xml</File></Hard_Point_Files>"},
             {"FactionFiles", "<Faction_Files><File>factions.xml</File></Faction_Files>"},
             {"CampaignFiles", "<Campaign_Files><File>campaigns.xml</File></Campaign_Files>"},
             {"SFXEventFiles", "<SFXEvent_Files><File>sfx.xml</File></SFXEvent_Files>"}})
        write(root / "XML" / (name + ".xml"), body);
    write(root / "XML" / "objects.xml", objects_xml);
    write(root / "XML" / "hardpoints.xml", "<HardPoints/>");
    write(root / "XML" / "factions.xml", "<Factions><Faction Name=\"EMPIRE\"/><Faction Name=\"REBEL\"/></Factions>");
    write(root / "XML" / "campaigns.xml", "<Campaigns/>");
    write(root / "XML" / "sfx.xml", "<SFXEvents/>");
    if (!constants.empty()) write(root / "XML" / "GameConstants.xml", constants);
    if (!module_text.empty()) write(root / "Scripts" / "Miscellaneous" / "TestScoring.lua", module_text);
    write(root / "Scripts" / "Library" / "placeholder.lua", "-- the library directory exists in every installation\n");
    for (const auto& [path, text] : extra_scripts) write(root / "Scripts" / path, text);
    const std::array mounts{eawr::vfs::MountSpec{"base", root, "data", {}}};
    auto files = take(eawr::vfs::Vfs::mount(mounts));
    out->files = std::make_shared<const eawr::vfs::Vfs>(std::move(files));
    auto loaded = take(eawr::data::load_catalog(*out->files, eawr::data::Profile::eaw));
    out->catalog = std::make_shared<const eawr::data::Catalog>(std::move(loaded).catalog);
    auto types = std::make_shared<eawr::units::GalacticTypeTable>();
    for (const auto* name : {"Test_Frigate", "Test_Cruiser"}) {
        eawr::units::GalacticType type; type.name = name; types->types.push_back(type);
    }
    out->source.files = out->files; out->source.catalog = out->catalog; out->source.types = types;
    out->source.type_names = {{1000, "Test_Frigate"}, {1001, "Test_Cruiser"}};
    out->source.planet_types = {{5, "Test_World"}, {6, "Test_World"}, {7, "Test_Moon"}};
    out->source.campaign_name = "Test_Campaign";
    return out;
}
constexpr std::string_view constants_xml =
    "<Game_Constants><Game_Scoring_Script_Name>TestScoring</Game_Scoring_Script_Name></Game_Constants>";

// ---------------------------------------------------------------------------------------------
void ledger_encoding() {
    galactic::CampaignScoreLedger ledger;
    expect(ledger.empty(), "a fresh ledger is empty, so its state section is absent");
    ledger.builds[{1, 5, 1000}] = 3;
    ledger.deaths[{1, 2, 1000}] = 2;
    ledger.deaths[{2, 0, 1001}] = 1;
    ledger.changes[{6, 2, 1}] = 4;
    ledger.quits.insert(2);
    std::vector<std::uint8_t> bytes;
    galactic::detail::encode_score_ledger(bytes, ledger);
    const auto decoded = galactic::detail::decode_score_ledger(bytes);
    expect(decoded && *decoded == ledger, "the ledger decodes to the value it encoded");
    std::vector<std::uint8_t> again;
    if (decoded) galactic::detail::encode_score_ledger(again, *decoded);
    expect(again == bytes, "the ledger encoding is canonical");
    auto trailing = bytes; trailing.push_back(0);
    expect(!galactic::detail::decode_score_ledger(trailing), "trailing bytes refuse");
    auto truncated = bytes; truncated.pop_back();
    expect(!galactic::detail::decode_score_ledger(truncated), "a truncated ledger refuses");
    galactic::CampaignScoreLedger zero;
    zero.builds[{1, 5, 1000}] = 0;
    std::vector<std::uint8_t> zero_bytes;
    galactic::detail::encode_score_ledger(zero_bytes, zero);
    expect(!galactic::detail::decode_score_ledger(zero_bytes), "a zero count row is not canonical");
}

// ---------------------------------------------------------------------------------------------
galactic::GalacticSetup production_setup() {
    galactic::SyntheticGalaxyOptions options; options.players = 2; options.planets = 4;
    options.fleets_per_player = 1; options.members_per_fleet = 2; options.debug_commands = true;
    auto config = galactic::synthetic_galaxy(options);
    config.rules.maximum_fleet_movement_distance = f(10000); config.rules.fiscal_cycle_frames = 3;
    config.fleet_control = galactic::FleetControlSetup{{}, {{1000, false, true, false}, {1001, false, true, false}}, {}};
    config.player_economy = galactic::PlayerEconomySetup{{{1, f(1000), f(10000), 2, 5}, {2, f(1000), f(10000), 2, 5}}};
    config.fiscal = galactic::FiscalSetup{f(2500), {{1, true, f(1)}, {2, true, f(1)}}, {}};
    config.production = galactic::ProductionSetup{5, {{1, true, false, true, f(50), f(0), {}, {}, {}, {}},
        {2, true, false, true, f(50), f(0), {}, {}, {}, {}}}, {}, {}, {}};
    for (const auto& planet : config.planets) {
        config.fiscal->planets.push_back({planet.id, f(10)});
        galactic::PlanetProduction production;
        production.planet = planet.id; production.target_owner = planet.owner; production.starbase_owner = planet.owner;
        production.ground_occupier = planet.owner; production.space_level = 1; production.maximum_space_level = 5;
        production.ground_slots = 3; production.space_slots = 3; production.maximum_ground_forces = 10;
        production.enabled = true; production.surface_accessible = true;
        galactic::ProductionOffer type; type.type = 1000; type.price = f(100);
        type.seconds = take(Fixed::from_decimal("0.1")); type.tech = 2; type.population = f(1);
        type.affiliated = true; type.direct_build_allowed = true;
        production.offers.push_back(type);
        config.production->planets.push_back(production);
    }
    return config;
}

galactic::PlanetId first_planet_of(const galactic::GalacticSetup& config, const galactic::PlayerId player) {
    for (const auto& planet : config.planets) if (planet.owner == player) return planet.id;
    throw std::runtime_error("the fixture has no planet of that player");
}

struct Run {
    galactic::CampaignScoreLedger ledger;
    std::string hash;
    std::string section_bytes_hash;
};
// One scripted campaign segment: a build completes, a planet changes hands twice, two units die
// with a recorded killer and one without, a player quits.
Run drive(const std::size_t workers) {
    const eawr::platform::ThreadWorkerAdapter pool(workers);
    const auto config = production_setup();
    auto game = take(eawr::campaign::GameSession::create(config));
    const auto planet = first_planet_of(config, 1), foreign = first_planet_of(config, 2);
    take(game.submit({{0, {1}, 1}, galactic::ProductionCommand{planet, 1000, galactic::ProductionAction::buy,
        galactic::ProductionDomain::ground, 0, {}}}));
    take(game.submit({{1, {1}, 2}, galactic::DebugSetPlanetOwner{foreign, 1}}));
    take(game.submit({{3, {2}, 1}, galactic::DebugSetPlanetOwner{foreign, 2}}));
    take(game.submit({{4, {2}, 2}, galactic::DebugSetPlanetOwner{foreign, 2}})); // no change, no record
    std::string last;
    for (int tick = 0; tick < 12; ++tick) last = take(game.step(pool)).state_hash.get();
    Run run; run.hash = last; run.ledger = game.galaxy().score_ledger();
    return run;
}

void session_producers() {
    const auto config = production_setup();
    const auto planet = first_planet_of(config, 1), foreign = first_planet_of(config, 2);
    std::optional<Run> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        auto run = drive(workers);
        if (!reference) reference = run;
        expect(run.ledger == reference->ledger && run.hash == reference->hash,
            "ledger and state hash equal on 1/2/4/8 workers");
    }
    const auto& ledger = reference->ledger;
    expect(ledger.builds.size() == 1 && ledger.builds.begin()->first == galactic::CampaignScoreLedger::BuildKey{1, planet, 1000}
        && ledger.builds.begin()->second == 1, "WGP-99: one completed build for the planet's owner");
    const galactic::CampaignScoreLedger::ChangeKey taken{foreign, 2, 1}, lost{foreign, 1, 2};
    expect(ledger.changes.size() == 2 && ledger.changes.at(taken) == 1 && ledger.changes.at(lost) == 1,
        "WGP-101: each ownership change records the new owner's acquisition and the old owner's loss, once");
    expect(ledger.deaths.empty(), "no death without a battle return");

    // Deaths: recorded final blow, missing killer, once only.
    auto world = take(galactic::GalacticSession::create(config));
    const auto& first = config.fleets[0].members; // player 1's fleet
    const auto& second = config.fleets[1].members; // player 2's fleet
    std::vector<eawr::sim::EntityId> destroyed{first[0].id, first[1].id, second[0].id};
    std::sort(destroyed.begin(), destroyed.end());
    std::vector<galactic::BattleKiller> killers{{first[0].id, 2}, {second[0].id, 1}};
    std::sort(killers.begin(), killers.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    take(world.apply_battle_losses(destroyed, killers));
    const auto& deaths = world.score_ledger().deaths;
    std::uint64_t total = 0;
    for (const auto& [key, count] : deaths) total += count;
    const auto type_first = first[0].type, type_second = second[0].type;
    expect(total == 3 && deaths.at({1, 2, type_first}) >= 1 && deaths.at({2, 1, type_second}) >= 1
        && deaths.contains({1, 0, first[1].type}), "WGP-98: owner, killer and type per death; a missing killer is the sentinel");
    const auto before = world.score_ledger();
    take(world.apply_battle_losses(destroyed, killers));
    expect(world.score_ledger() == before, "a loss is recorded once: removed identities are not victims again");

    take(world.record_player_quit(2));
    expect(world.score_ledger().quits.contains(2), "WGP-102: the quit table records the player");
    expect(!world.record_player_quit(99), "an unknown player cannot quit");
    expect(!world.score_ledger().empty() && world.state_sha256() != take(galactic::GalacticSession::create(config)).state_sha256(),
        "a nonempty ledger is part of the state hash");
    auto bare = take(galactic::GalacticSession::create(config));
    expect(bare.score_ledger().empty(), "a campaign without scoring activity has no section");
}

// ---------------------------------------------------------------------------------------------
void mounted_module() {
    const auto m = mount(scoring_module, constants_xml);
    galactic::CampaignScoreLedger ledger;
    const galactic::TypeId frigate = 1000, cruiser = 1001;
    ledger.builds[{1, 5, frigate}] = 200; // many events: bounded service slices
    ledger.deaths[{1, 2, frigate}] = 50;
    ledger.deaths[{1, 2, cruiser}] = 50;
    ledger.deaths[{2, 1, frigate}] = 150;
    ledger.changes[{5, 2, 1}] = 2;
    ledger.changes[{6, 1, 2}] = 1;
    const std::vector<platform::CampaignScoringPlayer> players{{1, "Empire"}, {2, "Rebel"}};
    const auto outcome = take(platform::evaluate_campaign_scoring(m->source, ledger, players, 1));
    expect(outcome.has_value(), "the named module mounts and answers");
    if (!outcome) return;
    // B=200, D=100: military 0.5; K=150*10=1500, L=50*10+50*30=2000: kill 0.75; sacked 2, lost 1: conquest 2.
    expect(outcome->efficiencies[0] && *outcome->efficiencies[0] == 0.5, "WGP-100: military efficiency from the mounted module");
    expect(outcome->efficiencies[1] && *outcome->efficiencies[1] == 2.0, "WGP-101: conquest efficiency from the mounted module");
    expect(outcome->efficiencies[2] && *outcome->efficiencies[2] == 0.75, "WGP-100: kill efficiency from authored combat power");
    expect(outcome->title_key == "TEXT_TITLE_EMPIRE_Test_World",
        "the title key is the module's string; the campaign (non-tactical) query is used; planet type is authored");

    // The rival's stats come from the same ledger (killer credit, owner debit): no builds but
    // 150 deaths is -1; sacked 1 and lost 2 is one half; K=2000 over L=1500.
    const auto other = take(platform::evaluate_campaign_scoring(m->source, ledger, players, 2));
    expect(other && other->efficiencies[0] && *other->efficiencies[0] == -1.0 && other->efficiencies[1]
        && *other->efficiencies[1] == 0.5 && other->efficiencies[2]
        && *other->efficiencies[2] == 2000.0 / 1500.0, "the same ledger answers for the other player");

    // WGP-102: a quitter's title is the module's quit key; efficiencies stay.
    auto quit = ledger; quit.quits.insert(1);
    const auto quitter = take(platform::evaluate_campaign_scoring(m->source, quit, players, 1));
    expect(quitter && quitter->title_key == "TEXT_TITLE_QUIT" && quitter->efficiencies == outcome->efficiencies,
        "a recorded quit changes the title only");

    // An empty ledger gives present zeros, not absent controls (WGP-97).
    const auto empty = take(platform::evaluate_campaign_scoring(m->source, {}, players, 1));
    expect(empty && empty->efficiencies[0] == 0.0 && empty->efficiencies[1] == 0.0 && empty->efficiencies[2] == 0.0,
        "an empty ledger yields present zero efficiencies");

    // Mod-faithful: no module name, no module file, no constants -> absent, never an error.
    const auto no_name = mount(scoring_module, "<Game_Constants/>");
    expect(take(platform::evaluate_campaign_scoring(no_name->source, ledger, players, 1)) == std::nullopt,
        "constants without a scoring module name provide no outcome");
    const auto no_module = mount("", constants_xml);
    expect(take(platform::evaluate_campaign_scoring(no_module->source, ledger, players, 1)) == std::nullopt,
        "a named module that is not authored provides no outcome");
    const auto no_constants = mount(scoring_module, "");
    expect(take(platform::evaluate_campaign_scoring(no_constants->source, ledger, players, 1)) == std::nullopt,
        "no constants file provides no outcome");
    const auto broken = mount("function Base_Definitions() error('boom') end", constants_xml);
    expect(!platform::evaluate_campaign_scoring(broken->source, ledger, players, 1),
        "a failing module is a failure the provider turns into an absent half");
}


// WGEP-132, WGP-104: a finished build passes the created object, or the type when it made none. The module answers with what
// its handler saw: objects as the military value, types as the conquest value; the title names the object's type and owner.
constexpr std::string_view build_argument_module = R"LUA(
function Base_Definitions() Objects = 0 Types = 0 Seen = "none" end
function main() end
function Game_Mode_Starting_Event(mode, map) end
function Galactic_Production_End_Event(planet, object)
    if object.Get_Type == nil then
        Types = Types + 1
        Seen = Seen .. "|type " .. object.Get_Name()
    else
        Objects = Objects + 1
        Seen = Seen .. "|object " .. object.Get_Type().Get_Name() .. " " .. object.Get_Game_Scoring_Type().Get_Name()
            .. " " .. object.Get_Owner().Get_ID() .. " " .. tostring(object.Is_Valid())
    end
end
function Get_Game_Stat_For_Control_ID(player, control, for_tactical)
    if control == "IDC_MILITARY_EFFICIENCY_STATIC" then return Objects end
    if control == "IDC_CONQUEST_EFFICIENCY_STATIC" then return Types end
    if control == "IDC_KILL_EFFICIENCY_STATIC" then return 0 end
    return Seen
end
)LUA";
void builds_pass_their_object() {
    const auto m = mount(build_argument_module, constants_xml);
    galactic::CampaignScoreLedger ledger;
    ledger.builds[{1, 5, 1000}] = 1;
    ledger.builds[{1, 6, 1001}] = 1;
    const std::vector<platform::CampaignScoringPlayer> players{{1, "Empire"}, {2, "Rebel"}};
    const auto outcome = take(platform::evaluate_campaign_scoring(m->source, ledger, players, 1, 0, {1001}));
    expect(outcome.has_value(), "the build argument module answers");
    if (!outcome) return;
    expect(outcome->efficiencies[0] == 1.0 && outcome->efficiencies[1] == 1.0,
        "a build that made an object passes the object, one that made none passes its type");
    expect(outcome->title_key == "none|object Test_Frigate Test_Frigate 1 true|type Test_Cruiser",
        "the object answers its type, scoring type, owner and validity: " + outcome->title_key);
    expect(outcome->report_count == 0 && outcome->first_report.empty(), "nothing is reported: " + outcome->first_report);
}

// The production provider tells the two apart by what the campaign's own production made: a unit, and a star base level.
void provider_builds() {
    const auto m = mount(build_argument_module, constants_xml);
    const auto provider = platform::campaign_end_inputs_provider(m->catalog, std::make_shared<platform::CampaignScoringSource>(m->source));
    auto config = production_setup();
    for (auto& planet : config.production->planets) {
        auto offers = std::vector<galactic::ProductionOffer>(planet.offers.begin(), planet.offers.end());
        auto base = offers.front();
        base.type = 1001; base.domain = galactic::ProductionDomain::space; base.kind = galactic::ProductionKind::starbase;
        base.base_level = 2; base.population = f(0);
        offers.push_back(base);
        planet.offers = std::move(offers);
    }
    const auto home = first_planet_of(config, 1);
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        auto game = take(eawr::campaign::GameSession::create(config));
        take(game.submit({{0, {1}, 1}, galactic::ProductionCommand{home, 1000, galactic::ProductionAction::buy,
            galactic::ProductionDomain::ground, 0, {}}}));
        take(game.submit({{0, {1}, 2}, galactic::ProductionCommand{home, 1001, galactic::ProductionAction::buy,
            galactic::ProductionDomain::space, 0, {}}}));
        for (int tick = 0; tick < 12; ++tick) (void)take(game.step(pool));
        expect(game.galaxy().score_ledger().builds.size() == 2, "both builds finished");
        galactic::CampaignResult result; result.condition.player = 1;
        const auto inputs = take(provider(game, result, 1));
        expect(inputs.scoring_seam.empty(), "the build events report nothing: " + inputs.scoring_seam);
        expect(inputs.title_key == "none|object Test_Frigate Test_Frigate 1 true|type Test_Cruiser",
            "the unit arrives as an object and the star base level as a type: " + inputs.title_key);
    }
}

// L-60: a report of the script ends the failing call only. The other events still count, the results are answered, a results
// call that fails has no value (never the previous control's), and the report is kept for the owner.
void script_reports_do_not_end_the_scores() {
    const auto m = mount(R"LUA(
function Base_Definitions() Good = 0 end
function main() end
function Game_Mode_Starting_Event(mode, map) end
function Galactic_Production_End_Event(planet, object)
    if object.Get_Type().Get_Name() == "Test_Cruiser" then object.No_Such_Call() end
    Good = Good + 1
end
function Get_Game_Stat_For_Control_ID(player, control, for_tactical)
    if control == "IDC_CONQUEST_EFFICIENCY_STATIC" then player.No_Such_Call() end
    if control == "IDC_TITLE_STATIC" then return "TEXT_TITLE_GOOD" end
    return Good
end
)LUA", constants_xml);
    galactic::CampaignScoreLedger ledger;
    ledger.builds[{1, 5, 1000}] = 40; // more than one service slice
    ledger.builds[{1, 5, 1001}] = 3;
    const std::vector<platform::CampaignScoringPlayer> players{{1, "Empire"}, {2, "Rebel"}};
    const auto result = platform::evaluate_campaign_scoring(m->source, ledger, players, 1);
    expect(static_cast<bool>(result), "script reports do not end the evaluation: " + (result ? std::string() : result.error().message));
    if (!result || !result.value()) return;
    const auto& outcome = *result.value();
    expect(outcome.efficiencies[0] == 40.0 && outcome.efficiencies[2] == 40.0, "every build whose handler ran to its end is counted");
    expect(!outcome.efficiencies[1], "a results call that fails has no value, not the previous control's");
    expect(outcome.title_key == "TEXT_TITLE_GOOD", "the title is answered after a failed control");
    expect(outcome.report_count == 4 && outcome.first_report.find("EAWR-SCRIPT-0211") != std::string::npos,
        "three builds and one control are reported: " + std::to_string(outcome.report_count) + " " + outcome.first_report);
    // The script's own end (its budget is spent) leaves nothing to answer: a failure that names the reason.
    const auto runaway = mount("function Base_Definitions() while true do end end\nfunction main() end\n", constants_xml);
    const auto ended = platform::evaluate_campaign_scoring(runaway->source, ledger, players, 1);
    expect(!ended && ended.error().message.find("EAWR-SCRIPT-0205") != std::string::npos,
        "a script that ended is a failure with its reason: " + (ended ? std::string("answered") : ended.error().message));
}

// ML-31/ML-38: the manifest pins every module of the directories the scheduler searches, so the scoring module can
// require a sibling from Miscellaneous (a mod's GalacticConquestEndings is one), whatever its file name's case.
void sibling_admission() {
    const std::vector<platform::CampaignScoringPlayer> players{{1, "Empire"}, {2, "Rebel"}};
    const galactic::CampaignScoreLedger empty;
    const auto with_require = [](std::string_view name) { return "require(\"" + std::string(name) + "\")\n" + std::string(scoring_module); };
    const auto helper = std::string("function Helper_Value() return 7 end\n");

    const auto sibling = mount(with_require("Helper"), constants_xml, {{"Miscellaneous/Helper.lua", helper}});
    const auto admitted = platform::evaluate_campaign_scoring(sibling->source, empty, players, 1);
    expect(admitted && admitted.value().has_value(), "a scoring module requires a sibling Helper.lua from data/scripts/miscellaneous/");

    const auto cased = mount(with_require("GalacticConquestEndings"), constants_xml,
        {{"Miscellaneous/GALACTICconquestENDINGS.lua", helper}});
    const auto resolved = platform::evaluate_campaign_scoring(cased->source, empty, players, 1);
    expect(resolved && resolved.value().has_value(), "a mixed-case module name resolves from a differently cased file");

    const auto library = mount(with_require("Helper"), constants_xml, {{"Library/Helper.lua", helper}});
    const auto from_library = platform::evaluate_campaign_scoring(library->source, empty, players, 1);
    expect(from_library && from_library.value().has_value(), "a Library helper still resolves");

    // Negative control: a module outside every configured directory is still refused.
    for (const auto* outside : {"Story/Helper.lua", "GameObject/Helper.lua", "AI/Helper.lua"}) {
        const auto refused = mount(with_require("Helper"), constants_xml, {{outside, helper}});
        const auto result = platform::evaluate_campaign_scoring(refused->source, empty, players, 1);
        expect(!result && (result.error().code + result.error().message).find("EAWR-SCRIPT-0207") != std::string::npos,
            std::string("a helper under ") + outside + " is not admitted (EAWR-SCRIPT-0207)");
    }
}

// ---------------------------------------------------------------------------------------------
galactic::GalacticSetup ending(std::string_view local_faction, std::string_view other_faction) {
    auto initial = galactic::synthetic_galaxy({.seed = 91, .planets = 16, .players = 3,
        .fleets_per_player = 2, .members_per_fleet = 2, .debug_commands = true, .coop_seat = true});
    initial.seats = {{{1}, 1, galactic::SeatKind::human, 1, true, 1},
        {{2}, 2, galactic::SeatKind::human, 2, true, 2}, {{3}, 1, galactic::SeatKind::human, 1, true, 1}};
    galactic::VictoryContext context;
    context.players = {{1, std::string(local_faction), false, true, true},
        {2, std::string(other_faction), false, true, true}, {3, "Neutral", true, false}};
    for (const auto& planet : initial.planets)
        context.planets.push_back({planet.id, 1001, planet.owner, planet.owner, planet.owner, false});
    context.types = {{"Fixture_Planet", 1001}};
    for (const auto& a : context.players) for (const auto& b : context.players)
        context.relations.push_back({a.player, b.player, a.player == b.player});
    galactic::VictoryAuthoring authored;
    authored.human = {galactic::VictoryKind::credits};
    authored.ai = authored.human;
    initial.victory = galactic::install_victory(authored, context, 1);
    return initial;
}

void production_provider() {
    const auto m = mount(scoring_module, constants_xml);
    auto source = std::make_shared<platform::CampaignScoringSource>(m->source);
    const auto provider = platform::campaign_end_inputs_provider(m->catalog, source);
    std::optional<platform::CampaignEndInputs> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        const auto config = ending("REBEL", "EMPIRE");
        auto game = take(eawr::campaign::GameSession::create(config));
        galactic::PlanetId taken{};
        for (const auto& planet : config.planets) if (planet.owner == 2) { taken = planet.id; break; }
        expect(taken != 0, "the fixture has a planet of the other player");
        take(game.submit({{1, {1}, 1}, galactic::DebugSetPlanetOwner{taken, 1}}));
        for (int tick = 0; tick < 4; ++tick) (void)take(game.step(pool));
        galactic::CampaignResult result;
        result.condition.player = 1; result.condition.kind = galactic::VictoryKind::credits; result.local_won = true;
        const auto inputs = take(provider(game, result, 1));
        expect(inputs.scoring_seam.empty(), "a mounted module leaves no scoring seam");
        expect(inputs.title_key == "TEXT_TITLE_REBEL_Test_World" || inputs.title_key.starts_with("TEXT_TITLE_REBEL_"),
            "the local faction comes from the victory monitor's player rows");
        expect(inputs.efficiencies[1] && *inputs.efficiencies[1] == 1.0
            && inputs.efficiencies[0] == 0.0 && inputs.efficiencies[2] == 0.0,
            "one acquisition without loss is the conquest efficiency; no builds or deaths are present zeros");
        if (!reference) reference = inputs;
        expect(inputs.title_key == reference->title_key && inputs.efficiencies == reference->efficiencies,
            "provider output equal on 1/2/4/8 workers");
    }
    // An absent module leaves the scoring half absent and names why; the authored half stays.
    const auto bare = mount("", "<Game_Constants/>");
    const auto bare_provider = platform::campaign_end_inputs_provider(bare->catalog,
        std::make_shared<platform::CampaignScoringSource>(bare->source));
    const eawr::platform::ThreadWorkerAdapter pool(1);
    auto game = take(eawr::campaign::GameSession::create(ending("REBEL", "EMPIRE")));
    galactic::CampaignResult result; result.condition.player = 1;
    const auto absent = take(bare_provider(game, result, 1));
    expect(absent.title_key.empty() && !absent.efficiencies[0] && !absent.efficiencies[1] && !absent.efficiencies[2]
        && !absent.scoring_seam.empty(), "an unavailable module leaves the half absent with its reason");
}

// L-54, RGC-195..198: a mod's campaign results functions may answer with GameRandom draws. They reach the end screen, stay
// in bounds and are a function of the campaign, so evaluating the same end twice gives the same numbers.
void random_results() {
    const auto m = mount(R"LUA(
function Base_Definitions() end
function main() end
function Game_Mode_Starting_Event(mode, map) end
function Get_Game_Stat_For_Control_ID(player, control, for_tactical)
    if control == "IDC_TITLE_STATIC" then return "TEXT_TITLE_" .. GameRandom(4, 4) end
    if control == "IDC_KILL_EFFICIENCY_STATIC" then return GameRandom(10, 20) end
    return GameRandom.Get_Float()
end
)LUA", constants_xml);
    const std::vector<platform::CampaignScoringPlayer> players{{1, "Rebel"}, {2, "Empire"}};
    const auto first = platform::evaluate_campaign_scoring(m->source, {}, players, 1);
    expect(first && first.value(), "a scoring module with random results answers at the campaign end");
    if (!first) { std::cerr << first.error().message << '\n'; return; }
    if (!first.value()) return;
    const auto& values = first.value()->efficiencies;
    expect(values[0] && *values[0] >= 0.0 && *values[0] <= 1.0 && values[1] && *values[1] >= 0.0 && *values[1] <= 1.0
        && values[2] && *values[2] >= 10.0 && *values[2] <= 20.0, "random campaign efficiencies stay in their bounds");
    expect(first.value()->title_key == "TEXT_TITLE_4", "equal bounds return the bound");
    const auto again = take(platform::evaluate_campaign_scoring(m->source, {}, players, 1));
    expect(again && again->efficiencies == values, "the same campaign end gives the same draws");
    const auto seeded = take(platform::evaluate_campaign_scoring(m->source, {}, players, 1, 5));
    const auto seeded_again = take(platform::evaluate_campaign_scoring(m->source, {}, players, 1, 5));
    expect(seeded && seeded_again && seeded->efficiencies == seeded_again->efficiencies && seeded->efficiencies != values,
        "the campaign's seed decides the draws");
}

// ---------------------------------------------------------------------------------------------
// WGP-178: the end screen asks the campaign's resident scoring script. Its title is built from a GlobalValue another script of the
// campaign set and from a live object, which only that script can see.
constexpr std::string_view resident_module = R"LUA(
function Base_Definitions() ServiceRate = 0 Asked = 0 Changes = 0 end
function main() while true do coroutine.yield(true) end end
function Galactic_Planet_Faction_Change(planet, new, old) Changes = Changes + 1 end
function Player_Quit_Event(player) Quitter = player.Get_Faction_Name() end
function Get_Game_Stat_For_Control_ID(player, control, for_tactical)
    Asked = Asked + 1
    GlobalValue.Set("ASKED", Asked)
    if control == "IDC_MILITARY_EFFICIENCY_STATIC" then return Asked end
    if control == "IDC_CONQUEST_EFFICIENCY_STATIC" then return Changes end
    if control == "IDC_KILL_EFFICIENCY_STATIC" then return player.No_Such_Call() end
    if Quitter then return "Quit " .. Quitter end
    return "Line " .. GlobalValue.Get("STORYLINE") .. ", " .. Find_First_Object("Probe_World").Get_Owner().Get_Faction_Name()
        .. ", " .. player.Get_Faction_Name() .. " " .. tostring(for_tactical)
end
)LUA";
constexpr std::string_view plot_script = R"LUA(
function Base_Definitions() ServiceRate = 0 end
function main() GlobalValue.Set("STORYLINE", "SHADOW") while true do coroutine.yield(true) end end
)LUA";

struct ResidentCampaign {
    std::shared_ptr<std::map<std::string, auth::Value>> registry = std::make_shared<std::map<std::string, auth::Value>>();
    std::shared_ptr<cpn::GameSession*> live = std::make_shared<cpn::GameSession*>(nullptr);
    std::unique_ptr<cpn::GameSession> game;

    ResidentCampaign(const Mounted& mounted, const galactic::GalacticSetup& setup) {
        galactic::story::SubPlotDef plot; plot.name = "Plot.xml"; plot.script = "Teller"; plot.owner = 1;
        const std::vector<galactic::story::SubPlotDef> plots{plot};
        const auto content = take(cpn::GalacticStoryScripts::load(*mounted.files, plots));
        galactic::story::Config config;
        config.factions = {{"ALPHA", 1}, {"BETA", 2}};
        cpn::GalacticStoryPlayers players;
        players.factions = {"Alpha", "Beta"};
        players.players = {{1, "Alpha"}, {2, "Beta"}};
        players.planets = {{"Probe_World", first_planet_of(setup, 2)}};
        players.campaign_name = "Test_Campaign";
        auth::SessionConfig clock;
        clock.seed = setup.seed; clock.galactic_clock = true; clock.tick_duration = {1, 30};
        const auto link = std::make_shared<cpn::GalacticStoryLink>();
        auto story = take(cpn::create_galactic_story_scheduler(*content, clock, false, players,
            [live = live]() -> std::shared_ptr<const galactic::GalacticSnapshot> { return *live ? (*live)->galaxy().snapshot() : nullptr; },
            [registry = registry](const std::string& name) -> std::optional<auth::Value> {
                const auto found = registry->find(name);
                return found == registry->end() ? std::nullopt : std::optional<auth::Value>(found->second);
            }, link));
        std::vector<std::string> notes;
        take(cpn::start_galactic_story_scripts(story, *content, notes, players.campaign_name));
        expect(notes.empty(), "the resident scoring script and the plot script start" + (notes.empty() ? std::string() : ": " + notes.front()));
        game = std::make_unique<cpn::GameSession>(take(cpn::GameSession::create(setup)));
        *live = game.get();
        take(game->install_story(config, {{1, "plot.xml"}}, plots));
        take(game->install_galactic_scripts(take(auth::ScriptScheduler::create(clock, {})), std::move(story)));
        game->galactic_scripts()->set_story_resident_instances({content->scoring_instance()});
        game->galactic_scripts()->set_global_value_committer([registry = registry](auth::ServiceReport& report) {
            std::erase_if(report.commands, [&](const auth::ScriptCommand& command) {
                if (command.verb != auth::global_value_command) return false;
                registry->insert_or_assign(std::get<std::string>(command.arguments.at(0).data), command.arguments.at(1));
                return true;
            });
        });
        game->bind_story_scripts(content);
        take(game->connect_story_link(link));
    }
    [[nodiscard]] std::string script_bytes() const { return take(game->galactic_scripts()->story_scheduler().save()); }
};

void resident_script_answers() {
    const auto m = mount(resident_module, constants_xml, {{"Story/Teller.lua", std::string(plot_script)}});
    const auto provider = platform::campaign_end_inputs_provider(m->catalog, std::make_shared<platform::CampaignScoringSource>(m->source));
    const auto config = production_setup();
    const auto foreign = first_planet_of(config, 2);
    galactic::CampaignResult result; result.condition.player = 1;

    // What the end screen did before: a fresh script told the ledger has neither the value nor the object, so it has no title.
    const std::vector<platform::CampaignScoringPlayer> players{{1, "Alpha"}, {2, "Beta"}};
    const auto fresh = take(platform::evaluate_campaign_scoring(m->source, {}, players, 1));
    expect(fresh && fresh->title_key.empty() && fresh->report_count != 0, "a fresh script cannot build this title");

    std::optional<std::string> title;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        ResidentCampaign asked(*m, config), quiet(*m, config);
        const auto both = [&](const int ticks) {
            for (int tick = 0; tick < ticks; ++tick) for (auto* campaign : {&asked, &quiet}) (void)take(campaign->game->step(pool));
        };
        both(5);
        for (auto* campaign : {&asked, &quiet})
            take(campaign->game->submit({{campaign->game->completed_tick(), {1}, 1}, galactic::DebugSetPlanetOwner{foreign, 1}}));
        both(1); // the capture waits for the script's next service
        // The planet was player 2's until the last step: the live galaxy answers, not the campaign's start.
        const std::string expected = "Line SHADOW, ALPHA, ALPHA false";

        for (int round = 0; round < 2; ++round) {
            const auto inputs = take(provider(*asked.game, result, 1));
            expect(inputs.title_key == expected, "the title has the campaign's value and its live object: " + inputs.title_key
                + " | " + inputs.scoring_seam);
            expect(inputs.efficiencies[0] == 1.0, "every question of one end screen starts from the campaign's own script state");
            expect(inputs.efficiencies[1] == 1.0, "a capture the script has not heard yet is counted, once");
            expect(!inputs.efficiencies[2], "a results call that fails has no value");
            expect(inputs.scoring_seam.starts_with("the scoring script reported 1 time(s), first: EAWR-SCRIPT-0211"),
                "the failed call is named: " + inputs.scoring_seam);
            if (!title) title = inputs.title_key;
            expect(inputs.title_key == *title, "the title is equal on 1/2/4/8 workers");
        }
        const auto equal = [&](const std::string_view when) {
            expect(asked.game->state_sha256() == quiet.game->state_sha256() && asked.script_bytes() == quiet.script_bytes()
                && !asked.registry->contains("ASKED"), "a campaign that was asked equals one that was not, " + std::string(when));
        };
        equal("at the end screen");
        both(3);
        equal("and after three more ticks");

        // WGP-180: a recorded quit reaches the script with the question.
        take(asked.game->galactic_scripts()->parent_world().record_player_quit(1));
        expect(take(provider(*asked.game, result, 1)).title_key == "Quit ALPHA", "the recorded quit is told before the title is asked");
    }

    // A resident script that answers nothing: the ledger host is asked as before, and the reason is kept.
    const auto silent = mount("function Base_Definitions() ServiceRate = 0 end\nfunction main() while true do coroutine.yield(true) end end\n",
        constants_xml, {{"Story/Teller.lua", std::string(plot_script)}});
    const eawr::platform::ThreadWorkerAdapter pool(1);
    ResidentCampaign campaign(*silent, config);
    for (int tick = 0; tick < 3; ++tick) (void)take(campaign.game->step(pool));
    const auto none = take(platform::campaign_end_inputs_provider(silent->catalog,
        std::make_shared<platform::CampaignScoringSource>(silent->source))(*campaign.game, result, 1));
    expect(none.title_key.empty() && !none.efficiencies[0] && none.scoring_seam.starts_with("the campaign's scoring script did not answer (")
        && none.scoring_seam.find("scoring module failed") != std::string::npos, "a script without the results function: " + none.scoring_seam);
}

// WGP-178: a resident script that ends while it is asked gives no score and the reason, also when it had answered some or all of the
// controls before. The ledger is not told to a fresh script then: here that one would answer every control.
void resident_script_ends() {
    struct Case { std::string_view name, control, ending, reason; bool while_heard; };
    const std::string exited = "scoring module failed: the scoring script has ended";
    const std::string faulted = exited + ": EAWR-SCRIPT-0205";
    const std::vector<Case> cases{
        {"its own exit at the second control", "IDC_CONQUEST_EFFICIENCY_STATIC", "_ScriptExit()", exited, false},
        {"its own exit at the last control", "IDC_TITLE_STATIC", "_ScriptExit()", exited, false},
        {"its own exit at an event it had not heard", "", "_ScriptExit()", exited, true},
        {"a spent budget at the second control", "IDC_CONQUEST_EFFICIENCY_STATIC", "while true do end", faulted, false},
        {"a spent budget at the last control", "IDC_TITLE_STATIC", "while true do end", faulted, false}};
    const auto config = production_setup();
    const auto foreign = first_planet_of(config, 2);
    galactic::CampaignResult result; result.condition.player = 1;
    const eawr::platform::ThreadWorkerAdapter pool(4);
    for (const auto& row : cases) {
        // STORYLINE is set in the campaign only, so a fresh script would live and answer.
        const std::string ending = "if GlobalValue.Get(\"STORYLINE\") then " + std::string(row.ending) + " end";
        const std::string module = "function Base_Definitions() ServiceRate = 0 end\n"
            "function main() while true do coroutine.yield(true) end end\n"
            "function Galactic_Planet_Faction_Change(planet, new, old) " + (row.while_heard ? ending : std::string()) + " end\n"
            "function Get_Game_Stat_For_Control_ID(player, control, for_tactical)\n"
            "    if control == \"" + std::string(row.control) + "\" then " + ending + " end\n"
            "    if control == \"IDC_TITLE_STATIC\" then return \"AFTER_THE_END\" end\n"
            "    return 1\nend\n";
        const auto m = mount(module, constants_xml, {{"Story/Teller.lua", std::string(plot_script)}});
        const auto fresh = take(platform::evaluate_campaign_scoring(m->source, {}, std::vector<platform::CampaignScoringPlayer>{{1, "Alpha"}, {2, "Beta"}}, 1));
        expect(fresh && fresh->title_key == "AFTER_THE_END" && fresh->efficiencies[0] == 1.0, "a fresh script would answer");
        ResidentCampaign campaign(*m, config);
        for (int tick = 0; tick < 3; ++tick) (void)take(campaign.game->step(pool));
        take(campaign.game->submit({{campaign.game->completed_tick(), {1}, 1}, galactic::DebugSetPlanetOwner{foreign, 1}}));
        (void)take(campaign.game->step(pool)); // the capture waits for the script's next service
        const auto hash = campaign.game->state_sha256();
        const auto script = campaign.script_bytes();
        const auto inputs = take(platform::campaign_end_inputs_provider(m->catalog,
            std::make_shared<platform::CampaignScoringSource>(m->source))(*campaign.game, result, 1));
        const std::string name(row.name);
        expect(!inputs.efficiencies[0] && !inputs.efficiencies[1] && !inputs.efficiencies[2] && inputs.title_key.empty(),
            "a script that ended gives no score: " + name + ": '" + inputs.title_key + "'");
        expect(inputs.scoring_seam.starts_with(row.reason), "the reason is named: " + name + ": " + inputs.scoring_seam);
        expect(campaign.game->state_sha256() == hash && campaign.script_bytes() == script,
            "the campaign, its script included, is as before the question: " + name);
    }

    // L-61, WST-90: an engine call that reports a script error and marks the script for exit is no such end. The call runs on, and
    // every answer stands beside the report (a real mod's title looks up a faction that is not there).
    const auto lookup = mount("function Base_Definitions() ServiceRate = 0 end\n"
        "function main() while true do coroutine.yield(true) end end\n"
        "function Get_Game_Stat_For_Control_ID(player, control, for_tactical)\n"
        "    if control == \"IDC_CONQUEST_EFFICIENCY_STATIC\" then Find_Player(\"NOT_A_FACTION\") return 2 end\n"
        "    if control == \"IDC_TITLE_STATIC\" then return \"Title of \" .. GlobalValue.Get(\"STORYLINE\") end\n"
        "    return 1\nend\n", constants_xml, {{"Story/Teller.lua", std::string(plot_script)}});
    ResidentCampaign campaign(*lookup, config);
    for (int tick = 0; tick < 3; ++tick) (void)take(campaign.game->step(pool));
    const auto inputs = take(platform::campaign_end_inputs_provider(lookup->catalog,
        std::make_shared<platform::CampaignScoringSource>(lookup->source))(*campaign.game, result, 1));
    expect(inputs.title_key == "Title of SHADOW" && inputs.efficiencies[0] == 1.0 && inputs.efficiencies[1] == 2.0 && inputs.efficiencies[2] == 1.0
        && inputs.scoring_seam.starts_with("the scoring script reported 1 time(s), first: EAWR-SCRIPT-0210"),
        "a lookup of an unknown faction ends neither the call nor the script: '" + inputs.title_key + "' " + inputs.scoring_seam);
}

// ---------------------------------------------------------------------------------------------
// The installed module (--installed, game-data label): the authored equations (WGP-100..103) are
// computed by the real GameScoring module and cross-checked against the documented formula.
std::optional<fs::path> game_root() {
    auto root = eawr::testing::game_root(eawr::testing::EmptyEnvironment::present);
    return root ? std::optional<fs::path>{std::move(*root)} : std::nullopt;
}
void installed_module() {
    const auto root = game_root();
    if (!root) throw std::runtime_error("installed scoring module requires EAWR_EAW_GAME_ROOT");
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(take(eawr::vfs::resolve_manifest_mount(id, *root / folder / "Data")).mount);
    auto files = std::make_shared<const eawr::vfs::Vfs>(take(eawr::vfs::Vfs::mount(mounts)));
    auto loaded = take(eawr::data::load_catalog(*files, eawr::data::Profile::foc));
    auto catalog = std::make_shared<const eawr::data::Catalog>(std::move(loaded).catalog);
    platform::CampaignScoringSource source;
    source.files = files; source.catalog = catalog;
    source.types = std::make_shared<const eawr::units::GalacticTypeTable>(eawr::units::galactic_type_table(*catalog));
    source.campaign_name = "Installed_Scoring";
    // The data picks its own strongest and weakest scored types: nothing here names a retail unit.
    struct Scored { std::string name; Fixed power; };
    std::vector<Scored> scored;
    for (const auto& type : source.types->types) {
        const auto object = catalog->resolve(type.name, eawr::data::Category::game_object);
        if (!object) continue;
        const auto* tag = object.value().value("AI_Combat_Power");
        if (!tag) continue;
        const auto parsed = Fixed::from_decimal(tag->value.raw_text);
        if (parsed && parsed.value().raw() > 0) scored.push_back({type.name, parsed.value()});
    }
    expect(scored.size() >= 2, "the installed data authors combat power on several galactic types");
    if (scored.size() < 2) return;
    const auto weak = std::min_element(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.power.raw() < b.power.raw(); });
    const auto strong = std::max_element(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.power.raw() < b.power.raw(); });
    expect(strong->power.raw() > weak->power.raw(), "the strong and weak scored types differ");
    const galactic::TypeId strong_id = 7001, weak_id = 7002;
    source.type_names = {{strong_id, strong->name}, {weak_id, weak->name}};
    galactic::CampaignScoreLedger ledger;
    ledger.builds[{1, 11, strong_id}] = 4;
    ledger.deaths[{1, 2, strong_id}] = 1;
    ledger.deaths[{2, 1, weak_id}] = 3;
    ledger.changes[{11, 2, 1}] = 1;
    const std::vector<platform::CampaignScoringPlayer> players{{1, "Rebel"}, {2, "Empire"}};
    const auto outcome = take(platform::evaluate_campaign_scoring(source, ledger, players, 1));
    expect(outcome.has_value(), "the installed scoring module mounts for a campaign");
    if (!outcome) return;
    // WGP-100: military (B-D)/B; kill credited victim power over lost power. WGP-101: no loss -> acquisitions.
    expect(outcome->efficiencies[0] && *outcome->efficiencies[0] == 0.75, "installed military efficiency is (B-D)/B");
    expect(outcome->efficiencies[1] && *outcome->efficiencies[1] == 1.0,
        "installed conquest efficiency without a loss is the acquisition count");
    if (outcome->efficiencies[2]) {
        const double expected = 3.0 * static_cast<double>(weak->power.raw()) / static_cast<double>(strong->power.raw());
        expect(std::abs(*outcome->efficiencies[2] - expected) < 1e-9,
            "installed kill efficiency is credited victim power over lost power");
    } else expect(false, "installed kill efficiency is present");
    // WGP-103: the Rebel faction alone selects the Rebel key prefix.
    expect(outcome->title_key.starts_with("TEXT_REBEL_TITLE"), "the Rebel faction uses the Rebel title keys");
    const std::vector<platform::CampaignScoringPlayer> as_empire{{1, "Empire"}, {2, "Rebel"}};
    const auto empire = take(platform::evaluate_campaign_scoring(source, ledger, as_empire, 1));
    expect(empire && empire->title_key.starts_with("TEXT_EMPIRE_TITLE"), "every other faction uses the Empire title keys");
    const std::vector<platform::CampaignScoringPlayer> as_underworld{{1, "Underworld"}, {2, "Rebel"}};
    const auto underworld = take(platform::evaluate_campaign_scoring(source, ledger, as_underworld, 1));
    expect(underworld && underworld->title_key.starts_with("TEXT_EMPIRE_TITLE"), "Underworld uses the Empire title keys");
    // WGP-102/103: a recorded quit forces the rank score to zero while the efficiencies stay.
    auto quit = ledger; quit.quits.insert(1);
    const auto quitter = take(platform::evaluate_campaign_scoring(source, quit, players, 1));
    expect(quitter && quitter->title_key == "TEXT_REBEL_TITLE0" && quitter->efficiencies == outcome->efficiencies,
        "a quitter's rank score is zero and the efficiencies stay");
    // WGP-102/103: an empty ledger scores nothing: exactly the lowest rank.
    const auto empty = take(platform::evaluate_campaign_scoring(source, {}, players, 1));
    expect(empty && empty->title_key == "TEXT_REBEL_TITLE0" && empty->efficiencies[0] == 0.0,
        "an empty ledger gives the lowest rank and present zero efficiencies");
}

// An installed mod's own scoring script (--installed-mod <workshop id> [military value]) at the end of a campaign with builds,
// losses and planet changes. The military value is the one the mod's own formula gives for four builds and one loss of the same
// type; without it only the presence of every score is checked (a mod may answer with random numbers). A mod that counts may
// also build its title from the campaign's GlobalValues and live objects, which this host does not have: there the title is
// printed, not checked (installed_live checks it).
int installed_mod(const std::string& id, const std::optional<double> military) {
    const auto root = game_root();
    if (!root) return eawr::testing::skip_installed("SKIPPED: set EAWR_EAW_GAME_ROOT\n", 77, std::cout);
    const auto folder = workshop_mod_folder(id, *root);
    auto layers = folder.empty() ? std::vector<eawr::vfs::LayerRoot>{} : eawr::vfs::mod_chain_roots(folder);
    if (layers.empty())
        return eawr::testing::skip_installed("SKIPPED: workshop mod " + id + " is not installed on this host\n", 77, std::cout);
    layers.emplace_back("expansion", *root / "corruption" / "Data");
    layers.emplace_back("base", *root / "GameData" / "Data");
    std::vector<eawr::vfs::MountSpec> mounts;
    for (auto& layer : take(eawr::vfs::resolve_manifest_chain(layers))) mounts.push_back(std::move(layer.mount));
    platform::CampaignScoringSource source;
    source.files = std::make_shared<const eawr::vfs::Vfs>(take(eawr::vfs::Vfs::mount(mounts)));
    auto loaded = take(eawr::data::load_catalog(*source.files, eawr::data::Profile::remake));
    source.catalog = std::make_shared<const eawr::data::Catalog>(std::move(loaded).catalog);
    source.types = std::make_shared<const eawr::units::GalacticTypeTable>(eawr::units::galactic_type_table(*source.catalog));
    source.campaign_name = "Installed_Mod_Scoring";
    source.planet_types = {{11, "Test_World"}};
    const auto priced = std::find_if(source.types->types.begin(), source.types->types.end(), [](const auto& type) {
        return type.build_cost_credits && type.build_cost_credits->raw() > 0 && type.ai_combat_power && type.ai_combat_power->raw() > 0; });
    expect(priced != source.types->types.end(), "the mod prices a type with combat power");
    if (priced == source.types->types.end()) return 1;
    // Every other priced type is built once by a third player, so the mod's own per-type build rules all run.
    const galactic::TypeId scored = 7000;
    source.type_names.emplace(scored, priced->name);
    galactic::CampaignScoreLedger ledger;
    galactic::TypeId next = scored;
    for (const auto& type : source.types->types) {
        if (&type == &*priced || !type.build_cost_credits || type.build_cost_credits->raw() <= 0) continue;
        source.type_names.emplace(++next, type.name);
        ledger.builds[{3, 11, next}] = 1;
    }
    ledger.builds[{1, 11, scored}] = 4;
    ledger.deaths[{1, 2, scored}] = 1;
    ledger.changes[{11, 2, 1}] = 1;
    const std::vector<platform::CampaignScoringPlayer> players{{1, "Rebel"}, {2, "Empire"}, {3, "Underworld"}};
    const auto outcome = platform::evaluate_campaign_scoring(source, ledger, players, 1);
    expect(static_cast<bool>(outcome), "the mod's scoring script answers after " + std::to_string(ledger.builds.size())
        + " built types: " + (outcome ? std::string() : outcome.error().message));
    if (!outcome) return 1;
    expect(outcome.value().has_value(), "the mod names a scoring script");
    if (!outcome.value()) return 1;
    const auto& scores = *outcome.value();
    std::cout << "scores";
    for (const auto& efficiency : scores.efficiencies) std::cout << ' ' << (efficiency ? std::to_string(*efficiency) : "absent");
    std::cout << " title '" << scores.title_key << "' reports " << scores.report_count << " first '" << scores.first_report << "'\n";
    for (const auto& efficiency : scores.efficiencies) expect(efficiency.has_value(), "every campaign efficiency is present");
    if (!military) expect(!scores.title_key.empty(), "the campaign title is present");
    if (military) expect(scores.efficiencies[0] && std::abs(*scores.efficiencies[0] - *military) < 1e-9,
        "the mod's own military value counts the builds");
    return 0;
}

// The end screen of a real campaign (--installed-live <workshop id, or stock> <campaign> [title start]): prepared as the viewer
// prepares it, run for some ticks, then asked. `title_start` is what the script's own title begins with.
int installed_live(const std::string& id, const std::string& campaign, const std::string& title_start) {
    const auto root = game_root();
    if (!root) return eawr::testing::skip_installed("SKIPPED: set EAWR_EAW_GAME_ROOT\n", 77, std::cout);
    const bool stock = id == "stock";
    const auto folder = stock ? fs::path{} : workshop_mod_folder(id, *root);
    auto layers = folder.empty() ? std::vector<eawr::vfs::LayerRoot>{} : eawr::vfs::mod_chain_roots(folder);
    if (layers.empty() && !stock)
        return eawr::testing::skip_installed("SKIPPED: workshop mod " + id + " is not installed on this host\n", 77, std::cout);
    layers.emplace_back("expansion", *root / "corruption" / "Data");
    layers.emplace_back("base", *root / "GameData" / "Data");
    std::vector<eawr::vfs::MountSpec> mounts;
    for (auto& layer : take(eawr::vfs::resolve_manifest_chain(layers))) mounts.push_back(std::move(layer.mount));
    const auto files = std::make_shared<const eawr::vfs::Vfs>(take(eawr::vfs::Vfs::mount(mounts)));
    const auto loaded = take(eawr::data::load_catalog(*files, stock ? eawr::data::Profile::foc : eawr::data::Profile::remake));
    const auto data = take(eawr::data::galactic::load_galactic_data(*files, loaded.catalog));
    const auto types = eawr::units::galactic_type_table(loaded.catalog);
    const auto* source = data.campaign(campaign);
    if (!source) throw std::runtime_error("the installed data has no campaign " + campaign);
    const auto human_faction = cpn::local_start_faction(data, *source);
    cpn::CampaignSetupOptions options;
    options.seed = 42;
    options.rules_flavour = cpn::campaign_rules_flavour(*source);
    galactic::PlayerId human{};
    for (const auto& faction : data.factions) {
        const auto player = static_cast<galactic::PlayerId>(options.players.size() + 1);
        options.players.push_back({{player, player, 0}, faction.name, true});
        const bool local = !human_faction.empty() && faction.name == human_faction;
        if (local) options.solo_reference_human = human = player;
        if (!faction.is_neutral.value_or(false)) options.seats.push_back({galactic::SeatId{player}, player,
            local ? galactic::SeatKind::human : galactic::SeatKind::ai, player - 1, true, local ? player : 0});
    }
    std::vector<std::string> names;
    for (const auto& type : types.types) names.push_back(type.name);
    std::sort(names.begin(), names.end());
    for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
    const auto prepared = take(platform::PreparedLiveCampaign::create(files, loaded.catalog, data, types, campaign, options,
        "Normal_Default", true));
    auto& game = platform::AgreedCampaignAccess::session(*prepared);
    const eawr::platform::ThreadWorkerAdapter pool(4);
    for (int tick = 0; tick < 150; ++tick) (void)take(game.step(pool));
    const auto before = game.state_sha256();
    galactic::CampaignResult result; result.condition.player = human;
    const auto start = std::chrono::steady_clock::now();
    const auto inputs = take(prepared->services()->campaign_end_inputs(game, result, human));
    const auto spent = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    std::cout << campaign << " as " << human_faction << ": title '" << inputs.title_key << "' scores";
    for (const auto& efficiency : inputs.efficiencies) std::cout << ' ' << (efficiency ? std::to_string(*efficiency) : "absent");
    std::cout << " note '" << inputs.scoring_seam << "' in " << spent << " ms\n";
    expect(!inputs.title_key.empty() && inputs.title_key.starts_with(title_start), "the script's own title is there: " + inputs.title_key);
    for (const auto& efficiency : inputs.efficiencies) expect(efficiency.has_value(), "every campaign efficiency is present");
    // A mod's own calls may report (a faction name it made up, before any planet changed hands); the stock script has none.
    if (stock) expect(inputs.scoring_seam.empty(), "the resident script answers without a report: " + inputs.scoring_seam);
    expect(game.state_sha256() == before, "the question leaves the campaign unchanged");
    const auto again = take(prepared->services()->campaign_end_inputs(game, result, human));
    expect(again.title_key == inputs.title_key && again.efficiencies == inputs.efficiencies, "asked again, the script answers the same");
    (void)take(game.step(pool));
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc > 1 && std::string_view(argv[1]) == "--installed") {
            installed_module();
        } else if (argc > 2 && std::string_view(argv[1]) == "--installed-mod") {
            const auto code = installed_mod(argv[2], argc > 3 ? std::optional<double>(std::stod(argv[3])) : std::nullopt);
            if (code == 77) return code;
        } else if (argc > 3 && std::string_view(argv[1]) == "--installed-live") {
            const auto code = installed_live(argv[2], argv[3], argc > 4 ? argv[4] : "");
            if (code == 77) return code;
        } else {
            ledger_encoding();
            session_producers();
            mounted_module();
            builds_pass_their_object();
            provider_builds();
            script_reports_do_not_end_the_scores();
            sibling_admission();
            production_provider();
            random_results();
            resident_script_answers();
            resident_script_ends();
        }
    } catch (const std::exception& error) {
        std::cerr << "campaign scoring checks threw: " << error.what() << '\n';
        return 1;
    }
    if (failures != 0) { std::cerr << failures << " campaign scoring checks failed\n"; return 1; }
    std::cout << "campaign scoring checks passed\n";
    return 0;
}
