// The data rules (docs/game-data-rules.md).
//
//   game_data_rules_tests contracts | stock
//
// contracts needs no game files. stock reads the installed game: the rules change nothing in a game that has the Steam data
// patch, and applied twice they give the same as once. With EAWR_COMPARE_GAME_ROOT naming a second install it also compares the
// loaded objects and maps of the two. No value from the game is kept here; it prints names only.

#include "../support/env.hpp"
#include "../support/temp_dir.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/vfs/vfs.hpp"
#include "game_data_rules.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

namespace data = eawr::data;
namespace vfs = eawr::vfs;
namespace assets = eawr::assets;

int failures = 0;
void expect(const bool condition, const std::string& message) {
    if (condition) return;
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
}

constexpr std::string_view blanks = " \t\r\n";
std::string trimmed(const std::string_view text) {
    const auto first = text.find_first_not_of(blanks);
    return first == std::string_view::npos ? std::string{} : std::string(text.substr(first, text.find_last_not_of(blanks) - first + 1));
}

// The bytes of a .meg archive with these files.
std::string meg(const std::vector<std::pair<std::string, std::string>>& entries) {
    std::string out;
    const auto number = [&](const std::size_t value, const unsigned bytes) {
        for (unsigned index = 0; index < bytes; ++index) out.push_back(static_cast<char>((value >> (8U * index)) & 0xffU));
    };
    std::size_t payload = 8;
    for (const auto& [name, bytes] : entries) payload += 2 + name.size() + 20;
    number(entries.size(), 4);
    number(entries.size(), 4);
    for (const auto& [name, bytes] : entries) { number(name.size(), 2); out += name; }
    for (std::size_t index = 0; index < entries.size(); ++index) {
        number(0, 4); // the name's CRC, which the reader does not use
        number(index, 4);
        number(entries[index].second.size(), 4);
        number(payload, 4);
        number(index, 4);
        payload += entries[index].second.size();
    }
    for (const auto& [name, bytes] : entries) out += bytes;
    return out;
}

void write(const std::filesystem::path& path, const std::string& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << bytes;
}

// Small objects with the names the rules know; every other name and number here is invented.
constexpr std::string_view objects = R"xml(<Objects>
<Planet Name="Three"><Special_Structures_Space> 3 </Special_Structures_Space></Planet>
<Planet Name="One"><Special_Structures_Space>1</Special_Structures_Space></Planet>
<UpgradeObject Name="Recharge"><Abilities SubObjectList="Yes"><Combat_Bonus_Ability Name="Recharge_Bonus">
  <Activation_Style>Ground_Automatic</Activation_Style><Ability_Recharge_Bonus_Percentage>0.75</Ability_Recharge_Bonus_Percentage>
</Combat_Bonus_Ability></Abilities></UpgradeObject>
<UpgradeObject Name="US_Strong"><Abilities SubObjectList="Yes"><Combat_Bonus_Ability Name="US_Strong_Bonus">
  <Activation_Style>Ground_Automatic</Activation_Style><Applicable_Unit_Categories>Structure</Applicable_Unit_Categories>
  <Applicable_Unit_Types></Applicable_Unit_Types><Ability_Recharge_Bonus_Percentage>-0.2</Ability_Recharge_Bonus_Percentage>
</Combat_Bonus_Ability></Abilities></UpgradeObject>
<SpaceUnit Name="Crusader_Gunship"><Max_Speed>2</Max_Speed></SpaceUnit>
<SpaceUnit Name="Wedge_XWing_Rogue"><Respawn_Whole_Team_When_Killed>No</Respawn_Whole_Team_When_Killed></SpaceUnit>
<MiscObject Name="Dummy_Barrage_Target"><Max_Speed>0</Max_Speed></MiscObject>
<Squadron Name="Underworld_TIE_Defender_Squadron"><Unit_Abilities_Data SubObjectList="Yes">
  <Unit_Ability><Type>OTHER</Type><Recharge_Seconds>7</Recharge_Seconds></Unit_Ability>
  <Unit_Ability><Type>ION_CANNON_SHOT</Type><Recharge_Seconds>7</Recharge_Seconds></Unit_Ability></Unit_Abilities_Data></Squadron>
