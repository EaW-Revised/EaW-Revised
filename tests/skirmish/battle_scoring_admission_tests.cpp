// ML-31/ML-38: the battle scoring manifest pins every `.lua` of the directories its scheduler searches
// (Library and Miscellaneous), so a scoring module may `require` a sibling of itself. Synthetic mounted
// data only; no game data.

#include "../galactic/workshop_mod_folder.hpp"
#include "../support/check.hpp"
#include "../support/env.hpp"
#include "../support/result.hpp"
#include "../support/self_test.hpp"
#include "../support/temp_dir.hpp"

#include "../../src/campaign/campaign_battle_globals.hpp"
#include "../../src/campaign/galactic_ai_lane_inbox.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/platform/battle_scoring.hpp"
#include "eawr/platform/campaign_scoring.hpp"
#include "eawr/platform/scoring_environment.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/tactical_bridge.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {

namespace fs = std::filesystem;
using eawr::testing::take;

eawr::testing::Checker checker;
void expect(const bool condition, const std::string_view message) { checker.check(condition, message, std::cerr); }

struct Tree {
    fs::path root = fs::temp_directory_path()
        / ("eawr-battle-scoring-admission-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Tree() { fs::create_directories(root); }
    ~Tree() { eawr::testing::remove_temp_directory(root); }
};
void write(const fs::path& path, const std::string_view value) {
    fs::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary);
    stream.write(value.data(), static_cast<std::streamsize>(value.size()));
}

constexpr std::string_view constants_xml =
    "<Game_Constants><Game_Scoring_Script_Name>TestScoring</Game_Scoring_Script_Name></Game_Constants>";
constexpr std::string_view helper_module = "function Helper_Value() return 7 end\n";

// The scoring module in the test's own words: it needs a sibling helper at load time and answers every
// control query with the helper's value.
std::string scoring_module(const std::string_view required) {
    return "require(\"" + std::string(required) + "\")\n"
        "function Base_Definitions() end\n"
        "function main() end\n"
        "function Game_Mode_Starting_Event(mode, map) end\n"
        "function Get_Game_Stat_For_Control_ID(player, control, for_tactical) return Helper_Value() end\n";
}

// `files` maps a path below the mounted `data` root to its text; the constants come with every tree.
eawr::core::Result<std::unique_ptr<eawr::platform::BattleScoring>> create_from(
    const std::map<std::string, std::string>& files) {
    Tree tree;
    for (const auto& [path, text] : files) write(tree.root / path, text);
    write(tree.root / "XML" / "GameConstants.xml", constants_xml);
    write(tree.root / "Scripts" / "Library" / "placeholder.lua", "-- the library directory exists in every installation\n");
    const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
    auto vfs = take(eawr::vfs::Vfs::mount(mounts));
    const eawr::data::Catalog catalog{};
    const eawr::units::UnitTables tables{};
    return eawr::platform::BattleScoring::create(vfs, catalog, tables, {{1, "Empire"}}, "Test_Map");
}

void sibling_in_miscellaneous() {
    auto scoring = create_from({{"Scripts/Miscellaneous/TestScoring.lua", scoring_module("Helper")},
        {"Scripts/Miscellaneous/Helper.lua", std::string(helper_module)}});
    expect(static_cast<bool>(scoring), "a scoring module requires a sibling Helper.lua from data/scripts/miscellaneous/");
    if (!scoring) { std::cerr << scoring.error().message << '\n'; return; }
    const auto value = scoring.value()->query(1, "IDC_ANY");
    expect(value && value.value() == "7", "the sibling's function answers the scoring query");
}

void sibling_in_library() {
    auto scoring = create_from({{"Scripts/Miscellaneous/TestScoring.lua", scoring_module("Helper")},
        {"Scripts/Library/Helper.lua", std::string(helper_module)}});
    expect(static_cast<bool>(scoring), "a Library helper still resolves");
}

void outside_every_configured_directory() {
    // Negative control: the same helper in a directory the scheduler does not search stays refused.
    for (const auto* directory : {"Scripts/Story/Helper.lua", "Scripts/GameObject/Helper.lua", "Scripts/AI/Helper.lua"}) {
        auto scoring = create_from({{"Scripts/Miscellaneous/TestScoring.lua", scoring_module("Helper")},
            {directory, std::string(helper_module)}});
        // The scoring script does not start (the report names EAWR-SCRIPT-0207) and the battle goes on without it.
        expect(static_cast<bool>(scoring), std::string("a helper under ") + directory + " does not stop the battle start");
        if (!scoring) continue;
        const auto reports = scoring.value()->take_diagnostics();
        expect(!reports.empty() && (reports.front().code + reports.front().message).find("EAWR-SCRIPT-0207") != std::string::npos,
            std::string("a helper under ") + directory + " is not admitted (EAWR-SCRIPT-0207)");
    }
}

void mixed_case_names() {
    // The VFS is case-insensitive and the manifest keys are normalised: the file name's case need not match the
    // request, as with a mod's GalacticConquestEndings in a differently cased file.
    auto scoring = create_from({{"Scripts/Miscellaneous/TestScoring.lua", scoring_module("GalacticConquestEndings")},
        {"Scripts/MISCELLANEOUS/galacticCONQUESTendings.lua", std::string(helper_module)}});
    expect(static_cast<bool>(scoring), "a mixed-case module name resolves from a differently cased file");
    if (!scoring) std::cerr << scoring.error().message << '\n';
}

// The scoring phase runs in the game's Lua environment (#6899): a module that finds a declared object type by a
// variable name, keeps a GlobalValue, and looks a player up must initialize. Synthetic mounted data only.
struct Scored {
    Tree tree;
    std::unique_ptr<eawr::platform::BattleScoring> scoring;
    std::string failure;
};
constexpr std::string_view objects_xml =
    "<Objects><GroundInfantry Name=\"Rev\"/><SpaceUnit Name=\"Hero_Ship\"/><SpaceUnit Name=\"Plain_Ship\"/><SpaceUnit Name=\"Other_Ship\"/></Objects>";

std::unique_ptr<Scored> create_with_catalog(const std::string& module, std::optional<eawr::sim::tactical::PlayerId> local_player,
    const eawr::units::UnitTables& tables, std::set<eawr::sim::tactical::PlayerId> humans = {}, const std::uint64_t seed = 0) {
    auto out = std::make_unique<Scored>();
    write(out->tree.root / "Scripts" / "Miscellaneous" / "TestScoring.lua", module);
    write(out->tree.root / "XML" / "GameConstants.xml", constants_xml);
    write(out->tree.root / "XML" / "GameObjectFiles.xml", "<Game_Object_Files><File>objects.xml</File></Game_Object_Files>");
    write(out->tree.root / "XML" / "objects.xml", objects_xml);
    write(out->tree.root / "Scripts" / "Library" / "placeholder.lua", "-- the library directory exists in every installation\n");
    const std::array mounts{eawr::vfs::MountSpec{"base", out->tree.root, "data", {}}};
    auto vfs = take(eawr::vfs::Vfs::mount(mounts));
    auto loaded = take(eawr::data::load_catalog(vfs, eawr::data::Profile::foc));
    auto created = eawr::platform::BattleScoring::create(vfs, loaded.catalog, tables, {{1, "Empire"}, {2, "Rebel"}},
        "Test_Map", local_player, std::move(humans), seed);
    if (created) out->scoring = std::move(created).value(); else out->failure = created.error().message;
    return out;
}

const std::string environment_module =
    "function Base_Definitions()\n"
    "  local found\n"
    "  for _, name in ipairs({\"Absent_Type\", \"REV\"}) do\n"            // a variable argument, any case
    "    if Find_Object_Type(name) then found = name break end\n"
    "  end\n"
    "  GlobalValue.Set(\"MOD_ID\", found)\n"
    "  GlobalValue.Set(\"A_FLAG\", true)\n"
    "end\n"
    "function main() end\n"
    "function Game_Mode_Starting_Event(mode, map) GlobalValue.Set(\"MODE\", Get_Game_Mode()) end\n"
    "function Get_Game_Stat_For_Control_ID(player, control, for_tactical)\n"
    "  local count = (GlobalValue.Get(\"COUNT\") or 0) + 1\n"
    "  GlobalValue.Set(\"COUNT\", count)\n"
    "  local local_player = Find_Player(\"local\")\n"
    "  local parts = {GlobalValue.Get(\"MOD_ID\"), tostring(GlobalValue.Get(\"A_FLAG\")), GlobalValue.Get(\"MODE\"), tostring(count),\n"
    "    tostring((Find_Object_Type(\"Not_Declared\"))), Find_Object_Type(\"plain_ship\").Get_Name(),\n"
    "    tostring(Find_Object_Type(\"Hero_Ship\").Is_Hero()), tostring(Find_Object_Type(\"Plain_Ship\").Is_Hero()),\n"
    "    Find_Player(\"rebel\").Get_Faction_Name(), local_player and local_player.Get_Name() or \"none\"}\n"
    "  return table.concat(parts, \",\")\n"
    "end\n";

void scoring_environment() {
    eawr::units::UnitTables tables;
    eawr::units::UnitType hero;
    hero.id = "Hero_Ship";
    hero.named_hero = true;
    tables.units.push_back(hero);
    eawr::units::UnitType plain;
    plain.id = "Plain_Ship";
    tables.units.push_back(plain);
    auto absent_local = create_with_catalog(environment_module, std::nullopt, tables);
    expect(absent_local->scoring != nullptr, "the scoring module finds a declared type by a variable name and keeps GlobalValues: " + absent_local->failure);
    if (!absent_local->scoring) return;
    const auto first = absent_local->scoring->query(1, "IDC_ANY");
    expect(first && first.value() == "REV,true,Space,1,nil,PLAIN_SHIP,true,false,REBEL,none",
        "types, globals, mode and players answer from the scoring environment: " + (first ? first.value() : first.error().message));
    const auto second = absent_local->scoring->query(1, "IDC_ANY");
    expect(second && second.value().find(",2,") != std::string::npos, "a GlobalValue written by one scoring call is read by the next");

    // The registry is saved with the continuation and an old loaded copy starts from it.
    const auto saved = absent_local->scoring->save();
    expect(static_cast<bool>(saved), "the scoring continuation with GlobalValues saves");
    if (saved) {
        auto restored = take(absent_local->scoring->fresh());
        expect(static_cast<bool>(restored->load(saved.value())), "the continuation loads");
        const auto third = restored->query(1, "IDC_ANY");
        expect(third && third.value().find(",3,") != std::string::npos, "the restored registry continues the count: " + (third ? third.value() : third.error().message));
    }

    // Find_Player("local") answers the local seat when the start names one.
    auto with_local = create_with_catalog(environment_module, eawr::sim::tactical::PlayerId{1}, tables);
    expect(with_local->scoring != nullptr, "a local seat starts: " + with_local->failure);
    if (with_local->scoring) {
        const auto value = with_local->scoring->query(1, "IDC_ANY");
        expect(value && value.value().ends_with(",REBEL,EMPIRE"), "Find_Player(\"local\") is the local seat");
    }
}

