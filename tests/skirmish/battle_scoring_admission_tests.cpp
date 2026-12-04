// ML-31/ML-38: the battle scoring manifest pins every `.lua` of the directories its scheduler searches
// (Library and Miscellaneous), so a scoring module may `require` a sibling of itself. Synthetic mounted
// data only; no game data.

#include "../support/check.hpp"
#include "../support/result.hpp"
#include "../support/self_test.hpp"
#include "../support/temp_dir.hpp"

#include "../../src/campaign/campaign_battle_globals.hpp"
#include "../../src/campaign/galactic_ai_lane_inbox.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/platform/battle_scoring.hpp"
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
    const auto seeded = scoring.share_globals([&game](const std::string& key) -> std::optional<lua::Value> {
        const auto found = game.find(key);
        if (found == game.end()) return std::nullopt;
        return found->second;
    });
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
            "function Base_Definitions() ServiceRate=0; pump_n=0; GlobalValue.Set(\"MOD_ID\", \"ICW\") end\n"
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
    std::map<std::string, std::string> modules{
        {"Data/Scripts/FreeStore/SharedFree.lua",
            "function Base_Definitions() ServiceRate=0; UnitServiceRate=0\n"
            "  GlobalValue.Set(\"SEEN\", string.lower(GlobalValue.Get(\"MOD_ID\")))\n"
            "  GlobalValue.Set(\"MOD_ID\", \"changed\")\nend\n"
            "function main() while true do coroutine.yield(true) end end\n"},
        {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};
    for (const auto name : {"PGCommands", "PGBaseDefinitions", "PGBase", "PGDebug", "PGEvents", "PGTaskForce"})
        modules.emplace(std::string("Data/Scripts/Library/") + name + ".lua", "");
    tactical::TacticalSetup world_setup;
    world_setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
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
        // #9160: a write the scorer makes during a visit reaches the registry (the before-world commit), and a restore keeps
        // the AI script's later overwrite of the scorer's start write (a re-seed would bring ICW back).
        expect(answer(*live, "LATE") != "nil", "a scorer write made during a visit is committed to the one registry");
        expect(answer(*reloaded, "SEEN") == "icw" && answer(*reloaded, "MOD_ID") == "changed" && answer(*reloaded, "LATE") != "nil",
            "a restored scorer reads the saved registry and the restore does not re-seed the start write: " + answer(*reloaded, "MOD_ID"));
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
        shared_environment_stages_writes();
        battle_shares_one_registry();
        campaign_battle_continues_registry();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return checker.finish();
}
