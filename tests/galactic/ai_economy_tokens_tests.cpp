#include <cstdint>
#include <set>
#include <exception>
#include <functional>
#include <memory>
#include <vector>
#include <iostream>
#include <cstddef>
#include <string_view>
#include <string>
#include <optional>
#include "../support/env.hpp"
#include "eawr/script/script_text.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../support/result.hpp"
// WGA-284..299: economy readers consume immutable completed inputs.
#include "galactic_support.hpp"
#include "galactic_ai_world.hpp"
#include "galactic_ai_execution.hpp"
#include "../../src/campaign/galactic_ai_lane_inbox.hpp"
#include "ai_script_evaluators.hpp"
#include "galactic_ai_funding.hpp"
#include "galactic_ai_state.hpp"
#include "tactical_ai_internal.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/core/sha256.hpp"
#include "galactic_ai_selection_content.hpp"
#include "galactic_ai.hpp"
#include "eawr/campaign/ai_perception_content.hpp"
#include "eawr/campaign/ai_selection_content.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/campaign/game_session.hpp"
#include "../../src/campaign/galactic_object_perception.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <stdexcept>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <utility>
using eawr::testing::must;

namespace {
namespace ai = eawr::script::foc::ai;
namespace foc = eawr::script::foc;
namespace gc = eawr::sim::galactic;
using galactic_test::expect;
using ai::real;
using eawr::sim::math::Fixed;
thread_local std::size_t evaluator_chain{};
Fixed whole(std::int64_t value) { return Fixed::from_integer(value).value(); }

ai::GalacticPerceptionSetup setup() {
    ai::GalacticPerceptionSetup out; out.maximum_ground_level = out.maximum_space_level = real(5);
    out.players = {{1, 1, "Empire", "Normal", false, true, false, 10},
        {2, 2, "Rebel", "Normal", false, false, true, 20}, {3, 3, "Pirates", "Normal", true, false, false, 0}};
    out.enemy_relations.emplace();
    for (const auto player : {1U, 2U, 3U}) for (const auto other : {1U, 2U, 3U})
        out.enemy_relations->push_back({player, other, player != other});
    out.planets = {{10, "ALPHA", 0, {}, {}, {}, {}, {}}, {11, "BETA", 0, {}, {}, {}, {}, {}}, {20, "GAMMA", 0, {}, {}, {}, {}, {}}};
    for (const auto id : {100U, 200U, 300U, 400U, 500U, 600U, 700U, 800U, 900U, 1000U}) {
        foc::AiType named; named.type_id = id; named.name = "TYPE" + std::to_string(id); out.types.push_back(named);
        ai::GalacticEconomyType type; type.type = id; type.generic_price = real(60); type.generic_seconds = real(2);
        type.maintenance = ai::parse_real("0.5").value(); type.affiliations = {"EMPIRE"};
        type.space_unit = id == 500 || id == 700; type.ground_unit = id == 800 || id == 900;
        type.ground_structure = id == 100; type.space_structure = id == 200 || id == 1000;
        type.built_on_ground = id == 100 || id == 300 || id == 400 || id == 800 || id == 900;
        if (id == 600) { type.advances_tech = 4; type.tech_level = 3; }
        if (id == 400) { type.initially_locked = true; type.tech_level = 5; }
        if (id == 700) type.maintenance = real(0);
        if (id == 800) { type.maintenance = real(1); type.generic_price = real(120); type.generic_seconds = real(4); }
        ai::GalacticForceType force; force.type = id; force.categories = 1;
        force.power = real(id == 500 ? 10 : id == 700 ? 8 : id == 800 ? 9 : id == 900 ? 11 : id == 200 ? 3 : id == 1000 ? 5 : 0);
        if (type.space_structure) force.space_structure_categories = 4;
        if (id == 500) force.starting_spawns[3] = {{0, 4}, {900, 2}}; // the leading null entry is skipped (RGC-24)
        // RGC-23: the owner is at tech 3, so a row authored only for tech 1 must not reach the player-wide totals (no downward fallback).
        if (id == 700) force.starting_spawns[1] = {{800, 5}};
        out.force_types.push_back(force); out.economy_types.push_back(type);
    }
    out.economy_types_complete = true; out.faction_maintenance = {{1, ai::parse_real("0.25").value()}, {2, real(1)}};
    return out;
}

std::shared_ptr<const gc::GalacticSnapshot> snapshot(std::uint64_t tick,
    std::shared_ptr<const gc::EconomyInputGeneration> generation, bool queued_tech = false, bool cap_block = false, bool own_planets = true,
    const std::function<void(gc::ProductionSetup&)>& adjust_production = {}, bool interpolate_motion = false,
    std::optional<gc::EconomyCorruptionState> corruption = {}) {
    gc::GalacticClock clock; clock.session_tick = clock.galactic_frame = tick;
    gc::PlayerEconomySetup accounts; accounts.players = {{1, whole(100), whole(9999), 3, 5}, {2, {}, whole(9999), 1, 5}, {3, {}, whole(9999), 1, 5}};
    gc::ProductionSetup production; production.maximum_human_queue = 1;
    gc::ProductionPlayer builder; builder.player = 1; builder.locked = {500}; builder.unlocked = {400};
    production.players = {builder};
    for (const auto id : {10U, 11U, 20U}) {
        gc::PlanetProduction location; location.planet = id;
        location.target_owner = location.starbase_owner = location.ground_occupier = location.orbit_occupier = id == 20 || !own_planets ? 2 : 1;
        location.ground_level = id == 10 ? 5 : id == 11 ? 6 : 0; location.space_level = id == 10 ? 5 : id == 11 ? 3 : 0;
        location.maximum_space_level = 5; location.ground_slots = location.space_slots = 5;
        location.enabled = location.surface_accessible = !cap_block;
        if (id == 10) {
            location.starbase_type = 1000;
            location.objects = {{70, 100, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure},
                {71, 100, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure},
                {72, 200, 1, {}, gc::ProductionDomain::space, gc::ProductionKind::structure}};
            location.queues[0] = {{300, 1, 80, whole(60), whole(2), whole(1)}, {400, 1, 81, whole(60), whole(2), whole(2)}};
            location.queues[1] = {{200, 1, 82, whole(60), whole(2), whole(1)}};
            for (auto& queue : location.queues) for (auto& entry : queue) { entry.start_frame = 0; entry.duration_frames = 60; }
        } else if (id == 11) location.objects = {{73, 100, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure}};
        for (const auto type : {200U, 300U, 400U, 600U}) {
            gc::ProductionOffer offer; offer.type = type; offer.domain = type == 200 || type == 600 ? gc::ProductionDomain::space : gc::ProductionDomain::ground;
            offer.kind = type == 600 ? gc::ProductionKind::technology : gc::ProductionKind::structure;
            offer.price = whole(60); offer.seconds = whole(2); offer.affiliated = offer.direct_build_allowed = true;
            if (type == 600) { offer.tech = 3; offer.target_tech = 4; }
            location.offers.push_back(offer);
        }
        if (id == 20 && queued_tech) location.queues[1] = {{600, 1, 83, whole(60), whole(2), whole(1)}};
        production.planets.push_back(location);
    }
    if (adjust_production) adjust_production(production);
    gc::Fleet fleet; fleet.id = 50; fleet.owner = 1; fleet.motion.transit.emplace(); fleet.members = {{51, 500}, {52, 700}};
    if (interpolate_motion) fleet.motion.position.x = whole(static_cast<std::int64_t>(tick));
    auto movement = std::make_shared<gc::MovementSetup>();
    gc::MovementType carrier; carrier.type = 700; carrier.transport = true; movement->types = {carrier};
    movement->contents = {{52, {{53, 800}}}, {53, {{54, 900}}}};
    gc::ObserverSetup observer;
    observer.players = {{1, true, false, 0, 0, {}, false}, {2, false, false, 0, 0, {}, false}, {3, false, false, 0, 0, {}, false}};
    for (const auto id : {10U, 11U, 20U}) {
        gc::ObserverPlanet planet; planet.planet = id; planet.allegiance = planet.target_owner = id == 20 || !own_planets ? 2 : 1;
        observer.planets.push_back(planet);
    }
    return std::shared_ptr<const gc::GalacticSnapshot>(new gc::GalacticSnapshot(tick, clock,
        {{1, 1, 0}, {2, 2, 0}, {3, 3, 0}}, {{10, {}, 1}, {11, {}, 1}, {20, {}, 2}}, {}, {fleet}, {}, {}, {}, movement, {}, {}, accounts,
        production, {}, {}, {}, observer, {}, {}, {}, {}, {}, {}, {}, {}, std::move(corruption), {}, 1, std::move(generation)));
}

struct Host {
    std::shared_ptr<foc::detail::Host> host = std::make_shared<foc::detail::Host>();
    std::shared_ptr<ai::GalacticWorld> world;
    ai::Engine engine;
    eawr::script::authoritative::ScriptScheduler scripts;
    static ai::AiData data() {
        const std::vector<std::pair<std::string, std::string>> expressions{
            {"CONTROL", "Variable_Self.PlanetsControlled"}, {"CONTROLRAW", "Variable_Self.PlanetsControlledUnnormalized"},
            {"ENEMYCONTROL", "Variable_Enemy.PlanetsControlled"}, {"HUMANCONTROL", "Variable_Human.PlanetsControlledUnnormalized"},
            {"DEFENDEDSPACE", "Variable_Self.SpaceDefendedPlanets"}, {"DEFENDEDGROUND", "Variable_Self.GroundDefendedPlanets"},
            {"HUMANSPACE", "Variable_Human.SpaceDefendedPlanets"}, {"HUMANGROUND", "Variable_Human.GroundDefendedPlanets"},
            {"DEFENDEDPARAMS", "Variable_Self.SpaceDefendedPlanets {Parameter_Faction=\"Unknown\",Parameter_Category=0}"},
            {"Num_Enemy_Space_Territories", "Variable_Human.SpaceDefendedPlanets * Variable_Human.PlanetsControlledUnnormalized"},
            {"Num_Enemy_Land_Territories", "Variable_Human.GroundDefendedPlanets * Variable_Human.PlanetsControlledUnnormalized"},
            {"MAXG", "Variable_Self.MaxedGroundbases"}, {"MAXS", "Variable_Self.MaxedStarbases"},
            {"AVGG", "Variable_Self.AverageGroundbase"}, {"AVGS", "Variable_Self.AverageStarbase"},
            {"MAXGRAW", "Variable_Target.MaxGroundbaseLevelUnnormalized"}, {"MAXSRAW", "Variable_Target.MaxStarbaseLevelUnnormalized"},
            {"SELFMAXGRAW", "Variable_Self.MaxGroundbaseLevelUnnormalized"}, {"SELFMAXSRAW", "Variable_Self.MaxStarbaseLevelUnnormalized"},
            {"SELFMAXG", "Variable_Self.MaxGroundbaseLevel"}, {"SELFMAXS", "Variable_Self.MaxStarbaseLevel"},
            {"NUMG", "Variable_Self.NumGroundbaseOfLevel {Parameter_Level=4.5,Parameter_Count=2}"},
            {"NUMS", "Variable_Self.NumStarbaseOfLevel {Parameter_Level=3}"},
            {"HASG", "Variable_Self.HasGroundbaseOfLevel {Parameter_Level=6}"},
            {"HASS", "Variable_Self.HasStarbaseOfLevel {Parameter_Level=5,Parameter_Count=2}"},
            {"COUNT", "Variable_Self.StructureCount {Parameter_Type=\"TYPE100\",Parameter_Type=\"TYPE200\"}"},
            {"COUNTQ", "Variable_Target.StructureCount {Parameter_Type=\"TYPE200\",Parameter_Type=\"TYPE200\"}"},
            {"COUNTDONE", "Variable_Target.StructureCount {Parameter_Type=\"TYPE200\",Parameter_Only_Consider_Complete=1}"},
            {"COUNTFLAG2", "Variable_Target.StructureCount {Parameter_Type=\"TYPE200\",Parameter_Only_Consider_Complete=2}"},
            {"COUNTFLAG0", "Variable_Target.StructureCount {Parameter_Type=\"TYPE200\",Parameter_Only_Consider_Complete=0}"},
            {"COUNTFLAGHALF", "Variable_Target.StructureCount {Parameter_Type=\"TYPE200\",Parameter_Only_Consider_Complete=0.5}"},
            {"STRUCT", "Variable_Self.HasStructure {Parameter_Type=\"TYPE100\",Parameter_Count=2}"},
            {"HEAD", "Variable_Target.HasStructure {Parameter_Type=\"TYPE300\"}"},
            {"TAIL", "Variable_Target.HasStructure {Parameter_Type=\"TYPE400\"}"},
            {"DONE", "Variable_Target.HasStructure {Parameter_Type=\"TYPE300\",Parameter_Only_Consider_Complete=1}"},
            {"HEAD0", "Variable_Target.HasStructure {Parameter_Type=\"TYPE300\",Parameter_Only_Consider_Complete=0}"},
            {"HEADHALF", "Variable_Target.HasStructure {Parameter_Type=\"TYPE300\",Parameter_Only_Consider_Complete=0.5}"},
            {"HEAD2", "Variable_Target.HasStructure {Parameter_Type=\"TYPE300\",Parameter_Only_Consider_Complete=2}"},
            {"UNIT", "Variable_Self.HasUnit {Parameter_Type=\"TYPE900\",Parameter_Only_Consider_Complete=1}"},
            {"UNITFRACTION", "Variable_Self.HasUnit {Parameter_Type=\"TYPE900\",Parameter_Count=1.9,Parameter_Only_Consider_Complete=1}"},
            {"UNITQ", "Variable_Self.HasUnit {Parameter_Type=\"TYPE300\"}"},
            {"UNITDONE", "Variable_Self.HasUnit {Parameter_Type=\"TYPE300\",Parameter_Only_Consider_Complete=2}"},
            {"UNIT0", "Variable_Self.HasUnit {Parameter_Type=\"TYPE300\",Parameter_Only_Consider_Complete=0}"},
            {"UNITHALF", "Variable_Self.HasUnit {Parameter_Type=\"TYPE300\",Parameter_Only_Consider_Complete=0.5}"},
            {"UNIT1", "Variable_Self.HasUnit {Parameter_Type=\"TYPE300\",Parameter_Only_Consider_Complete=1}"},
            {"EMPTYCOUNT", "Variable_Self.HasUnit {Parameter_Type=\"MISSING\",Parameter_Count=0}"},
            {"TECH", "Variable_Self.HasTechToProduce {Parameter_Type=\"TYPE500\"}"},
            {"UNLOCK", "Variable_Self.HasTechToProduce {Parameter_Type=\"TYPE400\"}"},
            {"ADVANCE", "Variable_Self.CanAdvanceTech"}, {"MAINT", "Variable_Self.Maintenance"},
            {"RAWMAINT", "Variable_Self.MaintenanceUnnormalized"}, {"GROSS", "Variable_Self.GrossIncomeUnnormalized"},
            {"NET", "Variable_Self.NetIncomeUnnormalized"}, {"SPACE", "Variable_Self.SpaceTotalUnnormalized"},
            {"AGE", "Game.Age"}, {"OPENRAW", "Variable_Target.OpenStructureSlotsUnnormalized"},
            {"GROUND", "Variable_Self.GroundTotalUnnormalized"},
            {"MASK", "Variable_Self.SpaceTotalUnnormalized {Parameter_Category=4}"},
            {"BUDGET", "Variable_Self.BudgetFractionToBuild {Parameter_Type=\"TYPE500\"}"},
            {"CATEGORY", "Variable_Self.BudgetFractionToBuild {Parameter_Type=\"TYPE500\",Parameter_Category=7}"},
            {"ACTIVE", "Variable_Self.BudgetFractionToBuild {Parameter_Type=\"TYPE300\"}"},
            {"FOREIGNBUDGET", "Variable_Enemy.BudgetFractionToBuild {Parameter_Type=\"TYPE500\"}"},
            {"FOREIGNCATEGORY", "Variable_Enemy.BudgetFractionToBuild {Parameter_Type=\"TYPE500\",Parameter_Category=7}"},
            {"FOREIGNACTIVE", "Variable_Enemy.BudgetFractionToBuild {Parameter_Type=\"TYPE300\"}"},
            {"ALLOC", "Variable_Self.BudgetAllocation {Parameter_Category=7}"},
            {"ALLOCNONE", "Variable_Self.BudgetAllocation {Parameter_Category=9}"},
            {"ALLOCUNSET", "Variable_Self.BudgetAllocation"},
            {"FOREIGNALLOC", "Variable_Enemy.BudgetAllocation {Parameter_Category=7}"},
            {"BLINDPRODUCTION", "40.0 * ((Variable_Self.BudgetAllocation {Parameter_Category=7} * 100.0) >= 5)"},
            {"TIMELINE", "Game.Timeline"}, {"NESTEDTIMELINE", "Function_TIMELINE.Evaluate"}, {"TIMELINEBASES", "Function_TIMELINE.Evaluate + Function_MAXG.Evaluate"}, {"FOREIGN", "Variable_Enemy.StructureCount {Parameter_Type=\"TYPE100\"}"},
            {"OPENSLOTS", "Variable_Target.OpenGroundCompanySlots"},
            {"CONFLICTAGE", "Variable_Target.TimeSinceSpaceConflict"},
            {"CONVERSIONAGE", "Variable_Target.TimeSinceConversion"},
            {"GROUNDAGE", "Variable_Target.TimeSinceGroundConflict"},
            {"DEFENDAGE", "Variable_Self.TimeSinceSpaceDefender"},
            {"ATTACKAGE", "Variable_Self.TimeSinceSpaceAttacker"},
            {"GROUNDDEFENDAGE", "Variable_Self.TimeSinceGroundDefender"},
            {"GROUNDATTACKAGE", "Variable_Self.TimeSinceGroundAttacker"},
            {"CONQUERABLE", "40.0 * (Variable_Target.TimeSinceConversion > 60.0)"},
            {"LUASUM", "Script_CustomSum.Evaluate {Parameter_Script_String=\"ok\",Parameter_Script_Number=2,Parameter_Script_Number=3}"},
            {"LUABOUND", "Script_CustomBound.Evaluate"}, {"LUANIL", "Script_CustomNil.Evaluate"},
            {"LUABOOM", "Script_CustomBoom.Evaluate"}, {"LUAMISSING", "Script_Unmounted.Evaluate"},
            {"LUACLOCK", "Script_CustomClock.Evaluate"},
            {"LUACOUNTA", "Script_CustomCounter.Evaluate {Parameter_Script_Number=1}"},
            {"LUACOUNTB", "Script_CustomCounter.Evaluate {Parameter_Script_Number=2}"},
            {"LUACOUNTC", "Script_CustomCounter.Evaluate {Parameter_Script_Number=3}"},
            {"LUADRAW", "Script_CustomDraw.Evaluate"}, {"LUADRAWMANY", "Script_CustomDrawMany.Evaluate"},
            {"HUMANCOUNT", "Variable_Human.StructureCount {Parameter_Type=\"TYPE100\",Parameter_Type=\"TYPE200\"}"},
            {"HUMANCOUNTDONE", "Variable_Human.StructureCount {Parameter_Type=\"TYPE100\",Parameter_Type=\"TYPE200\",Parameter_Only_Consider_Complete=1}"},
            {"HUMANSTRUCT", "Variable_Human.HasStructure {Parameter_Type=\"TYPE100\",Parameter_Count=2}"},
            {"HUMANNUMS", "Variable_Human.NumStarbaseOfLevel {Parameter_Level=3}"},
            {"HUMANHASG", "Variable_Human.HasGroundbaseOfLevel {Parameter_Level=6}"},
            {"HUMANMAINT", "Variable_Human.MaintenanceUnnormalized"},
            {"LUAPLANET", "Script_CustomPlanet.Evaluate"}, {"SEVEN", "7"}, {"LUAASK", "Script_CustomAsk.Evaluate"},
            {"LUAFACTION", "Script_CustomFaction.Evaluate"},
            {"LUAALLPLANETS", "Script_CustomAllPlanets.Evaluate"}, {"LUACORRUPTED", "Script_CustomCorrupted.Evaluate"},
            {"LUACORRUPTFLEET", "Script_CustomCorruptFleet.Evaluate"},
            {"PLANETCORRUPTED", "Variable_Target.IsCorrupted"}, {"LUAFOREIGN", "Script_CustomForeign.Evaluate"},
            {"LUAASKAGAIN", "Script_CustomAsk.Evaluate {Parameter_Script_Number=1}"},
            {"UNKNOWN", "Variable_Target.StructureCount"}};
        std::string xml = "<Equations>";
        for (const auto& [name, value] : expressions) xml += "<" + name + ">" + value + "</" + name + ">";
        xml += "</Equations>";
        ai::AiData out; out.equations = must(ai::EquationSet::parse({{"fixture.xml", xml}}, {}));
        out.players["QUERY"] = ai::PlayerType{}; return out;
    }
    Host(ai::GalacticPerceptionSetup input = setup()) : world(std::make_shared<ai::GalacticWorld>(std::move(input))), engine(host, data(), {}),
        scripts(must(eawr::script::authoritative::ScriptScheduler::create({}, {}))) {
        host->ai_world = world; host->engine = &engine;
        for (const auto& row : setup().players) host->setup.players.push_back({row.player, row.faction, row.neutral, row.ai, "QUERY", row.human});
        for (const auto& row : host->setup.players) host->players.emplace(row.player, &row);
    }
    std::optional<ai::Real> query(std::string_view name) { return world->evaluate(engine, name, 1, engine.target_of_object(10)); }
};

// GGL-01..03: signed occupancy, synchronization stamps and generic mounted Lua dispatch.
std::string ground_leaves(unsigned workers) {
    eawr::platform::ThreadWorkerAdapter executor(workers);
    const auto generation = std::make_shared<gc::EconomyInputGeneration>();
    gc::NativeSnapshotChanges changes;
    gc::PoliticalControlSetup control; control.max_ground_forces = 2;
    for (const auto id : {10U, 11U, 20U}) { gc::ControlPlanet row; row.planet = id; control.planets.push_back(row); }
    changes.control = control;
    auto observer = *snapshot(9, generation)->observer();
    // List size counts null, pending-deletion and foreign entries, independently of queues/structures.
    observer.planets.front().landed_transports = {{0, 1, false, false}, {51, 2, true, false}, {52, 1, false, true}};
    changes.observer = observer;
    const auto view = gc::GalacticSnapshot::native_view(snapshot(9, generation), changes);
    Host host;
    must(host.world->bind(view, {}, executor, 90, 200));
    std::uint64_t sequence{}; must(host.engine.before_service(*host.world, host.scripts, sequence, &executor));
    expect(host.query("OPENSLOTS") == real(-1), "GGL-01 overfull landed list gives signed negative capacity");
    expect(host.query("AGE") == ai::to_single(real(9) / real(30)), "Game.Age reads the galactic mode clock");
    auto sixty = setup(); sixty.logical_fps = 60;
    Host sixty_host(sixty);
    must(sixty_host.world->bind(view, {}, executor, 90, 200));
    std::uint64_t sixty_sequence{}; must(sixty_host.engine.before_service(*sixty_host.world, sixty_host.scripts, sixty_sequence, &executor));
    const auto age_root = std::filesystem::temp_directory_path() / "eawr-galactic-age-equation";
    const auto age_file = age_root / "xml" / "ai" / "perceptualequations" / "age.xml";
    std::filesystem::create_directories(age_file.parent_path());
    { std::ofstream out(age_file); out << "<Equations><Age>Game.Age</Age></Equations>"; }
    eawr::vfs::MountSpec age_mount; age_mount.layer_id = "age"; age_mount.data_root = age_root;
    const auto age_files = must(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{age_mount}));
    const auto story = must(eawr::campaign::GalacticObjectPerception::load(age_files));
    std::string why; std::uint64_t visited{};
    const auto story_age = story->evaluate("Age", 1, {}, *view, 0, why, visited, nullptr, nullptr, sixty.logical_fps);
    expect(story_age && story_age == sixty_host.query("AGE") && *story_age == ai::to_single(real(9) / real(60)),
        "story and AI Game.Age use the same nondefault logical rate");
    expect(host.query("OPENRAW") == real(3), "raw open structure slots subtract completed ground specials");
    auto overfull = *view->production();
    overfull.planets.front().ground_slots = 1;
    overfull.planets.front().ground_level = 0;
    gc::NativeSnapshotChanges changed; changed.production = overfull;
    Host zero_level;
    must(zero_level.world->bind(gc::GalacticSnapshot::native_view(view, changed), {}, executor, 90, 200));
    std::uint64_t zero_sequence{}; must(zero_level.engine.before_service(*zero_level.world, zero_level.scripts, zero_sequence, &executor));
    expect(zero_level.query("OPENRAW") == real(1), "zero base level suppresses the retained special count");
    changed.production->planets.front().ground_level = 1;
    Host negative;
    must(negative.world->bind(gc::GalacticSnapshot::native_view(view, changed), {}, executor, 90, 200));
    std::uint64_t negative_sequence{}; must(negative.engine.before_service(*negative.world, negative.scripts, negative_sequence, &executor));
    expect(negative.query("OPENRAW") == real(-1), "raw open slots preserve a signed overfull result");
    expect(host.world->evaluate(host.engine, "OPENSLOTS", 1, host.engine.target_of_object(11)) == real(2),
        "GGL-01 empty landed list leaves authored capacity despite production objects");
    expect(!host.world->evaluate(host.engine, "OPENSLOTS", 1, nullptr), "ground capacity requires a planet");
    expect(host.query("CONFLICTAGE") == ai::to_single(real(1000000000000000000LL)), "GGL-02 never-fought binary32 sentinel");
    host.world->space_conflict_ended(10, 60);
    const auto age = real(30) * ai::to_single(real(1) / real(30));
    expect(host.query("CONFLICTAGE") == age, "GGL-02 elapsed synchronization frames times binary32 inverse FPS");
    expect(host.world->evaluate(host.engine, "CONFLICTAGE", 2, host.engine.target_of_object(10)) == age,
        "conflict end reaches every configured player evaluator");
    host.world->space_conflict_ended(10, 45);
    expect(host.query("CONFLICTAGE") == age, "late older notice cannot move the last conflict backwards");
    // WGA-513: a planet that never changed owner reads the sentinel; a change stamps every evaluator, apart from conflicts.
    expect(host.query("CONVERSIONAGE") == ai::to_single(real(1000000000000000000LL)), "never-converted binary32 sentinel");
    expect(host.query("CONQUERABLE") == real(40), "an AOTCW-shaped conquest equation evaluates on a never-converted planet");
    host.world->planet_converted(10, 30);
    const auto converted = real(60) * ai::to_single(real(1) / real(30));
    expect(host.query("CONVERSIONAGE") == converted && host.query("CONFLICTAGE") == age,
        "WGA-513 elapsed frames since the change of owner, independent of the conflict stamp");
    expect(host.world->evaluate(host.engine, "CONVERSIONAGE", 2, host.engine.target_of_object(10)) == converted,
        "a change of owner reaches every configured player evaluator");
    expect(host.query("CONQUERABLE") == real(0), "a just-converted planet fails the wait");
    // WGA-517/518: ground conflicts stamp the planet at their end and each side's player at their start.
    const auto never = ai::to_single(real(1000000000000000000LL));
    expect(host.query("GROUNDAGE") == never && host.query("DEFENDAGE") == never && host.query("GROUNDDEFENDAGE") == never,
        "no conflict yet reads the sentinel");
    host.world->ground_conflict_ended(10, 30);
    expect(host.query("GROUNDAGE") == converted && host.query("CONFLICTAGE") == age,
        "a ground conflict ages apart from the space one");
    host.world->conflict_began(1, 2, false, 30);
    host.world->conflict_began(2, 1, true, 60);
    expect(host.query("DEFENDAGE") == real(60) / real(30) && host.query("ATTACKAGE") == never,
        "the defender keeps the start frame of a space conflict");
    expect(host.query("GROUNDATTACKAGE") == real(30) / real(30) && host.query("GROUNDDEFENDAGE") == never,
        "the invader keeps the start frame of a ground conflict");
    expect(host.world->evaluate(host.engine, "ATTACKAGE", 2, host.engine.target_of_object(10)) == real(60) / real(30),
        "the other player of the conflict is the attacker");
    // The same stamps through what a battle notice becomes: the listener's owned facts, delivered at once (the reference
    // schedule) or through a saved lane inbox (the async schedule). Both must keep who defended and who invaded.
    for (const bool queued : {false, true}) {
        namespace cp = eawr::campaign;
        Host fought; must(fought.world->bind(view, {}, executor, 90, 200));
        std::uint64_t order{}; must(fought.engine.before_service(*fought.world, fought.scripts, order, &executor));
        cp::ConflictRecord conflict; conflict.id = 700; conflict.planet = 10; conflict.layer = cp::BattleLayer::land;
        conflict.defender = 1; conflict.invader = 2;
        auto facts = cp::galactic_ai_battle_facts({cp::GalacticAiBattleKind::entered, 60, conflict, *view, {}, false});
        if (queued) {
            cp::GalacticAiLaneInbox inbox, reloaded; inbox.push(std::move(facts));
            std::vector<std::uint8_t> bytes; inbox.encode(bytes);
            expect(static_cast<bool>(reloaded.restore(bytes)), "a queued battle notice reloads");
            facts = std::get<cp::GalacticAiBattleFacts>(reloaded.take().front());
        }
        cp::record_galactic_ai_conflict(*fought.world, facts);
        expect(fought.query("GROUNDDEFENDAGE") == real(30) / real(30) && fought.query("GROUNDATTACKAGE") == never
            && fought.world->evaluate(fought.engine, "GROUNDATTACKAGE", 2, fought.engine.target_of_object(10)) == real(30) / real(30),
            "a battle notice stamps its defender and its invader");
    }
    const auto saved = must(host.world->capture());
    const auto digest = must(host.world->state_hash());
    {
        auto phase = must(host.world->begin_phase(executor));
        host.world->space_conflict_ended(10, 75); host.world->space_conflict_ended(11, 80);
        host.world->planet_converted(10, 90); host.world->planet_converted(11, 90);
        host.world->ground_conflict_ended(10, 90); host.world->conflict_began(1, 2, false, 90);
        expect(host.query("CONFLICTAGE") == real(15) * ai::to_single(real(1) / real(30)), "new conflict updates age");
        expect(phase->work().conflict_rows > 0, "conflict updates retain bounded undo rows");
        must(phase->rollback());
    }
    expect(must(host.world->capture()).components == saved.components && must(host.world->state_hash()) == digest,
        "conflict and conversion insert/update rollback restores exact canonical state");
    Host restored; must(restored.world->bind(view, {}, executor, 90, 200));
    sequence = 0; must(restored.engine.before_service(*restored.world, restored.scripts, sequence, &executor));
    expect(restored.engine.target_of_object(10) != nullptr, "restored engine initializes the conflict-age target");
    must(restored.world->restore(must(foc::galactic_ai::decode_native_state(must(foc::galactic_ai::encode_native_state(saved))))));
    expect(must(restored.world->capture()).components == saved.components,
        "perception v6 round-trips conflict, conversion and role stamps through native save bytes");
    expect(restored.query("GROUNDAGE") == converted && restored.query("DEFENDAGE") == real(60) / real(30),
        "restored ground and role stamps reproduce their ages");
    expect(restored.query("CONFLICTAGE") == age, "restored conflict stamps reproduce the target-bound age");
    expect(restored.query("CONVERSIONAGE") == converted, "restored conversion stamps reproduce the target-bound age");
    // Mode time stays at 9 while synchronization advances, including time outside the galactic mode.
    host.world->set_synchronized_frame(120); restored.world->set_synchronized_frame(120);
    expect(host.query("CONFLICTAGE") == real(60) * ai::to_single(real(1) / real(30))
        && restored.query("CONFLICTAGE") == host.query("CONFLICTAGE"), "conflict clock follows synchronization, including after load");
    auto invalid = restored.world->state(); invalid.space_conflicts.push_back(invalid.space_conflicts.front());
    expect(!restored.world->restore(invalid), "duplicate stamp is refused");
    invalid = restored.world->state(); invalid.space_conflicts.front().frame = 121;
    expect(!restored.world->restore(invalid), "future stamp is refused");
    invalid = restored.world->state(); invalid.space_conflicts.front().planet = 999;
    expect(!restored.world->restore(invalid), "unknown stamp planet is refused");

