#include "../support/temp_dir.hpp"
#include "../support/env.hpp"
#include "../galactic/workshop_mod_folder.hpp"
#include "../../src/units/unit_tables_decode.hpp"
#include "../support/check.hpp"
#include "eawr/core/text.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/tactical/motion.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using eawr::sim::math::Fixed;
static void write(const std::filesystem::path& p, const std::string& s) {
    std::filesystem::create_directories(p.parent_path()); std::ofstream(p)<<s;
}
static int paired(bool shadow) {
    const std::string upgrade="US_Targeting_Systems_L1_Upgrade";
    const auto dir=std::filesystem::temp_directory_path() / ("eawr-upgrade-identity-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    write(dir/"XML/GameObjectFiles.xml","<Game_Object_Files><File>probe.xml</File></Game_Object_Files>");
    write(dir/"XML/FactionFiles.xml","<Faction_Files><File>factions.xml</File></Faction_Files>");
    write(dir/"XML/factions.xml","<Factions><Faction Name=\"Underworld\"/></Factions>");
    // Invented station/target fixture; the repeated upgrade/ability identity is the stock pattern.
    write(dir/"XML/probe.xml", "<Objects><SpaceBuildable Name=\"Probe_Station\"><Affiliation>Underworld</Affiliation>"
        "<Tactical_Buildable_Objects_Multiplayer>Underworld,"+upgrade+",Probe_Token</Tactical_Buildable_Objects_Multiplayer></SpaceBuildable>"
        "<UpgradeObject Name=\"Probe_Token\"><Behavior>DUMMY_UPGRADE</Behavior><Affiliation>Underworld</Affiliation>"
        "<Tactical_Build_Cost_Multiplayer>25</Tactical_Build_Cost_Multiplayer><Tactical_Build_Time_Seconds>2</Tactical_Build_Time_Seconds>"
        "<Tactical_Production_Queue>Tactical_Upgrades</Tactical_Production_Queue></UpgradeObject>"
        "<SpaceBuildable Name=\"Probe_Pad\"><Affiliation>Underworld</Affiliation><Behavior>TACTICAL_BUILD_OBJECTS</Behavior>"
        "<Tactical_Buildable_Objects_Multiplayer>Underworld,Probe_Token</Tactical_Buildable_Objects_Multiplayer></SpaceBuildable>"
        "<SpaceBuildable Name=\"Probe_UC\"><Affiliation>Underworld</Affiliation><Behavior>TACTICAL_UNDER_CONSTRUCTION</Behavior>"
        "<Tactical_Buildable_Objects_Multiplayer>Underworld,Probe_Token</Tactical_Buildable_Objects_Multiplayer></SpaceBuildable>"
        "<UpgradeObject Name=\""+upgrade+"\"><Behavior>DUMMY_UPGRADE</Behavior><Affiliation>Underworld</Affiliation>"
        "<Tactical_Build_Cost_Multiplayer>950</Tactical_Build_Cost_Multiplayer><Tactical_Build_Time_Seconds>23</Tactical_Build_Time_Seconds>"
        "<Tactical_Production_Queue>Tactical_Upgrades</Tactical_Production_Queue><Abilities SubObjectList=\"Yes\">"
        "<Combat_Bonus_Ability Name=\""+(shadow?upgrade:upgrade+"_Ability")+"\"><Activation_Style>Space_Automatic</Activation_Style>"
        "<Applicable_Unit_Types>Probe_Target</Applicable_Unit_Types><Fire_Range_Bonus_Percentage>.15</Fire_Range_Bonus_Percentage>"
        "<Stacking_Category>3</Stacking_Category></Combat_Bonus_Ability></Abilities></UpgradeObject>"
        "<SpaceUnit Name=\"Probe_Target\"><Affiliation>Underworld</Affiliation></SpaceUnit></Objects>");
    const std::array mounts{eawr::vfs::MountSpec{"synthetic",dir,"data",{}}};
    auto vfs=eawr::vfs::Vfs::mount(mounts); if(!vfs) return 2;
    auto loaded=eawr::data::load_catalog(vfs.value(),eawr::data::Profile::foc); if(!loaded) return 2;
    auto& catalog=loaded.value().catalog;
    // Warm the legacy cache before production asks for its own namespace.
    const auto legacy=catalog.resolve(upgrade);
    if(!legacy) return 2;
    eawr::units::LoadInput input; input.catalog=&catalog; input.filesystem=&vfs.value();
    input.types={"Probe_Station","Probe_Target","Probe_Pad","Probe_UC"};
    auto loaded_tables=eawr::units::load_unit_tables(input); if(!loaded_tables) return 2;
    auto& tables=loaded_tables.value();
    for(const auto& tag: {"MP_Default_Credits","Tactical_Build_Time_Multiplier","Space_Elevated_Vulnerability_Factor",
        "Space_Elevated_Vulnerability_Duration","Space_Reinforcement_Collision_Check_Distance"})
        tables.constants.scalars.push_back({tag,std::string_view(tag)=="Space_Elevated_Vulnerability_Factor"?Fixed{}:Fixed::from_raw(Fixed::scale),{}});
    auto rules=eawr::skirmish::economy_rules({}, {}, tables); if(!rules) {std::cerr<<rules.error().message<<'\n'; return 2;}
    const auto* unit=tables.find(upgrade);
    const auto* menu=rules.value().menu(eawr::skirmish::type_id("Probe_Station"),eawr::skirmish::faction_id("Underworld"));
    const auto* option=menu?menu->find(eawr::skirmish::type_id(upgrade)):nullptr;
    const auto* profile=rules.value().upgrade(eawr::skirmish::type_id(upgrade));
    const auto* producer=tables.find("Probe_Station");
    const auto* token=menu?menu->find(eawr::skirmish::type_id("Probe_Token")):nullptr;
    const auto* token_profile=rules.value().upgrade(eawr::skirmish::type_id("Probe_Token"));
    const bool generic_producer=producer&&producer->kind!=eawr::units::UnitKind::station
        &&producer->production.income.empty()&&!producer->capture_point&&!producer->build_pad&&!producer->under_construction
        &&menu&&menu->station_producer;
    const bool token_available=token&&token->available&&token->kind==eawr::sim::tactical::BuildKind::upgrade
        &&token->price==Fixed::from_raw(25*Fixed::scale)&&token->build_frames==60&&token_profile
        &&!token_profile->level_up&&!token_profile->increments_tech&&token_profile->bonuses.empty();
    const auto* pad_menu=rules.value().menu(eawr::skirmish::type_id("Probe_Pad"),eawr::skirmish::faction_id("Underworld"));
    const auto* uc_menu=rules.value().menu(eawr::skirmish::type_id("Probe_UC"),eawr::skirmish::faction_id("Underworld"));
    const bool construction_excluded=pad_menu&&!pad_menu->station_producer&&uc_menu&&!uc_menu->station_producer;
    std::cout<<"shadow="<<shadow
        <<" table_type="<<(unit?unit->xml_type:"absent")<<" upgrade_object="<<(unit&&unit->production.upgrade_object)
        <<" price="<<(option?option->price.raw()/Fixed::scale:-1)<<" frames="<<(option?option->build_frames:0)
        <<" available="<<(option&&option->available)<<" upgrade_profile="<<(profile!=nullptr)
        <<" bonuses="<<(profile?profile->bonuses.size():0)<<'\n';
    const auto legacy_again=catalog.resolve(upgrade);
    eawr::testing::remove_temp_directory(dir);
    return !(generic_producer&&token_available&&construction_excluded&&legacy_again&&legacy_again.value().type_name==legacy.value().type_name&&unit&&unit->xml_type=="UpgradeObject"&&unit->production.upgrade_object&&option&&option->available
        &&option->price.raw()==950*Fixed::scale&&option->build_frames==690&&profile&&!profile->bonuses.empty());
}

// WST-03 (#1906): a Space_Automatic Battlefield_Modifier_Ability's Stealth_Duration_Multiplier loads
// as (multiplier - 1) for the owner and, with Apply_To_All_Allies, its allies; a multiplier of 1 or a
// ground style adds nothing. The upgrade becomes buyable, and the modifier binds content identity.
static int mode_ineligible_upgrades() {
    namespace t = eawr::sim::tactical;
    namespace sk = eawr::skirmish;
    const auto dir = std::filesystem::temp_directory_path() / ("eawr-upgrade-modes-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    write(dir/"XML/GameObjectFiles.xml", "<Game_Object_Files><File>probe.xml</File></Game_Object_Files>");
    write(dir/"XML/FactionFiles.xml", "<Faction_Files><File>factions.xml</File></Faction_Files>");
    write(dir/"XML/factions.xml", "<Factions><Faction Name=\"Probe_Faction\"/></Factions>");
    const auto bonus = [](const std::string& style) {
        return "<Combat_Bonus_Ability Name=\"Defence\"><Activation_Style>" + style
            + "</Activation_Style><Applicable_Unit_Types>Probe_Station</Applicable_Unit_Types>"
              "<Defense_Bonus_Percentage>0.15</Defense_Bonus_Percentage><Stacking_Category>3</Stacking_Category></Combat_Bonus_Ability>";
    };
    const auto unknown = [](const std::string& style) {
        return "<Unimplemented_Ability><Activation_Style>" + style + "</Activation_Style></Unimplemented_Ability>";
    };
    // Review reproduction: this recognized handler was admitted on BASE even with a
    // ground activation style. An unknown sibling must preserve that admission.
    // WRB-05 prunes switches without a loaded redirect handler, supplied below.
    const std::string enable = "<Enable_Ability Name=\"EnableProbe\"><Activation_Style>Ground_Automatic</Activation_Style>"
        "<Ability_Name>ProbeAbility</Ability_Name><Applicable_Unit_Types>Probe_Receiver</Applicable_Unit_Types></Enable_Ability>";
    const std::vector<std::pair<std::string, std::string>> definitions{
        {"Ground_Defence", bonus("Ground_Automatic")},
        {"Space_Defence", bonus("Space_Automatic")},
        {"Ground_Unknown", unknown("gRoUnD_aUtOmAtIc")},
        {"Galactic_Unknown", unknown("Galactic_Automatic")},
        {"Space_Unknown", unknown("Space_Automatic")},
        {"Event_Unknown", unknown("User_Input")},
        {"Invalid_Unknown", unknown("Invalid_Style")},
        {"Default_Unknown", unknown("")},
        {"Mixed_Unknown", bonus("Ground_Automatic") + unknown("Space_Automatic")},
        {"Mixed_Defence", bonus("Ground_Automatic") + bonus("Space_Automatic")},
        {"Two_Ineligible", bonus("Ground_Automatic") + unknown("Galactic_Automatic")},
        {"Two_Ground", bonus("Ground_Automatic") + unknown("Ground_Automatic")},
        // WSL-49: a space garrison addition is an effect; a ground one and a scripted upgrade stay unavailable.
        {"Space_Garrison", "<Garrison_Upgrade_Ability Name=\"G\"><Activation_Style>Space_Automatic</Activation_Style>"
            "<Apply_To_All_Allies>Yes</Apply_To_All_Allies>"
            "<Additional_Garrison_Units>Probe_Receiver, Probe_Receiver</Additional_Garrison_Units></Garrison_Upgrade_Ability>"},
        {"Scripted_Garrison", "<Garrison_Upgrade_Ability Name=\"S\"><Activation_Style>Space_Automatic</Activation_Style>"
            "<Additional_Garrison_Units>Probe_Receiver</Additional_Garrison_Units></Garrison_Upgrade_Ability>"
            "</Abilities><Lua_Script>Probe_Script</Lua_Script><Abilities SubObjectList=\"Yes\">"},
        {"Ground_Enable", enable},
        {"Mixed_Enable_Space", enable + unknown("Space_Automatic")},
        {"Mixed_Enable_Event", enable + unknown("User_Input")},
        {"Mixed_Enable_Default", enable + unknown("")},
        {"Mixed_Enable_Missing", enable + "<Unimplemented_Ability/>"},
        {"Mixed_Enable_Invalid", enable + unknown("Invalid_Style")},
    };
    std::string menu, objects;
    for (const auto& [name, abilities] : definitions) {
        menu += "," + name;
        objects += "<UpgradeObject Name=\"" + name + "\"><Behavior>DUMMY_UPGRADE</Behavior><Affiliation>Probe_Faction</Affiliation>"
            "<Tactical_Build_Cost_Multiplayer>1000</Tactical_Build_Cost_Multiplayer><Tactical_Build_Time_Seconds>1</Tactical_Build_Time_Seconds>"
            "<Tactical_Production_Queue>Tactical_Upgrades</Tactical_Production_Queue><Abilities SubObjectList=\"Yes\">"
            + abilities + "</Abilities></UpgradeObject>";
    }
    const auto research = [](const std::string& id, const std::string& extra) {
        return "<UpgradeObject Name=\"" + id + "\"><Behavior>DUMMY_UPGRADE</Behavior><Affiliation>Probe_Faction</Affiliation>"
            "<Land_Model_Name>Probe</Land_Model_Name><Tactical_Build_Cost_Multiplayer>150</Tactical_Build_Cost_Multiplayer>"
            "<Tactical_Build_Time_Seconds>4</Tactical_Build_Time_Seconds><Tactical_Production_Queue>Tactical_Upgrades</Tactical_Production_Queue>"
            "<Abilities SubObjectList=\"Yes\"><Combat_Bonus_Ability Name=\"" + id + "\"><Activation_Style>Ground_Automatic</Activation_Style>"
            "<Applicable_Unit_Types>Probe_Member</Applicable_Unit_Types>"
            + extra + "</Combat_Bonus_Ability></Abilities></UpgradeObject>";
    };
    const std::string defence_field = "<Defense_Bonus_Percentage>0.25</Defense_Bonus_Percentage>";
    const std::string recharge = "<Ability_Recharge_Bonus_Percentage>-0.15</Ability_Recharge_Bonus_Percentage>";
    const std::string icon = "<Icon_Name>x</Icon_Name>";
    const std::string zero = "<Ability_Recharge_Bonus_Percentage>0</Ability_Recharge_Bonus_Percentage>";
    const std::pair<const char*, std::string> unsupported[]{
        {"Probe_Reverse", recharge + "<Reverse_Application_Logic>Yes</Reverse_Application_Logic>"},
        {"Probe_Private", recharge + "<Apply_To_All_Allies>No</Apply_To_All_Allies>"},
        {"Probe_Ally", recharge + "<Affects_All_Allies>Yes</Affects_All_Allies>"},
        {"Probe_Build", recharge + "<Tactical_Build_Time_Bonus_Percentage>-0.1</Tactical_Build_Time_Bonus_Percentage>"},
        {"Probe_Disabled", recharge + "<Initially_Enabled>No</Initially_Enabled>"},
        {"Probe_Stack", recharge + "<Stacking_Category>1.5</Stacking_Category>"},
        {"Probe_Duplicate", recharge + "<Ability_Recharge_Bonus_Percentage>0</Ability_Recharge_Bonus_Percentage>"},
        {"Probe_Nested", recharge + "<Damage_Bonus_Percentage><Extra>1</Extra></Damage_Bonus_Percentage>"},
        {"Probe_Zero_First", defence_field + zero + recharge},
        {"Probe_Empty", defence_field + "<Ability_Recharge_Bonus_Percentage/>"},
        {"Probe_Invalid", defence_field + "<Ability_Recharge_Bonus_Percentage>bad</Ability_Recharge_Bonus_Percentage>"},
        {"Probe_Nested_Zero", defence_field + "<Ability_Recharge_Bonus_Percentage>0<Extra/></Ability_Recharge_Bonus_Percentage>"},
        {"Probe_Extra", recharge + icon}
    };
    std::string probe_menu;
    for (const auto& [id, field] : unsupported) {
        objects += research(id, field);
        probe_menu += "," + std::string(id);
    }
    for (const bool reverse : {false, true}) {
        const std::string id = reverse ? "Probe_Reverse_Capture" : "Probe_Owner_Capture";
        probe_menu += "," + id;
        objects += "<UpgradeObject Name=\"" + id + "\"><Behavior>DUMMY_UPGRADE</Behavior><Affiliation>Probe_Faction</Affiliation>"
            "<Tactical_Build_Cost_Multiplayer>150</Tactical_Build_Cost_Multiplayer><Tactical_Build_Time_Seconds>4</Tactical_Build_Time_Seconds>"
            "<Tactical_Production_Queue>Tactical_Upgrades</Tactical_Production_Queue><Build_Limit_Current_For_All_Allies>1</Build_Limit_Current_For_All_Allies>"
            "<Abilities SubObjectList=\"Yes\"><Battlefield_Modifier_Ability Name=\"" + id + "\"><Activation_Style>Ground_Automatic</Activation_Style>"
            "<Capture_Point_Time_Multiplier>0.5</Capture_Point_Time_Multiplier>"
            + (reverse ? "<Reverse_Application_Logic>Yes</Reverse_Application_Logic>" : "")
            + "</Battlefield_Modifier_Ability></Abilities></UpgradeObject>";
    }
    objects += "<GroundStructure Name=\"Probe_Lab\"><Tactical_Buildable_Objects_Multiplayer>Probe_Faction,Probe_Armor,Probe_Speed,Probe_Mixed,Probe_Recharge"
        + probe_menu + "</Tactical_Buildable_Objects_Multiplayer></GroundStructure><GroundInfantry Name=\"Probe_Member\"><Tactical_Health>20</Tactical_Health></GroundInfantry>"
        + research("Probe_Armor", defence_field + icon) + research("Probe_Mixed", defence_field + recharge)
        + research("Probe_Speed", icon + zero + "<Movement_Speed_Bonus_Percentage>0.25</Movement_Speed_Bonus_Percentage>")
        + research("Probe_Recharge", recharge + "<Applicable_Unit_Categories>Foot | Command</Applicable_Unit_Categories>");
    write(dir/"XML/enum/gameobjectcategorytype.xml", "<EnumDefinition><ProbeCategory>8</ProbeCategory></EnumDefinition>");
    const auto plate = [](const std::string& id, const std::string& extra) {
        return "<Redirect_Blaster_Ability Name=\"" + id + "\"><Initially_Enabled>No</Initially_Enabled>"
            "<Activation_Style>Take_Damage</Activation_Style><Redirect_Chance>0</Redirect_Chance><Block_Chance>0.25</Block_Chance>"
            "<Reaction_Arc_In_Degrees>360</Reaction_Arc_In_Degrees><Turn_To_Face_Unblockable_Shots>No</Turn_To_Face_Unblockable_Shots>"
            "<Max_Projectile_Redirection_Angle_In_Degrees>20</Max_Projectile_Redirection_Angle_In_Degrees>"
            "<Applicable_Unit_Categories>ProbeCategory</Applicable_Unit_Categories>" + extra + "</Redirect_Blaster_Ability>";
    };
    objects += "<GroundVehicle Name=\"Probe_Vehicle\"><Abilities SubObjectList=\"Yes\">"
        + plate("Probe_Plate", "") + plate("Locked_Plate", "<Must_Be_Bought_On_Black_Market>Yes</Must_Be_Bought_On_Black_Market>")
        + plate("Duplicate_Plate", "<Block_Chance>1</Block_Chance>")
        + plate("Nested_Plate", "<SFXEvent_Activate><Other_Condition/></SFXEvent_Activate>")
        + "<Laser_Defense_Ability Name=\"Not_A_Block\"/></Abilities></GroundVehicle>"
          "<GroundStructure Name=\"Probe_Structure\"><Abilities SubObjectList=\"Yes\">"
        + plate("Sealed", "") + "</Abilities></GroundStructure>"
          R"(<GroundInfantry Name="Probe_Guard"><Tactical_Health>30</Tactical_Health><Abilities SubObjectList="Yes">
          <Redirect_Blaster_Ability Name="Return"><Activation_Style>Take_Damage</Activation_Style>
          <Redirect_Chance>1</Redirect_Chance><Reaction_Arc_In_Degrees>180</Reaction_Arc_In_Degrees>
          <Applicable_Unit_Categories>ProbeCategory</Applicable_Unit_Categories></Redirect_Blaster_Ability>
          <Absorb_Blaster_Ability Name="Recover"><Activation_Style>Take_Damage</Activation_Style>
          <Initially_Enabled>Yes</Initially_Enabled><Absorb_Chance>1</Absorb_Chance>
          <Damage_Absorb_Amount>3</Damage_Absorb_Amount><Applicable_Unit_Types>Probe_Member</Applicable_Unit_Types>
          </Absorb_Blaster_Ability><Absorb_Blaster_Ability Name="Wrong"><Activation_Style>User_Input</Activation_Style>
          </Absorb_Blaster_Ability></Abilities></GroundInfantry>)"
          "<UpgradeObject Name=\"Vehicle_Upgrade\"><Behavior>DUMMY_UPGRADE</Behavior>"
          "<Build_Limit_Current_For_All_Allies>1</Build_Limit_Current_For_All_Allies>"
          "<Tactical_Production_Queue>Tactical_Upgrades</Tactical_Production_Queue><Abilities SubObjectList=\"Yes\">"
          "<Enable_Ability Name=\"Plate_Switch\"><Ability_Name>Probe_Plate</Ability_Name>"
          "<Applicable_Unit_Types>Probe_Vehicle</Applicable_Unit_Types><Affects_All_Allies>Yes</Affects_All_Allies>"
          "</Enable_Ability></Abilities></UpgradeObject>"
          "<UpgradeObject Name=\"Ambiguous_Switch\"><Behavior>DUMMY_UPGRADE</Behavior><Abilities SubObjectList=\"Yes\">"
          "<Enable_Ability Name=\"Ambiguous\"><Ability_Name>Probe_Plate</Ability_Name>"
          "<Applicable_Unit_Types>Probe_Vehicle</Applicable_Unit_Types><Affects_All_Allies>Yes</Affects_All_Allies>"
          "<Affects_All_Allies>No</Affects_All_Allies></Enable_Ability></Abilities></UpgradeObject>";
    write(dir/"XML/probe.xml", "<Objects><SpaceBuildable Name=\"Probe_Station\"><Affiliation>Probe_Faction</Affiliation>"
        "<Tactical_Buildable_Objects_Multiplayer>Probe_Faction" + menu + "</Tactical_Buildable_Objects_Multiplayer></SpaceBuildable>"
        "<SpaceUnit Name=\"Probe_Receiver\"><Abilities SubObjectList=\"Yes\">"
        "<Redirect_Blaster_Ability Name=\"ProbeAbility\"><Activation_Style>Space_Automatic</Activation_Style>"
        "</Redirect_Blaster_Ability></Abilities></SpaceUnit>" + objects + "</Objects>");
    const std::array mounts{eawr::vfs::MountSpec{"synthetic", dir, "data", {}}};
    auto vfs = eawr::vfs::Vfs::mount(mounts); if (!vfs) return 2;
    auto catalog = eawr::data::load_catalog(vfs.value(), eawr::data::Profile::foc); if (!catalog) return 2;
    eawr::units::LoadInput input; input.catalog = &catalog.value().catalog; input.filesystem = &vfs.value(); input.types = {"Probe_Station", "Probe_Receiver"};
    auto loaded = eawr::units::load_unit_tables(input); if (!loaded) return 2;
    auto& tables = loaded.value();
    for (const auto& tag : {"Tactical_Build_Time_Multiplier", "Space_Elevated_Vulnerability_Factor",
        "Space_Elevated_Vulnerability_Duration", "Space_Reinforcement_Collision_Check_Distance"})
        tables.constants.scalars.push_back({tag, std::string_view(tag) == "Space_Elevated_Vulnerability_Factor" ? Fixed{} : Fixed::from_raw(Fixed::scale), {}});
    auto rules = sk::economy_rules({}, {}, tables); if (!rules) return 2;
    const auto faction = sk::faction_id("Probe_Faction");
    const auto station = sk::type_id("Probe_Station");
    const auto* offers = rules.value().menu(station, faction); if (!offers) return 2;
    int failures = 0;
    const auto expect = [&](const bool okay, const std::string& label) { if (!okay) { ++failures; std::cerr << label << '\n'; } };
    const auto* receiver = tables.find("Probe_Receiver");
    expect(receiver && std::any_of(receiver->special_abilities.begin(), receiver->special_abilities.end(),
        [](const auto& ability) { return ability.kind == t::SpecialAbilityKind::redirect_blaster && ability.name == "ProbeAbility"; }),
        "enable fixture has a supported recipient handler before upgrade admission");
    for (const auto& definition : definitions) {
        const auto& name = definition.first;
        const bool ground_only = name == "Ground_Defence" || name == "Ground_Unknown" || name == "Two_Ground" || name == "Ground_Enable";
        const bool defence = name == "Space_Defence" || name == "Mixed_Defence";
        const bool mixed_enable = name.starts_with("Mixed_Enable_");
        const bool garrison = name == "Space_Garrison";
        const bool supported = defence || mixed_enable || garrison;
        const auto* offer = offers->find(sk::type_id(name));
        const auto* profile = rules.value().upgrade(sk::type_id(name));
        expect(offer && offer->available == supported, name + " mode-based admission");
        expect(offer && (ground_only ? offer->disabled_reason == "Only works in ground battles"
            : offer->disabled_reason != "Only works in ground battles"), name + " truthful mode tooltip");
        expect(profile && (defence ? profile->bonuses.size() == 1 : profile->bonuses.empty()), name + " only eligible defence bonuses survive");
        if (garrison) expect(profile && profile->garrison.size() == 1 && profile->garrison[0].all_allies
            && profile->garrison[0].units == std::vector<t::TypeId>(2, sk::type_id("Probe_Receiver")), name + " units with repeats");
        if (mixed_enable) {
            const auto* unit = tables.find(name);
            expect(offer && offer->disabled_reason.empty() && unit && unit->production.ability_enables.size() == 1
                && profile && profile->ability_enables.size() == 1, name + " preserves BASE recognized effect and admission");
        }
        if (ground_only) {
            const auto* unit = tables.find(name);
            expect(offer && !offer->available && unit
                && unit->ground_only_abilities == unit->inactive_abilities.size(), name + " all authored handlers are ground-only");
        }
    }
    auto economy = rules.value();
    economy.players = {{1, Fixed::from_raw(5000 * Fixed::scale), 25, false, {}, 1, 1}};
    t::TacticalSetup setup; setup.seed = 7541; setup.players = {{1, 0, faction, 1}};
    setup.units = {{1, station, 1, {}, eawr::sim::math::identity_quat(), {}}};
    auto session = t::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, {}, economy);
    expect(static_cast<bool>(session), "mode-ineligible purchase session creates");
    if (session) {
        const auto upgrade = sk::type_id("Ground_Defence");
        expect(static_cast<bool>(session.value().submit({{0, 1, 0}, {1}, t::BuyPayload{upgrade}})), "mode-ineligible buy submits");
        eawr::sim::InlineExecutor executor;
        bool rejected = false;
        for (int frame = 0; frame < 33; ++frame) {
            const auto step = session.value().step(executor);
            expect(static_cast<bool>(step), "mode-ineligible purchase steps");
            if (!step) break;
            rejected = rejected || std::any_of(step.value().snapshot->events().begin(), step.value().snapshot->events().end(),
                [](const auto& event) { return event.kind == t::EventKind::order_rejected; });
        }
        const auto ledger = session.value().ledgers();
        expect(rejected, "ground-only purchase is rejected");
        expect(!ledger.empty() && ledger[0].credits == Fixed::from_raw(5000 * Fixed::scale), "ground-only purchase spends no credits");
        expect(!ledger.empty() && ledger[0].completed.empty(), "ground-only purchase creates no held upgrade");
    }
    // The logical object and its handler deliberately share a name. The same
    // source mounted for land must bind the purchase, not the nested handler.
    input.domain = t::BattleDomain::land;
    input.types = {"Probe_Lab", "Probe_Member"};
    auto ground = eawr::units::load_unit_tables(input);
    if (!ground) return 2;
    sk::SkirmishStart start; start.setup.domain = input.domain;
    const auto land = sk::economy_rules(start, {}, ground.value());
    if (!land) return 2;
    const auto* lab = land.value().menu(sk::type_id("Probe_Lab"), faction);
    const auto* armor = lab ? lab->find(sk::type_id("Probe_Armor")) : nullptr;
    const auto* mixed = lab ? lab->find(sk::type_id("Probe_Mixed")) : nullptr;
    const auto* profile = land.value().upgrade(sk::type_id("Probe_Armor"));
    expect(armor && armor->available && armor->kind == t::BuildKind::upgrade && armor->price == Fixed::from_raw(150 * Fixed::scale)
        && profile && profile->bonuses.size() == 1 && profile->bonuses.front().applicable == std::vector<t::TypeId>{sk::type_id("Probe_Member")},
        "land upgrade identity survives a same-name nested ability and a land model");
    const auto* speed = lab ? lab->find(sk::type_id("Probe_Speed")) : nullptr;
    const auto* movement = land.value().upgrade(sk::type_id("Probe_Speed"));
    expect(speed && speed->available && movement && movement->bonuses.size() == 1
        && movement->bonuses.front().percentages[5] == Fixed::from_raw(Fixed::scale / 4),
        "a single zero recharge and icon metadata preserve the speed bonus");
    expect(mixed && !mixed->available && !mixed->disabled_reason.empty(), "recharge plus defense never charges for partial support");
    const auto* pending = lab ? lab->find(sk::type_id("Probe_Recharge")) : nullptr;
    const auto* decoded_recharge = ground.value().find("Probe_Recharge");
    expect(pending && !pending->available && !pending->disabled_reason.empty()
        && decoded_recharge && decoded_recharge->production.combat_bonuses.size() == 1
        && decoded_recharge->production.combat_bonuses.front().ability_recharge == Fixed::from_decimal("-0.15").value()
        && decoded_recharge->production.combat_bonuses.front().categories.size() == 2,
        "signed recharge and combined category mask decode, and the unbound card stays disabled");
    const auto* owner_only = lab ? lab->find(sk::type_id("Probe_Owner_Capture")) : nullptr;
    const auto* effect = owner_only ? land.value().capture_upgrade(owner_only->type) : nullptr;
    expect(owner_only && owner_only->available && effect && !effect->all_allies && effect->bonus.stacking_category == 0,
        "an omitted battlefield scope is owner-only and omitted category is zero");
    const auto* reversed = lab ? lab->find(sk::type_id("Probe_Reverse_Capture")) : nullptr;
    expect(reversed && !reversed->available && !reversed->disabled_reason.empty()
        && !land.value().upgrade(reversed->type), "a reversed battlefield effect cannot sell as forward");
    for (const auto& entry : unsupported) {
        const auto* card = ground.value().find(entry.first);
        const auto* option = lab ? lab->find(sk::type_id(entry.first)) : nullptr;
        // An unbound valid card is disabled too. Require the loader itself
        // to refuse the partial handler, independent of recipient binding.
        expect(card && card->production.combat_bonuses.empty() && option && !option->available
            && !option->disabled_reason.empty() && !land.value().upgrade(option->type), entry.first);
        if (!option) continue;
        t::PlayerEconomy account; account.player = 1; account.credits = Fixed::from_raw(500 * Fixed::scale);
        t::EconomyPlayer buyer; buyer.player = 1;
        expect(t::queue_build(account, buyer, land.value(), *option, 1, 0) == t::RejectReason::cannot_produce
            && account.credits == Fixed::from_raw(500 * Fixed::scale) && account.queues[1].empty(), entry.first);
    }
    const auto original = eawr::units::content_identity(ground.value());
    for (auto& unit : ground.value().units) if (unit.id == "Probe_Recharge" && !unit.production.combat_bonuses.empty())
        unit.production.combat_bonuses.front().ability_recharge = Fixed::from_ratio(-1, 4).value();
    const auto identity = eawr::units::content_identity(ground.value());
    expect(identity != original, "land recharge percentage changes content identity");
    for (auto& unit : ground.value().units) if (unit.id == "Probe_Armor" && !unit.production.combat_bonuses.empty())
        unit.production.combat_bonuses.front().percentages[4] = Fixed::from_raw(Fixed::scale / 2);
    expect(eawr::units::content_identity(ground.value()) != identity, "land research defense changes content identity");
    input.types = {"Probe_Guard", "Probe_Vehicle", "Probe_Structure", "Vehicle_Upgrade", "Ambiguous_Switch"};
    for (const auto domain : {t::BattleDomain::space, t::BattleDomain::land}) for (bool campaign : {false, true}) {
        input.domain = domain;
        input.campaign_scene = campaign;
        auto decoded = eawr::units::load_unit_tables(input);
        if (!decoded) return 2;
        const auto& rows = decoded.value();
        expect(std::any_of(rows.categories.begin(), rows.categories.end(), [](const auto& entry) {
            return eawr::core::iequals(entry.name, "ProbeCategory") && entry.value == 8;
        }), "the data mount resolves XML/enum/gameobjectcategorytype.xml and its explicit bit");
        const auto* vehicle = rows.find("Probe_Vehicle");
        const auto* structure = rows.find("Probe_Structure");
        const auto* card = rows.find("Vehicle_Upgrade");
        const bool active = domain == t::BattleDomain::land && !campaign;
        const auto redirect_count = [](const auto& unit) {
            return std::count_if(unit.special_abilities.begin(), unit.special_abilities.end(),
                [](const auto& handler) { return handler.kind == t::SpecialAbilityKind::redirect_blaster; });
        };
        // An unresolved explicit name can still have a placeholder row.
        expect(vehicle && eawr::core::iequals(vehicle->xml_type, "GroundVehicle")
            && structure && eawr::core::iequals(structure->xml_type, "GroundStructure")
            && card && eawr::core::iequals(card->xml_type, "UpgradeObject"),
            "explicit vehicle, structure and upgrade names resolve to their authored classes in every mode");
        if (!vehicle || !structure || !card) continue;
        expect(redirect_count(*structure) == (active ? 1 : 0)
            && redirect_count(*vehicle) == (active ? 1 : 0)
            && card->production.ability_enables.size() == (active ? 1U : 0U),
            "only standalone land retains the passive vehicle and building handlers and their switch");
        if (domain == t::BattleDomain::land) {
            const auto passive = eawr::units::land_ability_table(rows, eawr::units::ContentErrors::strict);
            const auto* guard = passive ? passive.value().find(sk::type_id("Probe_Guard")) : nullptr;
            expect(guard && guard->abilities.empty() && guard->special.size() == 2
                && guard->special[0].kind == t::SpecialAbilityKind::redirect_blaster
                && guard->special[0].filter.applicable_categories == 8
                && guard->special[0].redirect_chance == Fixed::from_raw(Fixed::scale)
                && guard->special[1].kind == t::SpecialAbilityKind::absorb_blaster
                && guard->special[1].absorb_amount == Fixed::from_raw(3 * Fixed::scale)
                && guard->special[1].filter.applicable_types == std::vector<t::TypeId>{sk::type_id("Probe_Member")},
                "land impact handlers retain XML order and shooter filters without creating buttons in either mode");
        }
        if (!active) continue;
        const auto* ambiguous = rows.find("Ambiguous_Switch");
        expect(ambiguous && ambiguous->production.ability_enables.empty(), "a contradictory switch is never partly applied");
        const auto profiles = eawr::units::land_ability_table(rows, eawr::units::ContentErrors::strict);
        const auto* bound = profiles ? profiles.value().find(sk::type_id("Probe_Vehicle")) : nullptr;
        expect(bound && bound->abilities.empty() && bound->special.size() == 1
            && bound->special.front().filter.applicable_categories == 8 && bound->special.front().initially_enabled == false,
            "a passive block has no command slot and uses the loaded category bit");
        const auto* sealed = profiles ? profiles.value().find(sk::type_id("Probe_Structure")) : nullptr;
        expect(sealed && sealed->abilities.empty() && sealed->special.size() == 1
            && sealed->special.front().name == "Sealed" && sealed->special.front().initially_enabled == false,
            "WRB-01: a building binds its disabled block like a vehicle");
        // A load without the handler's author drops the switch, unless its caller matches the names itself.
        auto alone = input;
        alone.types = {"Vehicle_Upgrade"};
        for (const bool keep : {false, true}) {
            alone.keep_unmatched_switches = keep;
            const auto cards = eawr::units::load_unit_tables(alone);
            const auto* lone = cards ? cards.value().find("Vehicle_Upgrade") : nullptr;
            expect(lone && lone->production.ability_enables.size() == (keep ? 1U : 0U),
                "an unmatched switch survives only on request");
        }
        const auto unbound = sk::economy_rules(start, {}, rows);
        expect(unbound && !unbound.value().upgrade(sk::type_id("Vehicle_Upgrade")),
            "without a physical start no vehicle switch is admitted");
    }
    eawr::testing::remove_temp_directory(dir);
    return failures ? 1 : 0;
}

