// ML-31/ML-38: the battle scoring manifest pins every `.lua` of the directories its scheduler searches
// (Library and Miscellaneous), so a scoring module may `require` a sibling of itself. Synthetic mounted
// data only; no game data.

#include "../support/check.hpp"
#include "../support/result.hpp"
#include "../support/self_test.hpp"
#include "../support/temp_dir.hpp"

#include "eawr/data/xml.hpp"
#include "eawr/platform/battle_scoring.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs.hpp"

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
        expect(!scoring && (scoring.error().code + scoring.error().message).find("EAWR-SCRIPT-0207") != std::string::npos,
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
    const eawr::units::UnitTables& tables, std::set<eawr::sim::tactical::PlayerId> humans = {}) {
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
        "Test_Map", local_player, std::move(humans));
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
    expect(first && first.value() == "REV,true,Space,1,nil,Plain_Ship,true,false,REBEL,none",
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
}

void unprovided_names_refuse_visibly() {
    const std::string module =
        "function Base_Definitions() Find_First_Object(\"Plain_Ship\") end\n"
        "function main() end\nfunction Game_Mode_Starting_Event(mode, map) end\n"
        "function Get_Game_Stat_For_Control_ID(player, control, for_tactical) return 0 end\n";
    auto refused = create_with_catalog(module, std::nullopt, eawr::units::UnitTables{});
    expect(refused->scoring == nullptr && refused->failure.find("does not provide Find_First_Object") != std::string::npos,
        "a name that returns data the scoring host does not provide fails with its own message: " + refused->failure);
}

// A declared type outside the battle's unit closure has no loaded facts: a fact question is refused, never a silent zero.
void type_outside_closure_refuses() {
    for (const char* call : {"Is_Hero()", "Get_Build_Cost()", "Get_Combat_Rating()"}) {
        const std::string module =
            "function Base_Definitions() local t = Find_Object_Type(\"Other_Ship\") GlobalValue.Set(\"X\", t.Get_Name()) t." + std::string(call) + " end\n"
            "function main() end\nfunction Game_Mode_Starting_Event(mode, map) end\n"
            "function Get_Game_Stat_For_Control_ID(player, control, for_tactical) return 0 end\n";
        auto refused = create_with_catalog(module, std::nullopt, eawr::units::UnitTables{});
        expect(refused->scoring == nullptr && refused->failure.find("not in the battle's unit closure") != std::string::npos,
            std::string(call) + " of a type outside the closure is refused: " + refused->failure);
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
        "  return GlobalValue.Get(\"MOD_ID\") == \"Hero_Ship\" and 7 or 0\nend\n";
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

void absent_module_refuses() {
    auto scoring = create_from({{"Scripts/Miscellaneous/Helper.lua", std::string(helper_module)}});
    expect(!scoring, "a named scoring module that is not authored still refuses");
}

} // namespace

int main() {
    if (!eawr::testing::support_contract_self_test()) {
        std::cerr << "FAIL: shared check/require self-test\n";
        return 1;
    }
    try {
        sibling_in_miscellaneous();
        sibling_in_library();
        outside_every_configured_directory();
        mixed_case_names();
        scoring_environment();
        scoring_player_is_human();
        unprovided_names_refuse_visibly();
        type_outside_closure_refuses();
        mode_follows_domain();
        local_seat_stays_out_of_hashed_copy();
        tr_shaped_scoring();
        halo_shaped_scoring();
        absent_module_refuses();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return checker.finish();
}