    const std::map<std::string, std::string> modules{
        {"Data/Scripts/Evaluators/CustomSum.lua", "function Evaluate(s,a,b) if s == 'OK' then return a+b end end"},
        {"Data/Scripts/Evaluators/CustomBound.lua", "function Evaluate() if Target then return PlayerObject.Get_ID() end end"},
        {"Data/Scripts/Evaluators/CustomNil.lua", "function Evaluate() return 'text' end"},
        {"Data/Scripts/Evaluators/CustomBoom.lua", "function Evaluate() error('expected') end"},
        {"Data/Scripts/Evaluators/CustomClock.lua", "function Evaluate() return GetCurrentTime() end"},
        {"Data/Scripts/Evaluators/CustomCounter.lua", "calls=0 function Evaluate(x) calls=calls+1 return calls end"},
        // The galactic evaluators host DiscreteDistribution and FindPlanet (the Halo AI scripts call both).
        {"Data/Scripts/Evaluators/CustomDraw.lua",
            "function Evaluate() local d = DiscreteDistribution.Create() d.Insert(7, 1) return d.Sample() end"},
        {"Data/Scripts/Evaluators/CustomDrawMany.lua",
            "function Evaluate() local d = DiscreteDistribution.Create() d.Insert(1, 1) d.Insert(2, 1) d.Insert(3, 1)\n"
            "  local seen, count = {}, 0\n"
            "  for i = 1, 60 do local v = d.Sample() if v ~= nil and not seen[v] then seen[v] = true count = count + 1 end end\n"
            "  return count end"},
        {"Data/Scripts/Evaluators/CustomPlanet.lua",
            "function Evaluate() return (FindPlanet(\"Coruscant\") ~= nil and 1 or 0) + (FindPlanet(\"nowhere\") == nil and 2 or 0) end"},
        // GA-08: the galaxy's planets as one number, a digit per planet in list order.
        {"Data/Scripts/Evaluators/CustomAllPlanets.lua",
            "function Evaluate() local value = 0\n"
            "  for i, planet in ipairs(FindPlanet.Get_All_Planets()) do\n"
            "    for j, name in ipairs({\"Coruscant\", \"Middle\", \"Far\"}) do\n"
            "      if planet == FindPlanet(name) then value = value * 10 + j end end end\n"
            "  return value end"},
        // The shape of a mod's corruption count: walk the galaxy and count the corrupted planets.
        {"Data/Scripts/Evaluators/CustomCorrupted.lua",
            "function Evaluate() local count = 0\n"
            "  for i, planet in pairs(FindPlanet.Get_All_Planets()) do if planet.Is_Corrupted() then count = count + 1 end end\n"
            "  return count end"},
        // The other calls a mod's galaxy walk makes on the listed planets: validity, owner, faction name and a perception. Ten per
        // corrupted planet of another player, one per planet the perception finds corrupted.
        {"Data/Scripts/Evaluators/CustomForeign.lua",
            "function Evaluate() local value = 0\n"
            "  for i, planet in pairs(FindPlanet.Get_All_Planets()) do if planet.Is_Valid() then\n"
            "    if planet.Get_Owner().Get_Faction_Name() ~= PlayerObject.Get_Faction_Name() and planet.Is_Corrupted() then value = value + 10 end\n"
            "    if EvaluatePerception(\"PlanetCorrupted\", PlayerObject, planet) == 1 then value = value + 1 end end end\n"
            "  return value end"},
        {"Data/Scripts/Evaluators/CustomCorruptFleet.lua",
            "function Evaluate() if FindPlanet(\"Fleet\").Is_Corrupted() then return 1 end return 0 end"},
        // The campaign's players carry their faction as authored ("Empire"); a script names it in any case and reads it in capitals.
        {"Data/Scripts/Evaluators/CustomFaction.lua",
            "function Evaluate() local value = 0\n"
            "  for i, name in ipairs({\"Empire\", \"EMPIRE\", \"empire\"}) do local p = Find_Player(name)\n"
            "    if p ~= nil and p.Get_ID() == PlayerObject.Get_ID() then value = value + 1 end end\n"
            "  if PlayerObject.Get_Faction_Name() == \"EMPIRE\" then value = value + 10 end\n"
            "  if Find_Player(\"Nobody\") == nil then value = value + 100 end return value end"},
        {"Data/Scripts/Evaluators/CustomMissingFaction.lua",
            "calls = 0\n"
            "function Evaluate(name) calls = calls + 1\n"
            "  if Find_Player(name) == nil then return calls end return 0 end"},
        // The shape of the stock ownership evaluators: ask for each player's perception and count a missing answer as 0.
        {"Data/Scripts/Evaluators/CustomAsk.lua",
            "function Evaluate() local own, other = Find_Player(\"Empire\"), Find_Player(\"Rebel\")\n"
            "  local a, b = EvaluatePerception(\"Seven\", own), EvaluatePerception(\"Seven\", other)\n"
            "  if a == nil then a = 0 end if b == nil then b = 0 end return a + 10 * b end"}};
    host.host->galactic_planets_by_name = std::make_shared<const std::map<std::string, std::uint64_t>>(
        std::map<std::string, std::uint64_t>{{"CORUSCANT", 10}, {"MIDDLE", 11}, {"FAR", 20}, {"FLEET", 50}});
    host.host->setup.faction_names = {"EMPIRE", "REBEL", "NOBODY"};
    auto evaluators = must(foc::tactical_ai_detail::ScriptEvaluators::create(host.host, modules));
    host.engine.attach_script_evaluators(evaluators);
    expect(host.query("LUASUM") == real(5), "generic Script_ dispatch preserves ordered string/number arguments");
    expect(host.query("LUABOUND") == real(1), "evaluator receives the context player and target");
    expect(!host.query("LUANIL") && !host.query("LUABOOM") && !host.query("LUAMISSING"),
        "nonnumeric/error/unmounted evaluators remain unavailable");
    expect(host.query("LUACLOCK") == ai::to_single(real(9) / real(gc::galactic_frames_per_second)),
        "galactic evaluator uses completed galactic mode time, separately from conflict age");
    // ScriptEvaluators::create hosts DiscreteDistribution and FindPlanet in the galactic evaluators.
    expect(host.query("LUADRAW") == real(7), "the galactic evaluators host DiscreteDistribution (one weighted entry)");
    {
        const auto drawn = host.query("LUADRAWMANY");
        expect(drawn && *drawn >= real(2) && *drawn <= real(3),
            "several weighted entries are drawn from the evaluator stream (more than one value in 60 draws)");
    }
    expect(host.query("LUAPLANET") == real(3), "the galactic evaluators host FindPlanet (case-insensitive hit, nil on a miss)");
    expect(host.query("LUAFACTION") == real(113), "GA-10 the galactic AI scripts find an authored faction in any case and read it in capitals");
    {
        const auto lookup = [&](std::string name) {
            return evaluators->evaluate("CUSTOMMISSINGFACTION", 1, nullptr, {{"PARAMETER_SCRIPT_NAME", name}});
        };
        expect(!lookup("MissingSide").value, "PE-29 an unknown faction fails the evaluator lookup");
        const auto errors = evaluators->take_faction_errors();
        expect(errors.size() == 1 && errors.front().message == "Find_Player -- unknown faction MissingSide.",
            "the evaluator forwards one unknown faction error");
        expect(lookup("Nobody").value == real(1) && evaluators->take_faction_errors().empty(),
            "PE-29 the next lookup reloads fresh globals and a known faction without a player is silent");
    }
    expect(host.query("LUAALLPLANETS") == real(321), "GA-08 a galactic evaluator lists every planet, newest first");
    expect(!host.query("LUACORRUPTED"), "WGA-451 a galaxy that publishes no corruption leaves the count unavailable, not zero");
    // WGA-451: the evaluator's Is_Corrupted reads the committed corruption of the completed galaxy it runs in.
    {
        gc::EconomyCorruptionState corruption;
        for (const auto id : {10U, 11U, 20U}) {
            gc::CorruptionEconomyPlanet row; row.planet = id;
            if (id != 11) row.corruption = gc::corruption_fixture::Type::piracy;
            corruption.planets.push_back(row);
        }
        Host corrupted;
        must(corrupted.world->bind(snapshot(9, generation, false, false, true, {}, false, corruption), {}, executor, 90, 200));
        std::uint64_t order{}; must(corrupted.engine.before_service(*corrupted.world, corrupted.scripts, order, &executor));
        corrupted.host->galactic_planets_by_name = host.host->galactic_planets_by_name;
        corrupted.host->view = corrupted.world->view();
        auto readers = must(foc::tactical_ai_detail::ScriptEvaluators::create(corrupted.host, modules));
        corrupted.engine.attach_script_evaluators(readers);
        expect(corrupted.query("LUACORRUPTED") == real(2), "WGA-451 a galactic evaluator counts the corrupted planets");
        expect(corrupted.query("LUAFOREIGN") == real(12), "a listed planet answers its validity, its owner and a perception");
        expect(!corrupted.query("LUACORRUPTFLEET"), "Is_Corrupted on an object that is no planet fails the evaluator, as in the AI's plans");
        // One planet is cleaned: the next completed galaxy answers, not the evaluator's kept result.
        corruption.planets.back().corruption = gc::corruption_fixture::Type::none;
        must(corrupted.world->bind(snapshot(10, std::make_shared<gc::EconomyInputGeneration>(), false, false, true, {}, false, corruption),
            {}, executor, 91, 200));
        corrupted.host->view = corrupted.world->view();
        expect(corrupted.query("LUACORRUPTED") == real(1), "WGA-451 the count follows the committed corruption");
        expect(corrupted.query("LUAFOREIGN") == real(1), "the planet of the other player is clean again");
    }
    // WGA-496: an evaluator gets no value for a player whose AI has not initialized yet, whichever player's equation runs it, and
    // the answer is not kept once the AI has. All of it on one bound view, as the players initialize one after another.
    {
        std::set<gc::PlayerId> waiting{1, 2};
        host.engine.set_pending_ai_reader({[&](auto player) { return waiting.contains(player); }, [&] { return waiting.size(); }});
        expect(host.query("LUAASK") == real(0), "WGA-496 an evaluator reads 0 while every AI is still waiting");
        waiting.erase(1);
        expect(host.query("LUAASK") == real(7), "WGA-496 the initialized player answers, the waiting one does not");
        waiting.erase(2);
        expect(host.query("LUAASK") == real(77), "WGA-496 both answer on the same view once both are initialized");
        host.engine.set_pending_ai_reader({});
        // The free-store window is keyed by the free store's instance id; an evaluator's own id can equal a player's.
        host.engine.set_startup_perception_reader([](auto, std::uint64_t) { return true; });
        expect(host.query("LUAASKAGAIN") == real(77), "WGA-496 a free-store window is not an evaluator's window");
        host.engine.set_startup_perception_reader({});
    }
    std::vector<std::shared_ptr<foc::tactical_ai_detail::ScriptEvaluators>> chains;
    for (unsigned i = 0; i < 8; ++i) chains.push_back(must(foc::tactical_ai_detail::ScriptEvaluators::create(host.host, modules)));
    host.engine.set_script_evaluator_reader([&] { return chains.at(evaluator_chain).get(); });
    const auto parallel = [&](std::string_view equation, ai::Real expected) {
        std::array<std::optional<ai::Real>, 8> values;
        {
            const auto reads = host.world->partitioned_reads();
            must(executor.execute_phase("independent-galactic-evaluators", values.size(), [&](std::size_t chain) {
                evaluator_chain = chain;
                values[chain] = host.world->evaluate(host.engine, equation, 1, host.engine.target_of_object(10));
            }));
        }
        expect(std::all_of(values.begin(), values.end(), [&](const auto& value) { return value == expected; }),
            "parallel decision chains keep independent Lua state and memo tables");
    };
    parallel("LUACOUNTA", real(1));
    std::vector<std::unique_ptr<foc::tactical_ai_detail::ScriptEvaluators::PhaseSavepoint>> phases;
    for (const auto& chain : chains) phases.push_back(must(chain->begin_phase(executor)));
    parallel("LUACOUNTB", real(2));
    for (auto& phase : phases) must(phase->rollback());
    parallel("LUACOUNTC", real(2));
    host.engine.set_script_evaluator_reader({});
    return must(host.world->state_hash()) + must(restored.world->state_hash());
}