<GroundVehicle Name="Pod_Walker"><Death_Clone>Damage_Normal, Wreck</Death_Clone></GroundVehicle>
<Container Name="Red_Squadron_Container"><Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>LUCKY_SHOT</Type>
  <Recharge_Seconds>9</Recharge_Seconds><GUI_Activated_Ability_Name>Red_Shot</GUI_Activated_Ability_Name></Unit_Ability></Unit_Abilities_Data>
  <Abilities SubObjectList="Yes"><Lucky_Shot_Attack_Ability Name="Red_Shot"><Activation_Style>User_Input</Activation_Style></Lucky_Shot_Attack_Ability>
  <Other_Ability Name="Red_Other"/></Abilities></Container>
<SpaceUnit Name="Luke_Jedi_XWing"><SpaceBehavior>TARGETING, WEAPON</SpaceBehavior><Unit_Abilities_Data SubObjectList="Yes">
  <Unit_Ability><Type>LUCKY_SHOT</Type></Unit_Ability></Unit_Abilities_Data></SpaceUnit>
<SpaceUnit Name="Pirate_Frigate"><Max_Speed>5</Max_Speed><Damage>3</Damage><Override_Bounty_SP>10</Override_Bounty_SP>
  <Override_Bounty_MP>11</Override_Bounty_MP><Tactical_Bribe_Cost>12</Tactical_Bribe_Cost>
  <Death_Clone>Damage_Normal, Pirate_Frigate_Death_Clone</Death_Clone></SpaceUnit>
<SpaceUnit Name="Pirate_Frigate_Death_Clone"><Scale_Factor>.5</Scale_Factor><Max_Speed>1</Max_Speed></SpaceUnit>
<SpaceUnit Name="Pirate_Frigate_Captain"><Variant_Of_Existing_Type>Pirate_Frigate</Variant_Of_Existing_Type><Max_Speed>8</Max_Speed></SpaceUnit>
</Objects>)xml";
constexpr std::string_view hardpoints = R"xml(<Hardpoints>
<HardPoint Name="HP_Acclamator_Weapon_BR"><Damage_Type>Right</Damage_Type></HardPoint>
<HardPoint Name="HP_Acclamator_Weapon_BL"><Damage_Type>Left</Damage_Type></HardPoint>
<HardPoint Name="HP_Crusader_Gunship_00"><Type>A</Type></HardPoint>
<HardPoint Name="HP_Crusader_Gunship_11"><Damage_Type>Own</Damage_Type></HardPoint>
</Hardpoints>)xml";

std::optional<data::Catalog> load(const std::filesystem::path& folder, const std::string& layer, const bool archived) {
    vfs::MountSpec spec{layer, folder, "data", {}};
    if (archived) spec.active_archives.push_back({folder / "game.meg", "game.meg", {}});
    auto files = vfs::Vfs::mount(std::array{spec});
    expect(files.has_value(), "the folder mounts");
    if (!files) return std::nullopt;
    auto loaded = data::load_catalog(files.value(), data::Profile::foc);
    expect(loaded.has_value(), "the catalog loads");
    if (!loaded) return std::nullopt;
    return std::move(loaded.value().catalog);
}

// The game's archive with a mod's loose files over it.
std::optional<data::Catalog> load_with_mod(const std::filesystem::path& mod, const std::filesystem::path& game) {
    const std::array specs{vfs::MountSpec{"some_mod", mod, "data", {}},
        vfs::MountSpec{"expansion", game, "data", {{game / "game.meg", "game.meg", {}}}}};
    auto files = vfs::Vfs::mount(specs);
    expect(files.has_value(), "the mod and the game mount");
    if (!files) return std::nullopt;
    auto loaded = data::load_catalog(files.value(), data::Profile::foc);
    expect(loaded.has_value(), "the catalog with a mod loads");
    if (!loaded) return std::nullopt;
    return std::move(loaded.value().catalog);
}

std::string value(const data::Catalog& catalog, const std::string_view id, const std::string_view tag) {
    const auto object = catalog.resolve(id);
    return object ? object.value().single_text(tag) : "?";
}

const data::XmlNode* node(const data::XmlNode& parent, const std::string_view name, const std::size_t index = 0) {
    std::size_t seen = 0;
    for (const auto& child : parent.children) if (child.name == name && seen++ == index) return &child;
    return nullptr;
}