static int cloaking() {
    const auto dir=std::filesystem::temp_directory_path() / ("eawr-cloaking-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    write(dir/"XML/GameObjectFiles.xml","<Game_Object_Files><File>probe.xml</File></Game_Object_Files>");
    write(dir/"XML/FactionFiles.xml","<Faction_Files><File>factions.xml</File></Faction_Files>");
    write(dir/"XML/factions.xml","<Factions><Faction Name=\"Underworld\"/></Factions>");
    const auto modifier=[](const std::string& name,const std::string& style,const std::string& multiplier,const std::string& allies) {
        return "<UpgradeObject Name=\""+name+"\"><Behavior>DUMMY_UPGRADE</Behavior><Affiliation>Underworld</Affiliation>"
            "<Tactical_Build_Cost_Multiplayer>1000</Tactical_Build_Cost_Multiplayer><Tactical_Build_Time_Seconds>30</Tactical_Build_Time_Seconds>"
            "<Tactical_Production_Queue>Tactical_Upgrades</Tactical_Production_Queue><Abilities SubObjectList=\"Yes\">"
            "<Battlefield_Modifier_Ability Name=\""+name+"_Effect\"><Activation_Style>"+style+"</Activation_Style>"
            "<Stealth_Duration_Multiplier>"+multiplier+"</Stealth_Duration_Multiplier><Apply_To_All_Allies>"+allies+"</Apply_To_All_Allies>"
            "<Stacking_Category>3</Stacking_Category></Battlefield_Modifier_Ability></Abilities></UpgradeObject>";
    };
    // Invented fixture objects in the stock cloaking-generator shape.
    write(dir/"XML/probe.xml", "<Objects><StarBase Name=\"Probe_Station\"><Affiliation>Underworld</Affiliation>"
        "<Tactical_Buildable_Objects_Multiplayer>Underworld,Probe_Cloak,Probe_Owner_Cloak,Probe_Plain,Probe_Ground</Tactical_Buildable_Objects_Multiplayer></StarBase>"
        +modifier("Probe_Cloak","Space_Automatic","1.25","Yes")+modifier("Probe_Owner_Cloak","Space_Automatic","1.50","No")
        +modifier("Probe_Plain","Space_Automatic","1.0","Yes")+modifier("Probe_Ground","Ground_Automatic","1.5","Yes")+"</Objects>");
    const std::array mounts{eawr::vfs::MountSpec{"synthetic",dir,"data",{}}};
    auto vfs=eawr::vfs::Vfs::mount(mounts); if(!vfs) return 2;
    auto loaded=eawr::data::load_catalog(vfs.value(),eawr::data::Profile::foc); if(!loaded) return 2;
    eawr::units::LoadInput input; input.catalog=&loaded.value().catalog; input.filesystem=&vfs.value();
    input.types={"Probe_Station"};
    auto loaded_tables=eawr::units::load_unit_tables(input); if(!loaded_tables) return 2;
    auto& tables=loaded_tables.value();
    for(const auto& tag: {"MP_Default_Credits","Tactical_Build_Time_Multiplier","Space_Elevated_Vulnerability_Factor",
        "Space_Elevated_Vulnerability_Duration","Space_Reinforcement_Collision_Check_Distance"})
        tables.constants.scalars.push_back({tag,std::string_view(tag)=="Space_Elevated_Vulnerability_Factor"?Fixed{}:Fixed::from_raw(Fixed::scale),{}});
    auto rules=eawr::skirmish::economy_rules({}, {}, tables); if(!rules) {std::cerr<<rules.error().message<<'\n'; return 2;}
    const auto* menu=rules.value().menu(eawr::skirmish::type_id("Probe_Station"),eawr::skirmish::faction_id("Underworld"));
    const auto check=[&](const char* name,const bool modified,const char* percentage,const bool allies) {
        const auto* unit=tables.find(name);
        const auto* option=menu?menu->find(eawr::skirmish::type_id(name)):nullptr;
        const auto* profile=rules.value().upgrade(eawr::skirmish::type_id(name));
        if(!unit||!option||!profile) return false;
        if(!modified) return unit->production.stealth_duration_bonuses.empty()&&profile->stealth_duration.empty()&&!option->available;
        return unit->production.stealth_duration_bonuses.size()==1&&option->available&&profile->stealth_duration.size()==1
            &&profile->stealth_duration[0].stacking_category==3&&profile->stealth_duration[0].all_allies==allies
            &&profile->stealth_duration[0].percentage==Fixed::from_decimal(percentage).value();
    };
    bool ok=check("Probe_Cloak",true,"0.25",true)&&check("Probe_Owner_Cloak",true,"0.5",false)
        &&check("Probe_Plain",false,"0",false)&&check("Probe_Ground",false,"0",false);
    const auto identity=eawr::units::content_identity(tables);
    auto variant=tables;
    for(auto& unit:variant.units) if(unit.id=="Probe_Cloak") unit.production.stealth_duration_bonuses[0].multiplier=Fixed::from_raw(Fixed::scale*2);
    ok=ok&&eawr::units::content_identity(variant)!=identity;
    std::cout<<"cloaking modifiers "<<(ok?"ok":"FAILED")<<'\n';
    eawr::testing::remove_temp_directory(dir);
    return ok?0:1;
}

// A synthetic space station that sells the given cards: name, nested abilities, other fields.
using ResearchCard = std::array<std::string, 3>;
static std::optional<eawr::units::UnitTables> research_tables(const std::vector<ResearchCard>& cards) {
    const auto dir=std::filesystem::temp_directory_path() / ("eawr-research-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    write(dir/"XML/GameObjectFiles.xml","<Game_Object_Files><File>probe.xml</File></Game_Object_Files>");
    write(dir/"XML/FactionFiles.xml","<Faction_Files><File>factions.xml</File></Faction_Files>");
    write(dir/"XML/factions.xml","<Factions><Faction Name=\"Underworld\"/></Factions>");
    std::string menu="Underworld", objects;
    for(const auto& [name,abilities,extra]: cards) {
        menu+=","+name;
        objects+="<UpgradeObject Name=\""+name+"\"><Behavior>DUMMY_UPGRADE</Behavior><Affiliation>Underworld</Affiliation>"
            "<Tactical_Build_Cost_Multiplayer>1000</Tactical_Build_Cost_Multiplayer><Tactical_Build_Time_Seconds>30</Tactical_Build_Time_Seconds>"
            "<Tactical_Production_Queue>Tactical_Upgrades</Tactical_Production_Queue>"+extra+"<Abilities SubObjectList=\"Yes\">"
            +abilities+"</Abilities></UpgradeObject>";
    }
    write(dir/"XML/probe.xml","<Objects><StarBase Name=\"Probe_Station\"><Affiliation>Underworld</Affiliation>"
        "<Override_Bounty_SP>30</Override_Bounty_SP><Override_Bounty_MP>40</Override_Bounty_MP>"
        "<Tactical_Buildable_Objects_Multiplayer>"+menu+"</Tactical_Buildable_Objects_Multiplayer></StarBase>"+objects+"</Objects>");
    std::optional<eawr::units::UnitTables> result;
    const std::array mounts{eawr::vfs::MountSpec{"synthetic",dir,"data",{}}};
    if(auto vfs=eawr::vfs::Vfs::mount(mounts)) if(auto loaded=eawr::data::load_catalog(vfs.value(),eawr::data::Profile::foc)) {
        eawr::units::LoadInput input; input.catalog=&loaded.value().catalog; input.filesystem=&vfs.value();
        input.types={"Probe_Station"};
        if(auto tables=eawr::units::load_unit_tables(input)) result=std::move(tables).value();
    }
    eawr::testing::remove_temp_directory(dir);
    return result;
}

// WBR-01, WST-03 (#10845): a space upgrade whose whole effect is one enabled, forward reveal multiplier is
// buyable and binds a held row; a card with any second effect stays greyed with the reason.
static int sensor_research() {
    namespace sk = eawr::skirmish;
    const auto handler=[](const std::string& fields,const std::string& style="Space_Automatic") {
        return "<Battlefield_Modifier_Ability Name=\"Mod_Sensors\"><Activation_Style>"+style+"</Activation_Style>"
            "<Stacking_Category>4</Stacking_Category>"+fields+"</Battlefield_Modifier_Ability>";
    };
    const std::string reveal="<FOW_Reveal_Range_Multiplier>1.5</FOW_Reveal_Range_Multiplier>";
    const std::vector<ResearchCard> cards{
        {"Sensors",handler(reveal),""},
        {"Sensors_Allied",handler(reveal+"<Apply_To_All_Allies>Yes</Apply_To_All_Allies>"),""},
        {"Sensors_L2",handler(reveal),"<Previous_Upgrade_Level_Type>Sensors</Previous_Upgrade_Level_Type>"},
        {"Sensors_Neutral",handler("<FOW_Reveal_Range_Multiplier>1.0</FOW_Reveal_Range_Multiplier>"),""},
        {"Sensors_Reversed",handler(reveal+"<Reverse_Application_Logic>Yes</Reverse_Application_Logic>"),""},
        {"Sensors_Disabled",handler(reveal+"<Initially_Enabled>No</Initially_Enabled>"),""},
        {"Sensors_Bombing",handler(reveal+"<Enable_Bombing_Runs>Yes</Enable_Bombing_Runs>"),""},
        {"Sensors_Twice",handler(reveal)+handler(reveal),""},
        {"Sensors_Unknown",handler(reveal)+"<Unimplemented_Ability><Activation_Style>Space_Automatic</Activation_Style></Unimplemented_Ability>",""},
        {"Sensors_Scripted",handler(reveal),"<Lua_Script>Probe_Script</Lua_Script>"},
        {"Sensors_Ground",handler(reveal,"Ground_Automatic"),""},
    };
    const auto loaded=research_tables(cards); if(!loaded) return 2;
    const auto& tables=*loaded;
    const auto rules=sk::economy_rules({}, {}, tables); if(!rules) {std::cerr<<rules.error().message<<'\n'; return 2;}
    const auto* menu=rules.value().menu(sk::type_id("Probe_Station"),sk::faction_id("Underworld"));
    bool ok=menu!=nullptr;
    for(const auto& card: cards) {
        const auto& name=card[0];
        const bool sold=name=="Sensors"||name=="Sensors_Allied"||name=="Sensors_L2";
        const auto id=sk::type_id(name);
        const auto* option=menu?menu->find(id):nullptr;
        const auto* row=rules.value().reveal_upgrade(id);
        bool good=option&&option->available==sold&&option->disabled_reason.empty()==sold&&(row!=nullptr)==sold;
        if(good&&sold) good=row->reveal_delta==Fixed::from_raw(Fixed::scale/2)&&row->bonus.stacking_category==4
            &&row->all_allies==(name=="Sensors_Allied")&&row->enabled_players.empty()
            &&rules.value().upgrade(id)->removes_previous==(name=="Sensors_L2"?sk::type_id("Sensors"):0);
        if(!good) std::cerr<<"sensor card "<<name<<" failed\n";
        ok=ok&&good;
    }
    ok=ok&&rules.value().command_bonuses.size()==3;
    const auto campaign=sk::economy_rules({}, {}, tables, true);
    ok=ok&&campaign&&campaign.value().command_bonuses.empty();
    auto variant=tables;
    for(auto& unit:variant.units) if(unit.id=="Sensors"&&!unit.production.battlefield_bonuses.empty())
        unit.production.battlefield_bonuses.front().reveal_delta=Fixed::from_raw(Fixed::scale);
    ok=ok&&eawr::units::content_identity(variant)!=eawr::units::content_identity(tables);
    std::cout<<"sensor research "<<(ok?"ok":"FAILED")<<'\n';
    return ok?0:1;
}

// WGCH-164, WGP-189 (#10850): a space upgrade whose whole effect is a bounty is buyable, and binds its rows with the
// victims' multiplayer values; a card with any second effect stays greyed.
static int bounty_research() {
    namespace sk = eawr::skirmish;
    const auto handler=[](const std::string& percentage) {
        return "<Bounty_On_Faction_Ability Name=\"Mod_Salvage\"><Apply_To_All_Allies>Yes</Apply_To_All_Allies>"
            "<Stacking_Category>2</Stacking_Category><Bounty_Percentage_Amount>"+percentage+"</Bounty_Percentage_Amount>"
            "<Target_Faction_Names>Underworld</Target_Faction_Names></Bounty_On_Faction_Ability>";
    };
    const std::vector<ResearchCard> cards{
        {"Bounty",handler("0.25"),""},
        {"Bounty_Zero",handler("0"),""},
        {"Bounty_Unknown",handler("0.25")+"<Unimplemented_Ability><Activation_Style>Space_Automatic</Activation_Style></Unimplemented_Ability>",""},
        {"Bounty_Sensors",handler("0.25")+"<Battlefield_Modifier_Ability Name=\"Mod_Sensors\"><Activation_Style>Space_Automatic</Activation_Style>"
            "<FOW_Reveal_Range_Multiplier>1.5</FOW_Reveal_Range_Multiplier></Battlefield_Modifier_Ability>",""},
        {"Bounty_Scripted",handler("0.25"),"<Lua_Script>Probe_Script</Lua_Script>"},
    };
    const auto loaded=research_tables(cards); if(!loaded) return 2;
    const auto& tables=*loaded;
    const auto rules=sk::economy_rules({}, {}, tables); if(!rules) {std::cerr<<rules.error().message<<'\n'; return 2;}
    const auto* menu=rules.value().menu(sk::type_id("Probe_Station"),sk::faction_id("Underworld"));
    bool ok=menu!=nullptr;
    for(const auto& card: cards) {
        const bool sold=card[0]=="Bounty"; const auto id=sk::type_id(card[0]);
        const auto* option=menu?menu->find(id):nullptr; const auto* profile=rules.value().upgrade(id);
        bool good=option&&profile&&option->available==sold&&option->disabled_reason.empty()==sold&&profile->bounties.size()==(sold?1U:0U)
            && (!sold || profile->script_creatable());
        if(good&&sold) { const auto& row=profile->bounties.front(); good=row.percentage==Fixed::from_raw(Fixed::scale/4)&&row.category==2
            &&row.all_allies&&row.factions==std::vector<eawr::sim::tactical::FactionId>{sk::faction_id("Underworld")}; }
        if(!good) std::cerr<<"bounty card "<<card[0]<<" failed\n";
        ok=ok&&good;
    }
    const std::pair station{sk::type_id("Probe_Station"),Fixed::from_raw(40*Fixed::scale)};
    const auto& values=rules.value().bounty_values;
    ok=ok&&std::find(values.begin(),values.end(),station)!=values.end();
    // Older space saves and recordings already identify the authored ability nodes. No new identity marker.
    auto legacy=tables;
    for(auto& unit:legacy.units) {
        unit.production.bounties.clear();
        unit.bounty_mp.reset();
    }
    legacy.constants.bounty_mp.clear();
    ok=ok&&eawr::units::content_identity(legacy)==eawr::units::content_identity(tables);
    // Content that sells no such card keeps its rules and identity free of bounty data (a script-created card too: SSU-03).
    auto unsold=tables;
    for(auto& unit:unsold.units) for(auto& group:unit.production.buildable) std::erase(group.types,"Bounty");
    const auto plain=sk::economy_rules({}, {}, unsold);
    ok=ok&&plain&&plain.value().bounty_values.empty()&&plain.value().upgrade(sk::type_id("Bounty"))->bounties.empty();
    auto looked_up=tables; looked_up.script_named={"Probe_Station"}; // SSU-09: a lookup-only producer binds nothing
    const auto unbound=sk::economy_rules({}, {}, looked_up);
    ok=ok&&unbound&&unbound.value().bounty_values.empty();
    auto unlisted=tables;
    for(auto& unit:unlisted.units) unit.production.buildable.clear();
    const auto unlisted_identity=eawr::units::content_identity(unlisted);
    for(auto& unit:unlisted.units) unit.production.bounties.clear();
    ok=ok&&eawr::units::content_identity(unlisted)==unlisted_identity; // rows nothing sells add no marker
    for(auto& unit:unsold.units) unit.production.bounties.clear();
    auto priced=unsold;
    for(auto& unit:priced.units) unit.bounty_mp=Fixed::from_raw(Fixed::scale);
    ok=ok&&eawr::units::content_identity(priced)==eawr::units::content_identity(unsold);
    std::cout<<"bounty research "<<(ok?"ok":"FAILED")<<'\n';
    return ok?0:1;
}

namespace {
eawr::testing::Checker local_checker;
int& failures = local_checker.failures;
void expect(bool condition, const std::string& message) {
    if (!condition) local_checker.check_before_print(condition, message, std::cerr, "FAIL: ");
}
struct StockUpgrade { const char* name; int price; int seconds; int first_station; };
constexpr StockUpgrade stock[]{
    {"US_Targeting_Systems_L1_Upgrade",950,23,3},
    {"US_Targeting_Systems_L2_Upgrade",2500,28,4},
    {"US_Targeting_Systems_L3_Upgrade",3500,35,5},
    {"US_BlackMarket_Reactors_L1_Upgrade",850,18,2},
    {"US_BlackMarket_Reactors_L2_Upgrade",1600,25,3},
    {"US_BlackMarket_Reactors_L3_Upgrade",2800,33,4},
    {"US_Carbonite_Coolant_Systems_L1_Upgrade",1200,25,3},
    {"US_Carbonite_Coolant_Systems_L2_Upgrade",2300,35,4},
    {"US_Plasma_Cannon_Use_Upgrade",2800,40,3},
    {"UL_Extort_Cash_L1_Upgrade",400,20,0},
    {"UL_Extort_Cash_L2_Upgrade",700,30,0},
};
std::string game_root() {
    return eawr::testing::game_root().value_or("");
}
// Before LC-92, any of these reasons already made a space placement a ship.
bool previously_live(eawr::units::detail::Object& object, const eawr::units::LoadInput& input,
                     eawr::units::detail::Report& report) {
    namespace decode = eawr::units::unit_tables_detail;
    namespace detail = eawr::units::detail;
    if (decode::has_behavior(object, "CAPTURE_POINT")
        || eawr::units::authors_automatic_ability(*object.effective, input.domain)) return true;
    const auto hull = object.fixed("Tactical_Health", report, false);
    if (hull && hull->raw() > 0 && detail::boolean(object.text("Collidable_By_Projectile_Living")).value_or(false))
        return true;
    for (const auto& id : detail::tokens(object.text("HardPoints"))) {
        auto mount = detail::resolve(*input.catalog, id, eawr::data::Category::hardpoint, id, "HardPoints", report);
        if (!mount || mount->text("Fire_Projectile_Type").empty()) continue;
        const auto authored = detail::trim(mount->text("Type"));
        for (const auto& [name, type] : decode::hardpoint_types)
            if (detail::iequals(name, authored) && decode::is_weapon(type)) return true;
    }
    return false;
}

bool installed_pad_identity(eawr::units::LoadInput input, const std::string& label) {
    namespace assets = eawr::assets;
    const auto types = assets::object_type_catalog(*input.catalog);
    std::map<std::string, std::string> first_map;
    std::size_t maps = 0;
    for (const auto directory : {"data/art/maps/", "data/custommaps/"}) {
        auto records = input.filesystem->enumerate(directory, ".ted");
        if (!records) { std::cerr << records.error().message << '\n'; return false; }
        for (const auto& record : records.value()) {
            const auto& path = record.canonical_path;
            const auto fail = [&](const auto& error) {
                std::cerr << label << ' ' << path << ": " << error.message << '\n';
                return false;
            };
            // As in setup_maps, avoid reading terrain for land maps. Include campaign and custom space maps.
            constexpr std::uint64_t prefix_size = 64U * 1024U;
            if (record.size > prefix_size) {
                if (auto prefix = input.filesystem->open_prefix(path, prefix_size)) {
                    auto source = assets::source_from(record);
                    source.stored_size = 0;
                    auto header = assets::load_map_header(prefix.value(), std::move(source));
                    if (header && header.value().kind == assets::MapKind::land) continue;
                }
            }
            auto bytes = input.filesystem->open(path);
            if (!bytes) return fail(bytes.error());
            auto header = assets::load_map_header(bytes.value(), assets::source_from(record));
            if (!header) return fail(header.error());
            if (header.value().kind != assets::MapKind::space) continue;
            auto map = assets::load_map(bytes.value(), assets::source_from(record), types);
            if (!map) return fail(map.error());
            ++maps;
            // Match placement_facts: an unknown CRC has no object, and the first candidate wins collisions.
            for (const auto& placement : map.value().placements)
                if (!placement.type_candidates.empty())
                    first_map.try_emplace(placement.type_candidates.front().logical_name, path);
        }
    }
    std::cout << label << " space maps " << maps << " placed types " << first_map.size() << '\n';
    if (maps == 0 || first_map.empty()) return false;
    input.types_may_be_empty = true;
    eawr::units::detail::Report report;
    for (const auto& [id, path] : first_map) {
        input.obstacles.push_back(id);
        auto object = eawr::units::detail::resolve(*input.catalog, id, eawr::data::Category::game_object, id, "map object", report);
        if (!object || !eawr::units::unit_tables_detail::has_behavior(*object, "TACTICAL_BUILD_OBJECTS")) continue;
        if (previously_live(*object, input, report)) continue;
        std::cerr << label << ' ' << path << " scenery pad becomes a ship: " << id << '\n';
        return false;
    }
    const auto tables = eawr::units::load_unit_tables(input);
    if (!tables || tables.value().units.empty()) return false;
    auto previous = tables.value();
    for (auto& unit : previous.units) if (unit.build_pad && !unit.capture_point) {
        unit.capture_radius.reset();
        unit.capture_seconds.reset();
    }
    const auto digest = eawr::core::sha256_hex(eawr::units::canonical_encoding(tables.value()));
    std::cout << label << " placed unit identity " << digest << '\n';
    return digest == eawr::core::sha256_hex(eawr::units::canonical_encoding(previous));
}

bool remake_pad_identity(const std::filesystem::path& game, const std::filesystem::path& mod) {
    auto roots = eawr::vfs::mod_chain_roots(mod);
    roots.emplace_back("expansion", game / "corruption" / "Data");
    roots.emplace_back("base", game / "GameData" / "Data");
    auto chain = eawr::vfs::resolve_manifest_chain(roots);
    if (!chain) return false;
    std::vector<eawr::vfs::MountSpec> specs;
    for (auto& layer : chain.value()) specs.push_back(std::move(layer.mount));
    auto filesystem = eawr::vfs::Vfs::mount(specs);
    if (!filesystem) return false;
    auto loaded = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::remake);
    if (!loaded) return false;
    eawr::units::LoadInput input;
    input.catalog = &loaded.value().catalog;
    input.filesystem = &filesystem.value();
    return installed_pad_identity(input, "Remake 4.0 (1770851727)");
}

int stock_contract() {
    const auto root=game_root();
    if(root.empty()) { std::cout<<"SKIPPED: stock game data requires EAWR_EAW_GAME_ROOT\n"; return 0; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for(const auto& [id,folder]: {std::pair{"expansion","corruption"},std::pair{"base","GameData"}}) {
        auto manifest=eawr::vfs::resolve_manifest_mount(id,std::filesystem::path(root)/folder/"Data");
        if(!manifest) { std::cerr<<manifest.error().message<<'\n'; return 2; }
        mounts.push_back(std::move(manifest).value().mount);
    }
    auto filesystem=eawr::vfs::Vfs::mount(mounts); if(!filesystem) return 2;
    auto loaded=eawr::data::load_catalog(filesystem.value(),eawr::data::Profile::foc); if(!loaded) return 2;
    eawr::units::LoadInput input; input.catalog=&loaded.value().catalog; input.filesystem=&filesystem.value();
    expect(installed_pad_identity(input, "FoC"), "stock space pad identity");
    const auto mod = galactic_test::workshop_mod_folder("1770851727", root);
    if (!mod.empty()) expect(remake_pad_identity(root, mod), "Remake 4.0 space pad identity");
    else if (eawr::testing::remake_mount()) expect(false, "Remake mount must supply workshop item 1770851727");
    else std::cout << "Remake 4.0 pad identity requires workshop item 1770851727\n";
    {
        auto land = input;
        land.domain = eawr::sim::tactical::BattleDomain::land;
        // The outfitter omits both capture timings. Use the existing U1
        // defaults of the static loader and the real faction-group parser.
        namespace sk = eawr::skirmish;
        sk::LandStartInputs placed;
        const std::vector<std::string> sellers{"Secondary_Mercenary_Outfitter"};
        placed.static_tables = eawr::units::load_land_static_tables(*land.catalog, sellers);
        sk::MapPlacement placement; placement.type = sellers.front();
        placed.common.placements.push_back(placement);
        const auto& points = placed.static_tables.land_static_objects;
        expect(points.size() == 1 && points.front().capture_point && points.front().ownership_sticks
            && points.front().capture_radius == Fixed::from_raw(200 * Fixed::scale)
            && points.front().capture_seconds == Fixed::from_raw(2 * Fixed::scale)
            && !points.front().influences_capture && points.front().living_projectile_collision,
            "stock placed outfitter retains static capture defaults and candidate flags");
        if (auto menus = sk::load_land_capture_menus(placed, land); !menus) {
            std::cerr << menus.error().message << '\n'; return 2;
        }
        sk::SkirmishStart start; start.setup.domain = land.domain;
        const auto rules = sk::economy_rules(start, {}, placed.pad_tables, false, nullptr, placed.static_tables.units);
        if (!rules) { std::cerr << rules.error().message << '\n'; return 2; }
        for (const auto* faction : {"Empire", "Rebel", "Underworld"}) {
            const auto* menu = rules.value().menu(sk::type_id(sellers.front()), sk::faction_id(faction));
            const auto name = std::string(1, faction[0]) + "_Secure_Area_Upgrade";
            const auto* option = menu ? menu->find(sk::type_id(name)) : nullptr;
            const auto* effect = rules.value().capture_upgrade(sk::type_id(name));
            expect(menu && menu->options.size() == 1 && option && option->available
                && option->price == Fixed::from_raw(1000 * Fixed::scale) && option->requirements.current_allies == 1U
                && effect && effect->all_allies && effect->bonus.stacking_category == 3
                && effect->capture_delta == Fixed::from_decimal("-0.15").value(),
                name + " is the isolated authored capture candidate before map admission");
        }
        land.types = {"UL_Ability_Recharge_L1_Upgrade", "UL_Ability_Recharge_L2_Upgrade"};
        const auto cards = eawr::units::load_unit_tables(land);
        if (!cards) { std::cerr << cards.error().message << '\n'; return 2; }
        for (const auto& name : land.types) {
            const auto* card = cards.value().find(name);
            expect(card && card->production.upgrade_object && card->production.combat_bonuses.size() == 1,
                name + " decodes its automatic combat handler");
            if (!card || card->production.combat_bonuses.size() != 1) continue;
            const auto& bonus = card->production.combat_bonuses.front();
            const auto& mask = bonus.categories;
            const bool second = name == land.types.back();
            expect(bonus.ability_recharge == Fixed::from_decimal("-0.15").value() && bonus.stacking_category == 3
                && mask.size() == (second ? 2U : 1U) && std::find(mask.begin(), mask.end(), "Infantry") != mask.end()
                && (!second || (std::find(mask.begin(), mask.end(), "LandHero") != mask.end()
                    && card->production.removes_previous == land.types.front())),
                name + " keeps the signed reduction and widens the target mask on replacement");
        }
    }
    input.types.clear();
    for(int level=1;level<=5;++level) input.types.push_back("Skirmish_Underworld_Star_Base_"+std::to_string(level));
    input.types.push_back("Underworld_Mineral_Extractor");
    for(const auto& entry:stock) input.types.push_back(entry.name);
    for(const auto* name: {"US_Cloaking_Generator_L1_Upgrade","US_Cloaking_Generator_L2_Upgrade"}) input.types.push_back(name);
    auto tables=eawr::units::load_unit_tables(input); if(!tables) return 2;
    // SSU-09: the stock Lua names capture points, which the load now carries as lookup-only types; as in every real start
    // (skirmish and campaign), the match declares its neutral player.
    eawr::skirmish::SkirmishStart neutral_start;
    neutral_start.setup.players={{1,0,eawr::skirmish::faction_id("Underworld"),1},{2,1,eawr::skirmish::faction_id("Neutral"),1}};
    eawr::skirmish::StartInputs inputs;
    eawr::skirmish::StartFaction neutral_faction; neutral_faction.name="Neutral"; neutral_faction.neutral=true;
    inputs.factions.push_back(neutral_faction);
    auto rules=eawr::skirmish::economy_rules(neutral_start, inputs, tables.value());
    if(!rules) {std::cerr<<rules.error().message<<'\n'; return 2;}
    expect(std::none_of(rules.value().load_notes.pending.begin(), rules.value().load_notes.pending.end(), [](const auto& note) {
        return note.code == "EAWR-LOAD-0355";
    }), "stock economy emits zero invalid-purchase notes");
    const auto faction=eawr::skirmish::faction_id("Underworld");
    for(std::size_t index=0;index<std::size(stock);++index) {
        const auto& entry=stock[index]; const std::string name=entry.name;
        const auto* unit=tables.value().find(name);
        expect(unit&&unit->xml_type=="UpgradeObject"&&unit->production.upgrade_object,name+" loads its parent object");
        if(!unit) continue;
        expect(unit->production.build_cost_multiplayer==Fixed::from_raw(entry.price*Fixed::scale),name+" retains price");
        expect(unit->production.build_time_seconds==Fixed::from_raw(entry.seconds*Fixed::scale),name+" retains build seconds");
        expect(unit->affiliation=="Underworld",name+" retains affiliation");
        const auto type=eawr::skirmish::type_id(name);
        const auto* profile=rules.value().upgrade(type);
        expect(profile!=nullptr,name+" has upgrade profile");
        if(index<8) expect(profile&&!profile->bonuses.empty()&&unit->production.combat_bonuses.size()==1,
            name+" retains its owned automatic combat ability");
        else if(index==8) expect(unit->special_unlocks.size()==1&&unit->special_unlocks.front().enable
                &&!unit->special_unlocks.front().all_allies&&!unit->special_unlocks.front().reverse,
                name+" retains its owner-only special-weapon enabling modifier");
        else expect(unit->production.income_bonuses.size()==2,name+" retains both owned income modifiers");
        for(int level=1;level<=5;++level) {
            const auto station="Skirmish_Underworld_Star_Base_"+std::to_string(level);
            const auto* menu=rules.value().menu(eawr::skirmish::type_id(station),faction);
            const auto* option=menu?menu->find(type):nullptr;
            const bool offered=entry.first_station>0&&level>=entry.first_station;
            expect((option!=nullptr)==offered,name+" station level "+std::to_string(level)+" menu membership");
            if(option) {
                expect(option->kind==eawr::sim::tactical::BuildKind::upgrade&&option->queue==eawr::sim::tactical::BuildQueue::upgrades,
                    name+" uses upgrade identity and queue");
                expect(option->price==Fixed::from_raw(entry.price*Fixed::scale)&&option->build_frames==static_cast<std::uint32_t>(entry.seconds*30),
                    name+" menu retains cost and duration");
                // WSW-06/07: the plasma use upgrade is a supported station option too.
                expect(option->available,name+" supported ability availability");
            }
        }
        if(index>=9) {
            const auto* menu=rules.value().menu(eawr::skirmish::type_id("Underworld_Mineral_Extractor"),faction);
            const auto* option=menu?menu->find(type):nullptr;
            expect(option&&option->kind==eawr::sim::tactical::BuildKind::upgrade&&option->price==Fixed::from_raw(entry.price*Fixed::scale)
                &&option->available&&profile&&profile->income_modifiers.size()==1,
                name+" belongs to the extractor and admits its space income modifier");
        }
        std::cout<<name<<" type="<<unit->xml_type<<" price="<<entry.price<<" first_station="<<entry.first_station<<'\n';
    }
    // WST-03 (#1906): the cloaking-generator upgrades lengthen the owner's and allies' cloaks.
    for(const auto& [name,percentage]: {std::pair{"US_Cloaking_Generator_L1_Upgrade","0.25"},std::pair{"US_Cloaking_Generator_L2_Upgrade","0.5"}}) {
        const auto* profile=rules.value().upgrade(eawr::skirmish::type_id(name));
        expect(profile&&profile->stealth_duration.size()==1&&profile->stealth_duration[0].stacking_category==3
            &&profile->stealth_duration[0].all_allies&&profile->stealth_duration[0].percentage==Fixed::from_decimal(percentage).value(),
            std::string(name)+" carries its cloak-duration modifier");
    }
    // Exercise the ordinary buy/completion path with the authored prerequisites, prices and durations.
    // Higher levels are bought after their preceding upgrades, with enough staged credits.
    namespace t=eawr::sim::tactical;
    auto economy=rules.value();
    // Isolate purchase debits from the placed station's ordinary income; unplaced
    // mine profiles remain valid targets for their now-supported upgrade modifiers.
    for(int level=1;level<=5;++level) {
        const auto station=eawr::skirmish::type_id("Skirmish_Underworld_Star_Base_"+std::to_string(level));
        std::erase_if(economy.income,[station](const auto& stream){return stream.source==station;});
    }
    economy.players={{1,Fixed::from_raw(50000*Fixed::scale),25,false,{},5,5},{2,Fixed::from_raw(0),25,false,{},5,5}};
    t::TacticalSetup setup; setup.seed=1034; setup.players={{1,0,faction,1},{2,1,eawr::skirmish::faction_id("Neutral"),1}};
    setup.units={{1,eawr::skirmish::type_id("Skirmish_Underworld_Star_Base_5"),1,{},eawr::sim::math::identity_quat(),{}}};
    auto session=t::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, {}, economy);
    expect(static_cast<bool>(session),"stock purchase fixture creates");
    if(session) {
        eawr::sim::InlineExecutor executor; std::uint64_t sequence{};
        auto remaining=50000*Fixed::scale;
        for(std::size_t index=0;index<8;++index) {
            const auto& entry=stock[index]; const auto type=eawr::skirmish::type_id(entry.name);
            const auto start=session.value().completed_tick();
            expect(static_cast<bool>(session.value().submit({{start,1,sequence++},{1},t::BuyPayload{type}})),std::string(entry.name)+" submit");
            bool rejected=false;
            const auto finish=start+static_cast<std::uint64_t>(entry.seconds*30)+2;
            while(session.value().completed_tick()<finish) {
                auto step=session.value().step(executor);
                expect(static_cast<bool>(step),"stock purchase step"); if(!step) break;
                for(const auto& event:step.value().snapshot->events()) if(event.kind==t::EventKind::order_rejected) rejected=true;
            }
            expect(!rejected,std::string(entry.name)+" buy is accepted with preceding upgrades owned");
            const auto ledgers=session.value().ledgers();
            expect(!ledgers.empty()&&std::any_of(ledgers[0].completed.begin(),ledgers[0].completed.end(),
                [type](const auto& completed){return completed.type==type&&completed.object!=0;}),std::string(entry.name)+" completes as a held upgrade");
            remaining-=entry.price*Fixed::scale;
            expect(!ledgers.empty()&&ledgers[0].credits.raw()==remaining,std::string(entry.name)+" charges authored price");
        }
    }
    return failures?1:0;
}
}
static int economy_defaults_contract() {
    namespace t = eawr::sim::tactical;
    eawr::units::UnitTables tables;
    auto built = eawr::skirmish::economy_rules({}, {}, tables);
    if (!built || built.value().match_policy != t::SkirmishMatchPolicy{} || built.value().vulnerability != Fixed::from_raw(-3 * Fixed::scale)
        || built.value().collision_distance != Fixed::from_raw(200 * Fixed::scale)
        || built.value().vulnerability_frames != 150) return 1;
    eawr::core::LoadNoteBuffer notes;
    t::TacticalSetup setup;
    if (built.value().match_policy.disabled_flags() != 0) setup.match_policy = built.value().match_policy;
    auto made = t::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, {}, built.value(), {}, &notes);
    eawr::core::LoadNoteCollector collected;
    collected.merge(notes);
    const auto emitted = collected.snapshot();
    if (emitted.size() != 4 || !std::all_of(emitted.begin(), emitted.end(), [](const auto& note) {
        return note.code == "EAWR-LOAD-0352" && note.classification == eawr::core::LoadCategory::retail_accepts
            && note.retail == "LSA-P5" && note.action == eawr::core::LoadAction::default_used;
    })) return 1;
    eawr::sim::InlineExecutor executor;
    if (!made || !made.value().step(executor)) return 1;
    auto replayed = t::TacticalSession::from_replay(made.value().record(), {}, {}, {}, std::nullopt, {}, {}, {}, built.value());
    if (!replayed || !replayed.value().step(executor)) return 1;
    if (made.value().state_sha256() != replayed.value().state_sha256()) return 1;
    eawr::units::UnitType type;
    type.id = "Synthetic_Construction";
    type.tactical_respawn_seconds = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
    type.under_construction = true;
    type.constructed_type = "Synthetic_Complete";
    type.production.build_time_seconds = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
    tables.units.push_back(type);
    tables.pad_ai_build_multiplier = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
    auto degraded = eawr::skirmish::economy_rules({}, {}, tables);
    // #5382: a clamped tag names the node that authored it; a type without recorded nodes names nothing.
    const auto respawn_source = [&](const eawr::units::UnitTables& from) {
        const auto rules = eawr::skirmish::economy_rules({}, {}, from);
        if (!rules) return std::string("no rules");
        for (const auto& note : rules.value().load_notes.pending)
            if (note.tag == "Tactical_Respawn_Time_In_Secs")
                return note.layer.mod_id + "|" + note.file + "|" + std::to_string(note.line.value_or(0));
        return std::string("no note");
    };
    if (respawn_source(tables) != "stock||0") { std::cerr << "unstamped: " << respawn_source(tables) << '\n'; return 1; }
    auto sourced = tables;
    sourced.units.back().source = {"data/xml/base.xml", "base", 3};
    sourced.units.back().economy_sources = {{"Tactical_Respawn_Time_In_Secs", {"data/xml/mod.xml", "mod", 7}}};
    if (respawn_source(sourced) != "mod|data/xml/mod.xml|7") { std::cerr << "stamped: " << respawn_source(sourced) << '\n'; return 1; }
    if (!degraded || degraded.value().pads.respawn.size() != 1
        || degraded.value().pads.respawn[0].frames != 86400U * 30U
        || degraded.value().pads.construction.size() != 1
        || degraded.value().pads.construction[0].seconds != 86400
        || degraded.value().pads.construction[0].ai_seconds != 86400) return 1;
    eawr::core::LoadNoteBuffer degraded_notes;
    auto safe = t::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, {}, degraded.value(), {}, &degraded_notes);
    eawr::core::LoadNoteCollector degraded_collector;
    degraded_collector.merge(degraded_notes);
    const auto diagnostic = degraded_collector.snapshot();
    if (!safe || !safe.value().step(executor) || !std::any_of(diagnostic.begin(), diagnostic.end(), [](const auto& note) {
        return note.code == "EAWR-LOAD-0354" && note.object == "Synthetic_Construction";
    })) return 1;
    return 0;
}