std::string defended_territories(unsigned workers) {
    eawr::platform::ThreadWorkerAdapter executor(workers);
    const auto generation = std::make_shared<gc::EconomyInputGeneration>();
    gc::NativeSnapshotChanges changes;
    gc::Fleet self; self.id = 90; self.owner = 1; self.orbit = 10; self.members = {{91, 100}};
    gc::Fleet human; human.id = 92; human.owner = 2; human.orbit = 20; human.members = {{93, 100}};
    changes.fleets = std::vector{self, human};
    gc::PoliticalControlSetup control;
    for (const auto id : {10U, 11U, 20U}) {
        gc::ControlPlanet planet; planet.planet = id;
        if (id != 11) planet.landed.push_back({id + 100, 700, id == 10 ? 1U : 3U});
        control.planets.push_back(planet);
    }
    changes.control = control;
    const auto base = snapshot(0, generation);
    changes.production = *base->production();
    changes.production->nested_creation.emplace();
    for (const auto player : {1U, 2U, 3U}) for (const auto other : {1U, 2U, 3U})
        changes.production->nested_creation->relations.push_back({player, other, player != other});
    const auto view = gc::GalacticSnapshot::native_view(base, changes);
    Host host;
    must(host.world->bind(view, {}, executor, 0, 200));
    std::uint64_t sequence{}; must(host.engine.before_service(*host.world, host.scripts, sequence, &executor));
    const std::array names{"DEFENDEDSPACE", "DEFENDEDGROUND", "HUMANSPACE", "HUMANGROUND",
        "Num_Enemy_Space_Territories", "Num_Enemy_Land_Territories", "DEFENDEDPARAMS"};
    const std::array expected{real(1) / real(2), real(1) / real(2), real(1), real(1), real(1), real(1), real(1) / real(2)};
    std::string trace;
    for (std::size_t i = 0; i < names.size(); ++i) {
        const auto value = host.query(names[i]);
        expect(value == expected[i], std::string("GDT-01..03 ") + names[i]);
        trace += value ? std::to_string(value->repr) : "none"; trace += ';';
    }
    // Both fleet types have zero power; buildings alone at the other owned planet do not give presence.
    const auto retained = host.world->state();
    const auto frozen = must(host.world->state_hash());
    expect(host.world->evaluate_read_only(host.engine, "HUMANGROUND", 1, nullptr) == real(1)
        && must(host.world->state_hash()) == frozen, "defended aggregate read-only query preserves native state");
    Host restored;
    must(restored.world->bind(view, {}, executor, 0, 200));
    sequence = 0; must(restored.engine.before_service(*restored.world, restored.scripts, sequence, &executor));
    must(restored.world->restore(retained));
    for (const auto name : names) expect(restored.query(name) == host.query(name), "defended aggregate restore agrees");

    ai::PlayerAi selected; selected.player = 1;
    auto context = host.world->goal_context(selected, nullptr);
    context.human = 3; // A player with forces elsewhere, but no owned planets.
    expect(host.world->evaluate(host.engine, "HUMANSPACE", context) == real(0)
        && host.world->evaluate(host.engine, "Num_Enemy_Land_Territories", context) == real(0), "no owned targets gives zero");
    context.human.reset();
    expect(!host.world->evaluate(host.engine, "HUMANSPACE", context)
        && !host.world->evaluate(host.engine, "Num_Enemy_Land_Territories", context), "absent human root remains unavailable");

    auto allied_setup = setup(); allied_setup.players[1].team = allied_setup.players[0].team;
    Host allied(allied_setup);
    gc::NativeSnapshotChanges alliance; alliance.observer = *view->observer();
    alliance.observer->players[0].allies = {2}; alliance.observer->players[1].allies = {1};
    alliance.production = *view->production();
    for (auto& relation : alliance.production->nested_creation->relations)
        if ((relation.player == 1 && relation.other == 2) || (relation.player == 2 && relation.other == 1)) relation.enemy = false;
    must(allied.world->bind(gc::GalacticSnapshot::native_view(view, alliance), {}, executor, 0, 200));
    sequence = 0; must(allied.engine.before_service(*allied.world, allied.scripts, sequence, &executor));
    expect(allied.query("HUMANSPACE") == real(0) && allied.query("HUMANGROUND") == real(1),
        "foreign allied player uses enemy presence: its own fleet is excluded, a third player's landed force qualifies");

    changes.fleets = std::vector<gc::Fleet>{}; changes.control->planets.back().landed.clear();
    Host empty;
    must(empty.world->bind(gc::GalacticSnapshot::native_view(snapshot(0, generation), changes), {}, executor, 0, 200));
    sequence = 0; must(empty.engine.before_service(*empty.world, empty.scripts, sequence, &executor));
    expect(empty.query("DEFENDEDSPACE") == real(0) && empty.query("HUMANSPACE") == real(0)
        && empty.query("HUMANGROUND") == real(0), "owned planets without forces give zero, including planets with bases");

    auto observed = *view->observer();
    for (auto& planet : observed.planets) planet.target_owner = 2;
    gc::NativeSnapshotChanges apparent; apparent.observer = observed;
    Host observer;
    must(observer.world->bind(gc::GalacticSnapshot::native_view(view, apparent), {}, executor, 0, 200));
    sequence = 0; must(observer.engine.before_service(*observer.world, observer.scripts, sequence, &executor));
    expect(observer.query("HUMANSPACE") == real(1) / real(3)
        && observer.query("HUMANGROUND") == real(1) / real(3)
        && observer.query("DEFENDEDSPACE") == real(0), "selected target-owner facts override physical ownership; thirds retain binary64 division");
    expect(observer.query("Num_Enemy_Space_Territories") == real(1)
        && observer.query("Num_Enemy_Land_Territories") == real(1), "XML-form equations multiply the fraction by observed controlled holdings");
    apparent.observer->planets.erase(apparent.observer->planets.begin() + 1);
    Host missing;
    must(missing.world->bind(gc::GalacticSnapshot::native_view(view, apparent), {}, executor, 0, 200));
    expect(!missing.query("DEFENDEDSPACE") && !missing.query("HUMANSPACE"),
        "a failed ownership read anywhere leaves the aggregate unavailable, rather than a partial count");

    auto cached_setup = setup();
    cached_setup.cache_intervals = {{"TARGETPLAYERID", real(-1)}, {"ENEMYFORCE.HASSPACEFORCE", real(-1)}};
    Host cached(cached_setup);
    gc::NativeSnapshotChanges initial; initial.fleets = std::vector{self, human};
    must(cached.world->bind(gc::GalacticSnapshot::native_view(snapshot(1, generation), initial), {}, executor, 1, 200));
    expect(cached.query("HUMANSPACE") == real(1), "aggregate populates nested cached ownership and presence reads");
    const auto saved = must(cached.world->capture());
    gc::NativeSnapshotChanges removed; removed.fleets = std::vector<gc::Fleet>{};
    const auto later = gc::GalacticSnapshot::native_view(snapshot(2, generation), removed);
    must(cached.world->bind(later, {}, executor, 2, 200));
    Host cold(cached_setup); must(cold.world->bind(later, {}, executor, 2, 200)); must(cold.world->restore(saved));
    expect(cached.query("HUMANSPACE") == real(1) && cold.query("HUMANSPACE") == real(1),
        "aggregate respects remembered presence instead of bypassing it with physical fleet counts");
    expect(must(cached.world->capture()).components == must(cold.world->capture()).components,
        "warm and restored aggregate continuation retain identical observation bytes");
    return trace;
}