std::string nested(const data::Catalog& catalog, const std::string_view id, const std::string_view list, const std::string_view entry,
    const std::string_view tag, const std::size_t index = 0) {
    const auto* definition = catalog.find(id);
    const auto* at = definition ? node(definition->root, list) : nullptr;
    if (at) at = node(*at, entry, index);
    if (at) at = node(*at, tag);
    return at ? trimmed(at->raw_text) : "-";
}

void file_order() {
    const auto ordered = [](const std::vector<std::string>& files) {
        std::string out;
        for (const auto place : data::game_object_file_order(files)) out += files[place] + " ";
        return out;
    };
    const std::string result = "Alpha.xml Starbases.xml GroundBuildablesSkirmish.xml Props_Felucia.xml Beta.xml "
        "Units_Hero_Underworld_Bossk.xml UNITS_LAND_UNDERWORLD_DISRUPTORINF.XML Units_Hero_Underworld_Silri.xml "
        "Props_Snow.xml Props_Desert.xml CIN_One.xml ";
    expect(ordered({"GroundBuildablesSkirmish.xml", "Props_Snow.xml", "Props_Desert.xml", "CIN_One.xml", "Alpha.xml", "Starbases.xml",
        "Units_Hero_Underworld_Silri.xml", "Units_Hero_Underworld_Bossk.xml", "Props_Felucia.xml", "UNITS_LAND_UNDERWORLD_DISRUPTORINF.XML",
        "Beta.xml"}) == result, "GDR-13: the moved files, and all others as listed");
    expect(ordered({"Alpha.xml", "Starbases.xml", "GroundBuildablesSkirmish.xml", "Props_Felucia.xml", "Beta.xml", "Units_Hero_Underworld_Bossk.xml",
        "UNITS_LAND_UNDERWORLD_DISRUPTORINF.XML", "Units_Hero_Underworld_Silri.xml", "Props_Snow.xml", "Props_Desert.xml", "CIN_One.xml"}) == result,
        "GDR-13: a list in that order stays as it is");
    expect(ordered({"GroundBuildablesSkirmish.xml", "Alpha.xml"}) == "GroundBuildablesSkirmish.xml Alpha.xml ", "GDR-13: no star bases, no move");
}