// Player.Is_Human: true for the seats the setup marks human (a mod's kill handler asks the killer).
void scoring_player_is_human() {
    const std::string module =
        "function Base_Definitions() end\nfunction main() end\nfunction Game_Mode_Starting_Event(mode, map) end\n"
        "function Get_Game_Stat_For_Control_ID(player, control, for_tactical)\n"
        "  return tostring(Find_Player(\"empire\").Is_Human()) .. \",\" .. tostring(Find_Player(\"rebel\").Is_Human())\nend\n";
    auto scored = create_with_catalog(module, std::nullopt, eawr::units::UnitTables{}, {eawr::sim::tactical::PlayerId{2}});
    expect(scored->scoring != nullptr, "the Is_Human module starts: " + scored->failure);
    if (!scored->scoring) return;
    const auto value = scored->scoring->query(1, "IDC_ANY");
    expect(value && value.value() == "false,true", "Is_Human is true for the human seat only: " + (value ? value.value() : value.error().message));

    // The copies follow the human set too, never the local seat: here the local seat (1, Empire) is not in the set.
    auto seated = create_with_catalog(module, eawr::sim::tactical::PlayerId{1}, eawr::units::UnitTables{}, {eawr::sim::tactical::PlayerId{2}});
    expect(seated->scoring != nullptr, "the Is_Human module starts with a local seat: " + seated->failure);
    if (!seated->scoring) return;
    for (const bool keep_local_player : {false, true}) {
        auto copy = take(seated->scoring->fresh(keep_local_player));
        const auto copied = copy->query(1, "IDC_ANY");
        expect(copied && copied.value() == "false,true", std::string(keep_local_player ? "the results copy" : "the hashed copy")
            + " reads Is_Human from the human set, not the local seat: " + (copied ? copied.value() : copied.error().message));
    }
}

// L-58: the scoring host has the StringCompare of every other host: ASCII case is ignored and a bad call answers false.
void scoring_string_compare() {
    const std::string module =
        "function Base_Definitions() end\nfunction main() end\nfunction Game_Mode_Starting_Event(mode, map) end\n"
        "function Get_Game_Stat_For_Control_ID(player, control, for_tactical)\n"
        "  return tostring(StringCompare(\"Rebel\", \"REBEL\")) .. \",\" .. tostring(StringCompare(\"a\", \"b\")) .. \",\""
        " .. tostring(StringCompare(\"a\")) .. \",\" .. tostring(StringCompare(\"a\", 5))\nend\n";
    auto scored = create_with_catalog(module, std::nullopt, eawr::units::UnitTables{});
    expect(scored->scoring != nullptr, "the StringCompare module starts: " + scored->failure);
    if (!scored->scoring) return;
    const auto value = scored->scoring->query(1, "IDC_ANY");
    expect(value && value.value() == "true,false,false,false", "StringCompare in a battle scoring script: " + (value ? value.value() : value.error().message));
}

void unprovided_names_refuse_visibly() {
    const std::string module =
        "function Base_Definitions() Find_First_Object(\"Plain_Ship\") end\n"
        "function main() end\nfunction Game_Mode_Starting_Event(mode, map) end\n"
        "function Get_Game_Stat_For_Control_ID(player, control, for_tactical) return 0 end\n";
    // Retail has the call; the host that lacks it reports the fault by name, the failing call gives nothing and the battle goes on.
    auto refused = create_with_catalog(module, std::nullopt, eawr::units::UnitTables{});
    expect(refused->scoring != nullptr, "a call the scoring host does not provide does not stop the battle: " + refused->failure);
    if (!refused->scoring) return;
    const auto reports = refused->scoring->take_diagnostics();
    expect(std::any_of(reports.begin(), reports.end(), [](const auto& report) {
        return report.message.find("does not provide Find_First_Object") != std::string::npos; }),
        "the missing call is reported by name");
}

// A declared type outside the battle's unit closure has no loaded facts: a fact question is refused, never a silent zero.
void type_outside_closure_refuses() {
    for (const char* call : {"Is_Hero()", "Get_Build_Cost()", "Get_Combat_Rating()"}) {
        const std::string module =
            "function Base_Definitions() local t = Find_Object_Type(\"Other_Ship\") GlobalValue.Set(\"X\", t.Get_Name()) t." + std::string(call) + " end\n"
            "function main() end\nfunction Game_Mode_Starting_Event(mode, map) end\n"
            "function Get_Game_Stat_For_Control_ID(player, control, for_tactical) return 0 end\n";
        auto refused = create_with_catalog(module, std::nullopt, eawr::units::UnitTables{});
        expect(refused->scoring != nullptr, std::string(call) + " of a type outside the closure does not stop the battle: " + refused->failure);
        if (!refused->scoring) continue;
        const auto reports = refused->scoring->take_diagnostics();
        expect(std::any_of(reports.begin(), reports.end(), [](const auto& report) {
            return report.message.find("not in the battle's unit closure") != std::string::npos; }),
            std::string(call) + " of a type outside the closure is refused with a report, never a silent zero");
    }
}

// The mode follows the battle's domain, not a constant.
void mode_follows_domain() {
    const std::string module =
        "function Base_Definitions() end\nfunction main() end\n"
        "function Game_Mode_Starting_Event(mode, map) GlobalValue.Set(\"START_MODE\", mode) end\n"
        "function Get_Game_Stat_For_Control_ID(player, control, for_tactical)\n"
        "  return GlobalValue.Get(\"START_MODE\") == Get_Game_Mode() and Get_Game_Mode() == \"Land\" and 1 or 0\nend\n";
    for (const auto domain : {eawr::sim::tactical::BattleDomain::space, eawr::sim::tactical::BattleDomain::land}) {
        eawr::units::UnitTables tables;
        tables.domain = domain;
        auto scored = create_with_catalog(module, std::nullopt, tables);
        expect(scored->scoring != nullptr, "a domain-specific scoring module starts: " + scored->failure);
        if (!scored->scoring) continue;
        const auto value = scored->scoring->query(1, "IDC_ANY");
        const bool land = domain == eawr::sim::tactical::BattleDomain::land;
        expect(value && value.value() == (land ? "1" : "0"), std::string("Get_Game_Mode and the start event follow the domain: ") + (land ? "land" : "space"));
        auto copy = take(scored->scoring->fresh());
        const auto again = copy->query(1, "IDC_ANY");
        expect(again && again.value() == (land ? "1" : "0"), "a fresh scoring copy keeps the domain's mode");
    }
}

// Find_Player("local") is a per-peer value: the copy that feeds the hashed AI host must not see it, so two peers with
// different local seats keep the same saved bytes even for a script that stores something derived from the local seat.
void local_seat_stays_out_of_hashed_copy() {
    const std::string module =
        "function Base_Definitions() end\nfunction main() end\nfunction Game_Mode_Starting_Event(mode, map) end\n"
        "function Get_Game_Stat_For_Control_ID(player, control, for_tactical)\n"
        "  local seat = Find_Player(\"local\")\n"
        "  GlobalValue.Set(\"SEAT\", seat and seat.Get_Name() or \"none\")\n"
        "  return 0\nend\n";
    eawr::units::UnitTables tables;
    auto first = create_with_catalog(module, eawr::sim::tactical::PlayerId{1}, tables);
    auto second = create_with_catalog(module, eawr::sim::tactical::PlayerId{2}, tables);
    expect(first->scoring && second->scoring, "two peers with different local seats start: " + first->failure + second->failure);
    if (!first->scoring || !second->scoring) return;
    auto hashed_one = take(first->scoring->fresh());
    auto hashed_two = take(second->scoring->fresh());
    expect(static_cast<bool>(hashed_one->query(1, "IDC_ANY")) && static_cast<bool>(hashed_two->query(1, "IDC_ANY")), "the hashed copies run");
    const auto bytes_one = hashed_one->save();
    const auto bytes_two = hashed_two->save();
    expect(bytes_one && bytes_two && bytes_one.value() == bytes_two.value(), "peers with different local seats save equal bytes in the hashed copy");
    auto shown_one = take(first->scoring->fresh(true));
    auto shown_two = take(second->scoring->fresh(true));
    expect(static_cast<bool>(shown_one->query(1, "IDC_ANY")) && static_cast<bool>(shown_two->query(1, "IDC_ANY")), "the presentation copies run");
    const auto shown_bytes_one = shown_one->save();
    const auto shown_bytes_two = shown_two->save();
    expect(shown_bytes_one && shown_bytes_two && shown_bytes_one.value() != shown_bytes_two.value(), "the presentation copy still answers the local seat");
}

// TR-shaped scoring (fixture modelled on the calls a mod's scoring script makes; no mod text): Base_Definitions finds
// types through a variable, the ending event hides result buttons through GUI_Component_* unconditionally.
void tr_shaped_scoring() {
    const std::string module =
        "function Disable_and_Hide_Button(name)\n"
        "  GUI_Component_Visibility(name, false)\n"
        "  GUI_Component_Enable(name, false)\nend\n"
        "function Base_Definitions()\n"
        "  for _, name in ipairs({\"Not_Declared\", \"Hero_Ship\"}) do\n"
        "    local found = Find_Object_Type(name)\n"
        "    if found then GlobalValue.Set(\"MOD_ID\", found.Get_Name()) break end\n"
        "  end\nend\n"
        "function main() end\nfunction Game_Mode_Starting_Event(mode, map) end\n"
        "function Game_Mode_Ending_Event(mode)\n"
        "  for _, button in ipairs({\"IDC_A\", \"IDC_B\", \"IDC_C\"}) do Disable_and_Hide_Button(button) end\nend\n"
        "function Get_Game_Stat_For_Control_ID(player, control, for_tactical)\n"
        "  Game_Mode_Ending_Event(Get_Game_Mode())\n"
        "  return GlobalValue.Get(\"MOD_ID\") == \"HERO_SHIP\" and 7 or 0\nend\n";
    eawr::units::UnitTables tables;
    eawr::units::UnitType hero;
    hero.id = "Hero_Ship";
    hero.named_hero = true;
    tables.units.push_back(hero);
    auto scored = create_with_catalog(module, std::nullopt, tables);
    expect(scored->scoring != nullptr, "a TR-shaped scoring module starts: " + scored->failure);
    if (!scored->scoring) return;
    const auto value = scored->scoring->query(1, "IDC_ANY");
    expect(value && value.value() == "7", "the unconditional GUI_Component_* calls of an ending event are inert: " + (value ? value.value() : value.error().message));
}