// Owner projection removes only rows the budget equations cannot consume. Check real active-head math,
// foreign evaluators, all status branches and the exact full/filtered values before the engine uses that view.
std::string budget_owner_projection(unsigned workers) {
    eawr::platform::ThreadWorkerAdapter executor(workers);
    Host host;
    const auto generation = std::make_shared<gc::EconomyInputGeneration>();
    must(host.world->bind(snapshot(0, generation), {}, executor, 0, 200));
    std::uint64_t sequence{}; must(host.engine.before_service(*host.world, host.scripts, sequence, &executor));
    std::string trace;
    using Build = ai::GalacticBudgetBuild;
    const std::array names{"BUDGET", "CATEGORY", "ACTIVE", "FOREIGNBUDGET", "FOREIGNCATEGORY", "FOREIGNACTIVE"};
    for (const auto owner : {gc::PlayerId{1}, gc::PlayerId{2}}) {
        ai::PlayerAi player; player.player = owner;
        auto context = host.world->goal_context(player, host.engine.target_of_object(10));
        context.enemy = owner == 1 ? 2U : 1U;
        for (const auto status : {Build::Status::unassigned, Build::Status::salvage, Build::Status::goal, Build::Status::finished}) {
            auto full = std::make_shared<ai::GalacticEconomyRuntime>(*ai::fresh_economy_runtime(setup().players));
            for (auto& budget : full->budgets) { budget.income = real(10); budget.categories[7] = {real(5), real(20)}; }
            full->build_tasks_complete = true;
            full->builds = {{10, 300, status, real(40), real(5), real(1), 1, gc::ProductionDomain::ground, 80},
                {20, 300, status, real(30), real(7), real(2), 2, gc::ProductionDomain::ground, 81},
                {11, 500, status, real(20), real(3), real(3), 3, gc::ProductionDomain::space, 82}};
            must(host.world->bind_economy_runtime(full));
            std::vector<std::optional<ai::Real>> before;
            for (const auto name : names) before.push_back(host.world->evaluate_read_only(host.engine, name, context));
            if (owner == 1 && status == Build::Status::goal)
                expect(before[2] == real(25) / real(10), "owner projection reference reaches the actual active-head budget branch");
            for (std::size_t i = 3; i < names.size(); ++i)
                expect(before[i] == real(0), "foreign budget forms are defined zero even when their real build row is published");
            auto filtered = std::make_shared<ai::GalacticEconomyRuntime>(*full);
            std::erase_if(filtered->builds, [owner](const auto& row) { return row.builder != owner; });
            must(host.world->bind_economy_runtime(filtered));
            for (std::size_t i = 0; i < names.size(); ++i) {
                const auto after = host.world->evaluate_read_only(host.engine, names[i], context);
                expect(after == before[i], "every budget equation keeps exactly the full-publication value after owner filtering");
                trace += after ? std::to_string(after->repr) : "none"; trace += ';';
            }
        }
    }
    return trace;
}


// Variable_Self.BudgetAllocation{Parameter_Category}: the category's income proportion of the evaluating player's own budget;
// a category the budget does not hold (or no category) reads zero, and another player's evaluator is unavailable. The
// force-production equations of the AOTCW AI (Allow_Blind_Space_Production) are built on it.
void budget_allocation_token() {
    eawr::platform::ThreadWorkerAdapter executor(1);
    Host host;
    const auto generation = std::make_shared<gc::EconomyInputGeneration>();
    must(host.world->bind(snapshot(0, generation), {}, executor, 0, 200));
    std::uint64_t sequence{}; must(host.engine.before_service(*host.world, host.scripts, sequence, &executor));
    ai::PlayerAi player; player.player = 1;
    auto context = host.world->goal_context(player, host.engine.target_of_object(10));
    context.enemy = 2U;
    for (const bool funded : {true, false}) {
        auto full = std::make_shared<ai::GalacticEconomyRuntime>(*ai::fresh_economy_runtime(setup().players));
        for (auto& budget : full->budgets) {
            budget.income = real(10);
            budget.categories[7] = {real(5), real(20), funded ? real(1) / real(4) : real(0)};
        }
        must(host.world->bind_economy_runtime(full));
        const auto read = [&](const char* name) { return host.world->evaluate_read_only(host.engine, name, context); };
        expect(read("ALLOC") == (funded ? real(1) / real(4) : real(0)), "the held category reads its income proportion");
        expect(read("ALLOCNONE") == real(0), "a category the budget does not hold reads zero");
        expect(read("ALLOCUNSET") == real(0), "no category parameter reads zero");
        expect(!read("FOREIGNALLOC"), "another player's evaluator is unavailable");
        expect(read("BLINDPRODUCTION") == (funded ? real(40) : real(0)), "an AOTCW-shaped force-production equation evaluates");
    }
}

// A mod can ask for another player's equations inside its own chain. The reader can be human and
// therefore have no native AI state; the query must still get its real active build budget.
void budget_query_reader() {
    eawr::platform::ThreadWorkerAdapter executor(1);
    Host host;
    const auto generation = std::make_shared<gc::EconomyInputGeneration>();
    must(host.world->bind(snapshot(0, generation, false, false, true, [](auto& production) {
        production.planets.back().queues[0] = {{300, 2, 84, whole(60), whole(2), whole(1)}};
        production.planets.back().queues[0].front().duration_frames = 60;
    }), {}, executor, 0, 200));
    std::uint64_t sequence{}; must(host.engine.before_service(*host.world, host.scripts, sequence, &executor));
    auto full = std::make_shared<ai::GalacticEconomyRuntime>(*ai::fresh_economy_runtime(setup().players));
    for (auto& budget : full->budgets) budget.income = real(10);
    full->build_tasks_complete = true;
    full->builds = {{20, 300, ai::GalacticBudgetBuild::Status::goal, real(40), real(5), real(1), 2, gc::ProductionDomain::ground, 84}};
    must(host.world->bind_economy_runtime(full));
    const auto expected = host.world->evaluate_read_only(host.engine, "ACTIVE", 2, host.engine.target_of_object(20));
    expect(expected == real(25) / real(10), "foreign evaluator reference reaches its own actual active build head");
    std::vector<gc::PlayerId> requested;
    host.world->bind_economy_supplier([&] {
        const auto reader = host.engine.build_budget_reader(); requested.push_back(reader);
        auto copy = std::make_shared<ai::GalacticEconomyRuntime>(*full);
        if (reader) std::erase_if(copy->builds, [reader](const auto& row) { return row.builder != reader; });
        return eawr::core::Result<std::shared_ptr<const ai::GalacticEconomyRuntime>>::success(std::move(copy));
    });
    {
        const ai::Engine::BuildBudgetReads caller(host.engine, 1);
        expect(host.world->evaluate_read_only(host.engine, "ACTIVE", 2, host.engine.target_of_object(20)) == expected,
            "an explicit human evaluator overrides the calling AI player's budget projection");
        expect(requested == std::vector<gc::PlayerId>{2} && host.engine.build_budget_reader() == 1,
            "the evaluator selects its own publication and restores the caller's reader scope");
        {
            const auto frozen = host.world->partitioned_reads();
            expect(requested == std::vector<gc::PlayerId>({2, 0}), "a mixed-player prepass requests all owners even inside a caller scope");
            expect(host.world->evaluate_read_only(host.engine, "ACTIVE", 2, host.engine.target_of_object(20)) == expected,
                "the mixed-player frozen publication retains the other evaluator's actual build budget");
        }
    }
    expect(host.engine.build_budget_reader() == 0, "the outer budget reader scope is restored");
    host.world->bind_economy_supplier({});
}

// WGEP-149: identity selection precedes admission and never falls through a tie.
std::string next_technology(unsigned workers) {
    eawr::platform::ThreadWorkerAdapter executor(workers);
    auto input = setup();
    auto& first = input.economy_types[4];
    first.advances_tech = 4; first.tech_level = 99; first.initially_locked = true;
    first.generic_price = {}; first.generic_seconds = {};
    const auto generation = std::make_shared<gc::EconomyInputGeneration>();
    std::string trace;
    const auto check = [&](const ai::GalacticPerceptionSetup& content,
        std::shared_ptr<const gc::GalacticSnapshot> view, ai::Real expected, std::string_view message) {
        Host host(content); must(host.world->bind(view, {}, executor, 0, 200));
        std::uint64_t sequence{}; must(host.engine.before_service(*host.world, host.scripts, sequence, &executor));
        expect(host.query("ADVANCE") == expected, std::string(message));
        Host restored(content); must(restored.world->bind(view, {}, executor, 0, 200));
        sequence = 0; must(restored.engine.before_service(*restored.world, restored.scripts, sequence, &executor));
        must(restored.world->restore(host.world->state()));
        expect(restored.query("ADVANCE") == expected, "restored first-match identity and target heads");
        trace += std::to_string(expected.repr) + ":" + must(host.world->state_hash()) + ";";
    };
    check(input, snapshot(0, generation), real(0), "unbuildable first match prevents usable later match");
    check(input, snapshot(0, generation, true, true), real(0), "queued later match cannot replace selected identity");
    check(input, snapshot(0, generation, false, true, true, [](auto& production) {
        auto& target = production.planets.back();
        // Retained heads still require bound offer metadata for population
        // reservations, even when locks and ownership prevent a new purchase.
        auto offer = target.offers.back(); offer.type = 500; offer.domain = gc::ProductionDomain::ground;
        target.offers.insert(std::lower_bound(target.offers.begin(), target.offers.end(), offer.type,
            [](const auto& row, auto type) { return row.type < type; }), offer);
        target.queues[0] = {{500, 1, 83, whole(60), whole(2), whole(1)}};
    }), real(1), "exact first match at ground head wins despite lock, price and target eligibility");
    std::swap(input.economy_types[4], input.economy_types[5]);
    check(input, snapshot(0, generation), real(1), "registration order beats ascending bound identity and ambiguity refusal");
    check(input, snapshot(0, generation, true, true), real(1), "exact space head on retained foreign target precedes admission");
    check(input, snapshot(0, generation, true, true, true, [](auto& production) {
        production.planets.back().queues[1].front().builder = 2;
    }), real(0), "another builder's head does not qualify");
    check(input, snapshot(0, generation, true, true, true, [](auto& production) {
        production.planets.back().queues[1].insert(production.planets.back().queues[1].begin(),
            {200, 1, 84, whole(60), whole(2), whole(1)});
    }), real(0), "exact identity in queue tail does not qualify");
    input.economy_types[4].affiliations = {"REBEL"};
    check(input, snapshot(0, generation), real(0), "faction filters identity before choosing the first match");
    input.economy_types[5].advances_tech = 5;
    check(input, snapshot(0, generation), real(0), "no exact next-level match is numeric zero");
    return trace;
}