void contracts() {
    file_order();
    const auto root = std::filesystem::temp_directory_path()
        / ("eawr-data-rules-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const std::vector<std::pair<std::string, std::string>> files{
        {"DATA\\XML\\GAMEOBJECTFILES.XML", "<Game_Object_Files><File>objects.xml</File></Game_Object_Files>"},
        {"DATA\\XML\\OBJECTS.XML", std::string(objects)},
        {"DATA\\XML\\HARDPOINTDATAFILES.XML", "<Hard_Point_Files><File>hard.xml</File></Hard_Point_Files>"},
        {"DATA\\XML\\HARD.XML", std::string(hardpoints)}};
    write(root / "archive/game.meg", meg(files));
    for (const auto& [name, bytes] : files) {
        auto path = name.substr(5);
        std::replace(path.begin(), path.end(), '\\', '/');
        write(root / "loose" / path, bytes);
    }
    const auto plain = load(root / "archive", "mod", true);
    const auto loose = load(root / "loose", "expansion", false);
    const auto game = load(root / "archive", "expansion", true);
    if (plain && loose && game) {
        for (const auto* other : {&*plain, &*loose}) {
            const std::string who = other == &*plain ? "a mod's archive" : "a loose file";
            expect(value(*other, "Three", "Special_Structures_Space") == "3", who + " keeps its planet");
            expect(value(*other, "Pirate_Frigate_Captain", "Tactical_Bribe_Cost") == "12", who + " keeps its variant");
            expect(other->find("Pirate_Frigate_Captain_Death_Clone") == nullptr, who + " gets no new object");
        }
        expect(value(*game, "Three", "Special_Structures_Space") == "2", "GDR-01: at most two slots");
        expect(value(*game, "One", "Special_Structures_Space") == "1", "GDR-01: fewer slots stay");
        const auto upgrade = [&](const std::string_view id, const std::string_view tag) {
            return nested(*game, id, "Abilities", "Combat_Bonus_Ability", tag);
        };
        expect(upgrade("Recharge", "Ability_Recharge_Bonus_Percentage") == "-0.25", "GDR-02: a factor is a reduction");
        expect(upgrade("US_Strong", "Ability_Recharge_Bonus_Percentage") == "-0.2", "GDR-02: a reduction stays");
        expect(upgrade("Recharge", "Activation_Style") == "Ground_Automatic", "GDR-03: a ground upgrade stays");
        expect(upgrade("US_Strong", "Activation_Style") == "Space_Automatic", "GDR-03: a space upgrade works in space");
        expect(upgrade("US_Strong", "Applicable_Unit_Categories").empty(), "GDR-04: no category");
        const auto types = upgrade("US_Strong", "Applicable_Unit_Types");
        expect(types.starts_with("Skirmish_Underworld_Star_Base_1, ") && types.ends_with(", Underworld_Star_Base_5")
            && std::count(types.begin(), types.end(), ',') == 9, "GDR-04: the ten star bases");
        const auto* effect = game->find("US_Strong_Bonus");
        expect(effect && node(effect->root, "Activation_Style") && node(effect->root, "Activation_Style")->raw_text == "Space_Automatic",
            "the ability on its own has the same values");
        expect(value(*game, "HP_Acclamator_Weapon_BR", "Damage_Type") == "Left", "GDR-05: both sides do the same damage");
        expect(value(*game, "HP_Crusader_Gunship_00", "Damage_Type") == "Damage_Corellian_Corvette", "GDR-06: a missing damage type");
        expect(value(*game, "HP_Crusader_Gunship_11", "Damage_Type") == "Own", "GDR-06: a given damage type stays");
        expect(value(*game, "Crusader_Gunship", "Ship_Class") == "corvette", "GDR-06: the ship class");
        expect(nested(*game, "Underworld_TIE_Defender_Squadron", "Unit_Abilities_Data", "Unit_Ability", "Recharge_Seconds", 0) == "7"
            && nested(*game, "Underworld_TIE_Defender_Squadron", "Unit_Abilities_Data", "Unit_Ability", "Recharge_Seconds", 1) == "25.0",
            "GDR-07: the ion shot alone");
        expect(value(*game, "Wedge_XWing_Rogue", "Respawn_Whole_Team_When_Killed") == "No", "GDR-08: a given value stays");
        expect(value(*game, "Dummy_Barrage_Target", "Immune_To_Damage") == "True", "GDR-11: the barrage target");
        expect(nested(*game, "Luke_Jedi_XWing", "Unit_Abilities_Data", "Unit_Ability", "Recharge_Seconds") == "9"
            && nested(*game, "Luke_Jedi_XWing", "Unit_Abilities_Data", "Unit_Ability", "GUI_Activated_Ability_Name") == "Luke_Jedi_Lucky_Shot_Ability"
            && nested(*game, "Luke_Jedi_XWing", "Abilities", "Lucky_Shot_Attack_Ability", "Activation_Style") == "User_Input"
            && nested(*game, "Luke_Jedi_XWing", "Abilities", "Other_Ability", "Type") == "-", "GDR-09: Red Squadron's shot, and only that");
        expect(value(*game, "Luke_Jedi_XWing", "SpaceBehavior") == "TARGETING, UNIT_AI, WEAPON", "GDR-09: its own unit AI");
        expect(game->find("Luke_Jedi_Lucky_Shot_Ability") != nullptr, "GDR-09: the ability has its name");
        for (const auto tag : {"Override_Bounty_SP", "Override_Bounty_MP", "Tactical_Bribe_Cost"})
            expect(value(*game, "Pirate_Frigate_Captain", tag).empty(), std::string("GDR-10: no ") + tag);
        expect(value(*game, "Pirate_Frigate_Captain", "Max_Speed") == "8" && value(*game, "Pirate_Frigate_Captain", "Damage") == "3",
            "GDR-10: the rest is as it was");
        expect(value(*game, "Pirate_Frigate", "Tactical_Bribe_Cost") == "12", "GDR-10: the frigate itself keeps its price");
        expect(value(*game, "Pirate_Frigate_Captain", "Death_Clone") == "Damage_Normal, Pirate_Frigate_Captain_Death_Clone"
            && value(*game, "Pirate_Frigate_Captain_Death_Clone", "Scale_Factor") == "0.25"
            && value(*game, "Pirate_Frigate_Captain_Death_Clone", "Max_Speed") == "1"
            && value(*game, "Pirate_Frigate_Death_Clone", "Scale_Factor") == ".5", "GDR-10: a wreck of its own size");
        const auto* walker = game->find("Pod_Walker");
        expect(walker && node(walker->root, "Death_Clone", 1) && !node(walker->root, "Death_Clone", 2)
            && node(walker->root, "Death_Clone", 1)->raw_text == "Damage_Crush, Large_Explosion_Land", "GDR-12: a crushed walker explodes");
    }
    // A mod that replaces one of the game's files has the last word on all of it. The rules still hold for the files it leaves.
    write(root / "mod/XML/Objects.xml", std::string(objects));
    if (const auto modded = load_with_mod(root / "mod", root / "archive")) {
        expect(value(*modded, "Three", "Special_Structures_Space") == "3", "a mod's planet keeps three slots over the game's data");
        expect(value(*modded, "Pirate_Frigate_Captain", "Tactical_Bribe_Cost") == "12"
            && modded->find("Pirate_Frigate_Captain_Death_Clone") == nullptr, "a mod's frigate stays as authored");
        expect(value(*modded, "Crusader_Gunship", "Ship_Class").empty(), "a value that a mod leaves out stays out");
        expect(value(*modded, "HP_Acclamator_Weapon_BR", "Damage_Type") == "Left", "the game's own hardpoints follow the rule beside a mod");
    }
    eawr::testing::remove_temp_directory(root);
}