// Halo-shaped scoring (same rules): the mode, a faction lookup, a declared-type lookup and GlobalValue, branching on Land.
void halo_shaped_scoring() {
    const std::string module =
        "function Base_Definitions() GlobalValue.Set(\"HALO_READY\", true) end\n"
        "function main() end\nfunction Game_Mode_Starting_Event(mode, map) end\n"
        "function Get_Game_Stat_For_Control_ID(player, control, for_tactical)\n"
        "  local rebel = Find_Player(\"Rebel\")\n"
        "  if Get_Game_Mode() == \"Land\" then return rebel.Get_ID() + 10 end\n"
        "  if Find_Object_Type(\"Plain_Ship\") and GlobalValue.Get(\"HALO_READY\") then return rebel.Get_ID() end\n"
        "  return -1\nend\n";
    for (const auto domain : {eawr::sim::tactical::BattleDomain::space, eawr::sim::tactical::BattleDomain::land}) {
        eawr::units::UnitTables tables;
        tables.domain = domain;
        auto scored = create_with_catalog(module, std::nullopt, tables);
        expect(scored->scoring != nullptr, "a Halo-shaped scoring module starts: " + scored->failure);
        if (!scored->scoring) continue;
        const auto value = scored->scoring->query(1, "IDC_ANY");
        const bool land = domain == eawr::sim::tactical::BattleDomain::land;
        expect(value && value.value() == (land ? "12" : "2"), std::string("the Halo-shaped branch follows the mode: ") + (value ? value.value() : value.error().message));
    }
}

// #8608: a mod's `<Create_Team>Tes</Create_Team>` and odd cost or squad-size text never refuse a battle start.
void odd_scoring_values_do_not_refuse() {
    const std::string module =
        "function Base_Definitions() end\nfunction main() end\nfunction Game_Mode_Starting_Event(mode, map) end\n"
        "function Get_Game_Stat_For_Control_ID(player, control, for_tactical) return 0 end\n";
    Tree tree;
    write(tree.root / "Scripts" / "Miscellaneous" / "TestScoring.lua", module);
    write(tree.root / "Scripts" / "Library" / "placeholder.lua", "-- the library directory exists in every installation\n");
    write(tree.root / "XML" / "GameConstants.xml", constants_xml);
    write(tree.root / "XML" / "GameObjectFiles.xml", "<Game_Object_Files><File>objects.xml</File></Game_Object_Files>");
    write(tree.root / "XML" / "objects.xml",
        "<Objects><SpaceUnit Name=\"Craft\"><Create_Team>Tes</Create_Team></SpaceUnit>"
        "<Squadron Name=\"Team\"><Max_Squad_Size>4.5 men</Max_Squad_Size><Build_Cost_Credits>12 cr</Build_Cost_Credits></Squadron></Objects>");
    const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
    auto vfs = take(eawr::vfs::Vfs::mount(mounts));
    auto loaded = take(eawr::data::load_catalog(vfs, eawr::data::Profile::foc));
    eawr::units::UnitTables tables;
    eawr::units::UnitType craft;
    craft.id = "Craft";
    tables.units.push_back(craft);
    eawr::units::UnitType team;
    team.id = "Team";
    team.kind = eawr::units::UnitKind::squadron;
    team.members.push_back({});
    team.members.front().craft = "Craft";
    team.members.front().craft_index = 0;
    tables.units.push_back(team);
    const auto created = eawr::platform::BattleScoring::create(vfs, loaded.catalog, tables, {{1, "Empire"}}, "Test_Map");
    expect(static_cast<bool>(created), "#8608: Create_Team Tes and odd numbers do not refuse the battle"
        + (created ? std::string() : ": " + created.error().message));
}

void absent_module_refuses() {
    auto scoring = create_from({{"Scripts/Miscellaneous/Helper.lua", std::string(helper_module)}});
    // The script cannot start: it is reported and the battle goes on without it (L-60; never stricter than the original).
    expect(static_cast<bool>(scoring), "a named scoring module that is not authored does not stop the battle start");
    if (!scoring) return;
    const auto reports = scoring.value()->take_diagnostics();
    expect(!reports.empty() && reports.front().message.find("scoring script") != std::string::npos,
        "a named scoring module that is not authored is reported as a script report");
}

// L-55 (#8726): a shared environment reads the game's registry after its own staged writes and hands those writes over
// in order; what it kept before it was shared comes back as writes in key order.
void shared_environment_stages_writes() {
    namespace lua = eawr::script::authoritative;
    const std::string module =
        "function Base_Definitions() GlobalValue.Set(\"B_KEY\", 2) GlobalValue.Set(\"A_KEY\", \"first\") end\n"
        "function main() end\nfunction Game_Mode_Starting_Event(mode, map) end\n"
        "function Get_Game_Stat_For_Control_ID(player, control, for_tactical)\n"
        "  if control == \"WRITE\" then GlobalValue.Set(\"A_KEY\", \"second\") GlobalValue.Set(\"B_KEY\", nil) return 0 end\n"
        "  return tostring((GlobalValue.Get(\"A_KEY\"))) .. \",\" .. tostring((GlobalValue.Get(\"B_KEY\"))) .. \",\" .. tostring((GlobalValue.Get(\"GAME\")))\n"
        "end\n";
    eawr::units::UnitTables tables;
    auto created = create_with_catalog(module, std::nullopt, tables);
    expect(created->scoring != nullptr, "the shared-registry scorer starts: " + created->failure);
    if (!created->scoring) return;
    auto& scoring = *created->scoring;
    std::map<std::string, lua::Value> game{{"GAME", lua::Value::text("owner")}};
    const auto shared = scoring.share_globals([&game](const std::string& key) -> std::optional<lua::Value> {
        const auto found = game.find(key);
        if (found == game.end()) return std::nullopt;
        return found->second;
    });
    expect(shared.has_value(), "a scorer's registry is shared once");
    if (!shared) return;
    const auto& seeded = shared.value();
    // #9160: a second battle on the same scorer would silently starve the first one.
    expect(!scoring.share_globals([](const std::string&) -> std::optional<lua::Value> { return lua::Value::text("other"); }),
        "sharing a scorer a second time is refused");
    const auto key_of = [](const lua::ScriptCommand& command) {
        const auto* key = command.arguments.empty() ? nullptr : std::get_if<std::string>(&command.arguments[0].data);
        return key ? *key : std::string();
    };
    expect(seeded.size() == 2 && key_of(seeded[0]) == "A_KEY" && key_of(seeded[1]) == "B_KEY"
        && seeded[0].verb == lua::global_value_command, "the scorer's start registry comes back as writes in key order");
    const auto empty_read = scoring.query(1, "READ");
    expect(empty_read && empty_read.value() == "nil,nil,owner", "a shared scorer reads the game's registry, not its old own one: "
        + (empty_read ? empty_read.value() : empty_read.error().message));
    expect(static_cast<bool>(scoring.query(1, "WRITE")), "a shared scorer writes");
    const auto own_read = scoring.query(1, "READ");
    expect(own_read && own_read.value() == "second,nil,owner", "a shared scorer reads its own staged writes before the owner commits them: "
        + (own_read ? own_read.value() : own_read.error().message));
    const auto writes = scoring.take_global_writes();
    expect(writes.size() == 2 && key_of(writes[0]) == "A_KEY" && key_of(writes[1]) == "B_KEY"
        && writes[1].arguments.size() == 2 && std::holds_alternative<std::monostate>(writes[1].arguments[1].data),
        "the staged writes, a delete included, come back in service order");
    expect(scoring.take_global_writes().empty(), "a take empties the staged writes");
    const auto after_take = scoring.query(1, "READ");
    expect(after_take && after_take.value() == "nil,nil,owner", "after the take the scorer reads the owner's registry again");
    const auto saved = scoring.save();
    expect(saved && saved.value().find("\"A_KEY\"") == std::string::npos, "a shared scorer's continuation keeps no registry");
    // A continuation that holds its own registry does not load into a shared scorer.
    auto unshared = create_with_catalog(module, std::nullopt, tables);
    expect(unshared->scoring != nullptr, "an unshared scorer starts: " + unshared->failure);
    if (!unshared->scoring) return;
    const auto private_bytes = unshared->scoring->save();
    expect(private_bytes && private_bytes.value().find("\"A_KEY\"") != std::string::npos, "an unshared scorer saves its registry");
    if (private_bytes) expect(!scoring.load(private_bytes.value()), "a private registry is refused by a shared scorer");
}

