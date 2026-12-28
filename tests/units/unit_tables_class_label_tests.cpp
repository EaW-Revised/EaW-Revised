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

} // namespace

void class_labels() {
    object_script_labels();
    generic_hero_labels();
}

} // namespace unit_tables_test_support