// One element as text: spaces collapsed, the order of unlike children ignored.
std::string described(const data::XmlNode& element) {
    std::string out = eawr::core::to_lower(element.name) + "=";
    bool space = false;
    for (const char c : trimmed(element.raw_text)) {
        const bool blank = blanks.find(c) != std::string_view::npos;
        if (!blank) { if (space) out.push_back(' '); out.push_back(c); }
        space = blank;
    }
    for (const auto& attribute : element.attributes) out += "@" + attribute.name + "=" + attribute.value;
    std::vector<std::string> children;
    for (const auto& child : element.children) children.push_back(described(child));
    std::stable_sort(children.begin(), children.end(), [](const std::string& a, const std::string& b) {
        return a.substr(0, a.find('=')) < b.substr(0, b.find('='));
    });
    out += "{";
    for (const auto& child : children) out += child + ";";
    return out + "}";
}

struct Install {
    std::optional<vfs::Vfs> files;
    std::optional<data::Catalog> catalog;
    bool data_patch{};
};

// `expansion`: the layer name of FoC's own archives. Under another name they are like a mod's, so no rule applies.
Install open(const std::filesystem::path& root, const std::string& expansion) {
    Install install;
    std::vector<vfs::MountSpec> specs;
    for (const auto& [id, folder] : {std::pair{expansion, std::string("corruption")}, std::pair{std::string("base"), std::string("GameData")}}) {
        auto manifest = vfs::resolve_manifest_mount(id, root / folder / "Data");
        expect(manifest.has_value(), "the game's folder mounts");
        if (!manifest) return install;
        specs.push_back(std::move(manifest).value().mount);
    }
    for (const auto& archive : specs.front().active_archives)
        if (eawr::core::to_lower(archive.path.filename().string()) == "patch2.meg") install.data_patch = true;
    auto files = vfs::Vfs::mount(specs);
    expect(files.has_value(), "the game mounts");
    if (!files) return install;
    install.files.emplace(std::move(files).value());
    auto loaded = data::load_catalog(*install.files, data::Profile::foc);
    expect(loaded.has_value(), "the game's catalog loads");
    if (loaded) install.catalog.emplace(std::move(loaded.value().catalog));
    return install;
}