static int economy_builder_rows_contract() {
    namespace t = eawr::sim::tactical;
    namespace sk = eawr::skirmish;
    int row_failures = 0;
    const auto expect = [&](bool okay, const char* label) { if (!okay) { ++row_failures; std::cerr << label << '\n'; } };
    const auto value = [](std::int64_t n) { return Fixed::from_raw(n * Fixed::scale); };
    eawr::units::UnitTables base;
    base.ai_credit_multiplier = value(1);
    base.pad_ai_build_multiplier = value(1);
    base.constants.scalars = {{"Tactical_Build_Time_Multiplier", value(1), "1"},
        {"Space_Elevated_Vulnerability_Factor", value(-3), "-3"},
        {"Space_Elevated_Vulnerability_Duration", value(5), "5"},
        {"Space_Reinforcement_Collision_Check_Distance", value(200), "200"}};
    sk::SkirmishStart start;
    start.setup.players = {{1, 0, sk::faction_id("SyntheticFaction"), 1}};
    sk::StartPlayer player;
    player.player = start.setup.players[0]; player.faction = "SyntheticFaction"; player.lobby = true;
    player.difficulty = t::AiLevel::normal;
    start.players.push_back(player);
    sk::StartInputs inputs;
    sk::StartFaction faction;
    faction.name = "SyntheticFaction"; faction.space_unit_cap = 20; faction.basic_ai = "SyntheticAI";
    inputs.factions.push_back(faction);
    const auto count = [&](const auto& made, const char* code, std::size_t expected) {
        expect(static_cast<bool>(made), "builder row accepts authored content");
        if (!made) return;
        expect(made.value().load_notes.pending.size() == expected, "builder row exact total note count");
        expect(static_cast<std::size_t>(std::count_if(made.value().load_notes.pending.begin(),
            made.value().load_notes.pending.end(), [&](const auto& note) { return note.code == code; })) == expected,
            "builder row exact code count");
    };
    auto missing = base;
    missing.ai_credit_multiplier.reset(); missing.pad_ai_build_multiplier.reset();
    auto no_cap = inputs; no_cap.factions[0].space_unit_cap.reset();
    auto fallback = sk::economy_rules(start, no_cap, missing);
    count(fallback, "EAWR-LOAD-0353", 3);
    if (fallback) {
        expect(fallback.value().players[0].population_cap == 0, "missing cap safely prevents new reinforcement population");
        expect(std::count_if(fallback.value().load_notes.pending.begin(), fallback.value().load_notes.pending.end(), [](const auto& n) {
            return n.classification == eawr::core::LoadCategory::retail_accepts;
        }) == 2, "missing credit and build multipliers use class B stock defaults");
    }
    auto absent = sk::economy_rules(start, {}, base);
    count(absent, "EAWR-LOAD-0353", 1);
    if (absent) expect(absent.value().load_notes.pending[0].message.find("faction is absent") != std::string::npos,
        "absent faction diagnostic distinguishes absent cap");
    for (const auto& values : {std::pair{"-2", "0"}, std::pair{"1e100", "1e100"}, std::pair{"0", "1"}}) {
        std::map<std::string, std::string, std::less<>> xml;
        xml["data/xml/difficultyadjustments.xml"] = "<Difficulty_Adjustments><Difficulty_Adjustment Name=\"Probe\">"
            "<Credit_Multiplier>" + std::string(values.first) + "</Credit_Multiplier><Space_Build_Time_Multiplier>"
            + values.second + "</Space_Build_Time_Multiplier></Difficulty_Adjustment></Difficulty_Adjustments>";
        xml["data/xml/ai/players/probe.xml"] = "<AIPlayerType><Name>SyntheticAI</Name><Difficulty_Adjustments>"
            "<Normal>Probe</Normal></Difficulty_Adjustments></AIPlayerType>";
        auto difficulty = eawr::script::foc::AiDifficultyTable::load(xml);
        expect(static_cast<bool>(difficulty), "synthetic difficulty XML loads");
        if (!difficulty) continue;
        auto adjusted = inputs;
        adjusted.difficulty = std::make_shared<const eawr::script::foc::AiDifficultyTable>(std::move(difficulty).value());
        auto made = sk::economy_rules(start, adjusted, base);
        count(made, "EAWR-LOAD-0350", std::string_view(values.first) == "0" ? 0 : 2);
        if (made) expect(made.value().players[0].credit_multiplier.raw() >= 0
            && made.value().players[0].ai_build_time_multiplier.raw() > 0, "difficulty effective multipliers are safe");
    }
    for (const auto seconds : {86400, 86401}) {
        auto tables = base;
        eawr::units::UnitType pad; pad.id = "SyntheticPad"; pad.build_pad = true;
        pad.production.buildable.push_back({"SyntheticFaction", {"SyntheticChild"}});
        eawr::units::UnitType child; child.id = "SyntheticChild"; child.under_construction = true;
        child.constructed_type = "SyntheticComplete"; child.production.build_time_seconds = value(seconds);
        child.production.build_cost_multiplayer = value(25);
        tables.units = {pad, child};
        auto made = sk::economy_rules(start, inputs, tables);
        count(made, "EAWR-LOAD-0354", seconds == 86400 ? 0 : 1);
        if (made) expect(made.value().pads.construction[0].seconds == 86400
            && made.value().menus[0].options[0].build_frames == 86400U * 30U,
            "structure and construction durations share bounded seconds without wrap");
        tables.units[0].build_pad = false;
        tables.units[1].under_construction = false;
        tables.units[1].production.upgrade_object = true;
        tables.units[1].production.build_time_seconds = value(2);
        tables.constants.scalars[0].value = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
        auto overflow = sk::economy_rules(start, inputs, tables);
        count(overflow, "EAWR-LOAD-0355", 1);
        if (overflow) expect(!overflow.value().menus[0].options[0].available, "overflow product disables only the affected offer");
    }
    for (const auto seconds : {86400, 86401}) {
        auto tables = base;
        tables.constants.scalars[2].value = value(seconds);
        tables.constants.scalars[2].text = std::to_string(seconds);
        auto made = sk::economy_rules(start, inputs, tables);
        count(made, "EAWR-LOAD-0351", seconds == 86400 ? 0 : 1);
        if (made) expect(made.value().vulnerability_frames == 86400U * 30U, "vulnerable duration clamps at exact day boundary");
    }
    {
        auto tables = base;
        eawr::units::UnitType point; point.id = "SyntheticPoint"; point.capture_point = true;
        point.capture_radius = value(1); point.capture_seconds = value(1);
        const auto huge = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
        point.scale_factor = huge;
        point.build_attachment.position = eawr::sim::math::Vec3{huge, huge, huge};
        tables.units.push_back(point);
        auto neutral = inputs; neutral.factions[0].neutral = true;
        auto made = sk::economy_rules(start, neutral, tables);
        count(made, "EAWR-LOAD-0361", 1);
        if (made) expect(made.value().pads.capture[0].attachment.x == value(-t::max_motion_coordinate)
            && made.value().pads.capture[0].attachment.y == value(t::max_motion_coordinate),
            "overflow attachment transform saturates and rotates safely");
    }
    {
        auto tables = base;
        tables.constants.scalars[1].value = value(-10);
        tables.constants.scalars[1].text = std::string(200, '9');
        auto made = sk::economy_rules(start, inputs, tables);
        count(made, "EAWR-LOAD-0365", 1);
        if (made) expect(made.value().load_notes.pending[0].authored_value.size() <= 128,
            "authored scalar text override is bounded before publication");
    }
    {
        auto campaign_start = start;
        campaign_start.setup.first_free_entity_id = 1;
        campaign_start.setup.campaign.emplace();
        t::EconomyPlayer account; account.player = 1; account.credits = value(-3); account.credit_cap = value(100);
        campaign_start.setup.campaign->players.push_back(account);
        auto made = sk::economy_rules(campaign_start, inputs, base, true);
        count(made, "EAWR-LOAD-0358", 1);
        if (made) {
            expect(made.value().match_policy == t::SkirmishMatchPolicy{}, "default campaign match policy uses canonical absent representation");
            if (made.value().match_policy.disabled_flags() != 0) campaign_start.setup.match_policy = made.value().match_policy;
            auto session = t::TacticalSession::create(campaign_start.setup, {}, {}, {}, std::nullopt, {}, {}, {}, made.value());
            eawr::sim::InlineExecutor executor;
            expect(session && session.value().step(executor), "campaign builder normalized accounts create and step");
            if (session) {
                auto replayed = t::TacticalSession::from_replay(session.value().record(), {}, {}, {}, std::nullopt,
                    {}, {}, {}, made.value());
                expect(replayed && replayed.value().step(executor), "campaign builder normalized accounts replay and step");
                if (replayed) expect(replayed.value().state_sha256() == session.value().state_sha256(), "campaign replay state matches");
            }
            auto mismatch = made.value(); mismatch.players[0].credits = value(5);
            expect(!t::TacticalSession::create(campaign_start.setup, {}, {}, {}, std::nullopt, {}, {}, {}, mismatch),
                "genuinely different campaign accounts still fail binding");
        }
    }
    return row_failures ? 1 : 0;
}

