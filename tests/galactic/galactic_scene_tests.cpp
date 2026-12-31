#include "galactic/scene_content.hpp"
#include "galactic/scene_refresh.hpp"
#include "galactic/planet_effect_defaults.hpp"
#include "galactic/distance_fade.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/core/text.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/campaign/mp_lobby_catalog.hpp"
#include "eawr/campaign/setup_plan.hpp"
#include "../support/env.hpp"
#include "../support/result.hpp"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::campaign {
core::Result<void> test_scene_validate_live_campaign_seats(const data::galactic::GalacticData&,
    std::span<const CampaignPlayerBinding>, std::span<const sim::galactic::Seat>);
}
// The campaign setup's own providers, for corruption_sound_follows_the_setup. The entry points are renamed, so the library's stay.
#define resolve_structure_requirements test_scene_resolve_structure_requirements
#define validate_live_campaign_seats test_scene_validate_live_campaign_seats
#define prepare_live_campaign_services test_scene_prepare_live_campaign_services
#include "../../src/campaign/live_setup.cpp"
#undef prepare_live_campaign_services
#undef validate_live_campaign_seats
#undef resolve_structure_requirements

using namespace eawr;
using namespace viewer::galactic;

template<class Catalog>
void destruction_art_authoring(const Catalog& catalog) {
    if constexpr (requires { load_destruction_effect_art(catalog, "Mod_Weapon", "Mod_Destroy"); }) {
        for (const auto source : {"Mod_Weapon", "Mod_Weapon_Variant"}) {
            const auto art = load_destruction_effect_art(catalog, source, "MOD_DESTROY");
            assert(art.target_sfx == "Mod_Target_A" && art.target_particle == "Mod_Base");
            assert(art.layer == SceneLayer::midground && art.lifetime_seconds == 2.0F && art.scale == 1.75F);
            const std::array overrides{
                data::ValueOverride{"Mod_Weapon", "Abilities/Planet_Destruction_Ability/SFXEvent_Target_Affected", {"Mod_Target_B"}},
                data::ValueOverride{"Mod_Weapon", "Abilities/Planet_Destruction_Ability/Target_Particle_Effect", {"Mod_Line"}},
                data::ValueOverride{"Mod_Line", "Particle_Lifetime_Frames", {"120"}},
                data::ValueOverride{"Mod_Line", "Scale_Factor", {"2.5"}}};
            const auto perturbed = data::with_overrides(catalog, overrides);
            assert(perturbed);
            const auto changed = load_destruction_effect_art(perturbed.value(), source, "Mod_Destroy");
            assert(changed.target_sfx == "Mod_Target_B" && changed.target_particle == "Mod_Line");
            assert(changed.layer == SceneLayer::midforeground && changed.lifetime_seconds == 4.0F && changed.scale == 2.5F);
            const auto wrong_name = load_destruction_effect_art(catalog, source, "Wrong_Name");
            assert(wrong_name.target_sfx.empty() && wrong_name.target_particle.empty());
        }
    } else {
        assert(false && "planet destruction target art must follow authored ability references");
    }
}

// WGCH-134 (#12966): the sounds a hero neutralization asks for are authored on the two types themselves.
void type_sounds(const data::Catalog& catalog) {
    using Sound = presentation::audio::GalacticTypeSound;
    sim::galactic::GalacticAbilityProfile profile;
    const Sound activation{Sound::Source::ability_activation, 1, sim::galactic::AbilityKind::hero_neutralization};
    const Sound death{Sound::Source::death, 1, {}};
    assert(load_type_sound(catalog, activation, "Mod_Hunter", nullptr).empty());
    assert(load_type_sound(catalog, activation, "Mod_Hunter", &profile).empty());
    profile.neutralize.emplace().name = "MOD_SECOND"; // the setup keeps the activated ability's name folded
    for (const auto type : {"Mod_Hunter", "Mod_Hunter_Variant"}) {
        assert(load_type_sound(catalog, activation, type, &profile) == "Mod_Second_Cue");
        assert(load_type_sound(catalog, death, type, &profile) == "Mod_Hunter_Death");
    }
    profile.neutralize->name = "MOD_SILENT"; // an ability without the tag stays silent
    assert(load_type_sound(catalog, activation, "Mod_Hunter", &profile).empty());
    // WGCH-104 (#13120): the siphon's cue comes from the siphon block, also beside a neutralization of the same name.
    const Sound siphon{Sound::Source::ability_activation, 1, sim::galactic::AbilityKind::credit_siphon};
    assert(load_type_sound(catalog, siphon, "Mod_Hunter", &profile).empty());
    profile.siphon.emplace().name = "MOD_SECOND";
    for (const auto type : {"Mod_Hunter", "Mod_Hunter_Variant"})
        assert(load_type_sound(catalog, siphon, type, &profile) == "Mod_Siphon_Cue");
    assert(load_type_sound(catalog, siphon, "Mod_Weapon", &profile).empty());
    // WGCH-128 (#13229): only the older corruption block has an activation sound, and the block that the action uses decides.
    const Sound corruption{Sound::Source::ability_activation, 1, sim::galactic::AbilityKind::corruption, 2};
    const auto planted = [&](const std::string_view type, std::string routed) {
        sim::galactic::GalacticAbilityProfile own;
        own.corruption.emplace().name = std::move(routed);
        return load_type_sound(catalog, corruption, type, &own);
    };
    for (const auto type : {"Mod_Old_Corruptor", "Mod_Old_Corruptor_Variant", "Mod_Both_Corruptor"})
        assert(planted(type, "MOD_PLANT") == "Mod_Plant_Cue");
    assert(planted("Mod_Old_Corruptor", "MOD_SILENT").empty()); // no tag
    assert(planted("Mod_New_Corruptor", "MOD_PLANT").empty()); // the other form never plays its tag
    assert(planted("Mod_Both_Corruptor", "MOD_NEW").empty()); // both forms on one type, the silent one used
    // One name for both forms: the last block counts, as in the campaign setup (corruption_sound_follows_the_setup).
    assert(planted("Mod_Both_Corruptor", "MOD_SAME") == "Mod_Plant_Cue" && planted("Mod_Both_Corruptor", "MOD_SWAPPED").empty());
    assert(load_type_sound(catalog, corruption, "Mod_Old_Corruptor", nullptr).empty()
        && load_type_sound(catalog, corruption, "Mod_Old_Corruptor", &profile).empty()); // no corruption ability in the setup
    assert(load_type_sound(catalog, death, "Mod_Weapon", nullptr).empty()); // so does a hero without a death sound
    assert(load_type_sound(catalog, death, "Mod_Unknown", nullptr).empty());
}