using Names = std::map<std::string, std::string>; // name, what it is
Names definitions(const data::Catalog& catalog) {
    Names out;
    for (const auto& definition : catalog.definitions()) {
        std::string text = described(definition.root);
        out[std::string(data::to_string(definition.category)) + " " + definition.id] += text;
    }
    return out;
}
Names effective(const data::Catalog& catalog) {
    Names out;
    for (const auto& definition : catalog.definitions()) {
        if (!definition.namespace_winner || definition.id.empty()) continue;
        const auto object = catalog.resolve(definition.id, definition.category);
        if (!object) continue;
        data::XmlNode whole;
        for (const auto& entry : object.value().values) whole.children.push_back(entry.value);
        std::erase_if(whole.children, [](const data::XmlNode& child) { return child.name == "Variant_Of_Existing_Type"; });
        out[std::string(data::to_string(definition.category)) + " " + definition.id] = described(whole);
    }
    return out;
}
Names maps(const Install& install) {
    Names out;
    const auto types = assets::object_type_catalog(*install.catalog);
    const auto records = install.files->enumerate("data/art/maps/", ".ted");
    expect(records.has_value(), "the maps are listed");
    if (!records) return out;
    for (const auto& record : records.value()) {
        const auto map = assets::load_map(*install.files, record.canonical_path, types);
        if (!map) continue;
        std::string text;
        for (const auto& placement : map.value().placements) {
            text += std::to_string(placement.key.record_ordinal) + ":" + (placement.type_candidates.empty() ? "?" : placement.type_candidates.front().logical_name);
            if (placement.position) text += assets::describe_source_vec3(*placement.position);
            for (const auto& field : placement.fields)
                if (field.id == 2) for (const auto byte : field.bytes) text += "," + std::to_string(std::to_integer<int>(byte));
            text += ";";
        }
        out["map " + record.canonical_path] = std::move(text);
    }
    return out;
}

std::size_t differences(const Names& left, const Names& right, const std::string_view what) {
    std::set<std::string> names;
    for (const auto& [name, text] : left) if (const auto other = right.find(name); other == right.end() || other->second != text) names.insert(name);
    for (const auto& [name, text] : right) if (!left.contains(name)) names.insert(name);
    std::cout << what << ": " << names.size() << " of " << left.size() << " differ\n";
    for (const auto& name : names) std::cout << "    " << name << '\n';
    return names.size();
}

int stock() {
    const auto root = eawr::testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root) { std::cout << "SKIPPED: EAWR_EAW_GAME_ROOT is not set\n"; return 77; }
    const auto game = open(*root, "expansion");
    const auto untouched = open(*root, "mod");
    if (!game.catalog || !untouched.catalog) return 1;
    const auto changed = differences(definitions(*untouched.catalog), definitions(*game.catalog), "objects the rules change")
        + differences(maps(untouched), maps(game), "maps the rules change");
    const auto file_order = [](const data::Catalog& catalog) {
        std::string out;
        for (const auto& file : catalog.registry_files()) if (file.category == data::Category::game_object) out += file.included_path + "\n";
        return out;
    };
    if (game.data_patch) expect(file_order(*untouched.catalog) == file_order(*game.catalog), "a game with the data patch keeps its file order");
    if (game.data_patch) expect(changed == 0, "a game with the data patch stays as it is");
    auto again = game.catalog->definitions();
    std::unordered_set<std::string> sources;
    for (const auto& definition : again) if (definition.root.source.layer_id == "expansion") sources.insert(definition.root.source.source_id);
    data::apply_game_data_rules(again, sources);
    expect(again.size() == game.catalog->definitions().size()
        && std::equal(again.begin(), again.end(), game.catalog->definitions().begin(),
            [](const data::Definition& a, const data::Definition& b) { return a.id == b.id && described(a.root) == described(b.root); }),
        "the rules applied twice give the same as once");
    if (const auto other = eawr::testing::environment("EAWR_COMPARE_GAME_ROOT")) {
        const auto second = open(*other, "expansion");
        if (!second.catalog) return 1;
        static_cast<void>(differences(effective(*game.catalog), effective(*second.catalog), "objects of the two installs"));
        std::cout << "file order of the two installs: " << (file_order(*game.catalog) == file_order(*second.catalog) ? "equal" : "differs") << '\n';
        static_cast<void>(differences(maps(game), maps(second), "maps of the two installs"));
    }
    return 0;
}

} // namespace

int main(const int argc, char** argv) {
    const std::string_view mode = argc > 1 ? argv[1] : "";
    if (mode == "contracts") contracts();
    else if (mode == "stock") { if (const int result = stock(); result == 77) return 77; else if (result != 0) ++failures; }
    else { std::cerr << "usage: game_data_rules_tests contracts|stock\n"; return 2; }
    if (failures == 0) std::cout << "data rules: " << mode << " passed\n";
    return failures == 0 ? 0 : 1;
}