// WGA-514: the asking AI (player 2) counts the human's (player 1) structures and bases through its own perception.
std::string observed_human_counts(unsigned workers) {
    eawr::platform::ThreadWorkerAdapter executor(workers);
    auto input = setup();
    input.players[0].ai = false; input.players[0].human = true;
    input.players[1].ai = true; input.players[1].human = false;
    Host host(input);
    const auto generation = std::make_shared<gc::EconomyInputGeneration>(); generation->income = {{10, whole(40)}, {11, whole(60)}, {20, whole(900)}};
    must(host.world->bind(snapshot(0, generation), {}, executor, 0, 200));
    std::uint64_t sequence{}; must(host.engine.before_service(*host.world, host.scripts, sequence, &executor));
    std::string trace;
    const auto check = [&](std::string_view name, ai::Real expected) {
        const auto value = host.world->evaluate(host.engine, name, 2, nullptr);
        expect(value == expected, std::string("human counts: ") + std::string(name));
        if (value) trace += std::to_string(value->repr) + ";";
    };
    check("HUMANCOUNT", real(5));      // four built and one queued space structure
    check("HUMANCOUNTDONE", real(4));  // complete-only drops the queue
    check("HUMANSTRUCT", real(1));     // two planets hold the type, requested count two
    check("HUMANNUMS", real(2)); check("HUMANHASG", real(1));
    check("COUNT", real(0));           // the asker's own planet is empty
    expect(!host.world->evaluate(host.engine, "HUMANMAINT", 2, nullptr), "WGA-299: another player's maintenance stays unavailable");
    return trace + must(host.world->state_hash());
}

// WGA-185: a fleet that skips combat is no presence, for a script exactly as for the AI.
void script_and_ai_agree_on_stealth(const eawr::campaign::GalacticObjectPerception& equations) {
    for (const bool skips : {false, true}) {
        const auto generation = std::make_shared<gc::EconomyInputGeneration>();
        gc::NativeSnapshotChanges changes;
        changes.fleets = std::vector<gc::Fleet>{{50, 1, 10, {{51, 500}}}};
        gc::CensusObject member; member.id = 51; member.original_type = member.current_type = 500; member.owner = 1;
        member.planet = 10; member.container = 50; member.combat_role = gc::ActorCombatRole::ordinary;
        member.abilities.present = true; member.abilities.combat_skip = skips;
        changes.actors = std::make_shared<const std::vector<gc::CensusObject>>(std::vector<gc::CensusObject>{member});
        const auto view = gc::GalacticSnapshot::native_view(snapshot(0, generation), changes);

        eawr::platform::ThreadWorkerAdapter executor(1);
        Host host;
        must(host.world->bind(view, {}, executor, 0, 200));
        must(host.world->bind_native_frontier(1, view, executor, 200));
        std::uint64_t sequence{}; must(host.engine.before_service(*host.world, host.scripts, sequence, &executor));
        const auto of_ai = host.query("DEFENDEDSPACE");

        const eawr::campaign::GalacticScriptWorld world(setup());
        const eawr::campaign::GalacticScriptView script{world, view};
        std::string why; std::uint64_t visited{};
        const auto of_script = equations.evaluate("Defended", 1, {}, *view, 0, why, visited, nullptr, nullptr, 30, nullptr, &script);
        // The token is the defended share of the owned planets: player 1 owns two, the fleet is at one.
        const auto expected = skips ? real(0) : real(1) / real(2);
        expect(of_ai == expected, "the AI counts a planet by its fleets that fight");
        expect(of_script == expected, "a script reads the AI's presence: " + why);
    }
}

// #6987: a malformed enum file costs the equations that need its names, never the load.
void perception_survives_a_malformed_enum() {
    const auto root = std::filesystem::temp_directory_path() / "eawr-galactic-perception-enum";
    std::filesystem::remove_all(root);
    const auto write = [&](std::string_view name, std::string_view text) {
        const auto file = root / "xml" / name;
        std::filesystem::create_directories(file.parent_path());
        std::ofstream(file) << text;
    };
    write("enum/gameobjectcategorytype.xml", "<Categories><Fighter>many</Fighter></Categories>");
    write("enum/gameobjectpropertiestype.xml", "<Properties><Shielded>0x2</Shielded></Properties>");
    write("ai/perceptualequations/category.xml",
        "<Equations><By_Category>Game.Age {Parameter_Category = GameObjectCategoryType[Fighter]}</By_Category></Equations>");
    write("ai/perceptualequations/property.xml",
        "<Equations><By_Property>Game.Age {Parameter_Property = GameObjectPropertiesType[Shielded]}</By_Property></Equations>");
    write("ai/perceptualequations/plain.xml", "<Equations><Plain>Game.Age</Plain></Equations>");
    eawr::vfs::MountSpec mount; mount.layer_id = "enum"; mount.data_root = root;
    const auto files = must(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const auto loaded = eawr::campaign::GalacticObjectPerception::load(files);
    expect(static_cast<bool>(loaded), "a malformed enum file does not refuse the perception equations");
    if (!loaded) return;
    const auto& notes = loaded.value()->notes();
    expect(std::count_if(notes.begin(), notes.end(), [](const std::string& note) {
        return note.starts_with("data/xml/enum/gameobjectcategorytype.xml: ");
    }) == 1, "the malformed enum file is named once");
    expect(loaded.value()->has_equation("Plain") && loaded.value()->has_equation("By_Property")
        && !loaded.value()->has_equation("By_Category") && notes.size() == 2,
        "only the equation file that needs the malformed names is skipped with it");
    std::filesystem::remove_all(root);
}

void galactic_find_player_passes() {
    namespace auth = eawr::script::authoritative;
    namespace ga = foc::galactic_ai;
    const eawr::sim::InlineExecutor executor;
    Host host;
    host.host->setup.faction_names = {"EMPIRE", "REBEL", "PIRATES", "NOBODY"};
    for (const bool freestore : {false, true}) {
        const std::string path = freestore ? "Data/Scripts/FreeStore/Lookup.lua" : "Data/Scripts/AI/Plans/Lookup.lua";
        auth::ModuleManifest modules;
        std::string source = R"(
function Base_Definitions() end
function main()
    if Find_Player("Nobody") == nil then print("absent") end
    coroutine.yield(true)
    if Find_Player("MissingSide") == nil then print("after error") end
    coroutine.yield(true)
    print("unexpected resume")
end
)";
        if (!freestore) source += "Create_Thread('main')";
        must(modules.add(path, std::move(source)));
        auth::SessionConfig config;
        config.galactic_clock = true;
        config.retire_on_lua_error = false;
        config.preserve_output_on_lua_error = true;
        auto scripts = must(auth::ScriptScheduler::create(config, std::move(modules)));
        std::vector<eawr::core::Diagnostic> errors;
        foc::detail::register_plan_bindings(scripts, host.host, errors);
        expect(errors.empty(), "galactic plan bindings register");
        must(scripts.create_instance(1, path));
        if (freestore) must(ga::attach_freestore(scripts, {1, 1}, true));

        const auto absent = must(scripts.service(executor));
        expect(absent.diagnostics.empty() && absent.removed_instances.empty()
            && absent.log.size() == 1 && absent.log.front().message == "absent",
            path + " a defined faction without a player answers nil silently");
        const auto unknown = must(scripts.service(executor));
        expect(unknown.diagnostics.size() == 1 && unknown.diagnostics.front().code == auth::codes::invalid_request
            && unknown.diagnostics.front().message == "Find_Player -- unknown faction MissingSide.",
            path + " reports the unknown faction once");
        expect(unknown.log.size() == 1 && unknown.log.front().message == "after error"
            && unknown.exited_instances == std::vector<std::uint64_t>{1},
            path + " finishes the current pass before exiting");
        const auto next = must(scripts.service(executor));
        expect(next.log.empty() && next.diagnostics.empty(), path + " never resumes after the error");
    }
}

