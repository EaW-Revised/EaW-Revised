// Tags that the space loader reads from the object whatever its element is called: each class spelling loads its own and
// its inherited value.
#include "unit_tables_support.hpp"
#include "unit_tables_synthetic_fixtures.hpp"

#include "eawr/skirmish/ai.hpp"
#include "eawr/skirmish/start.hpp"

#include <algorithm>
#include <string>

namespace unit_tables_test_support {
namespace {

// The fixture with two variants of the frigate written as `spelling`: one inherits everything, one authors `own`.
Loaded load_labels(const std::string& spelling, const std::string& parent, const std::string& own) {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), "<Template Name=\"Label_Parent\"><Variant_Of_Existing_Type>Test_Frigate"
        "</Variant_Of_Existing_Type>" + parent + "</Template>"
        "<" + spelling + " Name=\"Label_Inherits\"><Variant_Of_Existing_Type>Label_Parent</Variant_Of_Existing_Type></" + spelling + ">"
        "<" + spelling + " Name=\"Label_Overrides\"><Variant_Of_Existing_Type>Label_Parent</Variant_Of_Existing_Type>" + own
        + "</" + spelling + ">");
    write_fixture(tree.root, xml);
    return load(tree.root, models(-40.0F), "Normal_Default", eawr::sim::tactical::BattleDomain::space,
        {"Label_Inherits", "Label_Overrides"});
}

// SOS-01: the script of every space object with a body reaches the script host's type, which attaches any named script.
void object_script_labels() {
    for (const std::string spelling : {"SpaceUnit", "FlagshipUnit", "SkirmishSpaceUnit", "SpecialStructure", "SpaceBuildable",
            "StarBase", "Freighter", "TransportUnit"}) {
        const auto loaded = load_labels(spelling, "<Lua_Script>Mod_Parent_Script</Lua_Script>", "<Lua_Script>Mod_Own_Script</Lua_Script>");
        expect(loaded.tables.has_value(), "SOS-01: script label fixture loads: " + spelling);
        if (!loaded.tables) continue;
        const auto setup = eawr::skirmish::ai_setup({}, {}, *loaded.tables);
        const auto script = [&](const std::string_view id) {
            const auto type = std::find_if(setup.content.types.begin(), setup.content.types.end(),
                [&](const auto& row) { return row.type_id == eawr::assets::object_type_crc(id); });
            return type == setup.content.types.end() || type->decoration ? std::string{} : type->lua_script;
        };
        expect(script("Label_Inherits") == "Mod_Parent_Script" && script("Label_Overrides") == "Mod_Own_Script",
            "SOS-01: the inherited and the own object script reach the script host for " + spelling);
    }
}

// WHE-01, WSU-50: the generic hero flag, and the bar admission of an object that is not otherwise selectable.
void generic_hero_labels() {
    for (const std::string spelling : {"SpaceUnit", "UniqueUnit", "SpaceHero", "Freighter", "TransportUnit", "SpecialStructure"}) {
        const auto loaded = load_labels(spelling, "<Behavior>IDLE</Behavior><Is_Generic_Hero>Yes</Is_Generic_Hero>",
            "<Is_Generic_Hero>No</Is_Generic_Hero>");
        const auto* hero = loaded.tables ? loaded.tables->find("Label_Inherits") : nullptr;
        const auto* plain = loaded.tables ? loaded.tables->find("Label_Overrides") : nullptr;
        expect(hero && plain && hero->generic_hero && !plain->generic_hero,
            "WHE-01: the inherited and the overriding generic hero flag load for " + spelling);
        expect(hero && plain && hero->bar_admitted && !plain->bar_admitted,
            "WSU-50: the generic hero flag alone admits the bar of a " + spelling);
    }
}

// HA-03, SOS-34 (#12781): a type has a script of its own only when it authors Execute_Script_On_Type beside Lua_Script. A
// scripted hero without the tag is no hero candidate by its type, as the type itself, as a squadron's or a company's first unit.
void hero_type_scripts() {
    const std::string hero = "<Is_Named_Hero>Yes</Is_Named_Hero><Lua_Script>Mod_Hero_Script</Lua_Script>";
    auto loaded = load_labels("UniqueUnit", hero, "<Execute_Script_On_Type>Yes</Execute_Script_On_Type>");
    expect(loaded.tables.has_value(), "HA-03: the scripted hero fixture loads");
    if (!loaded.tables) return;
    auto& units = loaded.tables->units;
    const auto index = [&](const std::string_view id) {
        return static_cast<std::size_t>(std::find_if(units.begin(), units.end(), [&](const auto& unit) { return unit.id == id; }) - units.begin());
    };
    const auto squadron = index("Test_Squadron"), frigate = index("Test_Frigate");
    expect(squadron < units.size() && !units[squadron].members.empty() && frigate < units.size(), "HA-03: the containers load");
    if (squadron >= units.size() || units[squadron].members.empty() || frigate >= units.size()) return;
    for (const auto& [id, tagged] : {std::pair{std::string("Label_Inherits"), false}, std::pair{std::string("Label_Overrides"), true}}) {
        const auto body = index(id);
        expect(body < units.size() && units[body].lua_script == "Mod_Hero_Script" && units[body].named_hero, "HA-03: scripted hero " + id);
        if (body >= units.size()) continue;
        units[squadron].members.front().craft_index = body;
        units[frigate].company_members.assign(1, {});
        units[frigate].company_members.front().type = id;
        units[frigate].company_members.front().named_hero = true;
        const auto setup = eawr::skirmish::ai_setup({}, {}, *loaded.tables);
        for (const std::string& name : {id, std::string("Test_Squadron"), std::string("Test_Frigate")}) {
            const auto type = std::find_if(setup.content.types.begin(), setup.content.types.end(),
                [&](const auto& row) { return row.type_id == eawr::assets::object_type_crc(name); });
            expect(type != setup.content.types.end() && type->hero, "HA-03: " + name + " is a hero with " + id);
            if (type == setup.content.types.end()) continue;
            expect(type->hero_candidate == tagged, "HA-03: only Execute_Script_On_Type gives the type of " + name + " a script (" + id + ")");
            expect(type->hero_object_script, "HA-03: a live " + name + " still answers with its object's script (" + id + ")");
        }
    }
}

} // namespace

void class_labels() {
    hero_type_scripts();
    object_script_labels();
    generic_hero_labels();
}

} // namespace unit_tables_test_support