static int collision_projection_contract() {
    namespace sk = eawr::skirmish;
    namespace units = eawr::units;
    const auto value = [](int n) { return Fixed::from_raw(n * Fixed::scale); };
    units::UnitType loser; loser.id = "SYNTH_OIVRHNPFF4K4"; loser.table_order = 9;
    loser.influences_capture = true; loser.capture_point = true;
    loser.capture_radius = value(1); loser.capture_seconds = value(1);
    loser.production.build_cost_multiplayer = value(99);
    loser.production.income.push_back({"loser", value(90), value(1), false, false});
    loser.movement.layer_z_adjust = value(9);
    units::UnitType winner; winner.id = "SYNTH_QLU1MOI5PTT3"; winner.table_order = 2;
    winner.influences_capture = false; winner.hull = value(10);
    winner.production.build_cost_multiplayer = value(25); winner.production.build_time_seconds = value(2);
    winner.production.income.push_back({"winner", value(30), value(1), false, false});
    winner.movement.layer_z_adjust = value(2);
    units::UnitType station; station.id = "SyntheticStation"; station.table_order = 10;
    station.production.buildable.push_back({"Faction", {loser.id}});
    units::UnitTables tables; tables.units = {loser, winner, station};
    const auto id = sk::type_id(loser.id);
    if (id != sk::type_id(winner.id)) return 1;
    const auto check = [&](const units::UnitTables& input, bool expect_income) {
        const auto made = sk::economy_rules({}, {}, input);
        if (!made) { std::cerr << made.error().message << '\n'; return false; }
        const auto& rules = made.value();
        const auto* menu = rules.menu(sk::type_id(station.id), sk::faction_id("Faction"));
        const auto* option = menu ? menu->find(id) : nullptr;
        const auto influence = std::find_if(rules.pads.influence.begin(), rules.pads.influence.end(),
            [id](const auto& row) { return row.type == id; });
        const auto footprint = std::find_if(rules.footprints.begin(), rules.footprints.end(),
            [id](const auto& row) { return row.type == id; });
        const auto income = std::find_if(rules.income.begin(), rules.income.end(),
            [id](const auto& row) { return row.source == id; });
        const auto name = rules.load_notes.type_names.find(id);
        const auto note = std::find_if(rules.load_notes.pending.begin(), rules.load_notes.pending.end(),
            [](const auto& row) { return row.code == "EAWR-LOAD-0251"; });
        return option && option->price == value(25) && option->available
            && influence != rules.pads.influence.end() && !influence->influences
            && rules.pads.capture.empty() && footprint != rules.footprints.end() && footprint->layer_z == value(2)
            && (expect_income ? income != rules.income.end() && income->base_value == value(30) : income == rules.income.end())
            && name != rules.load_notes.type_names.end() && name->second == winner.id && note != rules.load_notes.pending.end();
    };
    if (!check(tables, true)) return 1;
    tables.units[1].production.income.clear();
    return check(tables, false) ? 0 : 1;
}