namespace {
void planet_bonus_metadata(const data::galactic::GalacticData& tables) {
    data::ui::TextDatabase text;
    const auto entry = [&](std::string key, std::u16string value) {
        text.entries.push_back({data::ui::text_key_crc(key), std::move(key), std::move(value)});
    };
    entry("MOD_NAME", u"Authored name"); entry("MOD_DESCRIPTION", u"Authored description");
    entry("INFO_TITLE", u"Retail title"); entry("ENC_FIRST", u"Retail body");
    entry("ENC_SECOND", u"Must not appear");
    entry("MOD_WILDLIFE", u"Synthetic wildlife \u03bb");
    for (std::uint32_t i = 0; i < text.entries.size(); ++i) text.crc_order.push_back(i);
    std::sort(text.crc_order.begin(), text.crc_order.end(),
        [&](const auto a, const auto b) { return text.entries[a].crc < text.entries[b].crc; });
    const auto* planet = tables.planet("Beta");
    assert(planet && planet->planet_ability_icon == "mod_bonus.tga");
    assert(planet->planet_weather_icon == "mod_weather.tga" && planet->planet_weather_name == "MOD_WEATHER");
    assert(planet->corruption_success_speech_event[0] == "MOD_SPEECH_ONE" && planet->corruption_success_speech_event[1].empty()
        && planet->corruption_success_hologram_name[1] == "Mod_Loop" && planet->corruption_success_hologram_name[0].empty());
    // WGM-81, SND-69: the failure and mission-commencing slots parse per slot, beside the success ones.
    assert(planet->corruption_failure_speech_event[0] == "MOD_FAIL_ONE" && planet->corruption_failure_speech_event[1].empty()
        && planet->corruption_failure_hologram_name[2] == "Mod_Fail_Loop" && planet->corruption_failure_hologram_name[0].empty()
        && planet->corruption_commencing_speech_event[1] == "MOD_COMMENCE_TWO" && planet->corruption_commencing_speech_event[0].empty());
    // Hover text: name, then info on its own line; either alone stands without a separator.
    assert(weather_tooltip({"i.tga", "Storm", "Wind"}) == std::string("Storm") + '\n' + "Wind");
    assert(weather_tooltip({"i.tga", "Storm", ""}) == "Storm" && weather_tooltip({"i.tga", "", "Wind"}) == "Wind");
    assert(planet->describe_history == "MOD_HISTORY");
    assert(planet->describe_wildlife == "MOD_WILDLIFE");
    const auto info = planet_info_metadata(*planet, &text);
    assert(info.wildlife == "Synthetic wildlife \xce\xbb");
    assert(info.encyclopedia.size() == 2);
    assert(planet_info_metadata(*planet, nullptr).wildlife.empty());
    auto unresolved = *planet;
    unresolved.describe_wildlife = "NO_SUCH_KEY";
    assert(planet_info_metadata(unresolved, &text).wildlife.empty());
    assert(planet->planet_ability_name == "MOD_NAME" && planet->planet_ability_description == "MOD_DESCRIPTION");
    std::vector<std::string> diagnostics;
    const auto bonus = planet_ability_metadata(*planet, &text, diagnostics);
    assert(diagnostics.empty());
    assert(bonus.authored_name == "Authored name" && bonus.authored_description == "Authored description");
    assert(bonus.title == "Retail title" && bonus.description == "Retail body" && bonus.icon == "mod_bonus.tga");
    auto missing = *planet;
    missing.describe_advantage = "MISSING"; missing.encyclopedia_text.clear();
    const auto partial = planet_ability_metadata(missing, &text, diagnostics);
    assert(partial.title.empty() && partial.description.empty() && diagnostics.size() == 2);
    assert(diagnostics[0].find("MISSING") != std::string::npos);
    data::galactic::Planet empty;
    diagnostics.clear();
    const auto absent = planet_ability_metadata(empty, &text, diagnostics);
    assert(absent.icon.empty() && absent.title.empty() && absent.description.empty() && diagnostics.empty());
}

void write(const std::filesystem::path& root, std::string_view path, std::string_view value) {
    const auto file = root / path;
    std::filesystem::create_directories(file.parent_path());
    std::ofstream output(file);
    output << value;
    assert(output.good());
}

// #2898: names resolve once. A second lookup of the display string misses and
// used to restore the raw object ID over a valid localized name.
void production_names_localize_once(const data::Catalog& catalog) {
    data::ui::TextDatabase text;
    const auto entry = [&](std::string key, std::u16string value) {
        text.entries.push_back({data::ui::text_key_crc(key), std::move(key), std::move(value)});
    };
    entry("TEXT_UNIT_GUNSHIP", u"Crusader Gunship");
    entry("TEXT_ENC_GUNSHIP_1", u"Line one");
    entry("TEXT_ENC_GUNSHIP_2", u"Line two");
    entry("TEXT_ENC_MULTIPLAYER", u"Multiplayer only");
    for (std::uint32_t i = 0; i < text.entries.size(); ++i) text.crc_order.push_back(i);
    std::sort(text.crc_order.begin(), text.crc_order.end(),
        [&](const auto a, const auto b) { return text.entries[a].crc < text.entries[b].crc; });
    const auto art = load_production_art(catalog, &text);
    assert(art.at("Crusader_Gunship").text == "Crusader Gunship");
    // The key survives for readers that resolve from it (battle summary).
    assert(art.at("Crusader_Gunship").text_id == "TEXT_UNIT_GUNSHIP");
    // P-1/P-2: the shared resolver preserves an untranslated line's slot.
    assert(art.at("Crusader_Gunship").encyclopedia == "Line one\n\nLine two");
    assert(art.at("Modded_Ship").text == "TEXT_MISSING" && art.at("Modded_Ship").encyclopedia.empty());
    assert(art.at("Modded_Ship").hero_rank == 25);
    const auto& inherited = art.at("Modded_Variant");
    assert(inherited.text == "Crusader Gunship" && inherited.text_id == "TEXT_UNIT_GUNSHIP");
    assert(inherited.icon == "i_variant.tga" && inherited.gui_row == 7);
    assert(inherited.hero_rank == 90 && art.at("Crusader_Gunship").hero_rank == 90);
    assert(inherited.encyclopedia == "Line one\n\nLine two");
    assert(inherited.encyclopedia_looks.name == "Crusader Gunship"
        && inherited.encyclopedia_looks.icon == "i_variant.tga"
        && inherited.encyclopedia_looks.description == "Line one\n\nLine two");
    assert(inherited.type_order > art.at("Crusader_Gunship").type_order);
    // #7373: fleet/production art and its encyclopedia use the same ML-24 scalar icon reader.
    assert(art.at("Mod_Repeated_Icon").icon == "i_repeat.tga");
    assert(art.at("Mod_Repeated_Icon").encyclopedia_looks.icon == "i_repeat.tga");
    assert(art.at("Mod_Inherited_Icon").icon == "i_repeat.tga");
    assert(art.at("Mod_Inherited_Icon").encyclopedia_looks.icon == "i_repeat.tga");
    // WGP-16: the fleet override model is read from the object (and its variant parent); a type without one has none.
    assert(art.at("Crusader_Gunship").fleet_override_model.find("custom_fleet.alo") != std::string::npos);
    assert(inherited.fleet_override_model == art.at("Crusader_Gunship").fleet_override_model);
    assert(art.at("Modded_Ship").fleet_override_model.empty());
    // The tags later load steps read come with the art, variant parents included.
    assert(inherited.kept_tags && inherited.kept_tags->score_cost == "250" && inherited.kept_tags->named_hero == "Yes");
    assert(inherited.kept_tags->fleet_reveal_range && inherited.kept_tags->fleet_reveal_range->raw_text == "300");
    const auto& untagged = art.at("Modded_Ship").kept_tags;
    assert(untagged && untagged->score_cost.empty() && untagged->named_hero.empty() && !untagged->fleet_reveal_range);
    // GBT-04, GBT-05: the facts the build tray groups by come with the production art.
    {
        const auto& ship = art.at("Mod_Tray_Ship");
        assert((ship.category_names == std::vector<std::string>{"Frigate", "AntiFighter"}));
        assert((ship.behaviors == std::vector<std::string>{"DUMMY_STAR_BASE", "SELECTABLE"}));
        assert((art.at("Mod_Tray_Squadron").members == std::vector<std::string>{"Mod_Tray_Ship", "Mod_Tray_Ship", "Modded_Ship"}));
        assert((art.at("Mod_Tray_Company").members == std::vector<std::string>{"Modded_Ship"}));
        assert((art.at("Mod_Tray_Company_Variant").members == std::vector<std::string>{"Modded_Ship"}));
        assert(art.at("Modded_Ship").category_names.empty() && art.at("Modded_Ship").members.empty());
        const auto index = build_tray_types(art);
        const auto* facts = index.find("mod_tray_ship");
        assert(facts && facts->building_role && facts->categories.size() == 2);
        assert(!index.find("Modded_Ship")->building_role);
        assert((index.categories_of("Mod_Tray_Squadron") == std::vector<std::string>{"Frigate", "AntiFighter"}));
    }
    {
        struct Member { std::uint64_t type; };
        const std::vector<Member> plain{{1}, {2}}, mixed{{1}, {7}, {8}}, none;
        const auto lookup = [](const std::uint64_t type) -> std::string { return type == 7 ? "first.alo" : type == 8 ? "second.alo" : ""; };
        assert(fleet_marker_model(plain, "stock.alo", lookup) == "stock.alo");
        assert(fleet_marker_model(mixed, "stock.alo", lookup) == "first.alo"); // U-05: the first overriding member
        assert(fleet_marker_model(none, "stock.alo", lookup) == "stock.alo");
    }
    const auto unlocalized = load_production_art(catalog);
    assert(unlocalized.at("Crusader_Gunship").text == "TEXT_UNIT_GUNSHIP");
    assert(unlocalized.at("Crusader_Gunship").text_id == "TEXT_UNIT_GUNSHIP");
}

void campaign_art_is_data_driven() {
    const auto root = std::filesystem::temp_directory_path() /
        ("eawr-scene-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    write(root, "Data/XML/GameObjectFiles.xml", "<Game_Object_Files><File>Planets.xml</File></Game_Object_Files>");
    write(root, "Data/XML/Planets.xml", R"XML(<Planets>
      <Planet Name="Backdrop"><Behavior>IDLE</Behavior><Galactic_Position>0,0,0</Galactic_Position><Galactic_Model_Name>galaxy.alo</Galactic_Model_Name>
      <Scale_Factor>1</Scale_Factor><In_Background>Yes</In_Background><Loop_Idle_Anim_00>Yes</Loop_Idle_Anim_00></Planet>
      <Planet Name="Alpha"><Behavior>PLANET</Behavior><Galactic_Position>12,34,10</Galactic_Position><Galactic_Model_Name>Alpha</Galactic_Model_Name>
      <Scale_Factor>2.5</Scale_Factor><Exclude_From_Distance_Fade>Yes</Exclude_From_Distance_Fade><Show_Name>Yes</Show_Name><Name_Adjust>1,2,3</Name_Adjust><Idle_Anim_00_Rate_Mod>2.5</Idle_Anim_00_Rate_Mod>
      <Special_Structures_Land>8</Special_Structures_Land><Max_Space_Base>4</Max_Space_Base>
      <Mouse_Collide_Override_Sphere_Radius>17</Mouse_Collide_Override_Sphere_Radius><Text_ID>ALPHA</Text_ID>
      <Planet_Ability_Name>BASE_NAME</Planet_Ability_Name><Planet_Ability_Description>BASE_DESCRIPTION</Planet_Ability_Description>
      <Planet_Ability_Icon>base_bonus.tga</Planet_Ability_Icon><Describe_Advantage>INFO_TITLE</Describe_Advantage>
      <Encyclopedia_Text>ENC_FIRST, ENC_SECOND</Encyclopedia_Text><Describe_Wildlife>MOD_WILDLIFE</Describe_Wildlife></Planet>
      <Planet Name="Gamma"><Behavior>PLANET</Behavior><Galactic_Position>5,6,10</Galactic_Position><Galactic_Model_Name>Gamma</Galactic_Model_Name></Planet>
      <Planet Name="Delta"><Behavior>PLANET</Behavior><Galactic_Position>7,8,10</Galactic_Position><Galactic_Model_Name>Delta</Galactic_Model_Name>
      <Scale_Factor>-3</Scale_Factor></Planet>
      <Planet Name="Beta"><Variant_Of_Existing_Type>Alpha</Variant_Of_Existing_Type>
      <Galactic_Position>99,0,10</Galactic_Position><Scale_Factor>TBD</Scale_Factor>
      <Planet_Ability_Name>MOD_NAME</Planet_Ability_Name><Planet_Ability_Description>MOD_DESCRIPTION</Planet_Ability_Description>
      <Planet_Ability_Icon>mod_bonus.tga</Planet_Ability_Icon>
      <Encyclopedia_Weather_Icon>mod_weather.tga</Encyclopedia_Weather_Icon>
      <Encyclopedia_Weather_Name>MOD_WEATHER</Encyclopedia_Weather_Name>
      <Corruption_1_Success_Speech_Event>MOD_SPEECH_ONE</Corruption_1_Success_Speech_Event>
      <Corruption_2_Success_Bink_Hologram_Name>Mod_Loop</Corruption_2_Success_Bink_Hologram_Name>
      <Corruption_1_Failure_Speech_Event>MOD_FAIL_ONE</Corruption_1_Failure_Speech_Event>
      <Corruption_3_Failure_Bink_Hologram_Name>Mod_Fail_Loop</Corruption_3_Failure_Bink_Hologram_Name>
      <Corruption_2_Mission_Commencing_Speech_Event>MOD_COMMENCE_TWO</Corruption_2_Mission_Commencing_Speech_Event>
      <Describe_History>MOD_HISTORY</Describe_History></Planet>
      <SpaceUnit Name="Crusader_Gunship"><Icon_Name>i_gunship.tga</Icon_Name><Text_ID>TEXT_UNIT_GUNSHIP</Text_ID>
      <Encyclopedia_Text>TEXT_ENC_GUNSHIP_1, TEXT_ENC_MISSING TEXT_ENC_GUNSHIP_2</Encyclopedia_Text>
      <MP_Encyclopedia_Text>TEXT_ENC_MULTIPLAYER</MP_Encyclopedia_Text><Ranking_In_Category>90</Ranking_In_Category>
      <Galactic_Fleet_Override_Model_Name> Custom_Fleet.alo </Galactic_Fleet_Override_Model_Name>
      <Score_Cost_Credits>250</Score_Cost_Credits><Is_Named_Hero>Yes</Is_Named_Hero>
      <Hyperspace_Fleet_Reveal_Range>300</Hyperspace_Fleet_Reveal_Range></SpaceUnit>
      <SpaceUnit Name="Modded_Ship"><Text_ID>TEXT_MISSING</Text_ID></SpaceUnit>
      <SpaceUnit Name="Mod_Tray_Ship"><CategoryMask>Frigate | AntiFighter</CategoryMask>
      <Behavior>DUMMY_STAR_BASE, SELECTABLE</Behavior></SpaceUnit>
      <Squadron Name="Mod_Tray_Squadron"><Squadron_Units>Mod_Tray_Ship, Mod_Tray_Ship</Squadron_Units>
      <Squadron_Units>Modded_Ship</Squadron_Units></Squadron>
      <GroundCompany Name="Mod_Tray_Company"><Company_Units>Modded_Ship</Company_Units></GroundCompany>
      <GroundCompany Name="Mod_Tray_Company_Variant"><Variant_Of_Existing_Type>Mod_Tray_Company</Variant_Of_Existing_Type></GroundCompany>
      <SpaceUnit Name="Modded_Variant"><Variant_Of_Existing_Type>Crusader_Gunship</Variant_Of_Existing_Type>
      <Icon_Name>i_variant.tga</Icon_Name><GUI_Row>7</GUI_Row></SpaceUnit>
      <HeroCompany Name="Mod_Repeated_Icon"><Icon_Name>i_repeat.tga</Icon_Name><Icon_Name></Icon_Name></HeroCompany>
      <HeroCompany Name="Mod_Inherited_Icon"><Variant_Of_Existing_Type>Mod_Repeated_Icon</Variant_Of_Existing_Type>
      <Icon_Name> </Icon_Name><Icon_Name>TBD</Icon_Name></HeroCompany>
      <SpaceUnit Name="Mod_Weapon"><Abilities><Planet_Destruction_Ability Name="Mod_Destroy">
      <SFXEvent_Target_Affected>Mod_Target_A</SFXEvent_Target_Affected><Target_Particle_Effect>Mod_Base</Target_Particle_Effect>
      </Planet_Destruction_Ability></Abilities></SpaceUnit>
      <SpaceUnit Name="Mod_Hunter"><Death_SFXEvent_Start_Die> Mod_Hunter_Death </Death_SFXEvent_Start_Die><Abilities>
        <Neutralize_Hero_Ability Name="Mod_First"><SFXEvent_Activate>Mod_First_Cue</SFXEvent_Activate></Neutralize_Hero_Ability>
        <Siphon_Credits_Ability Name="Mod_Second"><SFXEvent_Activate>Mod_Siphon_Cue</SFXEvent_Activate></Siphon_Credits_Ability>
        <Neutralize_Hero_Ability Name="Mod_Second"><SFXEvent_Activate> Mod_Second_Cue </SFXEvent_Activate></Neutralize_Hero_Ability>
        <Neutralize_Hero_Ability Name="Mod_Silent"></Neutralize_Hero_Ability></Abilities></SpaceUnit>
      <SpaceUnit Name="Mod_Old_Corruptor"><Abilities>
        <Corrupt_Planet_Ability Name="Mod_Silent"></Corrupt_Planet_Ability>
        <Corrupt_Planet_Ability Name="Mod_Plant"><SFXEvent_Activate> Mod_Plant_Cue </SFXEvent_Activate></Corrupt_Planet_Ability>
        </Abilities></SpaceUnit>
      <SpaceUnit Name="Mod_Old_Corruptor_Variant"><Variant_Of_Existing_Type>Mod_Old_Corruptor</Variant_Of_Existing_Type></SpaceUnit>
      <SpaceUnit Name="Mod_New_Corruptor"><Abilities>
        <Corruption_Ability Name="Mod_Plant"><SFXEvent_Activate>Mod_Unused_Cue</SFXEvent_Activate></Corruption_Ability></Abilities></SpaceUnit>
      <SpaceUnit Name="Mod_Both_Corruptor"><Abilities>
        <Corruption_Ability Name="Mod_New"><SFXEvent_Activate>Mod_Unused_Cue</SFXEvent_Activate></Corruption_Ability>
        <Corrupt_Planet_Ability Name="Mod_Plant"><SFXEvent_Activate>Mod_Plant_Cue</SFXEvent_Activate></Corrupt_Planet_Ability>
        <Corruption_Ability Name="Mod_Same"></Corruption_Ability>
        <Corrupt_Planet_Ability Name="Mod_Same"><SFXEvent_Activate>Mod_Plant_Cue</SFXEvent_Activate></Corrupt_Planet_Ability>
        <Corrupt_Planet_Ability Name="Mod_Swapped"><SFXEvent_Activate>Mod_Plant_Cue</SFXEvent_Activate></Corrupt_Planet_Ability>
        <Corruption_Ability Name="Mod_Swapped"><SFXEvent_Activate>Mod_Unused_Cue</SFXEvent_Activate></Corruption_Ability>
        </Abilities></SpaceUnit>
      <SpaceUnit Name="Mod_Hunter_Variant"><Variant_Of_Existing_Type>Mod_Hunter</Variant_Of_Existing_Type></SpaceUnit>
      <SpaceUnit Name="Mod_Weapon_Variant"><Variant_Of_Existing_Type>Mod_Weapon</Variant_Of_Existing_Type></SpaceUnit>
      <Particle Name="Mod_Base"><In_Midground>Yes</In_Midground><Particle_Lifetime_Frames>60</Particle_Lifetime_Frames>
      <Scale_Factor>1.75</Scale_Factor></Particle>
      <Particle Name="Mod_Line"><Variant_Of_Existing_Type>Mod_Base</Variant_Of_Existing_Type>
      <In_Midground>No</In_Midground><In_Midforeground>Yes</In_Midforeground></Particle>
    </Planets>)XML");
    write(root, "Data/XML/FactionFiles.xml", "<Faction_Files><File>Factions.xml</File></Faction_Files>");
    write(root, "Data/XML/Factions.xml", R"XML(<Factions><Faction Name="Test">
      <Faction_Leader>Modded_Ship</Faction_Leader><Tech_Tree_Dialog_Name>IDD_TECH_TREE_FOURTH</Tech_Tree_Dialog_Name>
      <Color>64,128,192,255</Color><Display_Font_Color>32,96,160,255</Display_Font_Color><Icon_Name>icon.tga</Icon_Name><Is_Playable>Yes</Is_Playable>
    </Faction><Faction Name="Neutral"><Color>100,100,100,255</Color></Faction>
      <Faction Name="Other"><Color>192,64,128,255</Color></Faction></Factions>)XML");
    write(root, "Data/XML/CampaignFiles.xml", "<Campaign_Files><File>Campaigns.xml</File></Campaign_Files>");
    write(root, "Data/XML/Campaigns.xml", R"XML(<Campaigns><Campaign Name="Art">
      <Locations>Backdrop,Alpha,Beta</Locations><Starting_Active_Player>Test</Starting_Active_Player>
      <Home_Location>tEsT,aLpHa</Home_Location><Home_Location>TEST,Absent</Home_Location></Campaign>
      <Campaign Name="Unscaled"><Locations>Alpha,Gamma,Delta</Locations><Starting_Active_Player>Test</Starting_Active_Player></Campaign></Campaigns>)XML");
    write(root, "Data/XML/HardPointDataFiles.xml", "<Hard_Point_Files/>");
    write(root, "Data/XML/SFXEventFiles.xml", "<SFXEvent_Files/>");
    write(root, "Data/XML/AbilityFiles.xml", "<AbilityFiles/>");
    write(root, "Data/XML/TradeRouteFiles.xml", "<Trade_Route_Files/>");
    write(root, "Data/XML/GameConstants.xml", R"XML(<GameConstants>
      <Player_Color>10,20,30,255</Player_Color><Enemy_Color>40,50,60,255</Enemy_Color>
      <Galactic_Zoom_Out_Light_Angle>999,120,30</Galactic_Zoom_Out_Light_Angle>
      <Particle_Brightness_Per_Corruption_Level>0.2,1.4,99</Particle_Brightness_Per_Corruption_Level>
      <Particle_Scale_Per_Corruption_Level>2,4</Particle_Scale_Per_Corruption_Level>
      <Particle_Energy_Per_Corruption_Level>0,0.8</Particle_Energy_Per_Corruption_Level>
      <Corruption_Particle_Line_Name>Mod_Line</Corruption_Particle_Line_Name>
      <Sabotage_Particle_Effect>Mod_Base</Sabotage_Particle_Effect>
      <Hack_Super_Weapon_Particle_Effect>Mod_Line</Hack_Super_Weapon_Particle_Effect>
      <Corruption_Line_Radius>17</Corruption_Line_Radius><Corruption_Line_Start_End_Offset>23</Corruption_Line_Start_End_Offset>
      <Corruption_Line_Grow_Seconds>11</Corruption_Line_Grow_Seconds><Corruption_Path_Width>19</Corruption_Path_Width>
      <Corruption_Path_Color>37,53,11,0</Corruption_Path_Color><Corruption_Path_Offset>1,2,3</Corruption_Path_Offset>
      <Fleet_Hyperspace_Band_Texture_Name>mod_band.tga</Fleet_Hyperspace_Band_Texture_Name>
      <Animate_During_Galactic_Mode_Pause>No</Animate_During_Galactic_Mode_Pause></GameConstants>)XML");
    vfs::MountSpec mount;
    mount.layer_id = "test";
    mount.data_root = root / "Data";
    write(root, "Data/Art/Models/alpha.alo", "synthetic model lookup marker");
    const std::array<vfs::MountSpec, 1> mounts{mount};
    auto filesystem = vfs::Vfs::mount(mounts);
    assert(filesystem);
    auto catalog = data::load_catalog_strict(filesystem.value(), data::Profile::foc);
    assert(catalog);
    assert(galactic_particle_layer(catalog.value().catalog, "Mod_Base") == SceneLayer::midground);
    assert(galactic_particle_layer(catalog.value().catalog, "Mod_Line") == SceneLayer::midforeground);
    production_names_localize_once(catalog.value().catalog);
    {
        // One production art table per catalog and view; a new catalog (a mod switch) gets its own.
        const auto first = shared_production_art(filesystem.value(), catalog.value().catalog);
        const auto again = shared_production_art(filesystem.value(), catalog.value().catalog);
        assert(&first.map() == &again.map());
        const auto own = load_production_art(catalog.value().catalog);
        assert(first.size() == own.size() && !first.empty());
        assert(first.find("Mod_Tray_Ship") != first.end() && first.at("Crusader_Gunship").text_id == own.at("Crusader_Gunship").text_id);
        const auto reloaded = data::load_catalog_strict(filesystem.value(), data::Profile::foc);
        assert(reloaded);
        const auto switched = shared_production_art(filesystem.value(), reloaded.value().catalog);
        assert(&switched.map() != &first.map() && switched.size() == first.size());
    }
    destruction_art_authoring(catalog.value().catalog);
    type_sounds(catalog.value().catalog);
    auto tables = data::galactic::load_galactic_data(filesystem.value(), catalog.value().catalog);
    assert(tables);
    planet_bonus_metadata(tables.value());
    assert(!tables.value().planet("Backdrop"));
    assert(tables.value().galaxy_art_object("Backdrop"));
    assert(tables.value().planet("Alpha") && tables.value().planet("Beta"));
    auto content = load_scene_content(filesystem.value(), catalog.value().catalog, tables.value(), "Art");
    if (!content) std::cerr << core::format_diagnostic(content.error()) << std::endl;
    assert(content);
    assert(content.value().ability_effects.sabotage == "Mod_Base" && content.value().ability_effects.superweapon_hack == "Mod_Line");
    assert(content.value().player_colour == (Rgb{10.0F/255,20.0F/255,30.0F/255}));
    assert(content.value().enemy_colour == (Rgb{40.0F/255,50.0F/255,60.0F/255}));
    assert(affiliation_for_owner(content.value(), 1)->playable);
    assert(content.value().art.at(2).ground_capacity == 8 && content.value().art.at(2).space_capacity == 4);
    assert(content.value().art.at(3).ground_capacity == 8 && content.value().art.at(3).space_capacity == 4);
    assert(!content.value().art.at(1).ground_capacity && !content.value().art.at(1).space_capacity);
    // Stock MP campaigns have faction rows but no solo Starting_Active_Player.
    auto multiplayer_tables = tables.value();
    auto multiplayer = multiplayer_tables.campaigns.front();
    multiplayer.name = "Multiplayer_Sandbox_Origin";
    multiplayer.is_multiplayer = true;
    multiplayer.starting_active_player.clear();
    multiplayer_tables.campaigns.push_back(std::move(multiplayer));
    const auto no_observer = load_scene_content(filesystem.value(), catalog.value().catalog, multiplayer_tables,
        "Multiplayer_Sandbox_Origin");
    assert(!no_observer && no_observer.error().message == "multiplayer scene requires a local observer faction");
    for (const auto faction : {"Test", "Other"}) {
        auto local = load_scene_content(filesystem.value(), catalog.value().catalog, multiplayer_tables,
            "Multiplayer_Sandbox_Origin", faction);
        assert(local);
        const auto player = local.value().snapshot.seats.front().player;
        assert(local.value().factions.at(player).faction == faction);
    }
    assert(!load_scene_content(filesystem.value(), catalog.value().catalog, multiplayer_tables,
        "Multiplayer_Sandbox_Origin", ""));
    assert(!load_scene_content(filesystem.value(), catalog.value().catalog, multiplayer_tables,
        "Multiplayer_Sandbox_Origin", "Absent"));
    // A listed single-player entry with an authored human faction takes the override (co-op); a story or tutorial
    // entry and one without a human faction keep refusing it.
    assert(load_scene_content(filesystem.value(), catalog.value().catalog, tables.value(), "Art", "Other"));
    for (const auto flag : {0, 1, 2, 3}) {
        auto flagged = tables.value();
        auto& entry = flagged.campaigns.front();
        if (flag == 0) entry.is_story_campaign = true;
        if (flag == 1) entry.tutorial = true;
        if (flag == 2) entry.is_listed = false;
        if (flag == 3) entry.starting_active_player.clear();
        assert(!load_scene_content(filesystem.value(), catalog.value().catalog, flagged, "Art", "Other"));
    }
    const auto& scene = content.value();
    assert(std::abs(scene.corruption_parameters.brightness[0]-0.2F) < 0.00001F
        && std::abs(scene.corruption_parameters.brightness[1]-1.4F) < 0.00001F);
    assert(scene.corruption_parameters.scale[1] == 4 && scene.corruption_parameters.energy[0] == 0);
    assert(scene.corruption_style.line_particle == "Mod_Line" && scene.corruption_style.radius == 17);
    assert(scene.corruption_style.endpoint_offset == 23 && scene.corruption_style.grow_seconds == 11);
    assert(scene.corruption_style.path_width == 19 && scene.corruption_style.path_colour[1] == 53);
    assert((scene.corruption_style.path_offset == Vec3{1,2,3}));
    assert(scene.corruption_style.path_texture == "mod_band.tga");
    assert(initial_home(scene, PlayerId{1}) && initial_home(scene, PlayerId{1})->name == "Alpha");
    assert(!initial_home(scene, PlayerId{999}));
    assert(scene.leader_types.at(1) == "Modded_Ship");
    assert(scene.factions.at(1).tech_tree_dialog == "IDD_TECH_TREE_FOURTH" && scene.factions.at(2).tech_tree_dialog.empty());
    const std::map<sim::galactic::TypeId, std::string> type_names{{7, "mOdDeD_sHiP"}, {9, "Other"}};
    assert(home_leader_type(scene, 1, type_names) == 7);
    assert(home_leader_type(scene, 999, type_names) == 0);
    assert(home_leader_type(scene, 1, {}) == 0);
    auto homes = scene;
    homes.home_types.at(1) = "aLpHa";
    assert(initial_home(homes, PlayerId{1}) == &homes.snapshot.planets[1]);
    homes.home_types.at(1) = "Absent";
    assert(!initial_home(homes, PlayerId{1})); // no fallback to the owned Alpha
    assert(scene.snapshot.planets.size() == 3);
    // A planet type that authors no Scale_Factor (or a non-positive one) stays in the scene at the type default 1.0
    // with one ledger note, so the live planet the simulation builds always has presentation metadata.
    {
        auto unscaled = load_scene_content(filesystem.value(), catalog.value().catalog, tables.value(), "Unscaled");
        assert(unscaled);
        const auto& rows = unscaled.value().snapshot.planets;
        assert(rows.size() == 3 && rows[0].name == "Alpha" && rows[1].name == "Gamma" && rows[2].name == "Delta");
        assert(rows[0].scale == sim::math::Fixed::from_decimal("2.5").value());
        assert(rows[1].scale == sim::math::Fixed::from_integer(1).value());
        assert(rows[2].scale == sim::math::Fixed::from_integer(1).value());
        std::size_t notes = 0;
        for (const auto& line : unscaled.value().diagnostics)
            if (line.find("Scale_Factor") != std::string::npos) ++notes;
        assert(notes == 2);
    }
    assert(scene.snapshot.planets[1].ability.icon == "base_bonus.tga");
    assert(scene.snapshot.planets[2].ability.name_key == "MOD_NAME"
        && scene.snapshot.planets[2].ability.description_key == "MOD_DESCRIPTION"
        && scene.snapshot.planets[2].ability.icon == "mod_bonus.tga");
    assert(scene.art.at(1).layer == SceneLayer::background);
    assert(scene.art.at(1).loop_idle);
    // WGP-02b: the type flag that bypasses the distance fade is read from the data, and a variant inherits it.
    assert(!scene.art.at(1).exclude_distance_fade && scene.art.at(2).exclude_distance_fade && scene.art.at(3).exclude_distance_fade);
    // Idle_Anim_00_Rate_Mod reaches the planet's idle clock: the authored 2.5 as the exact fraction 5/2, the variant inherits it,
    // and a planet that does not author it keeps rate 1.
    assert(scene.art.at(2).idle_rate == (presentation::animation::RateMod{5, 2}));
    assert(scene.art.at(3).idle_rate == (presentation::animation::RateMod{5, 2}));
    assert(scene.art.at(1).idle_rate == (presentation::animation::RateMod{1, 1}));
    assert(idle_rate_clock(2.0, scene.art.at(2).idle_rate) == 5.0);
    assert(idle_rate_clock(2.0, scene.art.at(1).idle_rate) == 2.0);
    assert(idle_rate_clock(2.0, presentation::animation::RateMod{0, 1}) == 0.0); // rate 0 freezes the clip at its first frame
    assert(scene.art.at(2).show_name && scene.art.at(2).label == "ALPHA");
    assert(scene.art.at(2).pick_radius == 17.0F);
    // WGCH-09/128: the planet's authored success speech/hologram reach the scene art per slot (0-based).
    assert(corruption_success_speech_event(scene.art.at(3), 0) == "MOD_SPEECH_ONE" && corruption_success_speech_event(scene.art.at(3), 1).empty()
        && corruption_success_speech_event(scene.art.at(3), 3).empty() && corruption_success_speech_event(scene.art.at(2), 0).empty());
    assert(scene.art.at(3).corruption_success_hologram[1] == "Mod_Loop" && scene.art.at(3).corruption_success_hologram[0].empty());
    // The notice kind picks the speech: success, failure or commencing, each for its own slot; nothing for another kind or slot.
    using Notice = eawr::sim::galactic::GalacticFeedbackNotice;
    assert(corruption_voice_event(scene.art.at(3), Notice::Kind::corruption_success_voiced, 0) == "MOD_SPEECH_ONE"
        && corruption_voice_event(scene.art.at(3), Notice::Kind::corruption_failure_voiced, 0) == "MOD_FAIL_ONE"
        && corruption_voice_event(scene.art.at(3), Notice::Kind::corruption_commencing_voiced, 1) == "MOD_COMMENCE_TWO"
        && corruption_voice_event(scene.art.at(3), Notice::Kind::corruption_commencing_voiced, 0).empty()
        && corruption_voice_event(scene.art.at(3), Notice::Kind::corruption_failure_voiced, 3).empty()
        && corruption_voice_event(scene.art.at(3), Notice::Kind::planet_corrupted, 0).empty());
    assert(scene.snapshot.planets[1].position[0] == sim::math::Fixed::from_decimal("12").value());
    assert(scene.snapshot.planets[1].scale == sim::math::Fixed::from_decimal("2.5").value());
    assert(scene.snapshot.planets[2].scale == scene.snapshot.planets[1].scale);
    assert(scene.snapshot.planets[1].model == "data/art/models/alpha.alo");
    assert(scene.snapshot.planets[2].model == "data/art/models/alpha.alo"); // inherited extensionless name
    assert(filesystem.value().stat(scene.snapshot.planets[1].model));
    assert(scene.snapshot.planets[1].owner && !scene.snapshot.planets[2].owner);
    assert(scene.factions.at(1).icon == "icon.tga");
    const auto* neutral = affiliation_for_owner(scene, scene.snapshot.planets[2].owner);
    assert(neutral && neutral->faction == "Neutral");
    assert(neutral->primary.r == 100.0F / 255.0F);
    // #6985: a planet known to have no owner takes exactly this presentation (an empty optional), and its colour is the
    // grey the HUD already uses for an unknown owner, so no name colour moves.
    assert(neutral->primary.g == 100.0F / 255.0F && neutral->primary.b == 100.0F / 255.0F);
    assert(affiliation_for_owner(scene, std::nullopt) == neutral);
    assert(affiliation_for_owner(scene, scene.snapshot.planets[1].owner)->faction == "Test");
    assert(!affiliation_for_owner(scene, PlayerId{999}));
    const std::vector<data::ValueOverride> overrides{{"Alpha", "Scale_Factor", {"4"}}, {"Alpha", "Galactic_Model_Name", {"other.alo"}}};
    auto changed = data::with_overrides(catalog.value().catalog, overrides);
    assert(changed);
    auto changed_tables = data::galactic::load_galactic_data(filesystem.value(), changed.value());
    assert(changed_tables);
    auto changed_scene = load_scene_content(filesystem.value(), changed.value(), changed_tables.value(), "Art");
    assert(changed_scene);
    assert(changed_scene.value().snapshot.planets[1].scale == sim::math::Fixed::from_decimal("4").value());
    assert(changed_scene.value().snapshot.planets[1].model == "data/art/models/other.alo");
    assert(!load_scene_content(filesystem.value(), catalog.value().catalog, tables.value(), "Missing"));
    const std::vector<data::ValueOverride> no_neutral_colour{{"Neutral", "Color", {"invalid"}}};
    auto uncoloured = data::with_overrides(catalog.value().catalog, no_neutral_colour);
    assert(uncoloured);
    const auto rejected = load_scene_content(filesystem.value(), uncoloured.value(), tables.value(), "Art");
    assert(!rejected);
    assert(rejected.error().message == "campaign has no drawable Neutral faction Color");
    auto no_neutral_tables = tables.value();
    std::erase_if(no_neutral_tables.factions, [](const auto& faction) { return faction.name == "Neutral"; });
    const auto missing_neutral = load_scene_content(filesystem.value(), catalog.value().catalog, no_neutral_tables, "Art");
    assert(!missing_neutral);
    assert(missing_neutral.error().message == "campaign has no drawable Neutral faction Color");
    // #4575: a roster numbering (the lobby's) replaces the scene's own; the faction behind an id follows the roster.
    auto rostered = scene;
    rebind_players(rostered, {{5, "NEUTRAL"}, {3, "test"}, {9, "Missing"}, {3, "Neutral"}});
    assert(rostered.snapshot.players.size() == 2 && rostered.factions.size() == 2);
    assert(rostered.factions.at(3).faction == "Test" && rostered.factions.at(5).faction == "Neutral");
    assert(!rostered.factions.contains(1) && !rostered.factions.contains(9));
    assert(affiliation_for_owner(rostered, PlayerId{3})->primary == scene.factions.at(1).primary);
    assert(affiliation_for_owner(rostered, std::nullopt)->faction == "Neutral");
    assert(rostered.leader_types.at(3) == "Modded_Ship" && core::iequals(rostered.home_types.at(3), "Alpha"));
    assert(rostered.snapshot.planets[1].owner == std::optional<PlayerId>{3});
    assert(!rostered.snapshot.planets[2].owner);
    assert(initial_home(rostered, PlayerId{3}) && !initial_home(rostered, PlayerId{1}));
    std::filesystem::remove_all(root);
}
}

// #4575: every playable faction of the installed data (base and expansion) draws with its authored Color. The
// expected value is read straight from the faction XML files, not through the catalog the viewer uses.
std::array<float, 4> authored_colour(const std::string& text) {
    std::array<float, 4> values{0, 0, 0, 255};
    std::string cleaned = text;
    std::replace(cleaned.begin(), cleaned.end(), ',', ' ');
    std::istringstream stream(cleaned);
    for (auto& value : values) if (!(stream >> value)) break;
    return values;
}

int stock_faction_colours() {
    const auto root = eawr::testing::game_root();
    if (!root) { std::cout << "SKIPPED: installed game data requires EAWR_EAW_GAME_ROOT\n"; return 77; }
    std::vector<vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(eawr::testing::must(vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data")).mount);
    auto files = eawr::testing::must(vfs::Vfs::mount(mounts));
    const auto loaded = eawr::testing::must(data::load_catalog_strict(files, data::Profile::foc));
    const auto tables = eawr::testing::must(data::galactic::load_galactic_data(files, loaded.catalog));
    const auto scene = eawr::testing::must(load_scene_content(files, loaded.catalog, tables, "Sandbox_Equal_Footing_Empire"));

    std::map<std::string, std::array<float, 4>> expected;
    const auto registry = eawr::testing::must(data::load_document(files, "data/xml/factionfiles.xml"));
    for (const auto& entry : registry.root.children) {
        if (!core::iequals(entry.name, "File")) continue;
        std::string path = entry.raw_text;
        path = core::trim(path, core::xml_whitespace);
        const auto document = eawr::testing::must(data::load_document(files, "data/xml/" + path));
        for (const auto& faction : document.root.children) {
            if (!core::iequals(faction.name, "Faction")) continue;
            for (const auto& attribute : faction.attributes) if (core::iequals(attribute.name, "Name"))
                for (const auto& tag : faction.children)
                    if (core::iequals(tag.name, "Color")) expected[core::to_lower(attribute.value)] = authored_colour(tag.raw_text);
        }
    }
    std::size_t checked = 0;
    bool underworld = false;
    for (const auto& faction : tables.factions) {
        if (!faction.is_playable.value_or(false)) continue;
        const auto want = expected.find(core::to_lower(faction.name));
        if (want == expected.end()) { std::cerr << "no authored Color for " << faction.name << std::endl; return 1; }
        const auto player = std::find_if(scene.snapshot.players.begin(), scene.snapshot.players.end(),
            [&](const auto& row) { return core::iequals(row.faction, faction.name); });
        if (player == scene.snapshot.players.end()) {
            std::cerr << "playable faction has no scene player: " << faction.name << '\n'; return 1;
        }
        const auto* appearance = affiliation_for_owner(scene, player->id);
        if (!appearance) { std::cerr << "no affiliation for " << faction.name << '\n'; return 1; }
        const std::array<float, 3> shown{appearance->primary.r, appearance->primary.g, appearance->primary.b};
        for (std::size_t i = 0; i < 3; ++i) {
            if (std::abs(shown[i] - want->second[i] / 255.0F) > 0.0001F
                || player->colour[i] != static_cast<std::uint8_t>(want->second[i])) {
                std::cerr << "faction colour differs from its authored Color: " << faction.name << '\n'; return 1;
            }
        }
        if (core::iequals(faction.name, "Underworld")) {
            underworld = true;
            assert(player->colour[0] == 247 && player->colour[1] == 201 && player->colour[2] == 13);
        }
        ++checked;
    }
    if (checked < 3 || !underworld) { std::cerr << "too few playable factions checked: " << checked << std::endl; return 1; }
    // The multiplayer lobby numbers only a campaign's own factions, so its ids differ from the scene's.
    std::size_t lobby_checked = 0, renumbered = 0;
    for (const auto& lobby : campaign::list_mp_lobby_campaigns(tables)) {
        // The stock multiplayer campaigns author no active faction, so no scene loads for them; faction colours do not
        // depend on the campaign, so the solo scene stands in and only the lobby's numbering is under test.
        auto rostered = scene;
        std::vector<std::pair<PlayerId, std::string>> roster;
        for (const auto& faction : lobby.factions) roster.emplace_back(faction.player, faction.name);
        for (const auto& faction : lobby.factions) {
            const auto* before = affiliation_for_owner(scene, PlayerId{faction.player});
            if (faction.playable && (!before || !core::iequals(before->faction, faction.name))) ++renumbered;
        }
        rebind_players(rostered, roster);
        for (const auto& faction : lobby.factions) {
            if (!faction.playable) continue;
            const auto want = expected.find(core::to_lower(faction.name));
            if (want == expected.end()) { std::cerr << "no authored Color for " << faction.name << std::endl; return 1; }
            const auto* appearance = affiliation_for_owner(rostered, PlayerId{faction.player});
            if (!appearance || !core::iequals(appearance->faction, faction.name)
                || std::abs(appearance->primary.r - want->second[0] / 255.0F) > 0.0001F
                || std::abs(appearance->primary.g - want->second[1] / 255.0F) > 0.0001F
                || std::abs(appearance->primary.b - want->second[2] / 255.0F) > 0.0001F) {
                std::cerr << "lobby " << lobby.name << ": " << faction.name << " does not draw with its authored Color\n"; return 1;
            }
            ++lobby_checked;
        }
    }
    // The scene's own numbering really does name another faction for lobby ids (the Underworld case of this bug).
    if (renumbered == 0) { std::cerr << "no lobby id differs from the scene numbering" << std::endl; return 1; }
    if (lobby_checked == 0) { std::cerr << "no lobby faction checked" << std::endl; return 1; }
    std::cout << "faction colours checked: " << checked << ", lobby: " << lobby_checked << '\n';
    return 0;
}

void stationary_layer_submission() {
    presentation::FixedCamera camera;
    std::optional<presentation::FixedCamera> world, background;
    assert(change_camera(world, camera));
    assert(change_camera(background, camera)); // Each layer owns its camera.
    for (int frame = 0; frame < 600; ++frame) assert(!change_camera(world, camera));

    const auto changed = [&](const presentation::FixedCamera& next) {
        assert(change_camera(world, next));
        assert(!change_camera(world, next));
        assert(!change_camera(background, camera));
        assert(change_camera(world, camera));
    };
    auto next = camera;
    next.eye[1] = std::nextafter(next.eye[1], 0.0F);
    changed(next);
    next = camera; next.target[1] += 1; changed(next);
    next = camera; next.up[0] += 0.01F; changed(next);
    next = camera; next.near_plane += 1; changed(next);
    next = camera; next.far_plane += 1; changed(next);
    next = camera; next.vertical_fov_degrees += 1; changed(next);
    next = camera; ++next.width; changed(next);
    next = camera; ++next.height; changed(next);

    // A waiting layer catches up one resize later, with no world camera change.
    auto resized = camera;
    resized.width = 1920;
    resized.height = 1080;
    assert(change_camera(world, resized));
    assert(!change_camera(background, camera));
    assert(!change_camera(world, resized));
    assert(change_camera(background, resized));

    // WGUI-05/60/62: all of these can change the visible surfaces without
    // advancing the simulation. A moved camera need not change the surface set.
    const SurfaceSelection overview{4, 3, 9, 42, 0};
    std::optional<SurfaceSelection> applied;
    assert(applied != overview);
    applied = overview;
    assert(applied == overview);
    auto selection = overview; ++selection.publication; assert(applied != selection);
    selection = overview; ++selection.orders_built; assert(applied != selection);
    selection = overview; ++selection.transforms_sent; assert(applied != selection);
    selection = overview; ++selection.target; assert(applied != selection);
    selection = overview; selection.alternate = 1; assert(applied != selection);
}

void retained_layer_refresh_work() {
    SceneRefresh refresh;
    const std::array<bool, 4> all{true, true, true, true};
    const std::array<bool, 4> world{true, false, false, false};
    const std::array<bool, 4> none{};
    assert(refresh.begin_frame(false) == none);
    assert(refresh.requests(1) == 0 && !refresh.valid(1));
    assert(refresh.begin_frame(true) == all);
    for (int frame = 0; frame < 120; ++frame) {
        refresh.invalidate(0); // Live units, routes and rotating stations stay downstream.
        assert(refresh.begin_frame(true) == world);
    }
    for (std::size_t layer = 1; layer < 4; ++layer) {
        assert(refresh.requests(layer) == 1 && refresh.valid(layer));
    }
    refresh.invalidate(2);
    assert((refresh.begin_frame(true) == std::array<bool, 4>{true, false, true, true}));
    refresh.invalidate(3);
    assert((refresh.begin_frame(true) == std::array<bool, 4>{true, false, false, true}));
    refresh.invalidate(1);
    assert(refresh.begin_frame(false) == none);
    assert(refresh.begin_frame(false) == none);
    assert(refresh.begin_frame(true) == all); // Hidden dirty work survives; resume refreshes the whole chain.
    const auto before = refresh.requests(1);
    for (int frame = 0; frame < 120; ++frame) {
        refresh.invalidate(1); // A live background idle also changes both empty filtered middle passes.
        assert(refresh.begin_frame(true) == all);
    }
    for (std::size_t layer = 1; layer < 4; ++layer)
        assert(refresh.requests(layer) >= before + 120);
    assert(refresh.begin_frame(true) == world);
    refresh.invalidate_all(); // Camera, size, lighting and filter/detail changes.
    assert(refresh.begin_frame(true) == all);

    // Loading a clean save removes both cloud and line owners. The first
    // owner-free frame must erase their cached pixels, then become static.
    const std::array<bool, 4> corruption{false, false, true, true};
    const std::array<bool, 4> middle{true, false, true, true};
    const auto background_requests = refresh.requests(1);
    refresh.observe_dynamic_owners(corruption);
    assert(refresh.begin_frame(true) == middle);
    refresh.observe_dynamic_owners(corruption);
    assert(refresh.begin_frame(true) == middle);
    refresh.observe_dynamic_owners(none);
    assert(refresh.begin_frame(true) == middle);
    refresh.observe_dynamic_owners(none);
    assert(refresh.begin_frame(true) == world);
    assert(refresh.requests(1) == background_requests);
    // A downstream-only line owner never refreshes the background/cloud pass.
    refresh.observe_dynamic_owners({false, false, false, true});
    assert((refresh.begin_frame(true) == std::array<bool, 4>{true, false, false, true}));
    refresh.observe_dynamic_owners(none);
    assert(refresh.begin_frame(false) == none);
    refresh.observe_dynamic_owners(none);
    assert(refresh.begin_frame(true) == all);
    assert(refresh.begin_frame(true) == world);

    // One refused decode of a kept picture: no input, no resize, no animation. The layer and the ones after it are drawn
    // again at once, then the scene is static again.
    const std::array<bool, 4> first_dark{false, true, false, false};
    const std::array<bool, 4> last_dark{false, false, false, true};
    const std::array<bool, 4> last_only{true, false, false, true};
    std::uint64_t now = 1'000;
    refresh.observe_undecoded(first_dark, none, now);
    assert(refresh.begin_frame(true) == all);
    refresh.observe_undecoded(none, none, now += 16);
    assert(refresh.begin_frame(true) == world);
    // A later refusal is a new one: again at once, not after the pause of the first.
    refresh.observe_undecoded(last_dark, none, now += 16);
    assert(refresh.begin_frame(true) == last_only);
    refresh.observe_undecoded(none, none, now += 16);
    assert(refresh.begin_frame(true) == world);
    refresh.observe_undecoded({true, false, false, false}, none, now += 16); // the world is drawn on every frame anyway
    assert(refresh.begin_frame(true) == world);
    // A driver that keeps refusing for a minute: at once, then every half second, not on every frame.
    const auto refused_before = refresh.requests(1);
    const std::uint64_t lasting = now + 60'000;
    for (now += 10; now < lasting; now += 10) {
        refresh.observe_undecoded(first_dark, none, now);
        const auto drawn = refresh.begin_frame(true);
        assert(drawn == all || drawn == world);
    }
    const auto retries = refresh.requests(1) - refused_before;
    assert(retries >= 119 && retries <= 121);
    // The picture is good again after all: nothing more is drawn.
    for (int frame = 0; frame < 120; ++frame) {
        refresh.observe_undecoded(none, none, now += 10);
        assert(refresh.begin_frame(true) == world);
    }
    assert(refresh.requests(1) - refused_before == retries);
    // Left out of the chain, its old dark picture is not shown and costs nothing; it is drawn when it comes back.
    refresh.observe_undecoded(last_dark, last_dark, now += 10);
    assert(refresh.begin_frame(true, last_dark) == world);
    refresh.observe_undecoded(last_dark, none, now += 10);
    assert(refresh.begin_frame(true) == last_only);
    refresh.observe_undecoded(none, none, now += 10);
    // Hidden behind a battle when it fails: the return draws everything.
    refresh.observe_undecoded(first_dark, none, now += 10);
    assert(refresh.begin_frame(false) == none);
    assert(refresh.begin_frame(true) == all);
    assert(refresh.begin_frame(true) == world);

    // #10790: two empty middle layers are left out. A live background idle then redraws only the background; the
    // empty layers are never drawn, count no request and read as current.
    const std::array<bool, 4> hollow{false, false, true, true};
    const std::array<bool, 4> background_only{true, true, false, false};
    const auto held_two = refresh.requests(2);
    const auto held_three = refresh.requests(3);
    for (int frame = 0; frame < 120; ++frame) {
        refresh.invalidate(1);
        assert(refresh.begin_frame(true, hollow) == background_only);
    }
    assert(refresh.requests(2) == held_two && refresh.requests(3) == held_three);
    assert(refresh.valid(2) && refresh.valid(3));
    // Content entering the second layer ends its bypass: it is drawn in that very frame, the third stays out.
    assert((refresh.begin_frame(true, {false, false, false, true}) == std::array<bool, 4>{true, false, true, false}));
    assert(refresh.requests(2) == held_two + 1 && refresh.requests(3) == held_three);
    // Content entering the third layer: drawn at once, and the second is not touched.
    refresh.invalidate(1);
    assert((refresh.begin_frame(true, {false, false, true, false}) == std::array<bool, 4>{true, true, false, true}));
    assert(refresh.requests(3) == held_three + 1);
    // A hidden galaxy keeps its pending work under a bypass as well.
    refresh.invalidate(1);
    assert(refresh.begin_frame(false, hollow) == none);
    assert(refresh.begin_frame(true, hollow) == (std::array<bool, 4>{true, true, false, false}));
}

// WGP-02b: the object distance fade. Half-extent length E, distance d from the eye to the object origin minus the camera's near depth:
// smoothstep(0, E / 2, d) * 0.9 + 0.1.
void galactic_distance_fade_rule() {
    const Vec3 origin{0.0F, 40.0F, -28.0F};
    const std::array<float, 3> half{1215.0F, 1215.0F, 1215.0F};
    const float length = std::sqrt(half[0] * half[0] + half[1] * half[1] + half[2] * half[2]);
    // Up to and beyond the lower edge the fade holds its 0.1 floor; from half the extent outward it is 1.
    assert(galactic_distance_fade({0.0F, 40.0F, 10.0F}, origin, 38.0F, half) == 0.1F);
    assert(galactic_distance_fade({0.0F, 40.0F, 100000.0F}, origin, 10.0F, half) == 1.0F);
    const Vec3 at_half{0.0F, 40.0F, -28.0F + 10.0F + 0.5F * length};
    assert(std::abs(galactic_distance_fade(at_half, origin, 10.0F, half) - 1.0F) < 1.0e-5F);
    // A quarter of the extent from the origin (d = E/4): t = 0.5, smoothstep 0.5, fade 0.55.
    const Vec3 quarter{0.0F, 40.0F, -28.0F + 10.0F + 0.25F * length};
    assert(std::abs(galactic_distance_fade(quarter, origin, 10.0F, half) - 0.55F) < 1.0e-4F);
    // Overview-like (700 away) keeps most of the backdrop, a camera tens of units from the origin keeps a tenth.
    const float overview = galactic_distance_fade({0.0F, -606.0F, 322.0F}, origin, 10.0F, half);
    assert(overview > 0.6F && overview < 0.9F);
    assert(galactic_distance_fade({0.0F, 20.0F, 17.0F}, origin, 10.0F, half) < 0.11F);
    // Scope: the world scene (layer 0) uses the camera's own near depth, every nonworld layer the fixed 10 (WGP-01a), so a world object
    // whose distance minus its near is within half its extent fades too.
    assert(scene_near_plane(0, 1.0F) == 1.0F && scene_near_plane(1, 1.0F) == 10.0F && scene_near_plane(3, 99.0F) == 10.0F);
    const std::array<float, 3> planet{2.0F, 2.0F, 2.0F}; // a planet-sized object, extent ~3.5
    const Vec3 planet_origin{100.0F, 100.0F, 10.0F};
    assert(galactic_distance_fade({100.0F, 100.0F, 11.5F}, planet_origin, scene_near_plane(0, 1.0F), planet) < 0.55F);
    assert(galactic_distance_fade({100.0F, 100.0F, 40.0F}, planet_origin, scene_near_plane(0, 1.0F), planet) == 1.0F);
    // Additive vs opaque: an additive surface takes the alpha as colour times alpha, a shield surface reads no light scale, an opaque
    // surface of the background pass is left unfaded and an opaque surface elsewhere multiplies its alpha.
    // The additive programs scale their colour by the fade through the light scale, the shield program through its own channel; every other surface (opaque, gloss, alpha, planet) blends it.
    assert(distance_fade_surface_kind("MeshAdditive.fx") == DistanceFadeSurface::additive);
    assert(distance_fade_surface_kind("MeshShield.fxo") == DistanceFadeSurface::shield);
    assert(distance_fade_surface_kind("MeshGloss.fx") == DistanceFadeSurface::alpha);
    assert(distance_fade_surface_kind("MeshAlpha.fx") == DistanceFadeSurface::alpha);
    assert(distance_fade_surface_kind("Planet.fx") == DistanceFadeSurface::alpha);
    // Transition: along a zoom path from the overview eye to the focused eye the fade falls monotonically with no pop (every 1/400 step
    // changes it by less than 0.02).
    float previous = galactic_distance_fade({0.0F, -606.0F, 322.0F}, origin, 10.0F, half);
    for (int step = 1; step <= 400; ++step) {
        const float t = static_cast<float>(step) / 400.0F;
        const float smooth = t * t * (3.0F - 2.0F * t);
        const Vec3 eye{0.0F, -606.0F + (20.0F + 606.0F) * smooth, 322.0F + (17.0F - 322.0F) * smooth};
        const float now = galactic_distance_fade(eye, origin, 10.0F, half);
        assert(now <= previous + 1.0e-6F && previous - now < 0.02F);
        previous = now;
    }
    // A model without a finite extent is never faded.
    assert(galactic_distance_fade({0.0F, 0.0F, 0.0F}, origin, 10.0F, {0.0F, 0.0F, 0.0F}) == 1.0F);
}

// GPR-01 (legacy #9964): the rim needs Atmosphere AND AtmospherePower. Without the power the rim factor is pow(x, 0) = 1 over the
// whole disc, so an unbound power must leave the Atmosphere unbound too (no rim), never a glowing planet.
void atmosphere_bindings_pair_up() {
    const PlanetEffectDefaults full{std::nullopt, 4.5F, assets::Vec4f{0.0F, 0.0F, 0.0F, 1.0F}};
    const PlanetEffectDefaults no_power{std::nullopt, std::nullopt, assets::Vec4f{0.0F, 0.0F, 0.0F, 1.0F}};
    const PlanetEffectDefaults no_atmosphere{std::nullopt, 4.5F, std::nullopt};
    const PlanetEffectDefaults none{};
    // The model sets neither: the mounted effect's two defaults fill both.
    auto plan = plan_atmosphere_bindings(false, false, full);
    assert(plan.bind_default_atmosphere && plan.bind_default_power && !plan.drop_model_atmosphere);
    // The model sets both: nothing is added or dropped.
    plan = plan_atmosphere_bindings(true, true, full);
    assert(!plan.bind_default_atmosphere && !plan.bind_default_power && !plan.drop_model_atmosphere);
    // The model omits only the power: the default power fills it.
    plan = plan_atmosphere_bindings(true, false, full);
    assert(!plan.bind_default_atmosphere && plan.bind_default_power && !plan.drop_model_atmosphere);
    // The model omits only the Atmosphere: the default Atmosphere fills it.
    plan = plan_atmosphere_bindings(false, true, no_power);
    assert(plan.bind_default_atmosphere && !plan.bind_default_power && !plan.drop_model_atmosphere);
    // No power anywhere: no default Atmosphere is bound, and one the model set is dropped (no rim, no glowing disc).
    plan = plan_atmosphere_bindings(false, false, no_power);
    assert(!plan.bind_default_atmosphere && !plan.bind_default_power && !plan.drop_model_atmosphere);
    plan = plan_atmosphere_bindings(true, false, no_power);
    assert(!plan.bind_default_atmosphere && !plan.bind_default_power && plan.drop_model_atmosphere);
    plan = plan_atmosphere_bindings(true, false, none);
    assert(!plan.bind_default_atmosphere && !plan.bind_default_power && plan.drop_model_atmosphere);
    // A power with no Atmosphere default anywhere binds the power alone (the factor is then 0 * ..., no rim).
    plan = plan_atmosphere_bindings(false, false, no_atmosphere);
    assert(!plan.bind_default_atmosphere && plan.bind_default_power && !plan.drop_model_atmosphere);
    // The binder applies the plan to a material: defaults are added, and a lone Atmosphere (mixed case) is removed.
    eawr::presentation::MaterialDescription material;
    bind_planet_atmosphere(material, full);
    assert(material.bindings.size() == 2 && material.bindings[0].name == "Atmosphere"
           && material.bindings[1].name == "AtmospherePower");
    material.bindings = {{"aTmOsPhErE", assets::Vec4f{1.0F, 1.0F, 1.0F, 1.0F}}};
    bind_planet_atmosphere(material, none);
    assert(material.bindings.empty());
    // GPR-03: a battle planet also gets the effect's city colour; the model's own (mixed case) wins, the galaxy binder adds none.
    PlanetEffectDefaults lit = full;
    lit.city_color = assets::Vec3f{1.0F, 1.0F, 1.0F};
    bind_battle_planet(material, lit);
    assert(material.bindings.size() == 3 && material.bindings[2].name == "CityColor");
    material.bindings = {{"cItYcOlOr", assets::Vec3f{0.0F, 0.0F, 0.0F}}};
    bind_battle_planet(material, lit);
    assert(material.bindings.size() == 3 && material.bindings[0].name == "cItYcOlOr");
    material.bindings.clear();
    bind_planet_atmosphere(material, lit);
    assert(material.bindings.size() == 2);
    // GPR-05: a battle planet without a cloud rate gets the effect's; the model's own (mixed case) wins.
    lit.cloud_scroll_rate = 0.0025F;
    material.bindings.clear();
    bind_battle_planet(material, lit);
    assert(std::count_if(material.bindings.begin(), material.bindings.end(),
        [](const auto& binding) { return binding.name == "CloudScrollRate"; }) == 1);
    material.bindings = {{"cLoUdScRoLlRaTe", -0.004F}};
    bind_battle_planet(material, lit);
    assert(std::none_of(material.bindings.begin(), material.bindings.end(),
        [](const auto& binding) { return binding.name == "CloudScrollRate"; }));
    // GPR-04: both normal samplers are always bound. An unauthored map is opaque black, an authored one that does not
    // load is a flat normal with no highlight, and a loaded one takes no substitute.
    std::vector<std::pair<std::string, assets::Texture>> substitutes;
    const auto load = [](const std::string&, const std::string& declared) { return declared == "a.tga"; };
    const auto add = [&](const std::string& binding, assets::Texture texture) { substitutes.emplace_back(binding, std::move(texture)); };
    material.bindings.clear();
    bind_planet_normals(material, {{"NormalTexture", "a.tga"}}, load, add);
    assert(material.bindings.size() == 2 && material.bindings[0].name == "NormalTexture"
           && material.bindings[1].name == "CloudNormalTexture");
    assert(substitutes.size() == 1 && substitutes[0].first == "CloudNormalTexture"
           && substitutes[0].second.mips[0].bytes[2] == std::byte{0} && substitutes[0].second.mips[0].bytes[3] == std::byte{255});
    substitutes.clear();
    material.bindings.clear();
    bind_planet_normals(material, {{"cloudnormaltexture", "missing.tga"}, {"NormalTexture", "a.tga"}}, load, add);
    assert(substitutes.size() == 1 && substitutes[0].second.mips[0].bytes[2] == std::byte{255}
           && substitutes[0].second.mips[0].bytes[3] == std::byte{0});
}

// The stock Planet.fx effect declares Atmosphere (0,0,0,1) and AtmospherePower 4.5.
int stock_planet_defaults() {
    const auto root = eawr::testing::game_root();
    if (!root) { std::cout << "SKIPPED: installed game data requires EAWR_EAW_GAME_ROOT\n"; return 77; }
    std::vector<vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(eawr::testing::must(vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data")).mount);
    auto files = eawr::testing::must(vfs::Vfs::mount(mounts));
    const PlanetEffectDefaults defaults = mounted_planet_defaults(files);
    assert(defaults.atmosphere.has_value() && defaults.atmosphere_power.has_value());
    assert(defaults.atmosphere->x == 0.0F && defaults.atmosphere->y == 0.0F && defaults.atmosphere->z == 0.0F && defaults.atmosphere->w == 1.0F);
    assert(*defaults.atmosphere_power == 4.5F);
    assert(defaults.city_color && defaults.city_color->x == 1.0F && defaults.city_color->y == 1.0F && defaults.city_color->z == 1.0F);
    // CEM-12: the stock Planet effect is not the Planet_Deathstar family.
    eawr::scene::VfsAssetCache effects(files);
    assert(eawr::scene::compiled_effect_alias(effects.access(), "Planet.fx").empty());
    // Both defaults read, so the model that omits both gets a bound pair.
    const auto plan = plan_atmosphere_bindings(false, false, defaults);
    assert(plan.bind_default_atmosphere && plan.bind_default_power);
    // MT-07: the stock additive effect samples linearly, so stock glows keep the linear sampler.
    assert(!defaults.glow_anisotropic);
    // MT-09: both spellings name the same file; an effect that is not there does not count.
    assert(!mounted_effect_samples_anisotropically(files, "MeshAdditive.fxo"));
    assert(!mounted_effect_samples_anisotropically(files, "MeshGloss.fx"));
    assert(!mounted_effect_samples_anisotropically(files, "NoSuchEffect.fx"));
    return 0;
}

// MT-07: only a sampler that declares anisotropic minification counts; linear, another state or no sampler does not.
void effect_sampler_anisotropy() {
    const std::array<std::byte, 4> anisotropic{std::byte{3}}, linear{std::byte{2}};
    const auto effect = [](const std::uint32_t identifier, const std::array<std::byte, 4>& word) {
        eawr::assets::EffectView view;
        view.values.resize(2);
        view.values[0].bytes = word;
        view.values[1].sampler_elements.push_back({{0}});
        view.states.push_back({.identifier = identifier, .value = 0});
        view.parameters.push_back({.value = 1, .flags = 0, .annotations = {}});
        return view;
    };
    assert(samples_anisotropically(effect(170, anisotropic)));
    assert(!samples_anisotropically(effect(170, linear)));
    assert(!samples_anisotropically(effect(174, anisotropic)));
    assert(!samples_anisotropically(eawr::assets::EffectView{}));
    // MT-09: every mipmapped sampler of a backdrop program changes its hint, once, and nothing else changes.
    std::string program = "uniform sampler2D A : filter_linear_mipmap, repeat_enable;\nuniform sampler2D B : filter_nearest;\n"
                          "uniform sampler2D C : filter_linear_mipmap, repeat_disable;\n";
    const std::string expected = "uniform sampler2D A : filter_linear_mipmap_anisotropic, repeat_enable;\nuniform sampler2D B : filter_nearest;\n"
                                 "uniform sampler2D C : filter_linear_mipmap_anisotropic, repeat_disable;\n";
    request_anisotropic_sampling(program);
    assert(program == expected);
    request_anisotropic_sampling(program);
    assert(program == expected);
}

// WGCH-128 (#13229): two corruption blocks of one name, in both orders, with their own enabled marks and sounds. The real campaign
// setup makes the profile, and the sound comes from the same block as the profile's enabled mark.
void corruption_sound_follows_the_setup() {
    namespace gc = sim::galactic;
    const auto root = std::filesystem::temp_directory_path() /
        ("eawr-corruption-sound-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const std::string older = "<Corrupt_Planet_Ability Name=\"Mod_Twice\"><Initially_Enabled>Yes</Initially_Enabled>"
        "<SFXEvent_Activate>Mod_Older_Cue</SFXEvent_Activate></Corrupt_Planet_Ability>";
    const std::string silent = "<Corruption_Ability Name=\"Mod_Twice\"><Initially_Enabled>No</Initially_Enabled>"
        "<SFXEvent_Activate>Mod_Unused_Cue</SFXEvent_Activate></Corruption_Ability>";
    const auto unit = [](const std::string& name, const std::string& blocks) {
        return "<GroundCompany Name=\"" + name + "\"><Behavior>DUMMY_GROUND_COMPANY</Behavior><Affiliation>A</Affiliation>"
            "<Abilities>" + blocks + "</Abilities></GroundCompany>";
    };
    const auto planet = [](const std::string& name, const std::string& position) {
        return "<Planet Name=\"" + name + "\"><Behavior>PLANET</Behavior><Galactic_Position>" + position + "</Galactic_Position>"
            "<Planet_Surface_Accessible>Yes</Planet_Surface_Accessible></Planet>";
    };
    write(root, "Data/XML/GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    write(root, "Data/XML/Objects.xml", "<Objects>" + planet("First", "0, 0, 0") + planet("Second", "100, 0, 0")
        + unit("Older_Last", silent + older) + unit("Silent_Last", older + silent) + "</Objects>");
    write(root, "Data/XML/FactionFiles.xml", "<Faction_Files><File>Factions.xml</File></Faction_Files>");
    write(root, "Data/XML/Factions.xml", R"XML(<Factions><Faction Name="A"><Is_Playable>Yes</Is_Playable>
      <Benefits_From_Corruption>No</Benefits_From_Corruption></Faction>
      <Faction Name="Neutral"><Is_Neutral>Yes</Is_Neutral></Faction></Factions>)XML");
    write(root, "Data/XML/CampaignFiles.xml", "<Campaign_Files><File>Campaigns.xml</File></Campaign_Files>");
    write(root, "Data/XML/Campaigns.xml", "<Campaigns><Campaign Name=\"Pair\"><Locations>First,Second</Locations></Campaign></Campaigns>");
    write(root, "Data/XML/HardPointDataFiles.xml", "<Hard_Point_Files/>");
    write(root, "Data/XML/SFXEventFiles.xml", "<SFXEvent_Files/>");
    write(root, "Data/XML/AbilityFiles.xml", "<AbilityFiles/>");
    write(root, "Data/XML/TradeRouteFiles.xml", "<Trade_Route_Files/>");
    write(root, "Data/XML/GameConstants.xml", "<GameConstants/>");
    {
        vfs::MountSpec mount; mount.layer_id = "corruption-sound"; mount.data_root = root / "Data";
        const auto files = testing::take(vfs::Vfs::mount(std::vector{mount}));
        const auto owned = std::make_shared<campaign::Prepared>();
        owned->catalog = testing::take(data::load_catalog(files, data::Profile::foc)).catalog;
        owned->data = testing::take(data::galactic::load_galactic_data(files, owned->catalog));
        owned->starting.types = units::galactic_type_table(owned->catalog);
        owned->starting.bindings = {{1, "Older_Last"}, {2, "Silent_Last"}};
        data::XmlNode routed; routed.name = "Activated_Corrupt_Planet_Ability_Names"; routed.raw_text = "Mod_Twice";
        owned->constants.root.children.push_back(std::move(routed));
        campaign::CampaignSetupOptions options;
        options.players = {{{1, 1, 0}, "A", true}, {{2, 2, 0}, "Neutral", true}};
        options.types = owned->starting.bindings;
        const auto plan = testing::take(campaign::plan_campaign_setup(owned->data, owned->starting.types, "Pair", options));
        auto setup = plan.galaxy();
        setup.census.emplace().types = {{1, {}, 0}, {2, {}, 0}};
        setup.economy_corruption.emplace();
        auto& control = setup.control.emplace();
        for (const auto& location : plan.locations()) {
            gc::ControlPlanet row; row.planet = location.planet->id;
            control.planets.push_back(std::move(row));
        }
        campaign::CampaignSetupServices services;
        campaign::install_live_ability_services(services, owned);
        const auto host = testing::take(services.ability_host(plan, setup));
        assert(host.profiles.size() == 2);
        for (const auto& profile : host.profiles) {
            const bool sounds = profile.type == 1; // Older_Last
            assert(profile.corruption && profile.corruption->name == "MOD_TWICE" && profile.corruption->initially_enabled == sounds);
            const presentation::audio::GalacticTypeSound asked{presentation::audio::GalacticTypeSound::Source::ability_activation,
                profile.type, gc::AbilityKind::corruption, 2};
            assert(load_type_sound(owned->catalog, asked, sounds ? "Older_Last" : "Silent_Last", &profile) == (sounds ? "Mod_Older_Cue" : ""));
        }
    }
    std::filesystem::remove_all(root);
}

int main(int argc, char** argv) {
    effect_sampler_anisotropy();
    galactic_distance_fade_rule();
    atmosphere_bindings_pair_up();
    stationary_layer_submission();
    retained_layer_refresh_work();
    if (argc > 1 && std::string_view(argv[1]) == "--stock-colours") {
        try { return stock_faction_colours(); }
        catch (const std::exception& error) { std::cerr << "stock colours: " << error.what() << std::endl; return 1; }
    }
    if (argc > 1 && std::string_view(argv[1]) == "--stock-planet-defaults") {
        try { return stock_planet_defaults(); }
        catch (const std::exception& error) { std::cerr << "stock planet defaults: " << error.what() << std::endl; return 1; }
    }
    campaign_art_is_data_driven();
    corruption_sound_follows_the_setup();
    const auto light = galaxy_lighting({123, 0, 90});
    const auto same = galaxy_lighting({999, 0, 90});
    assert(light.lights[0].direction.x == same.lights[0].direction.x);
    assert(light.lights[0].direction.z == same.lights[0].direction.z);
    assert(std::abs(light.lights[0].direction.z + 1.0F) < 0.0001F);
    assert(light.lights[0].color.a == 0.5F && light.ambient.r == 0.05F);
    assert(light.lights[1].color.a == 0.0F && light.lights[2].color.a == 0.0F);
    assert(animation_elapsed(0.5, true, false) == 0.0);
    assert(animation_elapsed(0.5, true, true) == 0.5);
    assert(animation_elapsed(0.5, false, false) == 0.5);
    Affiliation current;
    Affiliation apparent{{0.1F,0.2F,0.3F}, {0.4F,0.5F,0.6F}, "Faction", "icon", true, {}};
    update_affiliation(current, &apparent);
    update_affiliation(current, nullptr);
    assert(current.primary == apparent.primary && current.icon == "icon" && current.present);
    update_affiliation(current, &apparent, true);
    assert((current.secondary == Rgb{1,1,1}));
    SceneContent palette;
    palette.player_colour = Rgb{0.1F, 0.2F, 0.3F};
    palette.enemy_colour = Rgb{0.7F, 0.8F, 0.9F};
    Affiliation local; local.faction = "Local"; local.primary = {0.4F, 0.4F, 0.4F}; local.playable = true;
    Affiliation enemy; enemy.faction = "Other"; enemy.primary = {0.5F, 0.5F, 0.5F}; enemy.playable = true;
    Affiliation neutral; neutral.faction = "Neutral"; neutral.primary = {0.6F, 0.6F, 0.6F}; neutral.playable = true;
    Affiliation nonplayable = enemy; nonplayable.playable = false;
    assert(resolved_faction_colour(palette, local, &local, false) == local.primary);
    assert(resolved_faction_colour(palette, local, nullptr, true) == local.primary);
    assert(resolved_faction_colour(palette, local, &local, true) == *palette.player_colour);
    assert(resolved_faction_colour(palette, enemy, &local, true) == *palette.enemy_colour);
    assert(resolved_faction_colour(palette, neutral, &local, true) == neutral.primary);
    assert(resolved_faction_colour(palette, nonplayable, &local, true) == nonplayable.primary);
    palette.tutorial = true;
    assert(resolved_faction_colour(palette, enemy, &local, false) == *palette.enemy_colour);
    palette.enemy_colour.reset();
    assert(resolved_faction_colour(palette, enemy, &local, true) == enemy.primary);
    // Legacy #9305: the owner-keyed resolver the pending-battle and auto-resolve dialogs read (State::owner_display_colour).
    {
        SceneContent owners;
        owners.player_colour = Rgb{0.1F, 0.2F, 0.3F};
        owners.enemy_colour = Rgb{0.7F, 0.8F, 0.9F};
        for (auto* row : {&local, &enemy, &neutral, &nonplayable}) row->present = true;
        owners.factions = {{1, local}, {2, enemy}, {3, neutral}, {4, nonplayable}};
        Affiliation absent = enemy; absent.present = false;
        owners.factions.emplace(5, absent);
        // Option off, no tutorial: every owner keeps the ordinary colour.
        assert(resolved_owner_colour(owners, 1, 1, false) == local.primary);
        assert(resolved_owner_colour(owners, 2, 1, false) == enemy.primary);
        // Option on: local faction Player_Color, other playable Enemy_Color, Neutral and nonplayable ordinary.
        assert(resolved_owner_colour(owners, 1, 1, true) == *owners.player_colour);
        assert(resolved_owner_colour(owners, 2, 1, true) == *owners.enemy_colour);
        assert(resolved_owner_colour(owners, 3, 1, true) == neutral.primary);
        assert(resolved_owner_colour(owners, 4, 1, true) == nonplayable.primary);
        // No controllable local player: ordinary even with the option on.
        assert(resolved_owner_colour(owners, 1, 0, true) == local.primary);
        assert(resolved_owner_colour(owners, 2, 0, true) == enemy.primary);
        // A local player without a faction row cannot be resolved against: ordinary.
        assert(resolved_owner_colour(owners, 2, 9, true) == enemy.primary);
        // Unknown or absent owners have no colour.
        assert(!resolved_owner_colour(owners, 9, 1, true) && !resolved_owner_colour(owners, 5, 1, true));
        // The tutorial enables the resolver without the option.
        owners.tutorial = true;
        assert(resolved_owner_colour(owners, 1, 1, false) == *owners.player_colour);
        assert(resolved_owner_colour(owners, 2, 1, false) == *owners.enemy_colour);
    }
}