// L-55 (#8726): in one battle the scoring script, the AI scripts and the object scripts share one GlobalValue registry. A
// TR-shaped case in our own words: the scoring script's start sets MOD_ID, an AI script lower-cases it at its first
// service (string.lower(nil) faults while the stores are separate) and writes back, and the scorer reads that write.
// It holds across save/load (the registry is in the AI's saved native state) and on 1/2/4/8 workers.
void battle_shares_one_registry() {
    namespace lua = eawr::script::authoritative;
    namespace foc = eawr::script::foc;
    namespace tactical = eawr::sim::tactical;
    const auto scorer = [] {
        lua::ModuleManifest manifest;
        expect(manifest.add("data/scripts/miscellaneous/SharedProbe.lua",
            "function Base_Definitions() ServiceRate=0; pump_n=0; GlobalValue.Set(\"MOD_ID\", \"ICW\"); GlobalValue.Set(\"MOD_NAME\", \"PROBE\") end\n"
            // The pump runs inside the scorer's visits: from its third run it writes LATE, a write made DURING a visit.
            "function main() while true do pump_n=pump_n+1; if pump_n >= 3 then GlobalValue.Set(\"LATE\", pump_n) end coroutine.yield(true) end end\n"
            "function Game_Mode_Starting_Event(mode, map) end\n"
            "function Get_Game_Stat_For_Control_ID(player, control, for_tactical) return tostring((GlobalValue.Get(control))) end\n").has_value(),
            "the shared-registry scoring module is admitted");
        return eawr::platform::BattleScoring::from_scripts(std::move(manifest), "SharedProbe", "synthetic");
    };
    foc::AiSetup base;
    base.players = {{1, "SYNTHETIC", false, true, ""}, {2, "SYNTHETIC", false, false, ""}};
    base.freestore_module = "Data/Scripts/FreeStore/SharedFree.lua";
    // The goal system owns the battle's registry; a synthetic one with no goals is enough to stand it up.
    base.bounds = foc::AiBounds{eawr::script::numeric::LuaNumber(-1000), eawr::script::numeric::LuaNumber(1000),
        eawr::script::numeric::LuaNumber(1000), eawr::script::numeric::LuaNumber(-1000)};
    base.xml = {{"data/xml/gameconstants.xml", "<Root/>"}};
    // #9160: an object script reads the scorer's start write too, and writes back.
    constexpr tactical::TypeId scripted_type = 100;
    foc::AiType scripted;
    scripted.type_id = scripted_type; scripted.name = "SYNTHETIC_SHIP"; scripted.lua_script = "ObjectScript_SharedProbe";
    base.content.types = {scripted};
    std::map<std::string, std::string> modules{
        {"Data/Scripts/GameObject/OBJECTSCRIPT_SHAREDPROBE.lua",
            "function Base_Definitions() ServiceRate=0 end\n"
            "function main() GlobalValue.Set(\"OBJECT_SEEN\", string.lower(GlobalValue.Get(\"MOD_NAME\")))\n"
            "  while true do local late = GlobalValue.Get(\"LATE\"); if late ~= nil then GlobalValue.Set(\"OBJECT_LATE\", late) end\n"
            "    coroutine.yield(true) end end\n"},
        {"Data/Scripts/FreeStore/SharedFree.lua",
            "function Base_Definitions() ServiceRate=0; UnitServiceRate=0\n"
            "  GlobalValue.Set(\"SEEN\", string.lower(GlobalValue.Get(\"MOD_ID\")))\n"
            "  GlobalValue.Set(\"MOD_ID\", \"changed\")\nend\n"
            "function main() while true do local late = GlobalValue.Get(\"LATE\"); if late ~= nil then GlobalValue.Set(\"FREE_LATE\", late) end\n"
            "  coroutine.yield(true) end end\n"},
        {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};
    for (const auto name : {"PGCommands", "PGBaseDefinitions", "PGBase", "PGDebug", "PGEvents", "PGTaskForce"})
        modules.emplace(std::string("Data/Scripts/Library/") + name + ".lua", "");
    tactical::TacticalSetup world_setup;
    world_setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    tactical::UnitState ship;
    ship.entity_id = 1; ship.type_id = scripted_type; ship.owner = 1;
    world_setup.units = {ship};
    const auto answer = [](eawr::platform::BattleScoring& scoring, const char* key) {
        const auto value = scoring.query(1, key);
        return value ? value.value() : "error: " + value.error().message;
    };
    std::vector<std::string> golden;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto scoring = scorer();
        expect(scoring.has_value(), "the shared-registry scorer starts");
        if (!scoring) return;
        std::shared_ptr<eawr::platform::BattleScoring> live = std::move(scoring).value();
        auto setup = base;
        setup.scoring = live;
        auto world = tactical::TacticalSession::create(world_setup);
        expect(world.has_value(), "the synthetic battle world starts");
        if (!world) return;
        auto session = foc::create_session(std::move(world).value(), setup, modules);
        expect(session.has_value(), "the battle with scoring and a goal-system AI starts: " + (session ? std::string() : session.error().message));
        if (!session) return;
        std::vector<std::string> hashes;
        for (unsigned frame = 0; frame < 3; ++frame) {
            const auto tick = session.value().step(executor);
            if (!tick) { expect(false, "the shared-registry battle steps: " + tick.error().message); return; }
            // The goal system's startup notes are warnings; a script fault (string.lower(nil)) is an error.
            const auto& diagnostics = tick.value().scripts.diagnostics;
            const auto fault = std::find_if(diagnostics.begin(), diagnostics.end(), [](const auto& diagnostic) {
                return diagnostic.code != std::string(lua::codes::script_warning);
            });
            expect(fault == diagnostics.end(), "the AI script reads the scoring script's MOD_ID without a fault: "
                + (fault == diagnostics.end() ? std::string() : fault->code + " " + fault->message));
            hashes.push_back(tick.value().state_sha256);
        }
        // Save, then continue both the original and a restore with a newly started scorer, whose start writes are dropped.
        const auto saved = session.value().save_scripts();
        const auto checkpoint = session.value().world().save_checkpoint_state();
        auto restored_scoring = scorer();
        auto restored_world = tactical::TacticalSession::from_replay(session.value().record());
        expect(saved && checkpoint && restored_scoring && restored_world, "the shared-registry battle saves");
        if (!saved || !checkpoint || !restored_scoring || !restored_world) return;
        std::shared_ptr<eawr::platform::BattleScoring> reloaded = std::move(restored_scoring).value();
        auto restored_setup = base;
        restored_setup.scoring = reloaded;
        auto prepared = foc::prepare_session(restored_setup, modules);
        expect(prepared && restored_world.value().load_checkpoint_state(checkpoint.value()), "the restored battle prepares");
        if (!prepared) return;
        auto restored = lua::ScriptedTacticalSession::restore(std::move(restored_world).value(), std::move(prepared.value().scripts), saved.value());
        expect(restored && prepared.value().bind(restored.value()), "the restored battle binds its scorer to the saved registry");
        if (!restored) return;
        const auto original_tick = session.value().step(executor);
        const auto restored_tick = restored.value().step(executor);
        expect(original_tick && restored_tick && original_tick.value().state_sha256 == restored_tick.value().state_sha256,
            "the restored battle continues with the same world, script and registry state");
        if (original_tick) hashes.push_back(original_tick.value().state_sha256);
        expect(answer(*live, "SEEN") == "icw" && answer(*live, "MOD_ID") == "changed",
            "the scorer reads the AI script's writes, over its own start write, from the one registry: " + answer(*live, "SEEN"));
        expect(answer(*live, "OBJECT_SEEN") == "probe" && answer(*reloaded, "OBJECT_SEEN") == "probe",
            "an object script reads the scorer's start write and the scorer reads the object script's: " + answer(*live, "OBJECT_SEEN"));
        // #9160: a write the scorer makes during a visit reaches the registry (the before-world commit), and a restore keeps
        // the AI script's later overwrite of the scorer's start write (a re-seed would bring ICW back).
        expect(answer(*live, "LATE") != "nil", "a scorer write made during a visit is committed to the one registry");
        expect(answer(*reloaded, "SEEN") == "icw" && answer(*reloaded, "MOD_ID") == "changed" && answer(*reloaded, "LATE") != "nil",
            "a restored scorer reads the saved registry and the restore does not re-seed the start write: " + answer(*reloaded, "MOD_ID"));
        // The scorer reads its own staged write even when nobody commits it, so LATE alone does not prove the commit: the
        // object script and the AI script must have read this tick's value in their own services after the visit.
        for (auto* scoring_copy : {live.get(), reloaded.get()}) {
            const auto late = answer(*scoring_copy, "LATE");
            expect(late != "nil" && answer(*scoring_copy, "OBJECT_LATE") == late && answer(*scoring_copy, "FREE_LATE") == late,
                "object and AI scripts read a scorer write made during the same tick's visit: " + late + ", object "
                    + answer(*scoring_copy, "OBJECT_LATE") + ", AI " + answer(*scoring_copy, "FREE_LATE"));
        }
        if (golden.empty()) golden = hashes;
        else expect(golden == hashes, "the shared-registry battle hashes are equal on 1/2/4/8 workers");
    }
}