static int battlefield_reveal_binding_contract() {
    namespace sk = eawr::skirmish;
    namespace t = eawr::sim::tactical;
    const auto value = [](int n) { return Fixed::from_raw(n * Fixed::scale); };
    eawr::units::UnitType body; body.id = "Mod_Reveal_Body"; body.hull = value(100);
    eawr::units::BattlefieldBonus bonus; bonus.name = "Mod_Reveal"; bonus.category = 4;
    bonus.reveal_delta = Fixed::from_raw(Fixed::scale / 2); bonus.all_allies = true;
    body.production.battlefield_bonuses = {bonus};
    body.production.combat_bonuses.emplace_back(); // keeps the authored command slot namespace
    body.production.combat_bonuses.back().enabled = false;
    auto disabled = body; disabled.id = "Mod_Disabled";
    disabled.production.battlefield_bonuses.front().enabled = false;
    auto upgrade = body; upgrade.id = "Mod_Upgrade"; upgrade.production.upgrade_object = true;
    eawr::units::UnitTables tables; tables.units = {body, disabled, upgrade};
    sk::SkirmishStart start; start.setup.players = {{1, 0, 1, 1}, {2, 1, 2, 1}, {3, 0, 1, 1}};
    const auto made = sk::economy_rules(start, {}, tables);
    if (!made) { std::cerr << made.error().message << '\n'; return 1; }
    const auto& profiles = made.value().command_bonuses;
    // WBR-05: a disabled handler binds too, switched off, because an upgrade or a hardpoint can switch it on later.
    if (profiles.size() != 2) return 1;
    const bool live_first = profiles.front().type == sk::type_id(body.id);
    const auto& row = profiles[live_first ? 0 : 1];
    const auto& off = profiles[live_first ? 1 : 0];
    if (off.type != sk::type_id(disabled.id) || off.initially_enabled || !row.initially_enabled
        || row.ability_name != "mod_reveal") return 1;
    if (row.type != sk::type_id(body.id) || row.slot != 1 || !row.battlefield || !row.apply_to_self
        || !row.all_allies || row.reveal_delta != bonus.reveal_delta || row.bonus.stacking_category != 4
        || row.enabled_players != std::vector<t::PlayerId>{1, 2, 3}
        || row.bonus.applicable != std::vector<t::TypeId>{row.type}) return 1;
    const auto campaign = sk::economy_rules(start, {}, tables, true);
    return campaign && campaign.value().command_bonuses.empty() ? 0 : 1;
}