// GOL-17: a script's lookup is the AI's own read, from a private store.
void script_world_lookups() {
    const auto root = std::filesystem::temp_directory_path() / "eawr-galactic-script-world";
    const auto file = root / "xml" / "ai" / "perceptualequations" / "script.xml";
    std::filesystem::create_directories(file.parent_path());
    { std::ofstream out(file); out << "<Equations><Yards>Variable_Self.StructureCount {Parameter_Type=\"TYPE100\",Parameter_Type=\"TYPE200\"}</Yards>"
        "<Nested>Function_Yards.Evaluate + Variable_Self.PlanetsControlledUnnormalized</Nested>"
        "<Defended>Variable_Self.SpaceDefendedPlanets</Defended>"
        "<Hinted>Variable_Target.StoryTrigger {Parameter_Trigger=\"X\"}</Hinted>"
        "<Share>Variable_Self.BudgetAllocation {Parameter_Category=7}</Share>"
        "<One>Variable_Self.StructureCount {Parameter_Type=\"TYPE100\"}</One>"
        "<Repeated>Function_Yards.Evaluate + Function_Yards.Evaluate + Function_One.Evaluate + Variable_Self.StructureCount "
        "{Parameter_Type=\"TYPE100\",Parameter_Type=\"TYPE200\"}</Repeated></Equations>"; }
    eawr::vfs::MountSpec mount; mount.layer_id = "script"; mount.data_root = root;
    const auto files = must(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const auto equations = must(eawr::campaign::GalacticObjectPerception::load(files));
    const eawr::campaign::GalacticScriptWorld world(setup());
    const auto view = snapshot(0, std::make_shared<gc::EconomyInputGeneration>());
    const eawr::campaign::GalacticScriptView script{world, view};
    std::string why; std::uint64_t visited{};
    const auto ask = [&](std::string_view name, std::optional<gc::PlanetId> at) {
        why.clear();
        return equations->evaluate(name, 1, at, *view, 0, why, visited, nullptr, nullptr, 30, nullptr, &script);
    };
    expect(ask("Yards", {}) == real(5), "script StructureCount is the AI's value");
    expect(ask("Nested", {}) == real(7), "a script's nested function reads through the same view");
    // IB2: a lookup an evaluation repeats, in itself or in a function, answers as before and is paid for once; other bindings are
    // another lookup.
    const auto one = ask("One", {});
    const auto paid_one = visited;
    const auto repeated = ask("Repeated", {});
    expect(one && one != real(5) && repeated == real(5) + real(5) + *one + real(5),
        "repeated lookups answer as each asked alone");
    expect(visited - paid_one == 2 * view->planets().size(), "each distinct lookup of an evaluation is charged once");
    expect(!ask("Hinted", 10U) && !why.empty(), "story flags belong to a campaign's store and stay unavailable");
    script_and_ai_agree_on_stealth(*equations);
    expect(!ask("Share", {}), "GA-24 without the AI's budgets BudgetAllocation is unavailable");
    struct Reader final : eawr::campaign::GalacticScriptWorld::BudgetReader {
        std::optional<eawr::campaign::GalacticScriptWorld::Budgets> held;
        [[nodiscard]] std::optional<eawr::campaign::GalacticScriptWorld::Budgets> read() const override { return held; }
    };
    const auto reader = std::make_shared<Reader>();
    auto& held = reader->held;
    world.use_budgets(reader, {1, 2});
    expect(!ask("Share", {}), "GA-24 a reader without an answer leaves BudgetAllocation unavailable");
    held.emplace();
    expect(ask("Share", {}) == real(0), "GA-24 a category the budget does not hold reads zero");
    (*held)[1].categories[7].share = whole(1);
    expect(ask("Share", {}) == real(1) && ask("Yards", {}) == real(5),
        "GA-24 a script reads the budget as it is now, on the same completed world");
}

std::string contracts(unsigned workers) {
    eawr::platform::ThreadWorkerAdapter executor(workers); Host host;
    auto generation = std::make_shared<gc::EconomyInputGeneration>(); generation->income = {{10, whole(40)}, {11, whole(60)}, {20, whole(900)}};
    must(host.world->bind(snapshot(0, generation), {}, executor, 0, 200));
    std::uint64_t sequence{}; must(host.engine.before_service(*host.world, host.scripts, sequence, &executor));
    const auto frozen_hash = must(host.world->state_hash());
    expect(host.world->evaluate_with_timeline(host.engine, "NESTEDTIMELINE", 1, host.engine.target_of_object(10), 4) == real(4)
        && must(host.world->state_hash()) == frozen_hash, "nested copied child timeline overrides parent without publishing state");
    host.world->bind_timeline_reader([] { return eawr::core::Result<int>::success(3); });
    expect(host.query("NESTEDTIMELINE") == real(3), "live mode reader propagates through nested equation");
    host.world->bind_timeline_reader({});
    expect(host.world->evaluate_read_only(host.engine, "MAXG", 1, host.engine.target_of_object(10)) == ai::parse_real("0.5").value()
        && host.world->evaluate_read_only(host.engine, "COUNT", 1, host.engine.target_of_object(10)) == real(5)
        && must(host.world->state_hash()) == frozen_hash, "read-only nested economy reads preserve parent native state and revision");
    const auto check = [&](std::string_view name, ai::Real expected) { expect(host.query(name) == expected, std::string(name)); };
    check("CONTROL", real(2) / real(3)); check("CONTROLRAW", real(2)); check("ENEMYCONTROL", real(1) / real(3)); check("HUMANCONTROL", real(1));
    check("MAXG", ai::parse_real("0.5").value()); check("MAXS", ai::parse_real("0.5").value());
    // WGA-504: owned planets 10 (ground 5, station 5) and 11 (ground 6, station 3), both levels normalized by 5.
    check("AVGG", (real(1) + real(6) / real(5)) / real(2)); check("AVGS", (real(1) + real(3) / real(5)) / real(2));
    check("MAXGRAW", real(5)); check("MAXSRAW", real(5));
    // WGA-504: the self maxima are the highest current owned level, raw or normalized.
    check("SELFMAXGRAW", real(6)); check("SELFMAXSRAW", real(5)); check("SELFMAXG", real(6) / real(5)); check("SELFMAXS", real(1));
    check("NUMG", real(1)); check("NUMS", real(2)); check("HASG", real(1)); check("HASS", real(0));
    check("COUNT", real(5)); check("COUNTQ", real(3)); check("COUNTDONE", real(1)); check("STRUCT", real(1));
    check("COUNTFLAG0", real(2)); check("COUNTFLAGHALF", real(2)); check("COUNTFLAG2", real(2)); check("UNITFRACTION", real(1));
    check("HEAD", real(1)); check("HEAD0", real(1)); check("HEADHALF", real(1)); check("HEAD2", real(1)); check("TAIL", real(0)); check("DONE", real(0));
    check("UNIT", real(1)); check("UNITQ", real(1)); check("UNIT0", real(1)); check("UNITHALF", real(0)); check("UNIT1", real(0)); check("UNITDONE", real(0)); check("EMPTYCOUNT", real(1));
    check("TECH", real(1)); check("UNLOCK", real(1)); check("ADVANCE", real(1));
    const auto maintenance = ai::parse_real("0.375").value();
    check("RAWMAINT", maintenance); check("GROSS", real(100)); check("MAINT", maintenance / real(100)); check("NET", real(100) - maintenance);
    check("SPACE", real(48)); check("GROUND", real(42)); check("MASK", real(8));
    expect(!host.query("BUDGET") && !host.query("TIMELINE") && !host.query("UNKNOWN"), "named missing-input refusals");
    check("FOREIGN", real(0)); // WGA-514: the enemy's planet holds no structure
    auto runtime = std::make_shared<ai::GalacticEconomyRuntime>(*ai::fresh_economy_runtime(setup().players));
    must(host.world->bind_economy_runtime(runtime)); check("TIMELINE", real(0)); check("BUDGET", real(60) / real(100)); check("ACTIVE", real(0));
    runtime = std::make_shared<ai::GalacticEconomyRuntime>(*runtime); runtime->budgets[0].income = real(10);
    runtime->budgets[0].categories[7] = {real(5), real(20)};
    runtime->builds = {{10, 300, ai::GalacticBudgetBuild::Status::goal, real(40), real(5), real(1), 1, gc::ProductionDomain::ground, 80}};
    must(host.world->bind_economy_runtime(runtime)); check("BUDGET", real(60) / real(120)); check("CATEGORY", real(2)); check("ACTIVE", real(25) / real(10));
    auto wrong_builder = std::make_shared<ai::GalacticEconomyRuntime>(*runtime); wrong_builder->builds.front().builder = 2;
    must(host.world->bind_economy_runtime(wrong_builder)); check("ACTIVE", real(0));
    auto wrong_build = std::make_shared<ai::GalacticEconomyRuntime>(*runtime); wrong_build->builds.front().build = 81;
    must(host.world->bind_economy_runtime(wrong_build)); check("ACTIVE", real(0));
    must(host.world->bind_economy_runtime(runtime));
    std::uint32_t supplier_calls{};
    host.world->bind_economy_supplier([&]() {
        ++supplier_calls;
        return eawr::core::Result<std::shared_ptr<const ai::GalacticEconomyRuntime>>::success(runtime);
    });
    check("BUDGET", real(60) / real(120));
    expect(host.world->evaluate_read_only(host.engine, "CATEGORY", 1, host.engine.target_of_object(10)) == real(2)
        && supplier_calls == 2, "ordinary and read-only refresh copied funding outside cache lock");
    host.world->bind_economy_supplier({});
    const auto state = host.world->state();
    Host restored; must(restored.world->bind(snapshot(0, generation), {}, executor, 0, 200));
    sequence = 0; must(restored.engine.before_service(*restored.world, restored.scripts, sequence, &executor));
    must(restored.world->restore(state)); must(restored.world->bind_economy_runtime(runtime));
    expect(restored.query("ACTIVE") == host.query("ACTIVE") && restored.query("MAXG") == host.query("MAXG"), "restored observer context and runtime copy agree");
    const auto previous_input = host.world->copy_input();
    const auto previous_native = must(host.world->capture());
    must(host.world->bind(snapshot(1, generation), {}, executor, 1, 200));
    expect(host.world->work().economy_rebuilds == 0 && host.world->work().economy_objects == 0, "quiet completed tick reuses census without sweep");
    expect(host.world->work().prepared_planets == 0 && host.world->work().prepared_objects == 0
        && host.world->work().producer_offers == 0,
        "qualified clock-only bind reuses physical rows and producer admission");
    expect(host.world->completed_tick() == 1 && host.world->view()->tick == 1
        && host.world->copy_input()->clocks.synchronization == 1
        && previous_input->clocks.synchronization == 0,
        "reused physical publication advances clocks without changing retained inputs");
    expect(must(host.world->capture()).components == previous_native.components,
        "clock-only binding leaves canonical perception state unchanged");
    auto other_publisher = std::make_shared<gc::EconomyInputGeneration>(*generation);
    must(host.world->bind(snapshot(1, other_publisher), {}, executor, 1, 200));
    expect(host.world->work().prepared_objects != 0,
        "equal generation numbers from a different publisher rebuild physical rows");
    expect(!host.query("BUDGET") && !host.query("TIMELINE"), "stale runtime publication refuses");
    auto changed = std::make_shared<gc::EconomyInputGeneration>(*generation); ++changed->census;
    must(host.world->bind(snapshot(2, changed, false, true), {}, executor, 2, 200)); check("ADVANCE", real(0));
    expect(host.world->work().economy_rebuilds == 1, "dirty census rebuilds once");
    changed = std::make_shared<gc::EconomyInputGeneration>(*changed); ++changed->census;
    must(host.world->bind(snapshot(3, changed, true, true), {}, executor, 3, 200)); check("ADVANCE", real(1));
    changed = std::make_shared<gc::EconomyInputGeneration>(*changed); ++changed->census;
    must(host.world->bind(snapshot(4, changed, false, false, false), {}, executor, 4, 200));
    check("CONTROL", real(0)); check("CONTROLRAW", real(0)); check("ENEMYCONTROL", real(1));
    check("MAXG", real(0)); check("MAXS", real(0)); check("GROSS", real(0)); check("MAINT", real(0));
    check("AVGG", real(0)); check("AVGS", real(0)); check("SELFMAXGRAW", real(0)); check("SELFMAXS", real(0));
    ai::GalacticFunding funding; must(funding.initialize(1, {}, whole(100)));
    expect(funding.state().at(1).last_service_income == Fixed{} && funding.state().timeline == 0, "fresh native retained zeros");
    const auto revision = funding.state_revision(); must(funding.set_timeline(3));
    must(funding.notify(gc::GalacticSession::CreditNotification{gc::GalacticSession::CreditNotification::Kind::fiscal, 1, whole(100), whole(40), whole(2)}));
    expect(funding.state_revision() > revision && funding.state().at(1).last_service_income == whole(20), "every native retained write advances revision");
    const auto bytes = must(foc::galactic_ai::encode_funding_state(funding.state()));
    ai::GalacticFunding loaded; must(loaded.restore(must(foc::galactic_ai::decode_funding_state(bytes))));
    expect(loaded.state() == funding.state() && must(foc::galactic_ai::encode_funding_state(loaded.state())) == bytes, "funding v4 exact saved rate and timeline");
    auto invalid = loaded.state(); invalid.timeline = -1; expect(!loaded.restore(invalid), "out of range retained timeline rejected atomically");
    ai::GalacticFunding empty; must(empty.set_timeline(2));
    const auto empty_bytes = must(foc::galactic_ai::encode_funding_state(empty.state()));
    const auto empty_saved = must(foc::galactic_ai::decode_funding_state(empty_bytes));
    expect(empty_saved.empty() && empty_saved.timeline == 2 && empty_saved.constructor_income == Fixed{}, "empty pre-manager save retains explicit scalar and constructor rate");
    auto old_version = bytes;
    // Funding domain is length-prefixed, followed by its explicit four-byte version.
    const auto version_at = std::size_t{4} + std::string_view("eawr-galactic-ai-funding").size(); old_version[version_at] = 2;
    expect(!foc::galactic_ai::decode_funding_state(old_version), "old funding format has no compatibility reader");
    return std::to_string(host.query("SPACE")->repr) + ":" + std::to_string(host.query("RAWMAINT")->repr)
        + ":" + std::to_string(host.query("ADVANCE")->repr) + ":" + eawr::core::sha256_hex(bytes);
}
// The original resolver, kept here as the independent oracle for the name index.
std::optional<std::vector<eawr::sim::tactical::TypeId>> reference_selected_types(const std::vector<foc::AiType>& types,
    const std::vector<ai::Binding>& bindings) {
    std::vector<eawr::sim::tactical::TypeId> out;
    for (const auto& binding : bindings) if (binding.parameter == "PARAMETER_TYPE") {
        const auto* text = std::get_if<std::string>(&binding.value); if (!text) return {};
        const auto name = ai::upper_case(*text);
        const auto at = std::find_if(types.begin(), types.end(), [&](const auto& row) { return ai::upper_case(row.name) == name; });
        out.push_back(at == types.end() ? 0 : at->type_id);
    }
    if (out.empty()) return {};
    return out;
}

void type_name_index() {
    std::vector<foc::AiType> types;
    for (const auto& [id, name] : std::vector<std::pair<std::uint32_t, std::string>>{{100, "Alpha"}, {150, "ALPHA"}, {200, "beta"},
        {250, "Beta"}, {300, ""}, {400, "Gamma_Ship"}, {500, "alpha"}}) { foc::AiType row; row.type_id = id; row.name = name; types.push_back(row); }
    const ai::GalacticTypeNames indexed(types);
    const auto type = [](std::string name) { return ai::Binding{"PARAMETER_TYPE", std::move(name)}; };
    const std::vector<std::vector<ai::Binding>> cases{
        {}, {type("Alpha")}, {type("alpha")}, {type("ALPHA")}, {type("Beta")}, {type("BETA")}, {type("")}, {type("Missing")},
        {type("Gamma_Ship")}, {type("gamma_ship")}, {type("Gamma_Shi")}, {type("Gamma_Ship ")},
        {type("Alpha"), type("Alpha")}, {type("Missing"), type("Beta"), type("Missing"), type("Alpha"), type("Beta")},
        {{"PARAMETER_COUNT", real(2)}, type("Beta"), {"PARAMETER_LEVEL", real(1)}, type("Gamma_Ship"), {"PARAMETER_COUNT", real(3)}},
        {{"PARAMETER_COUNT", real(2)}}, {type("Alpha"), {"PARAMETER_TYPE", real(1)}}, {{"PARAMETER_TYPE", real(1)}, type("Alpha")},
        {{"PARAMETER_TYPE_", std::string("Alpha")}}, {{"parameter_type", std::string("Alpha")}}};
    for (const auto& bindings : cases) {
        const auto want = reference_selected_types(types, bindings);
        expect(ai::selected_type_ids(indexed, bindings) == want, "name index equals the original setup-type scan");
    }
    // First insertion wins for names colliding after upper-casing: the lowest type ID.
    expect(ai::selected_type_ids(indexed, {type("alpha")}) == std::vector<eawr::sim::tactical::TypeId>{100}, "case collision keeps the lowest type ID");
    expect(ai::selected_type_ids(indexed, {type("beta")}) == std::vector<eawr::sim::tactical::TypeId>{200}, "second collision keeps the lowest type ID");
    expect((ai::selected_type_ids(indexed, {type("Missing"), type("Alpha"), type("Missing")})
        == std::vector<eawr::sim::tactical::TypeId>{0, 100, 0}), "unknown names stay zero in place and duplicates are kept");
    expect(ai::selected_type_ids(indexed, {type("")}) == std::vector<eawr::sim::tactical::TypeId>{300}, "an empty name resolves like the scan");
    expect(!ai::selected_type_ids(indexed, {{"PARAMETER_COUNT", real(1)}}) && !ai::selected_type_ids(ai::GalacticTypeNames{}, {}), "no type binding is nullopt");
    expect(ai::GalacticTypeNames{}.find("ALPHA") == 0, "an empty index finds nothing");
}
void generations(unsigned workers) {
    auto galaxy = must(gc::GalacticSession::create(gc::synthetic_galaxy({42, 4, 2, 1, 1, true, false})));
    eawr::platform::ThreadWorkerAdapter executor(workers); must(galaxy.step(executor)); // consume genuine initial dirty publication
    const auto first = galaxy.snapshot()->economy_input_generation();
    must(galaxy.step(executor));
    expect(galaxy.snapshot()->economy_input_generation() == first, "session quiet tick retains derived generation");
    const auto census = first->census;
    const auto command = galactic_test::owner(galaxy.completed_tick(), {1}, 1, galaxy.setup().planets.front().id, 2);
    must(galaxy.submit(command)); must(galaxy.step(executor));
    expect(galaxy.snapshot()->economy_input_generation() != first, "real owner write changes derived generation");
    expect(first->census == census, "old snapshot generation remains immutable");
    Host live;
    live.world->enable_live_deltas(300, std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers));
    auto generation = std::make_shared<gc::EconomyInputGeneration>();
    must(live.world->bind(snapshot(1, generation, false, false, true, {}, true), {}, executor, 1, 200));
    const auto retained_view = live.world->view();
    const auto retained_input = live.world->copy_input();
    const auto retained_native = must(live.world->capture());
    auto changed = std::make_shared<gc::EconomyInputGeneration>(*generation); ++changed->census; ++changed->accounts;
    const auto current = snapshot(2, changed, false, false, true, {}, true);
    must(live.world->bind(current, {}, executor, 2, 200));
    Host atomic; must(atomic.world->bind(current, {}, executor, 2, 200));
    expect(live.world->work().prepared_objects == 0 && live.world->work().prepared_planets == 0,
        "motion-only generation publishes live deltas without rebuilding perception rows");
    for (const auto id : {50U, 51U, 52U, 53U, 54U}) {
        const auto* actual = live.world->view()->find(id); const auto* expected = atomic.world->view()->find(id);
        expect(actual && expected && actual->position == expected->position && actual->position.x == whole(2),
            "fleet, members and nested payload motion match atomic current-world view");
        expect(retained_view->find(id)->position.x == whole(1), "prior motion publication remains immutable");
    }
    expect(retained_input->clocks.synchronization == 1 && live.world->copy_input()->clocks.synchronization == 2
        && must(live.world->capture()).components == retained_native.components,
        "motion deltas advance clocks without altering saved perception caches");
    must(live.world->bind(current, {}, executor, 2, 200, true));
    expect(live.world->work().prepared_objects != 0, "an inclusive perception deadline admits the atomic row refresh");
}
std::string game_root() {
    auto root = eawr::testing::game_root(eawr::testing::EmptyEnvironment::present);
    if (!root) throw std::runtime_error("installed economy contracts require game root");
    return std::move(*root);
}
std::string read(const eawr::vfs::Vfs& filesystem, std::string_view path) {
    const auto bytes = must(filesystem.open(path)); std::string text(bytes.size(), '\0');
    if (!text.empty()) { std::memcpy(text.data(), bytes.data(), text.size()); }
    return text;
}
// #2971: a partitioned phase that queries perception (the usability phase, a
// partitioned Lua service) opens partitioned_reads() first. The owner refreshes
// the copied economy input once; no partition calls the supplier, which reads
// owner caches that are not thread-safe.
std::string partitioned_supplier(unsigned workers) {
    eawr::platform::ThreadWorkerAdapter executor(workers); Host host;
    auto generation = std::make_shared<gc::EconomyInputGeneration>(); generation->income = {{10, whole(40)}, {11, whole(60)}, {20, whole(900)}};
    must(host.world->bind(snapshot(0, generation), {}, executor, 0, 200));
    std::uint64_t sequence{}; must(host.engine.before_service(*host.world, host.scripts, sequence, &executor));
    auto runtime = std::make_shared<ai::GalacticEconomyRuntime>(*ai::fresh_economy_runtime(setup().players));
    runtime->budgets[0].income = real(10); runtime->budgets[0].categories[7] = {real(5), real(20)};
    runtime->builds = {{10, 300, ai::GalacticBudgetBuild::Status::goal, real(40), real(5), real(1), 1, gc::ProductionDomain::ground, 80}};
    const auto owner = std::this_thread::get_id();
    std::atomic<std::uint32_t> calls{}, foreign{};
    host.world->bind_economy_supplier([&] {
        ++calls; if (std::this_thread::get_id() != owner) ++foreign;
        // A fresh publication per call, as the stock selector fixture's supplier makes.
        return eawr::core::Result<std::shared_ptr<const ai::GalacticEconomyRuntime>>::success(
            std::make_shared<const ai::GalacticEconomyRuntime>(*runtime));
    });
    std::vector<std::optional<ai::Real>> values(eawr::sim::tick_partition_count);
    {
        const auto reads = host.world->partitioned_reads();
        must(executor.execute_phase("test-partitioned-perception", values.size(), [&](std::size_t partition) {
            values[partition] = host.world->evaluate(host.engine, "CATEGORY", 1, host.engine.target_of_object(10));
        }));
    }
    expect(calls == 1 && foreign == 0, "the owner refreshes the copied economy input once; no partition calls the supplier");
    expect(std::all_of(values.begin(), values.end(), [](const auto& value) { return value == real(2); }),
        "every partition reads the copied category budget");
    expect(host.query("CATEGORY") == real(2) && calls == 2, "a closed scope restores per-query refresh");
    host.world->bind_economy_supplier({});
    return std::to_string(values.front().value_or(ai::Real{}).repr) + ":" + must(host.world->state_hash());
}
// #2971: a fan-out that queries perception without partitioned_reads() (battle
// child scripts querying their galactic parent) still never runs the supplier
// on two threads at once.
std::string unguarded_supplier(unsigned workers) {
    eawr::platform::ThreadWorkerAdapter executor(workers); Host host;
    auto generation = std::make_shared<gc::EconomyInputGeneration>(); generation->income = {{10, whole(40)}, {11, whole(60)}, {20, whole(900)}};
    must(host.world->bind(snapshot(0, generation), {}, executor, 0, 200));
    std::uint64_t sequence{}; must(host.engine.before_service(*host.world, host.scripts, sequence, &executor));
    auto runtime = std::make_shared<ai::GalacticEconomyRuntime>(*ai::fresh_economy_runtime(setup().players));
    runtime->budgets[0].income = real(10); runtime->budgets[0].categories[7] = {real(5), real(20)};
    runtime->builds = {{10, 300, ai::GalacticBudgetBuild::Status::goal, real(40), real(5), real(1), 1, gc::ProductionDomain::ground, 80}};
    std::atomic<std::uint32_t> inside{}, overlaps{}, calls{};
    host.world->bind_economy_supplier([&] {
        ++calls;
        if (inside.fetch_add(1) != 0) ++overlaps;
        // Hold the call open long enough for an unserialised second worker to enter.
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(500);
        while (overlaps.load() == 0 && std::chrono::steady_clock::now() < until) std::this_thread::yield();
        inside.fetch_sub(1);
        return eawr::core::Result<std::shared_ptr<const ai::GalacticEconomyRuntime>>::success(
            std::make_shared<const ai::GalacticEconomyRuntime>(*runtime));
    });
    std::vector<std::optional<ai::Real>> values(eawr::sim::tick_partition_count);
    must(executor.execute_phase("test-unguarded-perception", values.size(), [&](std::size_t partition) {
        values[partition] = host.world->evaluate(host.engine, "CATEGORY", 1, host.engine.target_of_object(10));
    }));
    host.world->bind_economy_supplier({});
    expect(overlaps == 0 && calls == values.size(), "unguarded partitioned queries take turns in the supplier");
    expect(std::all_of(values.begin(), values.end(), [](const auto& value) { return value == real(2); }),
        "unguarded partitioned queries read the supplied category budget");
    return std::to_string(values.front().value_or(ai::Real{}).repr) + ":" + must(host.world->state_hash());
}
std::string aggregate_restore_observations(unsigned workers) {
    eawr::platform::ThreadWorkerAdapter executor(workers);
    auto inputs = setup(); inputs.cache_intervals = {{"TARGETPLAYERID", real(0)}};
    const auto generation = std::make_shared<gc::EconomyInputGeneration>();
    Host continuous(inputs);
    must(continuous.world->bind(snapshot(1, generation), {}, executor, 1, 200));
    expect(continuous.query("CONTROLRAW") == real(2), "ordinary aggregate reads the owned planet count");
    const auto saved = must(continuous.world->capture());
    expect(continuous.query("CONTROLRAW") == real(2) && must(continuous.world->capture()).components == saved.components,
        "aggregate memo reuses one frame's already published observations");
    const auto current = snapshot(2, generation);
    must(continuous.world->bind(current, {}, executor, 2, 200));
    Host restored(inputs);
    must(restored.world->bind(current, {}, executor, 2, 200));
    must(restored.world->restore(saved));
    expect(continuous.query("CONTROLRAW") == restored.query("CONTROLRAW"), "warm and restored aggregate values agree");
    const auto expected = must(continuous.world->capture());
    expect(expected.components == must(restored.world->capture()).components,
        "warm aggregate and cold restore publish identical next-frame native observations");
    const auto state = continuous.world->state();
    expect(state.cache.size() == 3 && std::all_of(state.cache.begin(), state.cache.end(), [](const auto& row) {
        return row.key.tokens == std::vector<std::string>{"VARIABLE_TARGET", "TARGETPLAYERID"} && row.frame == 2;
    }), "zero-interval ownership reads publish this frame even on unchanged physical input");
    expect(std::all_of(state.visibility.begin(), state.visibility.end(), [](const auto& row) { return row.last_observed == 2; }),
        "aggregate continuation retains the same visibility observation ages after restore");
    expect(continuous.world->work().economy_rebuilds == 0, "per-frame observations do not rebuild the quiet economy projection");
    expect(continuous.query("CONTROLRAW") == real(2) && must(continuous.world->capture()).components == expected.components,
        "same-frame reuse leaves native observation bytes unchanged");
    return must(continuous.world->state_hash());
}
void cached_bases(unsigned workers) {
    eawr::platform::ThreadWorkerAdapter executor(workers);
    auto inputs = setup(); inputs.cache_intervals = {{"GROUNDBASELEVEL", real(1)}, {"MAXGROUNDBASELEVEL", real(-1)}};
    Host host(std::move(inputs)); auto generation = std::make_shared<gc::EconomyInputGeneration>();
    must(host.world->bind(snapshot(1, generation), {}, executor, 1, 200));
    std::uint64_t sequence{}; must(host.engine.before_service(*host.world, host.scripts, sequence, &executor));
    auto retained = host.world->state();
    retained.cache.push_back({{1, 2, 2, 10, {"VARIABLE_TARGET", "GROUNDBASELEVEL"}, {}}, real(0), real(1), 1});
    must(host.world->restore(std::move(retained)));
    expect(host.query("MAXG") == real(0), "maxed aggregate consumes retained target level rather than raw census");
    must(host.world->bind(snapshot(31, generation), {}, executor, 31, 200));
    expect(host.query("MAXG") == real(0), "target cache equality at expiry remains retained through aggregate memo");
    const auto child_timeline = std::make_shared<const eawr::campaign::ModeTimelineSnapshot>(
        eawr::campaign::ModeTimelineSnapshot{{eawr::campaign::SessionMode::battle, 900}, 31, 4});
    const ai::GalacticParentContext child_context{&host.engine, host.world.get(), 10, true, child_timeline, {}};
    const ai::GalacticParentContext value_context{&host.engine, host.world.get(), 10, true, {}, 4};
    const auto positive_bytes = must(host.world->capture());
    expect(ai::evaluate_in_galactic_context(child_context, "TIMELINEBASES", 1) == real(4)
        && ai::evaluate_in_galactic_context(value_context, "TIMELINEBASES", 1) == real(4)
        && must(host.world->capture()).components == positive_bytes.components,
        "positive cache equality under nested child override keeps exact parent bytes");
    must(host.world->bind(snapshot(32, generation), {}, executor, 32, 200));
    const auto parent = must(host.world->state_hash());
    const auto expired_bytes = must(host.world->capture());
    expect(ai::evaluate_in_galactic_context(child_context, "TIMELINEBASES", 1) == ai::parse_real("4.5").value()
        && ai::evaluate_in_galactic_context(value_context, "TIMELINEBASES", 1) == ai::parse_real("4.5").value()
        && must(host.world->capture()).components == expired_bytes.components,
        "expired cache computes under nested child override without publishing parent bytes");
    expect(host.world->evaluate_read_only(host.engine, "MAXG", 1, host.engine.target_of_object(10)) == ai::parse_real("0.5").value()
        && must(host.world->state_hash()) == parent, "expired nested base read computes without parent publication");
    expect(host.query("MAXG") == ai::parse_real("0.5").value(), "positive visible target deadline expires aggregate memo on quiet input");
    expect(host.world->work().economy_rebuilds == 0, "cache deadline refresh never rebuilds quiet census");
}