// L-55 (#8532): a campaign battle continues the campaign's registry. The battle starts from the link's seed (an AI script
// reads a campaign key at its first service), and the link receives the battle's registry after the start, after each
// service that wrote it and after a restore, so the campaign owner can write it back when the battle ends.
void campaign_battle_continues_registry() {
    namespace lua = eawr::script::authoritative;
    namespace foc = eawr::script::foc;
    namespace tactical = eawr::sim::tactical;
    // The production link over the real story-owned store: its checked commit and quotas, not a stand-in.
    struct Adapter final : eawr::campaign::CampaignGlobalStore {
        explicit Adapter(std::shared_ptr<eawr::campaign::GalacticStoryGlobals> s) : store_(std::move(s)) {}
        const Registry* values() const override { return &store_->values(); }
        void commit(lua::ServiceReport& report) override { store_->commit(report); }
        void notes(std::vector<eawr::core::LoadNote>&) override {}
        std::shared_ptr<eawr::campaign::GalacticStoryGlobals> store_;
    };
    struct Owner {
        std::shared_ptr<eawr::campaign::GalacticStoryGlobals> store = std::make_shared<eawr::campaign::GalacticStoryGlobals>();
        std::shared_ptr<eawr::campaign::CampaignBattleGlobals> link;
        explicit Owner(const std::map<std::string, std::string>& rows, bool with_flag) {
            eawr::campaign::GalacticStoryGlobals::Values start;
            for (const auto& [key, value] : rows) start.emplace(key, value);
            if (with_flag) start.emplace("STALE", eawr::campaign::GalacticStoryGlobals::Scalar(std::in_place_type<bool>, true));
            store->activate(std::move(start));
            link = std::make_shared<eawr::campaign::CampaignBattleGlobals>(std::make_shared<Adapter>(store));
        }
        [[nodiscard]] std::string text(const std::string& key) const {
            const auto found = store->values().find(key);
            const auto* value = found == store->values().end() ? nullptr : std::get_if<std::string>(&found->second);
            return value ? *value : std::string("<absent>");
        }
    };
    foc::AiSetup base;
    base.players = {{1, "SYNTHETIC", false, true, ""}, {2, "SYNTHETIC", false, false, ""}};
    base.freestore_module = "Data/Scripts/FreeStore/CampaignFree.lua";
    base.bounds = foc::AiBounds{eawr::script::numeric::LuaNumber(-1000), eawr::script::numeric::LuaNumber(1000),
        eawr::script::numeric::LuaNumber(1000), eawr::script::numeric::LuaNumber(-1000)};
    base.xml = {{"data/xml/gameconstants.xml", "<Root/>"}};
    std::map<std::string, std::string> modules{
        {"Data/Scripts/FreeStore/CampaignFree.lua",
            "function Base_Definitions() ServiceRate=0; UnitServiceRate=0\n"
            "  GlobalValue.Set(\"SEEN_MAP\", string.lower(GlobalValue.Get(\"Galactic_Map\")))\n"
            "  GlobalValue.Set(\"STALE\", nil)\nend\n"
            "function main() while true do coroutine.yield(true) end end\n"},
        {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};
    for (const auto name : {"PGCommands", "PGBaseDefinitions", "PGBase", "PGDebug", "PGEvents", "PGTaskForce"})
        modules.emplace(std::string("Data/Scripts/Library/") + name + ".lua", "");
    tactical::TacticalSetup world_setup;
    world_setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    const eawr::platform::ThreadWorkerAdapter executor(2);
    Owner campaign({{"Galactic_Map", "SYNTHETIC_MAP"}}, true);
    auto setup = base;
    setup.campaign_globals = campaign.link;
    auto world = tactical::TacticalSession::create(world_setup);
    expect(world.has_value(), "the campaign battle world starts");
    if (!world) return;
    auto session = foc::create_session(std::move(world).value(), setup, modules);
    expect(session.has_value(), "a campaign battle with a goal-system AI starts");
    if (!session) return;
    for (unsigned frame = 0; frame < 2; ++frame) {
        const auto tick = session.value().step(executor);
        if (!tick) { expect(false, "the campaign battle steps: " + tick.error().message); return; }
        const auto& diagnostics = tick.value().scripts.diagnostics;
        expect(std::none_of(diagnostics.begin(), diagnostics.end(), [](const auto& diagnostic) {
            return diagnostic.code != std::string(lua::codes::script_warning);
        }), "#8532: the AI script reads the campaign key without a fault");
    }
    // The battle ends: its registry is written back through the session's own link into the campaign's store.
    expect(static_cast<bool>(campaign.link->write_back()), "#8532: the write-back at the battle's end succeeds");
    expect(campaign.text("SEEN_MAP") == "synthetic_map" && campaign.text("Galactic_Map") == "SYNTHETIC_MAP" && campaign.text("STALE") == "<absent>"
        && !campaign.store->values().contains("STALE"),
        "#8532: the battle's writes and deletes reach the campaign registry: " + campaign.text("SEEN_MAP"));
    // A restored battle republishes its saved registry (the owner's copy is runtime only), without reseeding.
    const auto saved = session.value().save_scripts();
    const auto checkpoint = session.value().world().save_checkpoint_state();
    auto restored_world = tactical::TacticalSession::from_replay(session.value().record());
    Owner other({{"Galactic_Map", "OTHER"}}, false);
    auto restored_setup = base;
    restored_setup.campaign_globals = other.link;
    auto prepared = foc::prepare_session(restored_setup, modules);
    expect(saved && checkpoint && restored_world && prepared && restored_world.value().load_checkpoint_state(checkpoint.value()),
        "the campaign battle saves and prepares a restore");
    if (!saved || !checkpoint || !restored_world || !prepared) return;
    auto restored = lua::ScriptedTacticalSession::restore(std::move(restored_world).value(), std::move(prepared.value().scripts), saved.value());
    expect(restored && prepared.value().bind(restored.value()), "the restored campaign battle binds");
    expect(static_cast<bool>(other.link->write_back()) && other.text("SEEN_MAP") == "synthetic_map" && other.text("Galactic_Map") == "SYNTHETIC_MAP",
        "#8532: a restore publishes the saved battle registry and does not reseed from the campaign");
}


// ---- The scoring script lists the battle's objects (Find_All_Objects_Of_Type) ----------------------------------------
// The mod's spectator library (our own words: a player's selectable objects decide whether it still fights; a
// player with none gets the whole map revealed) runs in the scoring script, which lives in the game's Lua environment.
// Synthetic data only; the snapshot is built by hand so the rows are known.
eawr::sim::tactical::TacticalSnapshot battle_snapshot(const std::uint64_t tick,
    const std::vector<std::array<std::uint64_t, 3>>& rows /* entity, type name hash id, owner */) {
    namespace tactical = eawr::sim::tactical;
    std::vector<tactical::SnapshotPlayer> players;
    players.push_back({1, 1, false, false});
    players.push_back({2, 2, false, false});
    std::vector<tactical::TacticalInstance> instances;
    for (const auto& row : rows) {
        tactical::TacticalInstance instance;
        instance.entity_id = row[0];
        instance.type_id = row[1];
        instance.owner = static_cast<tactical::PlayerId>(row[2]);
        instances.push_back(instance);
    }
    return tactical::TacticalSnapshot(tick, std::move(players), std::move(instances), {});
}

eawr::units::UnitTables live_tables() {
    eawr::units::UnitTables tables;
    tables.categories = {{"Capital", 1}, {"Fighter", 2}};
    tables.properties = {{"Heavy", 4}};
    eawr::units::UnitType plain;
    plain.id = "Plain_Ship";
    plain.category_bits = 1;
    plain.selectable = true;
    tables.units.push_back(plain);
    eawr::units::UnitType hero;
    hero.id = "Hero_Ship";
    hero.category_bits = 2;
    hero.property_bits = 4;
    hero.selectable = false;
    tables.units.push_back(hero);
    return tables;
}

const std::string live_module =
    "function Base_Definitions() ServiceRate = 0 end\n"
    "function main() while true do coroutine.yield(true) Probe_Service() end end\n"
    "function Game_Mode_Starting_Event(mode, map) end\n"
    "function Get_Game_Stat_For_Control_ID(player, control, for_tactical) return tostring((GlobalValue.Get(control))) end\n"
    "function TestValid(wrapper) if wrapper == nil then return false end return wrapper.Is_Valid() end\n"
    "function Count_Selectable(player)\n"
    "  local list = Find_All_Objects_Of_Type(player)\n"
    "  if list == nil then return -1 end\n"
    "  local n = 0\n"
    "  for _, unit in pairs(list) do if TestValid(unit) and unit.Is_Selectable() then n = n + 1 end end\n"
    "  return n\nend\n"
    "function Probe_Service()\n"
    "  local empire, rebel = Find_Player(\"Empire\"), Find_Player(\"Rebel\")\n"
    "  local mine = Find_All_Objects_Of_Type(empire)\n"
    "  GlobalValue.Set(\"E_ALL\", table.getn(mine))\n"
    "  GlobalValue.Set(\"E_SEL\", Count_Selectable(empire))\n"
    "  GlobalValue.Set(\"R_ALL\", table.getn(Find_All_Objects_Of_Type(rebel)))\n"
    "  GlobalValue.Set(\"BY_TYPE\", table.getn(Find_All_Objects_Of_Type(Find_Object_Type(\"Plain_Ship\"))))\n"
    "  GlobalValue.Set(\"BY_NAME_OWNER\", table.getn(Find_All_Objects_Of_Type(\"Plain_Ship\", rebel)))\n"
    "  GlobalValue.Set(\"OWNER_NAME\", table.getn(Find_All_Objects_Of_Type(rebel, \"Hero_Ship\")))\n"
    "  GlobalValue.Set(\"BY_CATEGORY\", table.getn(Find_All_Objects_Of_Type(\"Capital\")))\n"
    "  GlobalValue.Set(\"BY_CATEGORIES\", table.getn(Find_All_Objects_Of_Type(\"Capital | Fighter\")))\n"
    "  GlobalValue.Set(\"BY_PROPERTY\", table.getn(Find_All_Objects_Of_Type(\"Heavy\")))\n"
    "  local first = mine[1]\n"
    "  if Saved == nil then Saved = first end\n"
    "  GlobalValue.Set(\"FIRST\", first.Get_Type().Get_Name() .. \"/\" .. first.Get_Owner().Get_Faction_Name())\n"
    "  GlobalValue.Set(\"SAVED_VALID\", tostring(Saved.Is_Valid()))\n"
    "  GlobalValue.Set(\"SAVED_TYPE\", tostring((Saved.Get_Type())))\n"
    "  GlobalValue.Set(\"SAVED_SELECTABLE\", tostring((Saved.Is_Selectable())))\n"
    "end\n";

void scoring_lists_live_objects() {
    namespace tactical = eawr::sim::tactical;
    const auto plain = eawr::battle::type_id("Plain_Ship");
    const auto hero = eawr::battle::type_id("Hero_Ship");
    auto scored = create_with_catalog(live_module, std::nullopt, live_tables());
    expect(scored->scoring != nullptr, "the live-object scoring module starts: " + scored->failure);
    if (!scored->scoring) return;
    auto& scoring = *scored->scoring;
    const auto visit = [&](const tactical::TacticalSnapshot& snapshot) {
        const auto result = scoring.visit(snapshot);
        expect(static_cast<bool>(result), "a visit with live objects does not fail: " + (result ? std::string() : result.error().message));
    };
    const auto answer = [&](const char* key) {
        const auto value = scoring.query(1, key);
        return value ? value.value() : "error: " + value.error().message;
    };
    // Empire: Hero_Ship 10 (not selectable), Plain_Ship 11 (selectable). Rebel: Plain_Ship 12, Hero_Ship 13.
    const auto first = battle_snapshot(1, {{10, hero, 1}, {11, plain, 1}, {12, plain, 2}, {13, hero, 2}});
    visit(first);
    visit(first);
    expect(answer("E_ALL") == "2" && answer("R_ALL") == "2", "a player filter lists that player's objects: " + answer("E_ALL") + "," + answer("R_ALL"));
    expect(answer("E_SEL") == "1", "Is_Selectable follows the type's SELECTABLE behaviour: " + answer("E_SEL"));
    expect(answer("BY_TYPE") == "2" && answer("BY_NAME_OWNER") == "1" && answer("OWNER_NAME") == "1",
        "a type handle, a type name and a player filter combine in any order: " + answer("BY_TYPE") + "," + answer("BY_NAME_OWNER") + "," + answer("OWNER_NAME"));
    expect(answer("BY_CATEGORY") == "2" && answer("BY_CATEGORIES") == "4" && answer("BY_PROPERTY") == "2",
        "category names, a `|` list and a property name filter by the type's tags: " + answer("BY_CATEGORY") + "," + answer("BY_CATEGORIES") + "," + answer("BY_PROPERTY"));
    expect(answer("FIRST") == "PLAIN_SHIP/EMPIRE", "RGC-113: the newest object is first and answers its type and owner: " + answer("FIRST"));
    expect(answer("SAVED_VALID") == "true" && answer("SAVED_SELECTABLE") == "true", "a held object is valid while it lives");
    // Object 11 is destroyed: the held handle stops being valid and answers nothing, and the lists follow the new tick.
    const auto second = battle_snapshot(2, {{10, hero, 1}, {12, plain, 2}, {13, hero, 2}});
    visit(second);
    expect(answer("E_ALL") == "1" && answer("E_SEL") == "0", "the lists follow the completed tick: " + answer("E_ALL") + "," + answer("E_SEL"));
    expect(answer("SAVED_VALID") == "false" && answer("SAVED_TYPE") == "nil" && answer("SAVED_SELECTABLE") == "nil",
        "a destroyed object is invalid and answers nothing: " + answer("SAVED_VALID") + "," + answer("SAVED_TYPE") + "," + answer("SAVED_SELECTABLE"));
    // The listing is a pure function of the snapshot: a restored copy of the same state gives the same answers.
    const auto saved = scoring.save();
    expect(static_cast<bool>(saved), "a scorer holding object handles saves");
    if (saved) {
        auto restored = take(scoring.fresh());
        expect(static_cast<bool>(restored->load(saved.value())), "and loads");
        expect(static_cast<bool>(restored->visit(second)), "the restored scorer visits the same snapshot");
        const auto value = restored->query(1, "SAVED_VALID");
        expect(value && value.value() == "false", "a handle held in the saved script state stays an object of the same identity");
    }
}

// Retail (debug build, rig run in the GameScoring state): a filter nothing recognizes, or none, is logged as an error of the
// call and stops the script's thread; the battle goes on. Here the scorer reports the original's text, the thread ends, and
// neither a visit nor the session fails; the faulting thread stops and reports once.
void scoring_filter_errors_end_the_script_only() {
    for (const auto& [call, text] : std::vector<std::pair<std::string, std::string>>{
             {"Find_All_Objects_Of_Type(\"No_Such_Thing\")", "FindAllObjectsOfType -- unknown filter parameter 1."},
             {"Find_All_Objects_Of_Type(Find_Player(\"Empire\"), \"No_Such_Thing\")", "FindAllObjectsOfType -- unknown filter parameter 2."},
             {"Find_All_Objects_Of_Type()", "FindAllObjectsOfType -- Expected a filter parameter."},
             {"Find_All_Objects_Of_Type(Find_Player(\"Nobody\"))", "FindAllObjectsOfType -- Expected a filter parameter."}}) {
        const std::string module =
            "function Base_Definitions() ServiceRate = 0 end\n"
            "function main() while true do coroutine.yield(true) Probe_Service() end end\n"
            "function Game_Mode_Starting_Event(mode, map) end\n"
            "function Get_Game_Stat_For_Control_ID(player, control, for_tactical) return 0 end\n"
            "function Probe_Service() local ignored = " + call + " end\n";
        auto scored = create_with_catalog(module, std::nullopt, live_tables());
        expect(scored->scoring != nullptr, "the filter-error module starts: " + scored->failure);
        if (!scored->scoring) return;
        const auto snapshot = battle_snapshot(1, {{10, eawr::battle::type_id("Plain_Ship"), 1}});
        for (int visit = 0; visit < 3; ++visit) {
            const auto result = scored->scoring->visit(snapshot);
            expect(static_cast<bool>(result), "a faulting scoring script does not fail the visit: " + call
                + (result ? std::string() : " " + result.error().message));
        }
        const auto reports = scored->scoring->take_diagnostics();
        const auto reported = std::any_of(reports.begin(), reports.end(), [&](const auto& report) {
            return report.message.find(text) != std::string::npos; });
        expect(reported, "the original's text is reported: " + text);
        expect(std::none_of(reports.begin() + (reports.empty() ? 0 : 1), reports.end(), [&](const auto& report) {
            return report.message.find(text) != std::string::npos; }), "an ended script reports once, not on every visit");
    }
}

// A scoring module that cannot be mounted (not authored, or an error in its own top level) is a script that does not start:
// the creation and every visit succeed, the report names the scoring script, and the battle goes on without it (L-60).
void scoring_module_that_cannot_load_reports_only() {
    namespace lua = eawr::script::authoritative;
    for (const auto& [label, module_text] : std::vector<std::pair<std::string, std::optional<std::string>>>{
             {"not authored", std::nullopt},
             {"error at its top level", std::string("error(\"scoring module cannot start\")\n")}}) {
        lua::ModuleManifest manifest;
        if (module_text) expect(manifest.add("data/scripts/miscellaneous/CannotLoad.lua", *module_text).has_value(), "the module is admitted: " + label);
        auto scored = eawr::platform::BattleScoring::from_scripts(std::move(manifest), "CannotLoad", "synthetic");
        expect(static_cast<bool>(scored), "a scoring module that cannot load does not stop the battle start: " + label
            + (scored ? std::string() : " " + scored.error().message));
        if (!scored) continue;
        const auto reports = scored.value()->take_diagnostics();
        expect(!reports.empty() && std::all_of(reports.begin(), reports.end(), [](const auto& report) {
            return report.message.find("scoring script") != std::string::npos || report.message.find("scoring module") != std::string::npos; }),
            "the script that cannot load is reported as a script report: " + label);
        const auto snapshot = battle_snapshot(1, {{10, eawr::battle::type_id("Plain_Ship"), 1}});
        for (int visit = 0; visit < 3; ++visit) {
            const auto result = scored.value()->visit(snapshot);
            expect(static_cast<bool>(result), "a visit with no scoring script does not fail: " + label
                + (result ? std::string() : " " + result.error().message));
        }
    }
}

// FogOfWar.Reveal_All(player) names a player for the scorer's owner, each once however often the script asks.
void scoring_reveal_all_names_players() {
    namespace tactical = eawr::sim::tactical;
    const std::string module =
        "function Base_Definitions() ServiceRate = 0 end\n"
        "function main() while true do coroutine.yield(true) Probe_Service() end end\n"
        "function Game_Mode_Starting_Event(mode, map) end\n"
        "function Get_Game_Stat_For_Control_ID(player, control, for_tactical) return 0 end\n"
        "function Probe_Service()\n"
        "  FogOfWar.Reveal_All(Find_Player(\"Rebel\"))\n"
        "  FogOfWar.Reveal_All(Find_Player(\"Rebel\"))\nend\n";
    auto scored = create_with_catalog(module, std::nullopt, live_tables());
    expect(scored->scoring != nullptr, "the reveal module starts: " + scored->failure);
    if (!scored->scoring) return;
    const auto snapshot = battle_snapshot(1, {{10, eawr::battle::type_id("Plain_Ship"), 1}});
    expect(static_cast<bool>(scored->scoring->visit(snapshot)) && static_cast<bool>(scored->scoring->visit(snapshot)), "the reveal visits run");
    const auto reveals = scored->scoring->take_reveals();
    expect(reveals.size() == 1 && reveals.front() == 2, "Reveal_All(Rebel) asks for player 2 once");
    expect(scored->scoring->take_reveals().empty(), "a take empties the pending reveals");
}

void scoring_reveal_survives_save() {
    namespace auth = eawr::script::authoritative;
    namespace foc = eawr::script::foc;
    namespace tactical = eawr::sim::tactical;
    const auto setup = [] {
        auto scored = create_with_catalog(
            "function Base_Definitions() ServiceRate = 0 end\n"
            "function Game_Mode_Starting_Event(mode, map) end\n"
            "function main()\n"
            "  coroutine.yield(true)\n"
            "  coroutine.yield(true)\n"
            "  FogOfWar.Reveal_All(Find_Player(\"Rebel\"))\n"
            "  while true do coroutine.yield(true) end\nend\n", std::nullopt, live_tables());
        expect(scored->scoring != nullptr, "the battle reveal module starts: " + scored->failure);
        foc::AiSetup ai;
        ai.players = {{1, "EMPIRE", false, true, ""}, {2, "REBEL", false, false, ""}};
        ai.freestore_module = "Data/Scripts/FreeStore/Idle.lua";
        ai.scoring = std::move(scored->scoring);
        return ai;
    };
    const eawr::script::ScriptModules modules{
        {"Data/Scripts/FreeStore/Idle.lua", "function Base_Definitions() ServiceRate=0 end\n"
            "function main() while true do coroutine.yield(true) end end\n"}};
    tactical::TacticalSetup world;
    world.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    std::vector<std::string> golden;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto battle = take(foc::create_session(take(tactical::TacticalSession::create(world)), setup(), modules));
        std::vector<std::string> hashes;
        auto tick = take(battle.step(executor));
        for (unsigned frame = 1; frame <= 5; ++frame) {
            const auto at = " at tick " + std::to_string(frame);
            const auto reveals = std::count_if(tick.scripts.commands.begin(), tick.scripts.commands.end(),
                [](const auto& command) { return command.verb == foc::verb_reveal_all; });
            expect(reveals == (frame == 3 ? 1 : 0), "only the third tick has a pending reveal" + at);
            hashes.push_back(tick.state_sha256);

            const auto saved = take(battle.save_scripts());
            const auto checkpoint = take(battle.world().save_checkpoint_state());
            auto rebuilt = take(tactical::TacticalSession::from_replay(battle.record()));
            take(rebuilt.load_checkpoint_state(checkpoint));
            auto prepared = take(foc::prepare_session(setup(), modules));
            auto restored = auth::ScriptedTacticalSession::restore(std::move(rebuilt), std::move(prepared.scripts), saved);
            tick = take(battle.step(executor));
            if (!restored) {
                expect(false, "restore failed" + at + ": " + restored.error().code + " " + restored.error().message);
                continue;
            }
            take(prepared.bind(restored.value()));
            const auto next = take(restored.value().step(executor));
            expect(!tick.state_sha256.empty() && next.state_sha256 == tick.state_sha256,
                "the next state hash matches after restoring the save" + at);
        }
        if (golden.empty()) golden = hashes;
        else expect(hashes == golden, "the reveal battle hashes agree on 1/2/4/8 workers");
    }
}