// RG-04 (legacy #10859, #6884): an offer the project cannot sell stays listed and says why.
static int unsellable_offer_reasons_contract() {
    namespace sk = eawr::skirmish;
    const auto value = [](int n) { return Fixed::from_raw(n * Fixed::scale); };
    const auto offer = [&](const char* id, int price, int seconds) {
        eawr::units::UnitType type; type.id = id;
        if (price != 0) type.production.build_cost_multiplayer = value(price);
        if (seconds != 0) type.production.build_time_seconds = value(seconds);
        return type;
    };
    auto sellable = offer("Mod_Sellable", 1, 1); sellable.hull = value(10);
    auto unpriced = offer("Mod_Unpriced", 0, 1); unpriced.hull = value(10);
    auto untimed = offer("Mod_Untimed", 1, 0); untimed.hull = value(10);
    auto token = offer("Mod_Token", 1, 1); token.production.upgrade_object = true;
    auto unpriced_token = offer("Mod_Unpriced_Token", 0, 1); unpriced_token.production.upgrade_object = true;
    auto untimed_token = offer("Mod_Untimed_Token", 1, 0); untimed_token.production.upgrade_object = true;
    // A more specific reason keeps its text.
    auto unsupported = offer("Mod_Unsupported", 0, 1); unsupported.production.upgrade_object = true;
    unsupported.inactive_abilities = {"Unimplemented_Ability"};
    const std::string no_purchase = "Not available yet: this entry has no purchase price or build time in the game data.";
    const std::string no_body = "Not available yet: this entry has no hull or members in the game data.";
    const std::vector<std::pair<eawr::units::UnitType, std::string>> cases{
        {sellable, ""}, {token, ""}, {offer("Mod_Hull_Less_Pad", 1, 1), no_body}, {unpriced, no_purchase}, {untimed, no_purchase},
        {unpriced_token, no_purchase}, {untimed_token, no_purchase},
        {unsupported, "Not available yet: this upgrade's effect is not supported in this version."}};
    eawr::units::UnitType station; station.id = "SyntheticStation";
    station.production.buildable.push_back({"Faction", {}});
    eawr::units::UnitTables tables;
    for (const auto& [type, reason] : cases) {
        station.production.buildable.front().types.push_back(type.id);
        tables.units.push_back(type);
    }
    tables.units.push_back(station);
    const auto made = sk::economy_rules({}, {}, tables);
    if (!made) { std::cerr << made.error().message << '\n'; return 1; }
    const auto* menu = made.value().menu(sk::type_id(station.id), sk::faction_id("Faction"));
    int failures = 0;
    for (const auto& [type, reason] : cases) {
        const auto* option = menu ? menu->find(sk::type_id(type.id)) : nullptr;
        if (option && option->available == reason.empty() && option->disabled_reason == reason) continue;
        std::cerr << type.id << " available=" << (option && option->available) << " reason=\""
            << (option ? option->disabled_reason : "unlisted") << "\"\n";
        ++failures;
    }
    return failures;
}

int main(int argc,char** argv) {
    if (battlefield_reveal_binding_contract() != 0) { std::cerr << "WBR-01 binding failed\n"; return 1; }
    if(argc>1&&std::string_view(argv[1])=="--stock") return stock_contract();
    if (mode_ineligible_upgrades() != 0) return 1;
    if (unsellable_offer_reasons_contract() != 0) { std::cerr << "unsellable offer reasons contract failed\n"; return 1; }
    if (collision_projection_contract() != 0) { std::cerr << "collision projection contract failed\n"; return 1; }
    if (economy_builder_rows_contract() != 0) return 1;
    if (economy_defaults_contract() != 0) { std::cerr << "economy defaults contract failed\n"; return 1; }
    const auto control=paired(false); const auto duplicate=paired(true); const auto cloak=cloaking();
    const auto sensors=sensor_research(); const auto bounty=bounty_research();
    return control==0&&duplicate==0&&cloak==0&&sensors==0&&bounty==0?0:1;
}