void installed() {
    namespace cp = eawr::campaign;
    namespace ga = foc::galactic_ai;
    const auto root = std::filesystem::path(game_root()); std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(must(eawr::vfs::resolve_manifest_mount(id, root / folder / "Data")).mount);
    const auto filesystem = must(eawr::vfs::Vfs::mount(mounts));
    const auto loaded = must(eawr::data::load_catalog(filesystem, eawr::data::Profile::foc));
    const auto data = must(eawr::data::galactic::load_galactic_data(filesystem, loaded.catalog));
    const auto types = eawr::units::galactic_type_table(loaded.catalog);
    cp::CampaignSetupOptions options; options.seed = 42;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1); options.players.push_back({{id, id, 0}, faction.name, true});
        const bool human = faction.name == "Rebel"; if (human) options.solo_reference_human = id;
        if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id, human ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, human ? id : 0});
    }
    std::vector<std::string> names; for (const auto& type : types.types) names.push_back(type.name); std::sort(names.begin(), names.end());
    for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
    const auto planned = must(cp::plan_live_campaign_setup(filesystem, data, types, "Sandbox_Equal_Footing_Empire", options, "Normal_Default"));
    const auto services = must(cp::prepare_live_campaign_services(filesystem, loaded.catalog, data, types, planned, "Normal_Default"));
    const auto content = must(cp::prepare_ai_selection_content(filesystem, loaded.catalog, data, types, planned));
    const auto prepared = must(cp::prepare_ai_perception_content(filesystem, data, planned, *content, "Normal"));
    // WGA-520: a campaign whose planets carry no income still prepares, and BaseIncome reads 0.
    auto unpaid = data;
    for (auto& planet : unpaid.planets) planet.planet_credit_value = eawr::sim::math::Fixed{};
    const auto zero = must(cp::prepare_ai_perception_content(filesystem, unpaid, planned, *content, "Normal"));
    expect(!zero->planets.empty() && std::all_of(zero->planets.begin(), zero->planets.end(),
        [](const auto& row) { return row.base_income && *row.base_income == ai::Real{}; }),
        "WGA-520: a zero maximum income normalizes to zero");
    std::vector<gc::TypeId> registered;
    for (const auto& type : eawr::units::galactic_type_table(loaded.catalog, true).types) {
        const auto bound = std::find_if(content->types.begin(), content->types.end(), [&](const auto& row) {
            return row.second.name == ai::upper_case(type.name);
        });
        if (bound != content->types.end()) registered.push_back(bound->first);
    }
    expect(content->registered_types == registered && registered.size() == content->types.size(),
        "installed catalog winner order survives bound type lookup");
    std::vector<gc::TypeId> category_order;
    for (const auto& type : content->ai.types) category_order.push_back(type.type_id);
    expect(category_order.size() > 2 && !std::is_sorted(registered.begin(), registered.end()),
        "PL-20: the installed fixture distinguishes registration order from binding-id order");
    expect(category_order == registered,
        "PL-20: prepare_ai_selection_content enumerates category candidates in type-table order");
    std::vector<gc::TypeId> perception_order;
    for (const auto& type : prepared->economy_types) perception_order.push_back(type.type);
    expect(perception_order == registered, "installed perception carries complete registration order");
    ga::LifecycleSetup lifecycle; for (const auto& path : ga::required_xml()) lifecycle.xml.emplace(path, read(filesystem, path));
    const auto ai_data = must(ga::load_data(lifecycle));
    eawr::script::ScriptModules evaluator_modules;
    for (const auto& asset : must(filesystem.enumerate("data/scripts", ".lua")))
        if (asset.canonical_path.starts_with("data/scripts/library/") || asset.canonical_path.starts_with("data/scripts/evaluators/"))
            evaluator_modules.emplace(asset.canonical_path, must(eawr::script::read_script(filesystem, asset.canonical_path)));
    gc::PlayerId empire{}; for (const auto& player : prepared->players) if (ai::upper_case(player.faction) == "EMPIRE") empire = player.player;
    expect(empire != 0, "installed Empire player present"); std::string baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto campaign = must(cp::CampaignRoot::create(planned, services)); auto& galaxy = campaign.game()->galaxy();
        auto host = std::make_shared<foc::detail::Host>(); host->setup.seed = prepared->seed; host->setup.content = content->ai;
        for (const auto& type : host->setup.content.types) { host->types.emplace(type.type_id, &type); host->types_by_name.emplace(ai::upper_case(type.name), &type); }
        for (const auto& player : prepared->players) host->setup.players.push_back({player.player, player.faction, player.neutral, player.ai, player.ai ? "BASICEMPIRE" : "", player.human});
        for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
        auto world = std::make_shared<ai::GalacticWorld>(*prepared); host->ai_world = world;
        ai::Engine engine(host, ai_data, {}); host->engine = &engine;
        auto scripts = must(eawr::script::authoritative::ScriptScheduler::create({}, {})); std::uint64_t sequence{};
        const auto view = galaxy.snapshot(); must(world->bind(view, {}, executor, view->completed_tick(), galaxy.next_entity_id()));
        must(world->bind_economy_runtime(ai::fresh_economy_runtime(prepared->players)));
        const std::array selected{ga::PlayerSelection{empire, "BASICEMPIRE", "NORMAL", {}, {}}};
        must(engine.begin_galactic_barrier(*world, {view->completed_tick(), view->clock().galactic_frame}, scripts, sequence, selected, &executor));
        host->find_target_queries = std::make_shared<ai::GalacticFindTargetQueries>(engine, *world, nullptr, nullptr, ga::Mode::galactic);
        engine.attach_script_evaluators(must(foc::tactical_ai_detail::ScriptEvaluators::create(host, evaluator_modules)));
        const auto& player_type = ai_data.players.at("BASICEMPIRE");
        const auto policy = ga::apply_template(ai_data, {}, {}, ai_data.templates.at(player_type.galactic_templates.front()));
        must(engine.apply_galactic_policy(empire, policy));
        ai::EvaluatedFundingTemplate evaluated;
        std::string trace;
        for (const auto& [category, setting] : policy.equations) {
            const auto value = engine.evaluate(setting.value, empire, nullptr);
            if (!value) throw std::runtime_error("stock Normal budget unavailable: " + setting.value);
            evaluated.equations.push_back({ai_data.goal_categories.at(category), must(eawr::script::numeric::to_fixed(*value))});
            trace += setting.value + ":" + std::to_string(value->repr) + ";";
        }
        expect(engine.evaluate("BasicEmpireInfrastructureBudgetAllocation", empire, nullptr).has_value(), "actual Normal infrastructure budget closure available");
        ai::GalacticFunding funding;
        for (const auto& account : view->player_economy()->players) if (account.player == empire) must(funding.initialize(empire, std::array{evaluated}, account.credits));
        expect(!funding.state().at(empire).categories.empty(), "actual Normal equations initialize real retained categories");
        const auto probe = [&](std::string expression, const ai::Target* target = nullptr) {
            const auto parsed = must(ai::EquationSet::parse({{"probe.xml", "<Equations><ECONPROBE>" + expression + "</ECONPROBE></Equations>"}}, {}));
            ai::PlayerAi player; player.player = empire; const auto context = world->goal_context(player, target); ai::AiRandom random;
            const auto value = world->perception(engine, *parsed.find("ECONPROBE"), context, random);
            if (!value) throw std::runtime_error("stock token unavailable: " + expression);
            trace += expression + ":" + std::to_string(value->repr) + ";"; return *value;
        };
        for (const auto token : {"PlanetsControlled", "PlanetsControlledUnnormalized", "SpaceDefendedPlanets", "GroundDefendedPlanets", "MaxedStarbases", "MaxedGroundbases", "AverageStarbase", "AverageGroundbase", "NumStarbaseOfLevel", "NumGroundbaseOfLevel", "HasStarbaseOfLevel", "HasGroundbaseOfLevel",
            "Maintenance", "MaintenanceUnnormalized", "GrossIncomeUnnormalized", "NetIncomeUnnormalized", "CanAdvanceTech", "SpaceTotalUnnormalized", "GroundTotalUnnormalized"})
            static_cast<void>(probe("Variable_Self." + std::string(token)));
        for (const auto name : {"Num_Enemy_Space_Territories", "Num_Enemy_Land_Territories"}) {
            const auto value = engine.evaluate(name, empire, nullptr);
            expect(value.has_value(), "mounted stock defended-territory equation is available");
            if (value) trace += std::string(name) + ":" + std::to_string(value->repr) + ";";
        }
        const auto type = std::find_if(prepared->economy_types.begin(), prepared->economy_types.end(), [&](const auto& row) {
            return std::any_of(row.affiliations.begin(), row.affiliations.end(), [](const auto& faction) { return ai::upper_case(faction) == "EMPIRE"; }) && row.generic_price > real(0) && row.generic_seconds > real(0);
        });
        expect(type != prepared->economy_types.end(), "authored Empire production type for parameter probes");
        if (type == prepared->economy_types.end()) throw std::runtime_error("no stock economy production type");
        const auto named = std::find_if(prepared->types.begin(), prepared->types.end(), [&](const auto& row) { return row.type_id == type->type; });
        if (named == prepared->types.end()) throw std::runtime_error("stock type name unavailable");
        const auto parameter = " {Parameter_Type=\"" + named->name + "\"}";
        for (const auto token : {"HasUnit", "HasTechToProduce", "StructureCount", "HasStructure", "BudgetFractionToBuild"}) static_cast<void>(probe("Variable_Self." + std::string(token) + parameter));
        const auto* target = engine.target_of_object(view->planets().front().id);
        for (const auto token : {"OpenGroundCompanySlots", "TimeSinceSpaceConflict", "TimeSinceConversion"})
            static_cast<void>(probe("Variable_Target." + std::string(token), target));
        expect(engine.evaluate("Allow_Blind_Ground_Production", empire, nullptr).has_value(),
            "mounted Script_ evaluator and reachable ground-slot equation are available");
        for (const auto token : {"StructureCount", "HasStructure"}) static_cast<void>(probe("Variable_Target." + std::string(token) + parameter, target));
        expect(probe("Game.Timeline") == real(0), "authentic fresh retained timeline zero");
        const auto bytes = must(ga::encode_funding_state(funding.state())); ai::GalacticFunding restored; must(restored.restore(must(ga::decode_funding_state(bytes))));
        expect(restored.state() == funding.state(), "stock retained budgets survive native codec exactly");
        trace += eawr::core::sha256_hex(bytes) + galaxy.state_sha256();
        if (baseline.empty()) baseline = trace; else expect(trace == baseline, "stock economy and actual Normal budget 1/2/4/8 equality");
        std::cout << "stock Normal budget and economy tokens workers=" << workers << '\n';
    }
}