// The failing side of the fault policy (FH-17, #9921's allow-list): only the codes a script's own content raises are
// reported and survived; a host refusal (a 0209 "cannot allocate a Lua state", an invalid or unroutable request, a refused
// save or load) and any code added later keep failing the battle start and the visit. A host failure cannot be provoked
// from script text, so the policy is pinned over every code of the scheduler.
void scoring_fault_policy_is_an_allow_list() {
    namespace codes = eawr::script::authoritative::codes;
    using eawr::platform::is_scoring_creation_fault;
    using eawr::platform::is_scoring_script_report;
    for (const auto code : {codes::module_rejected, codes::script_error, codes::instruction_budget, codes::identity_quota, codes::logical_quota}) {
        expect(is_scoring_creation_fault(code) && is_scoring_script_report(code), "a script's own fault is survived: " + std::string(code));
    }
    for (const auto code : {codes::invalid_request, codes::missing_api, codes::unsupported_api, codes::script_warning}) {
        expect(!is_scoring_creation_fault(code) && is_scoring_script_report(code),
            "a running script's report is survived, a creation with it still fails: " + std::string(code));
    }
    for (const auto code : {codes::protected_binding, codes::weak_or_finalizer, codes::forbidden_capability, codes::impure_comparator,
            codes::session_abort, codes::save_refused, codes::load_rejected, codes::command_unroutable, codes::script_log,
            std::string_view("EAWR-SCRIPT-0299"), std::string_view("EAWR-VIEWER-SCORING"), std::string_view()}) {
        expect(!is_scoring_creation_fault(code) && !is_scoring_script_report(code),
            "a host refusal or an unknown code still fails: " + std::string(code));
    }
}