// #6806 / CGS-22: a company whose first member is out of the type table (its variant base is defined nowhere) is a null reference, not a
// refusal of the campaign start. Synthetic mod-free overlay on the installed data: one dummy company of two members whose variant base does
// not exist; the selection content must still build, name the member as unresolved and keep the company's own row.
void orphan_company_member() {
    namespace cp = eawr::campaign;
    const auto root = std::filesystem::path(game_root()); std::vector<eawr::vfs::MountSpec> stock;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        stock.push_back(must(eawr::vfs::resolve_manifest_mount(id, root / folder / "Data")).mount);
    const auto stock_files = must(eawr::vfs::Vfs::mount(stock));
    const auto overlay = std::filesystem::temp_directory_path() / "eawr_orphan_company_overlay";
    std::filesystem::remove_all(overlay); std::filesystem::create_directories(overlay / "XML");
    auto list = read(stock_files, "data/xml/gameobjectfiles.xml");
    const auto close = list.rfind("</");
    expect(close != std::string::npos, "the installed object file list parses as a closed element");
    list.insert(close, "<File>Eawr_Orphan_Company.xml</File>\n");
    const auto write_file = [&](const std::filesystem::path& path, const std::string& text) {
        std::ofstream out(path, std::ios::binary); out << text;
    };
    write_file(overlay / "XML" / "GameObjectFiles.xml", list);
    write_file(overlay / "XML" / "Eawr_Orphan_Company.xml", R"xml(<?xml version="1.0"?>
<Props_Story>
  <Props_Story Name="Eawr_Orphan_Member">
    <Variant_Of_Existing_Type>Eawr_Base_Defined_Nowhere</Variant_Of_Existing_Type>
    <Tactical_Health>100</Tactical_Health>
  </Props_Story>
  <Props_Story Name="Eawr_Orphan_Company">
    <Is_Dummy>Yes</Is_Dummy>
    <Behavior>DUMMY_GROUND_COMPANY</Behavior>
    <Build_Cost_Credits>0</Build_Cost_Credits>
    <Build_Time_Seconds>0</Build_Time_Seconds>
    <Company_Units>Eawr_Orphan_Member, Eawr_Orphan_Member</Company_Units>
    <Max_Squad_Size> 2 </Max_Squad_Size>
  </Props_Story>
  <Props_Story Name="Eawr_Cost_Authored">
    <Tech_Level>0</Tech_Level>
    <Build_Cost_Credits>250.9</Build_Cost_Credits>
  </Props_Story>
  <Props_Story Name="Eawr_Cost_Inherited">
    <Variant_Of_Existing_Type>Eawr_Cost_Authored</Variant_Of_Existing_Type>
  </Props_Story>
  <Props_Story Name="Eawr_Cost_Omitted">
    <Tech_Level>0</Tech_Level>
  </Props_Story>
</Props_Story>)xml");
    std::vector<eawr::vfs::MountSpec> mounts;
    mounts.push_back({"overlay", overlay, "data", {}});
    for (auto& mount : stock) mounts.push_back(std::move(mount));
    const auto filesystem = must(eawr::vfs::Vfs::mount(mounts));
    const auto loaded = must(eawr::data::load_catalog(filesystem, eawr::data::Profile::foc));
    const auto data = must(eawr::data::galactic::load_galactic_data(filesystem, loaded.catalog));
    const auto types = eawr::units::galactic_type_table(loaded.catalog);
    expect(types.find("Eawr_Orphan_Company") != nullptr && types.find("Eawr_Orphan_Member") == nullptr,
        "the company is in the type table and its member, whose variant base is defined nowhere, is not");
    cp::CampaignSetupOptions options; options.seed = 42;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1); options.players.push_back({{id, id, 0}, faction.name, true});
        const bool human = faction.name == "Rebel"; if (human) options.solo_reference_human = id;
        if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id, human ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, human ? id : 0});
    }
    std::vector<std::string> names; for (const auto& type : types.types) names.push_back(type.name); std::sort(names.begin(), names.end());
    for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
    const auto planned = must(cp::plan_live_campaign_setup(filesystem, data, types, "Sandbox_Equal_Footing_Empire", options, "Normal_Default"));
    const auto content = cp::prepare_ai_selection_content(filesystem, loaded.catalog, data, types, planned);
    expect(static_cast<bool>(content), "a company with an unresolvable first member does not refuse the selection content: "
        + (content ? std::string() : content.error().message));
    if (content) {
        const auto& unresolved = content.value()->unresolved_names;
        expect(std::find(unresolved.begin(), unresolved.end(), "Eawr_Orphan_Company Company_Units: Eawr_Orphan_Member") != unresolved.end(),
            "the orphan first member is reported as an unresolved name (CGS-07)");
        expect(content.value()->null_references == std::vector<std::string>{"Eawr_Orphan_Member"},
            "the orphan member is one null reference, named once however often the company lists it (CGS-22)");
        const auto row = std::find_if(content.value()->types.begin(), content.value()->types.end(),
            [](const auto& entry) { return entry.second.name == "EAWR_ORPHAN_COMPANY"; });
        expect(row != content.value()->types.end() && row->second.company && row->second.survival_type == "EAWR_ORPHAN_COMPANY",
            "the company keeps its own row and survival type");
        // #12238 / RGC-125: what Type.Get_Build_Cost answers in the campaign AI's scripts. Every type has a cost: its own or its
        // variant parent's integer, and 0 without the tag (WGEP-92).
        const auto& rows = content.value()->ai.types;
        const auto cost = [&](std::string_view name) -> std::optional<std::int32_t> {
            const auto found = std::find_if(rows.begin(), rows.end(), [&](const auto& entry) { return entry.name == name; });
            return found == rows.end() ? std::nullopt : found->build_cost;
        };
        expect(cost("EAWR_COST_AUTHORED") == 250, "a campaign AI type answers its authored build cost as an integer");
        expect(cost("EAWR_COST_INHERITED") == 250, "a campaign AI type answers the build cost of its variant parent");
        expect(cost("EAWR_COST_OMITTED") == 0, "a campaign AI type without a build cost answers 0");
        expect(!rows.empty() && std::all_of(rows.begin(), rows.end(), [](const auto& entry) { return entry.build_cost.has_value(); }),
            "every campaign AI type has a build cost");
    }
    std::filesystem::remove_all(overlay);
}
}
// The step memo answers a repeat as an evaluation would: the same values and the same saved state as with it off,
// across repeats, a change of owner and a later frame.
void step_memo() {
    eawr::platform::ThreadWorkerAdapter executor(1);
    const auto generation = std::make_shared<gc::EconomyInputGeneration>();
    const auto view = snapshot(9, generation);
    Host on, off;
    off.world->enable_step_memo(false);
    for (auto* host : {&on, &off}) {
        must(host->world->bind(view, {}, executor, 90, 200));
        std::uint64_t sequence{}; must(host->engine.before_service(*host->world, host->scripts, sequence, &executor));
    }
    const auto same = [&](std::string_view message) {
        for (int round = 0; round < 3; ++round)
            for (const auto* name : {"HEAD", "COUNTQ", "OPENRAW", "CONVERSIONAGE", "CONTROL", "ALLOC"})
                for (const auto player : {1U, 2U}) for (const auto planet : {10U, 11U})
                    expect(on.world->evaluate(on.engine, name, player, on.engine.target_of_object(planet))
                        == off.world->evaluate(off.engine, name, player, off.engine.target_of_object(planet)), message);
        expect(must(on.world->state_hash()) == must(off.world->state_hash()), message);
    };
    same("step memo: first frame");
    const auto repeated = on.world->step_memo_work();
    expect(repeated.hits > 0 && repeated.stored > 0, "step memo serves repeats of a structure read");
    expect(off.world->step_memo_work().hits == 0, "a disabled step memo serves nothing");
    on.world->planet_converted(10, 30); off.world->planet_converted(10, 30);
    expect(on.query("CONVERSIONAGE") == real(60) * ai::to_single(real(1) / real(30)), "step memo forgets on a change of owner");
    same("step memo: after a change of owner");
    on.world->set_synchronized_frame(120); off.world->set_synchronized_frame(120);
    expect(on.query("CONVERSIONAGE") == real(90) * ai::to_single(real(1) / real(30)), "step memo forgets at the next frame");
    same("step memo: a later frame");
}

int case_galactic_ai_economy_tokens_tests(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--installed") { installed(); orphan_company_member(); return galactic_test::failures ? 1 : 0; }
        if (argc != 1) throw std::runtime_error("economy contracts accept only --installed");
        budget_query_reader();
        budget_allocation_token();
        const auto leaves = ground_leaves(1);
        for (const auto workers : {2U, 4U, 8U}) expect(ground_leaves(workers) == leaves,
            "ground leaves and restored stamps agree on 1/2/4/8 workers");
        const auto territories = defended_territories(1);
        for (const auto workers : {2U, 4U, 8U}) expect(defended_territories(workers) == territories,
            "defended territory fractions and stock-form equation results agree on 1/2/4/8 workers");
        const auto projection = budget_owner_projection(1);
        for (const auto workers : {2U, 4U, 8U}) expect(budget_owner_projection(workers) == projection,
            "full/owner-filtered budget values are equal on 1/2/4/8 workers");
        const auto baseline = contracts(1);
        for (const auto workers : {2U, 4U, 8U}) expect(contracts(workers) == baseline, "1/2/4/8 source token and save equality");
        const auto human_counts = observed_human_counts(1);
        for (const auto workers : {2U, 4U, 8U}) expect(observed_human_counts(workers) == human_counts, "observed human counts 1/2/4/8 equality");
        galactic_find_player_passes();
        script_world_lookups();
        perception_survives_a_malformed_enum();
        const auto next_baseline = next_technology(1);
        for (const auto workers : {2U, 4U, 8U}) expect(next_technology(workers) == next_baseline, "next-tech identity and restored state 1/2/4/8 equality");
        const auto supplier_baseline = partitioned_supplier(1);
        for (const auto workers : {2U, 4U, 8U, 16U}) expect(partitioned_supplier(workers) == supplier_baseline, "partitioned supplier 1/2/4/8/16 equality");
        const auto unguarded_baseline = unguarded_supplier(1);
        for (const auto workers : {2U, 4U, 8U, 16U}) expect(unguarded_supplier(workers) == unguarded_baseline, "unguarded supplier 1/2/4/8/16 equality");
        const auto aggregate_baseline = aggregate_restore_observations(1);
        for (const auto workers : {2U, 4U, 8U}) expect(aggregate_restore_observations(workers) == aggregate_baseline,
            "aggregate observation continuation is identical on 1/2/4/8 workers");
        for (const auto workers : {1U, 2U, 4U, 8U}) cached_bases(workers);
        for (const auto workers : {1U, 2U, 4U, 8U}) generations(workers);
        type_name_index();
        step_memo();
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