const std::string results_module =
    "function Base_Definitions() ServiceRate = 0 end\n"
    "function main() while true do coroutine.yield(true) Probe_Service() end end\n"
    "function Game_Mode_Starting_Event(mode, map) end\n"
    "function Get_Game_Stat_For_Control_ID(player, control, for_tactical)\n"
    "  if control == \"BAD\" then error(\"no value for this control\") end\n"
    "  if control == \"ENGINE\" then local ignored = Find_All_Objects_Of_Type() end\n"
    "  return 5\nend\n"
    "function Probe_Service() end\n";

// L-60: the debug build drops the script after an engine function error; a Lua runtime error only stops its thread.
void scoring_engine_function_error_drops_the_script() {
    const auto module = [](const std::string& body) {
        return "function Base_Definitions() ServiceRate = 0 end\n"
               "function main() while true do coroutine.yield(true) Probe_Service() end end\n"
               "function Game_Mode_Starting_Event(mode, map) end\n"
               "function Get_Game_Stat_For_Control_ID(player, control, for_tactical) return 5 end\n"
               "function Probe_Service() " + body + " end\n";
    };
    const auto snapshot = battle_snapshot(1, {{10, eawr::battle::type_id("Plain_Ship"), 1}});
    auto engine = create_with_catalog(module("local ignored = Find_All_Objects_Of_Type()"), std::nullopt, live_tables());
    auto thread = create_with_catalog(module("error(\"scoring thread error\")"), std::nullopt, live_tables());
    expect(engine->scoring && thread->scoring, "the modules start");
    if (!engine->scoring || !thread->scoring) return;
    for (int visit = 0; visit < 4; ++visit) {
        expect(static_cast<bool>(engine->scoring->visit(snapshot)) && static_cast<bool>(thread->scoring->visit(snapshot)),
            "no report fails a visit");
    }
    const auto ended = engine->scoring->query(1, "ANY");
    expect(!ended && ended.error().message.find("has ended") != std::string::npos,
        "after an engine function error the script is gone: " + (ended ? ended.value() : ended.error().message));
    const auto reports = engine->scoring->take_diagnostics();
    expect(std::any_of(reports.begin(), reports.end(), [](const auto& report) {
        return report.message.find("ended after an engine function error") != std::string::npos; }), "the end of the script is reported");
    const auto stopped = thread->scoring->query(1, "ANY");
    expect(stopped && stopped.value() == "5", "a Lua runtime error stops its thread only: the script still answers queries: "
        + (stopped ? stopped.value() : stopped.error().message));
    // A call the host cannot answer in the results phase (the battle's objects are not available there) is the host's gap,
    // not the original's engine error: that call gives no value and the script stays.
    const std::string listing =
        "function Base_Definitions() ServiceRate = 0 end\nfunction main() end\n"
        "function Game_Mode_Starting_Event(mode, map) end\n"
        "function Get_Game_Stat_For_Control_ID(player, control, for_tactical)\n"
        "  if control == \"LIST\" then local ignored = Find_All_Objects_Of_Type(Find_Player(\"Empire\")) end\n"
        "  return 5\nend\n";
    auto phase = create_with_catalog(listing, std::nullopt, live_tables());
    expect(phase->scoring != nullptr, "the listing module starts: " + phase->failure);
    if (!phase->scoring) return;
    const auto unavailable = phase->scoring->query(1, "LIST");
    expect(!unavailable && unavailable.error().message.find("results call failed") != std::string::npos,
        "a listing in the results phase gives no value: " + (unavailable ? unavailable.value() : unavailable.error().message));
    const auto answered = phase->scoring->query(1, "OTHER");
    expect(answered && answered.value() == "5", "and does not drop the script: " + (answered ? answered.value() : answered.error().message));
}

// A results query whose call fails never returns the previous control's number (no stale EAWR_Result_Value).
void scoring_results_query_never_returns_a_stale_value() {
    auto scored = create_with_catalog(results_module, std::nullopt, live_tables());
    expect(scored->scoring != nullptr, "the results module starts: " + scored->failure);
    if (!scored->scoring) return;
    auto& scoring = *scored->scoring;
    const auto good = scoring.query(1, "GOOD");
    expect(good && good.value() == "5", "a control the script answers gives its number");
    const auto bad = scoring.query(1, "BAD");
    expect(!bad && bad.error().message.find("results call failed") != std::string::npos,
        "a control whose call errors gives no value, not the previous control's: " + (bad ? bad.value() : bad.error().message));
    const auto again = scoring.query(1, "GOOD");
    expect(again && again.value() == "5", "a Lua error in one call leaves the script: the next control is answered");
    const auto engine = scoring.query(1, "ENGINE");
    expect(!engine && engine.error().message.find("results call failed") != std::string::npos,
        "an engine function error in the results call gives no value: " + (engine ? engine.value() : engine.error().message));
    const auto gone = scoring.query(1, "GOOD");
    expect(!gone && gone.error().message.find("has ended") != std::string::npos, "and the script is gone for the next control");
}

// Save, restore and the continuation of a scorer that holds no instance: an unmountable module, and a script the engine
// function error dropped. The aborted-start path feeds the state hash and the checkpoints on every peer.
void scoring_without_an_instance_saves_and_restores() {
    namespace lua = eawr::script::authoritative;
    const auto snapshot = battle_snapshot(1, {{10, eawr::battle::type_id("Plain_Ship"), 1}});
    const auto make_missing = [] {
        return take(eawr::platform::BattleScoring::from_scripts(lua::ModuleManifest{}, "CannotLoad", "synthetic"));
    };
    auto first = make_missing();
    auto second = make_missing();
    for (int visit = 0; visit < 2; ++visit) {
        expect(static_cast<bool>(first->visit(snapshot)) && static_cast<bool>(second->visit(snapshot)), "a scorer without an instance visits");
    }
    const auto saved = first->save();
    const auto saved_twin = second->save();
    expect(saved && saved_twin && saved.value() == saved_twin.value(), "two peers' scorers without an instance save the same bytes");
    if (!saved) return;
    auto restored = take(first->fresh());
    expect(static_cast<bool>(restored->load(saved.value())), "a scorer without an instance loads");
    const auto again = restored->save();
    expect(again && again.value() == saved.value(), "and saves the same bytes again");
    expect(static_cast<bool>(restored->visit(snapshot)) && static_cast<bool>(restored->visit(snapshot)), "the restored scorer visits");
    const auto none = restored->query(1, "ANY");
    expect(!none && none.error().message.find("has ended") != std::string::npos, "a restored scorer without an instance answers that the script has ended");

    // The same for a script that was dropped after an engine function error.
    const std::string module =
        "function Base_Definitions() ServiceRate = 0 end\n"
        "function main() while true do coroutine.yield(true) Probe_Service() end end\n"
        "function Game_Mode_Starting_Event(mode, map) end\n"
        "function Get_Game_Stat_For_Control_ID(player, control, for_tactical) return 5 end\n"
        "function Probe_Service() local ignored = Find_All_Objects_Of_Type() end\n";
    auto dropped = create_with_catalog(module, std::nullopt, live_tables());
    auto twin = create_with_catalog(module, std::nullopt, live_tables());
    if (!dropped->scoring || !twin->scoring) { expect(false, "the dropping module starts"); return; }
    for (int visit = 0; visit < 4; ++visit) {
        expect(static_cast<bool>(dropped->scoring->visit(snapshot)) && static_cast<bool>(twin->scoring->visit(snapshot)), "visits go on");
    }
    const auto dropped_saved = dropped->scoring->save();
    const auto twin_saved = twin->scoring->save();
    expect(dropped_saved && twin_saved && dropped_saved.value() == twin_saved.value(), "two peers that dropped the script save the same bytes");
    if (!dropped_saved) return;
    auto reloaded = take(dropped->scoring->fresh());
    expect(static_cast<bool>(reloaded->load(dropped_saved.value())), "a scorer whose script was dropped loads");
    const auto reloaded_saved = reloaded->save();
    expect(reloaded_saved && reloaded_saved.value() == dropped_saved.value(), "and saves the same bytes again");
    expect(static_cast<bool>(reloaded->visit(snapshot)), "and visits");
    const auto gone = reloaded->query(1, "ANY");
    expect(!gone && gone.error().message.find("has ended") != std::string::npos, "and still has no script");
}

// FogOfWar.Reveal_All returns nothing (rig run: nil, with or without further arguments).
void scoring_reveal_all_returns_nothing() {
    const std::string module =
        "function Base_Definitions() ServiceRate = 0 end\n"
        "function main() while true do coroutine.yield(true) Probe_Service() end end\n"
        "function Game_Mode_Starting_Event(mode, map) end\n"
        "function Get_Game_Stat_For_Control_ID(player, control, for_tactical) return tostring((GlobalValue.Get(control))) end\n"
        "function Probe_Service()\n"
        "  GlobalValue.Set(\"REVEAL_RESULT\", tostring((FogOfWar.Reveal_All(Find_Player(\"Rebel\")))))\n"
        "  GlobalValue.Set(\"REVEAL_EXTRA\", tostring((FogOfWar.Reveal_All(Find_Player(\"Rebel\"), 1))))\nend\n";
    auto scored = create_with_catalog(module, std::nullopt, live_tables());
    expect(scored->scoring != nullptr, "the reveal-result module starts: " + scored->failure);
    if (!scored->scoring) return;
    const auto snapshot = battle_snapshot(1, {{10, eawr::battle::type_id("Plain_Ship"), 1}});
    for (int visit = 0; visit < 3; ++visit) expect(static_cast<bool>(scored->scoring->visit(snapshot)), "the reveal visits run");
    const auto plain = scored->scoring->query(1, "REVEAL_RESULT");
    const auto extra = scored->scoring->query(1, "REVEAL_EXTRA");
    expect(plain && plain.value() == "nil" && extra && extra.value() == "nil", "Reveal_All returns nil, with or without a further argument");
}

// L-54, L-59, RGC-195..198: the scoring script runs in the game's own Lua environment, so it has GameRandom. A mod's results
// functions answer every efficiency with GameRandom.Get_Float() (the fixture is in our own words, no mod text).
const std::string random_module =
    "function Base_Definitions() end\nfunction main() end\nfunction Game_Mode_Starting_Event(mode, map) end\n"
    "function Efficiency() return GameRandom.Get_Float(), GameRandom.Get_Float() end\n"
    "function Whole(value) return string.find(tostring(value), \"^%d+$\") ~= nil end\n"
    "function Forms()\n"
    "  for draw = 1, 200 do\n"
    "    local unit, upto, between = GameRandom.Get_Float(), GameRandom.Get_Float(4), GameRandom.Get_Float(9, 5)\n"
    "    if unit < 0 or unit > 1 or upto < 0 or upto > 4 or between < 5 or between > 9 then return \"float\" end\n"
    "    local any, six, dice = GameRandom(), GameRandom(6), GameRandom(6, 1)\n"
    "    if any < 0 or any > 32766 or six < 0 or six > 6 or dice < 1 or dice > 6 then return \"integer\" end\n"
    "    if not (Whole(any) and Whole(six) and Whole(dice)) then return \"whole\" end\n"
    "    local free, whole = GameRandom.Free_Random(2, 3), GameRandom.Free_Random()\n"
    "    if whole < 0 or whole > 32766 then return \"free whole\" end\n"
    "    if free ~= 2 and free ~= 3 then return \"free\" end\n"
    "  end\n"
    "  if GameRandom(7, 7) ~= 7 or GameRandom.Get_Float(3, 3) ~= 3 then return \"equal\" end\n"
    "  return \"ok\"\nend\n"
    "function Get_Game_Stat_For_Control_ID(player, control, for_tactical)\n"
    "  if control == \"FORMS\" then return Forms() end\n"
    "  local military, kill = Efficiency()\n"
    "  if control == \"SUM\" then return military + kill end\n"
    "  return military\nend\n";

void scoring_random_draws() {
    auto scored = create_with_catalog(random_module, std::nullopt, eawr::units::UnitTables{});
    expect(scored->scoring != nullptr, "a scoring module with random results starts: " + scored->failure);
    if (!scored->scoring) return;
    const auto forms = scored->scoring->query(1, "FORMS");
    expect(forms && forms.value() == "ok", "GameRandom, Get_Float and Free_Random answer inside their bounds: "
        + (forms ? forms.value() : forms.error().message));
    const auto saved = scored->scoring->save();
    expect(static_cast<bool>(saved), "a scorer that drew random numbers saves");
    std::set<std::string> values;
    std::vector<std::string> answers;
    for (int call = 0; call < 8; ++call) {
        const auto value = scored->scoring->query(1, "IDC_MILITARY_EFFICIENCY_STATIC");
        expect(static_cast<bool>(value), "a random efficiency is a results value: " + (value ? value.value() : value.error().message));
        if (!value) return;
        const auto number = std::stod(value.value());
        expect(number >= 0.0 && number <= 1.0, "a random efficiency is from 0 to 1");
        answers.push_back(value.value());
        values.insert(value.value());
    }
    expect(values.size() > 1, "successive results calls draw new numbers");
    // The draws are a function of the battle, never of the process: a restored copy answers the same numbers.
    auto restored = take(scored->scoring->fresh());
    if (!saved || !restored->load(saved.value())) { expect(false, "the scorer with random draws restores"); return; }
    for (const auto& answer : answers) {
        const auto value = restored->query(1, "IDC_MILITARY_EFFICIENCY_STATIC");
        expect(value && value.value() == answer, "a restored scorer repeats the same draws");
    }
    // The battle's seed decides them: the same seed repeats, another seed draws other numbers, and a fresh copy keeps it.
    const auto row = [](eawr::platform::BattleScoring& scoring) {
        std::vector<std::string> out;
        for (int call = 0; call < 8; ++call) {
            const auto value = scoring.query(1, "IDC_MILITARY_EFFICIENCY_STATIC");
            out.push_back(value ? value.value() : value.error().message);
        }
        return out;
    };
    const auto seeded = [](const std::uint64_t seed) {
        return create_with_catalog(random_module, std::nullopt, eawr::units::UnitTables{}, {}, seed);
    };
    auto five = seeded(5), five_again = seeded(5), six = seeded(6);
    expect(five->scoring && five_again->scoring && six->scoring, "seeded scorers start");
    if (!five->scoring || !five_again->scoring || !six->scoring) return;
    auto five_fresh = take(five->scoring->fresh());
    const auto five_row = row(*five->scoring);
    expect(row(*five_again->scoring) == five_row, "the same battle seed gives the same draws");
    expect(row(*five_fresh) == five_row, "a fresh copy keeps the battle's seed");
    expect(row(*six->scoring) != five_row, "another battle seed gives other draws");
}

// The scoring script of an installed workshop mod answers every control the results screens ask, in a battle and at a
// campaign end. The equations stay the mod's; each control must only give a number or a text key.
int installed_mod_results(const std::string& id) {
    const auto root = eawr::testing::game_root();
    if (!root) return eawr::testing::skip_installed("SKIPPED: set EAWR_EAW_GAME_ROOT\n", 77, std::cout);
    const fs::path game(*root);
    const auto folder = galactic_test::workshop_mod_folder(id, game);
    auto layers = folder.empty() ? std::vector<eawr::vfs::LayerRoot>{} : eawr::vfs::mod_chain_roots(folder);
    if (layers.empty()) return eawr::testing::skip_installed("SKIPPED: workshop mod " + id + " is not installed on this host\n", 77, std::cout);
    layers.emplace_back("expansion", game / "corruption" / "Data");
    layers.emplace_back("base", game / "GameData" / "Data");
    std::vector<eawr::vfs::MountSpec> mounts;
    for (auto& layer : take(eawr::vfs::resolve_manifest_chain(layers))) mounts.push_back(std::move(layer.mount));
    const auto files = std::make_shared<const eawr::vfs::Vfs>(take(eawr::vfs::Vfs::mount(mounts)));
    auto loaded = take(eawr::data::load_catalog(*files, eawr::data::Profile::remake));
    const auto catalog = std::make_shared<const eawr::data::Catalog>(std::move(loaded).catalog);
    constexpr std::array controls{"IDC_YOUR_LOSS_VAL_STATIC", "IDC_ENEMY_LOSS_VAL_STATIC", "IDC_MILITARY_EFFICIENCY_STATIC",
        "IDC_KILL_EFFICIENCY_STATIC", "IDC_CONQUEST_EFFICIENCY_STATIC", "IDC_TITLE_STATIC"};
    const auto scoring = take(eawr::platform::BattleScoring::create(*files, *catalog, eawr::units::UnitTables{},
        {{1, "Empire"}, {2, "Rebel"}}, "Test_Map", eawr::sim::tactical::PlayerId{1}));
    for (const auto& report : scoring->take_diagnostics()) expect(false, "the mod's scoring script starts clean: " + report.message);
    for (const eawr::sim::tactical::PlayerId player : {1U, 2U}) {
        for (const auto* control : controls) {
            const auto value = scoring->query(player, control);
            expect(value && !value.value().empty(), std::string("the battle results answer ") + control + ": "
                + (value ? value.value() : value.error().message));
        }
    }
    eawr::platform::CampaignScoringSource source;
    source.files = files;
    source.catalog = catalog;
    source.types = std::make_shared<const eawr::units::GalacticTypeTable>(eawr::units::galactic_type_table(*catalog));
    source.campaign_name = "Installed_Mod_Scoring";
    const std::vector<eawr::platform::CampaignScoringPlayer> players{{1, "Rebel"}, {2, "Empire"}};
    const auto outcome = eawr::platform::evaluate_campaign_scoring(source, {}, players, 1);
    expect(static_cast<bool>(outcome), "the mod's scoring script answers at a campaign end: "
        + (outcome ? std::string() : outcome.error().message));
    if (outcome && outcome.value()) {
        for (const auto& efficiency : outcome.value()->efficiencies) expect(efficiency.has_value(), "a campaign efficiency is present");
        expect(!outcome.value()->title_key.empty(), "the campaign title key is present");
    } else expect(false, "the mod's scoring module mounts for a campaign");
    return checker.finish();
}

} // namespace

int main(int argc, char** argv) {
    if (!eawr::testing::support_contract_self_test()) {
        std::cerr << "FAIL: shared check/require self-test\n";
        return 1;
    }
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--installed-mod") return installed_mod_results(argv[2]);
        sibling_in_miscellaneous();
        sibling_in_library();
        outside_every_configured_directory();
        mixed_case_names();
        scoring_environment();
        scoring_player_is_human();
        scoring_string_compare();
        unprovided_names_refuse_visibly();
        type_outside_closure_refuses();
        mode_follows_domain();
        local_seat_stays_out_of_hashed_copy();
        tr_shaped_scoring();
        halo_shaped_scoring();
        absent_module_refuses();
        odd_scoring_values_do_not_refuse();
        shared_environment_stages_writes();
        battle_shares_one_registry();
        campaign_battle_continues_registry();
        scoring_lists_live_objects();
        scoring_filter_errors_end_the_script_only();
        scoring_module_that_cannot_load_reports_only();
        scoring_reveal_all_names_players();
        scoring_reveal_survives_save();
        scoring_fault_policy_is_an_allow_list();
        scoring_engine_function_error_drops_the_script();
        scoring_results_query_never_returns_a_stale_value();
        scoring_without_an_instance_saves_and_restores();
        scoring_reveal_all_returns_nothing();
        scoring_random_draws();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return checker.finish();
}
