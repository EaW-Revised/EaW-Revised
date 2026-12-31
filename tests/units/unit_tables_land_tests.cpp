#include "unit_tables_foc_fixtures.hpp"

#include "eawr/assets/map.hpp"
#include "eawr/sim/tactical/land_terrain.hpp"
#include "eawr/units/land_companies.hpp"
#include "eawr/skirmish/ai.hpp"
#include "eawr/skirmish/land_content.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/sim/tactical/pads.hpp"
#include "../../src/sim/tactical/session_land_combat_internal.hpp"

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <cstdint>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace unit_tables_test_support {

std::string socket_clip(std::uint32_t frames, std::uint32_t fps_bits, std::uint32_t height_bits = 0);

namespace {

using eawr::sim::tactical::BattleDomain;
using eawr::units::LandCompany;
using eawr::units::LandObjectKind;

std::string repeat(const std::string_view item, const int count) {
    std::string result;
    for (int index = 0; index < count; ++index) result += (index == 0 ? "" : ", ") + std::string(item);
    return result;
}

std::string land_xml() {
    return R"xml(
<Props_Generic Name="Mod_Static"><LandBehavior>LAND_OBSTACLE, GARRISON_STRUCTURE, SPACE_OBSTACLE</LandBehavior>
  <Space_Layer>Frigate</Space_Layer>
  <Garrison_Category>Infantry, Vehicle</Garrison_Category><Num_Garrison_Slots>7</Num_Garrison_Slots>
  <Num_Garrison_Guns>3</Num_Garrison_Guns><Garrison_Radius>9</Garrison_Radius>
  <Garrison_Enter_Dist>4</Garrison_Enter_Dist><Garrison_Exit_Dist>12</Garrison_Exit_Dist>
  <Garrison_Bone_Names>Root, HP_F-L_BONE</Garrison_Bone_Names>
  <Land_Model_Name>test_frigate</Land_Model_Name><Scale_Factor>2</Scale_Factor>
  <Obstacle_Width>60</Obstacle_Width><Obstacle_Height>100</Obstacle_Height>
  <Obstacle_X_Offset>-30</Obstacle_X_Offset><Obstacle_Y_Offset>-50</Obstacle_Y_Offset>
  <Fine_Tune_Occupied_Passability>No</Fine_Tune_Occupied_Passability>
</Props_Generic>
<Props_Generic Name="Mod_Proxy_Static"><LandBehavior>LAND_OBSTACLE, SPACE_OBSTACLE</LandBehavior><Obstacle_Proxy_Type>Mod_Static</Obstacle_Proxy_Type>
  <Space_Layer>Frigate | Corvette</Space_Layer>
  <Custom_Hard_XExtent>9</Custom_Hard_XExtent><Custom_Hard_YExtent>12</Custom_Hard_YExtent>
  <Land_Model_Name>test_frigate</Land_Model_Name><Scale_Factor>4</Scale_Factor></Props_Generic>
<Props_Generic Name="Mod_Bad_Static"><LandBehavior>LAND_OBSTACLE</LandBehavior><Obstacle_Width>bad</Obstacle_Width></Props_Generic>
<GroundInfantry Name="Land_Trooper">
  <Create_Team>Yes</Create_Team><Create_Team_Type>Land_Trooper_Team</Create_Team_Type>
  <MovementClass>Infantry</MovementClass>
  <LandBehavior>IDLE, LAND_TEAM_INFANTRY_LOCOMOTOR, WEAPON</LandBehavior>
  <Max_Speed> 1 </Max_Speed>
  <Max_Rate_Of_Turn>12</Max_Rate_Of_Turn><OverrideAcceleration>.0625</OverrideAcceleration>
  <OverrideDeceleration>.125</OverrideDeceleration><Scale_Factor>2</Scale_Factor>
  <Custom_Soft_Footprint_Radius>3</Custom_Soft_Footprint_Radius>
  <Custom_Hard_XExtent>2</Custom_Hard_XExtent><Custom_Hard_YExtent>4</Custom_Hard_YExtent>
  <UnitCollisionClass> Infantry </UnitCollisionClass><FormationSpacing>.4</FormationSpacing>
</GroundInfantry>
<Container Name="Land_Trooper_Team"><OccupationStyle>1x1</OccupationStyle><LandBehavior>LAND_TEAM_CONTAINER_LOCOMOTOR, GARRISON_UNIT</LandBehavior><Garrison_Category>Infantry</Garrison_Category><Garrison_Value>2</Garrison_Value><Max_Speed> .8 </Max_Speed></Container>
<GroundVehicle Name="Land_Walker">
  <Tactical_Bribe_Cost>400</Tactical_Bribe_Cost>
  <Create_Team>No</Create_Team>
  <MovementClass>Walker</MovementClass>
  <LandBehavior>WALKER_LOCOMOTOR</LandBehavior>
  <Max_Speed>0.6</Max_Speed>
</GroundVehicle>
<GroundVehicle Name="Land_Hero_Walker"><Variant_Of_Existing_Type>Land_Walker</Variant_Of_Existing_Type></GroundVehicle>
<HeroUnit Name="Land_Hero">
  <Bribe_Modifier_On_Corrupted_Planets>0.75</Bribe_Modifier_On_Corrupted_Planets>
  <Bribe_Modifier_On_Uncorrupted_Planets>1.25</Bribe_Modifier_On_Uncorrupted_Planets>
  <Is_Named_Hero>Yes</Is_Named_Hero>
  <Unique_Ground_Unit>Land_Hero_Walker</Unique_Ground_Unit>
</HeroUnit>
<GroundVehicle Name="Land_Hover_Mod"><MovementClass>Hover</MovementClass><LandBehavior>HOVER_LOCOMOTOR</LandBehavior></GroundVehicle>
<GroundStructure Name="Land_Turret"><LandBehavior>TARGETING</LandBehavior></GroundStructure>
<GroundCompany Name="Land_Infantry_Company">
  <Company_Units>)xml" + repeat("Land_Trooper", 18) + R"xml(</Company_Units>
  <Max_Squad_Size> 9 </Max_Squad_Size>
  <Create_Team_Type> Land_Trooper_Team </Create_Team_Type>
</GroundCompany>
<GroundCompany Name="Land_Walker_Company">
  <Company_Units>)xml" + repeat("Land_Walker", 4) + R"xml(</Company_Units>
  <Max_Squad_Size> 1 </Max_Squad_Size>
</GroundCompany>
<GroundCompany Name="Land_Single_Company">
  <Company_Units>Land_Walker</Company_Units>
  <Max_Squad_Size> 1 </Max_Squad_Size>
</GroundCompany>
<GroundCompany Name="Land_Direct_Company">
  <MovementClass>Wheeled</MovementClass>
  <LandBehavior>WHEELED_LOCOMOTOR</LandBehavior>
</GroundCompany>
<HeroCompany Name="Land_Hero_Company"><Company_Units>Land_Hero</Company_Units></HeroCompany>
<GroundCompany Name="Land_Generic_Team_Company">
  <Company_Units>)xml" + repeat("Land_Trooper", 5) + R"xml(</Company_Units>
  <Max_Squad_Size>3</Max_Squad_Size>
</GroundCompany>
<GroundCompany Name="Land_Unsized_Company">
  <Company_Units>)xml" + repeat("Land_Trooper", 4) + R"xml(</Company_Units>
</GroundCompany>
<GroundCompany Name="Land_Mod_Company">
  <Company_Units>Land_Hover_Mod, Land_Turret, Land_Hover_Mod</Company_Units>
</GroundCompany>
<GroundCompany Name="Land_Bad_Size_Company">
  <Company_Units>Land_Walker</Company_Units>
  <Max_Squad_Size>0</Max_Squad_Size>
</GroundCompany>
<GroundCompany Name="Land_Fractional_Size_Company">
  <Company_Units>Land_Walker</Company_Units>
  <Max_Squad_Size>2.5</Max_Squad_Size>
</GroundCompany>
<GroundCompany Name="Land_Bad_Member_Company">
  <Company_Units>Land_Walker, Land_Missing_Member</Company_Units>
</GroundCompany>
<GroundCompany Name="Land_Bad_Team_Company">
  <Company_Units>Land_Trooper</Company_Units>
  <Create_Team_Type>Land_Missing_Team</Create_Team_Type>
</GroundCompany>
<GroundCompany Name="Land_Empty_Company"><Company_Units/></GroundCompany>
<GroundVehicle Name="Mod_Siege_Tank"><MovementClass>ModHover</MovementClass><LandBehavior>HOVER_LOCOMOTOR</LandBehavior>
  <OccupationStyle> 1X1 </OccupationStyle>
  <Land_Model_Name>test_frigate</Land_Model_Name><Max_Speed>1</Max_Speed><Max_Rate_Of_Turn>2</Max_Rate_Of_Turn>
  <Walk_Animation_Speed>0.3</Walk_Animation_Speed><Crouch_Animation_Speed>0.4</Crouch_Animation_Speed>
  <Rotation_Animation_Speed>0.5</Rotation_Animation_Speed><Max_Rate_Of_Roll>2</Max_Rate_Of_Roll><Bank_Turn_Angle>35</Bank_Turn_Angle>
  <Custom_Hard_XExtent>-0.4</Custom_Hard_XExtent><Custom_Hard_YExtent>-0.4</Custom_Hard_YExtent>
  <Min_Speed_Fraction_For_Turn> .25 </Min_Speed_Fraction_For_Turn><Close_Enough_Angle_For_Move_Start> 45 </Close_Enough_Angle_For_Move_Start>
  <UnitCollisionClass>Vehicle</UnitCollisionClass></GroundVehicle>
<GroundCompany Name="Mod_Siege_Tank_Company"><Company_Units>Mod_Siege_Tank</Company_Units></GroundCompany>
<GroundVehicle Name="Mod_Bad_Grid"><Variant_Of_Existing_Type>Mod_Siege_Tank</Variant_Of_Existing_Type>
  <OccupationStyle>2x3</OccupationStyle></GroundVehicle>
<GroundCompany Name="Mod_Bad_Grid_Company"><Company_Units>Mod_Bad_Grid</Company_Units></GroundCompany>
<GroundVehicle Name="Mod_No_Grid"><Variant_Of_Existing_Type>Mod_Siege_Tank</Variant_Of_Existing_Type>
  <OccupationStyle>none</OccupationStyle></GroundVehicle>
<GroundVehicle Name="Mod_Wide_Grid"><Variant_Of_Existing_Type>Mod_No_Grid</Variant_Of_Existing_Type>
  <OccupationStyle>3x3</OccupationStyle></GroundVehicle>
<GroundVehicle Name="Mod_Air_Grid"><Variant_Of_Existing_Type>Mod_No_Grid</Variant_Of_Existing_Type>
  <LandBehavior>FLYING_LOCOMOTOR</LandBehavior></GroundVehicle>
<GroundCompany Name="Mod_No_Grid_Company"><Company_Units>Mod_No_Grid, Mod_Wide_Grid, Mod_No_Grid</Company_Units>
  <Max_Squad_Size>1</Max_Squad_Size></GroundCompany>
<GroundCompany Name="Mod_Air_Grid_Company"><Company_Units>Mod_Air_Grid</Company_Units></GroundCompany>
<GroundInfantry Name="Mod_Grid_Trooper"><Variant_Of_Existing_Type>Land_Trooper</Variant_Of_Existing_Type>
  <OccupationStyle>1x1</OccupationStyle></GroundInfantry>
<GroundCompany Name="Mod_Generic_Grid_Company"><Company_Units>Land_Trooper, Mod_Grid_Trooper</Company_Units></GroundCompany>
<GroundInfantry Name="Mod_Model_Guard"><MovementClass>Infantry</MovementClass><LandBehavior>IDLE, LAND_TEAM_INFANTRY_LOCOMOTOR</LandBehavior>
  <Land_Model_Name>test_frigate</Land_Model_Name><Max_Speed>0.0</Max_Speed><Max_Rate_Of_Turn>0.0</Max_Rate_Of_Turn>
  <Scale_Factor></Scale_Factor><Custom_Soft_Footprint_Radius>0</Custom_Soft_Footprint_Radius>
  <OverrideAcceleration>1,5</OverrideAcceleration><UnitCollisionClass>Infantry</UnitCollisionClass></GroundInfantry>
<GroundInfantry Name="Mod_Blank_Flags"><Variant_Of_Existing_Type>Land_Trooper</Variant_Of_Existing_Type>
  <Create_Team></Create_Team><Walk_Transition/><Has_Pre_Turn_Anim>TBD</Has_Pre_Turn_Anim><Is_Named_Hero> </Is_Named_Hero></GroundInfantry>
<GroundCompany Name="Mod_Blank_Flags_Company"><Company_Units>Mod_Blank_Flags</Company_Units>
  <Create_Team_Type>Land_Trooper_Team</Create_Team_Type></GroundCompany>
<GroundCompany Name="Land_TBD_Company"><Company_Units>TBD</Company_Units></GroundCompany>
<GroundCompany Name="Mod_Model_Guard_Company"><Company_Units>Mod_Model_Guard</Company_Units><Max_Squad_Size>-1</Max_Squad_Size></GroundCompany>
<GroundCompany Name="Land_Whitespace_Company"><Company_Units>
  </Company_Units></GroundCompany>
)xml";
}

// WLPA-73: every engine class name, a case/padding variant, an absent tag and an unknown name.
const std::array<std::string_view, 11> class_authored{"None", "Landing Transport", " Build Pad ", "Low Obstacle",
    "Medium Obstacle", "High Obstacle", "infantry", "BIKE", "Vehicle", "Large Vehicle", "Giant Vehicle"};

std::string class_xml() {
    std::string members, xml;
    for (std::size_t i = 0; i < class_authored.size(); ++i) {
        const auto id = "Land_Class_" + std::to_string(i);
        xml += "<GroundVehicle Name=\"" + id + "\"><MovementClass>Walker</MovementClass><LandBehavior>WALKER_LOCOMOTOR</LandBehavior>"
            "<UnitCollisionClass>" + std::string(class_authored[i]) + "</UnitCollisionClass></GroundVehicle>\n";
        members += (i == 0 ? "" : ", ") + id;
    }
    xml += "<GroundVehicle Name=\"Land_Class_Absent\"><MovementClass>Walker</MovementClass><LandBehavior>WALKER_LOCOMOTOR</LandBehavior></GroundVehicle>\n";
    xml += "<GroundInfantry Name=\"Land_Class_Bad\"><Variant_Of_Existing_Type>Land_Trooper</Variant_Of_Existing_Type>"
        "<UnitCollisionClass>Mod Foot</UnitCollisionClass></GroundInfantry>\n";
    xml += "<GroundCompany Name=\"Land_Class_Company\"><Company_Units>" + members + ", Land_Class_Absent</Company_Units></GroundCompany>\n";
    xml += "<GroundCompany Name=\"Land_Bad_Class_Company\"><Company_Units>Land_Class_Bad</Company_Units></GroundCompany>\n";
    return xml;
}

const std::vector<std::string> land_types{"Land_Infantry_Company", "Land_Walker_Company", "Land_Single_Company",
    "Land_Direct_Company", "Land_Hero_Company", "Land_Generic_Team_Company", "Land_Unsized_Company", "Land_Mod_Company",
    "Land_Bad_Size_Company", "Land_Fractional_Size_Company", "Land_Bad_Member_Company", "Land_Bad_Team_Company",
    "Land_Empty_Company", "Land_Whitespace_Company", "Land_Class_Company", "Land_Bad_Class_Company",
    "Mod_Bad_Grid_Company", "Mod_No_Grid_Company", "Mod_Air_Grid_Company", "Mod_Generic_Grid_Company", "Mod_Siege_Tank_Company", "Mod_Model_Guard_Company", "Mod_Blank_Flags_Company", "Land_TBD_Company"};

Loaded load_types(const std::filesystem::path& root, const BattleDomain domain, std::vector<std::string> types,
    std::vector<std::string> obstacles = {"Mod_Static", "Mod_Proxy_Static", "Mod_Bad_Static"},
    eawr::data::Catalog* loaded_catalog = nullptr) {
    Loaded result;
    const std::array mounts{eawr::vfs::MountSpec{"base", root, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "L2a: fixture mounts");
    if (!mounted) return result;
    auto catalog = eawr::data::load_catalog(mounted.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(catalog), "L2a: fixture catalog loads");
    if (!catalog) return result;
    auto assets = models(-40.0F);
    eawr::assets::Mesh geometry;
    geometry.collidable = true; geometry.bone = 0;
    geometry.bounds_min = {4, -8, 10}; geometry.bounds_max = {10, 2, 24};
    eawr::assets::Submesh surface;
    for (const auto point : std::array<eawr::assets::Vec3f, 3>{{{4, -8, 10}, {10, -8, 10}, {4, 2, 10}}}) {
        eawr::assets::Vertex vertex; vertex.position = point; surface.vertices.push_back(vertex);
    }
    surface.indices = {0, 1, 2}; geometry.submeshes.push_back(surface);
    assets.at("data/art/models/test_frigate.alo").meshes.push_back(geometry);
    eawr::units::LoadInput input;
    input.catalog = &catalog.value().catalog;
    input.domain = domain;
    input.filesystem = &mounted.value();
    input.model = [&](const std::string_view path) -> const eawr::assets::Model* {
        const auto found = assets.find(std::string(path));
        return found == assets.end() ? nullptr : &found->second;
    };
    input.types = std::move(types);
    if (domain == BattleDomain::land) input.obstacles = std::move(obstacles);
    auto tables = eawr::units::load_unit_tables(input);
    expect(static_cast<bool>(tables), "L2a: fixture tables load");
    if (tables) result.tables = std::move(tables).value();
    if (loaded_catalog) *loaded_catalog = std::move(catalog.value().catalog);
    return result;
}

// LS shoot PR 1: a stock-shaped land fixture. An infantry and a tank with the weapon, health, armor, targeting, collision
// and death rows land objects author on themselves, one blaster projectile, a tank variant that only changes tags, and a
// damageable static.
std::string combat_xml() {
    return R"xml(
<Projectile Name="Shoot_Proj_Blaster">
  <Max_Speed>11</Max_Speed><Projectile_Category>Laser</Projectile_Category>
  <Projectile_Max_Flight_Distance>400</Projectile_Max_Flight_Distance>
  <Projectile_Damage>2.0</Projectile_Damage><Damage_Type>Damage_Blaster</Damage_Type>
  <Projectile_Does_Shield_Damage>No</Projectile_Does_Shield_Damage>
  <Projectile_Does_Hitpoint_Damage>Yes</Projectile_Does_Hitpoint_Damage>
</Projectile>
<Projectile Name="Shoot_Proj_Rocket">
  <Max_Speed>7</Max_Speed><Projectile_Category>Laser</Projectile_Category>
  <Projectile_Max_Flight_Distance>500</Projectile_Max_Flight_Distance>
  <Projectile_Damage>5.0</Projectile_Damage><Damage_Type>Damage_Blaster</Damage_Type>
</Projectile>
<Container Name="Shoot_Team"><LandBehavior>LAND_TEAM_CONTAINER_LOCOMOTOR</LandBehavior><Max_Speed>.8</Max_Speed></Container>
<GroundInfantry Name="Shoot_Trooper">
  <Create_Team>Yes</Create_Team><Create_Team_Type>Shoot_Team</Create_Team_Type>
  <MovementClass>Infantry</MovementClass>
  <LandBehavior>IDLE, LAND_TEAM_INFANTRY_LOCOMOTOR, WEAPON</LandBehavior>
  <Max_Speed>1</Max_Speed><Max_Rate_Of_Turn>12</Max_Rate_Of_Turn><Scale_Factor>2</Scale_Factor>
  <Custom_Soft_Footprint_Radius>3</Custom_Soft_Footprint_Radius>
  <Custom_Hard_XExtent>2</Custom_Hard_XExtent><Custom_Hard_YExtent>4</Custom_Hard_YExtent>
  <UnitCollisionClass>Infantry</UnitCollisionClass>
  <Land_Model_Name>test_frigate</Land_Model_Name>
  <Tactical_Health>48</Tactical_Health><Shield_Points>0</Shield_Points>
  <Armor_Type>Armor_Infantry</Armor_Type><Damage_Type>Damage_Blaster</Damage_Type>
  <CategoryMask>Fighter</CategoryMask><Targeting_Priority_Set>Frigate</Targeting_Priority_Set>
  <Targeting_Max_Attack_Distance>150</Targeting_Max_Attack_Distance>
  <Targeting_Stickiness_Time_Threshold>2</Targeting_Stickiness_Time_Threshold>
  <Idle_Chase_Range>200</Idle_Chase_Range><Guard_Chase_Range>250</Guard_Chase_Range>
  <Attack_Move_Response_Range>300</Attack_Move_Response_Range>
  <Ranged_Target_Z_Adjust>3</Ranged_Target_Z_Adjust>
  <Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <Collidable_By_Projectile_Dead>Yes</Collidable_By_Projectile_Dead>
  <Projectile_Types>Shoot_Proj_Blaster</Projectile_Types><Projectile_Damage>3.0</Projectile_Damage>
  <Projectile_Fire_Recharge_Seconds>1.5</Projectile_Fire_Recharge_Seconds>
  <Projectile_Fire_Pulse_Count>2</Projectile_Fire_Pulse_Count>
  <Projectile_Fire_Pulse_Delay_Seconds>.2</Projectile_Fire_Pulse_Delay_Seconds>
  <Targeting_Fire_Inaccuracy> Fighter, 4.0 </Targeting_Fire_Inaccuracy>
  <Death_Clone>Damage_Blaster, Shoot_Trooper_Death</Death_Clone>
  <Death_Fade_Time>3</Death_Fade_Time><Death_Persistence_Duration>5</Death_Persistence_Duration>
  <Uses_Multiple_Locomotors>Yes</Uses_Multiple_Locomotors>
  <Primary_Locomotor_Name>WALK_LOCOMOTOR</Primary_Locomotor_Name><Secondary_Locomotor_Name>JETPACK_LOCOMOTOR</Secondary_Locomotor_Name>
  <Hover_Offset>16.0</Hover_Offset><Max_Lift> .6 </Max_Lift><Alternate_Max_Speed> 2.5 </Alternate_Max_Speed><Alternate_Max_Rate_Of_Turn> 6.0 </Alternate_Max_Rate_Of_Turn>
  <Unit_Abilities_Data SubObjectList="Yes">
    <Unit_Ability><Type>JET_PACK</Type><Recharge_Seconds>45</Recharge_Seconds><Effective_Radius> 150.0 </Effective_Radius></Unit_Ability>
    <Unit_Ability>
      <Type>STIM_PACK</Type><Expiration_Seconds>8</Expiration_Seconds><Recharge_Seconds>40</Recharge_Seconds>
      <Damage_Percent_When_Activated>0.3</Damage_Percent_When_Activated>
      <Mod_Multiplier>SPEED_MULTIPLIER, 2.0</Mod_Multiplier><Mod_Multiplier>WEAPON_DELAY_MULTIPLIER, 0.5</Mod_Multiplier>
    </Unit_Ability>
    <Unit_Ability><Type>SPRINT</Type><Expiration_Seconds>8</Expiration_Seconds><Recharge_Seconds>40</Recharge_Seconds></Unit_Ability>
    <Unit_Ability><Type>STEALTH</Type><Expiration_Seconds>6</Expiration_Seconds>
      <GUI_Activated_Ability_Name>Hide</GUI_Activated_Ability_Name></Unit_Ability>
    <Unit_Ability><Type>FORCE_CLOAK</Type><Expiration_Seconds>7</Expiration_Seconds>
      <GUI_Activated_Ability_Name>Vanish</GUI_Activated_Ability_Name></Unit_Ability>
  </Unit_Abilities_Data>
  <Abilities SubObjectList="Yes">
    <Stealth_Ability Name="Hide"><Activation_Style>User_Input</Activation_Style>
      <Stealth_Transition_Time>0.25</Stealth_Transition_Time></Stealth_Ability>
    <Force_Cloak_Ability Name="Vanish"><Activation_Style>User_Input</Activation_Style>
      <Force_Cloak_Transition_In_Secs>0.5</Force_Cloak_Transition_In_Secs></Force_Cloak_Ability>
  </Abilities>
</GroundInfantry>
<GroundVehicle Name="Shoot_Tank">
  <MovementClass>ModHover</MovementClass><LandBehavior>HOVER_LOCOMOTOR</LandBehavior>
  <Max_Speed>.9</Max_Speed><Max_Rate_Of_Turn>12</Max_Rate_Of_Turn><Scale_Factor>2</Scale_Factor>
  <Custom_Soft_Footprint_Radius>5</Custom_Soft_Footprint_Radius>
  <Custom_Hard_XExtent>6</Custom_Hard_XExtent><Custom_Hard_YExtent>8</Custom_Hard_YExtent>
  <UnitCollisionClass>Vehicle</UnitCollisionClass>
  <Land_Model_Name>test_frigate</Land_Model_Name>
  <Tactical_Health>100</Tactical_Health><Armor_Type>Armor_Tank</Armor_Type><Damage_Type>Damage_Blaster</Damage_Type>
  <CategoryMask>Corvette</CategoryMask><Targeting_Priority_Set>Frigate</Targeting_Priority_Set>
  <Targeting_Max_Attack_Distance>200</Targeting_Max_Attack_Distance>
  <Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <Projectile_Types>Shoot_Proj_Blaster</Projectile_Types>
  <Projectile_Fire_Recharge_Seconds>2</Projectile_Fire_Recharge_Seconds>
  <Projectile_Fire_Pulse_Count>4</Projectile_Fire_Pulse_Count>
  <Projectile_Fire_Pulse_Delay_Seconds>.2</Projectile_Fire_Pulse_Delay_Seconds>
</GroundVehicle>
<GroundVehicle Name="Shoot_Tank_Mod"><Variant_Of_Existing_Type>Shoot_Tank</Variant_Of_Existing_Type>
  <Tactical_Health>150</Tactical_Health><Projectile_Damage>6.0</Projectile_Damage>
  <Targeting_Max_Attack_Distance>250</Targeting_Max_Attack_Distance>
</GroundVehicle>
<Props_Generic Name="Shoot_Wall"><LandBehavior>LAND_OBSTACLE, DISABLE_FORCE_ABILITIES</LandBehavior>
  <Disable_Force_Abilities_Range>150</Disable_Force_Abilities_Range>
  <Land_Model_Name>test_frigate</Land_Model_Name><Scale_Factor>1</Scale_Factor>
  <Tactical_Health>500</Tactical_Health><Armor_Type>Armor_Tank</Armor_Type>
  <Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
</Props_Generic>
<Props_Generic Name="Shoot_Rocket_Gun"><LandBehavior>LAND_OBSTACLE</LandBehavior>
  <Land_Model_Name>test_frigate</Land_Model_Name><Scale_Factor>1</Scale_Factor>
  <Tactical_Health>80</Tactical_Health><Armor_Type>Armor_Tank</Armor_Type><Damage_Type>Damage_Blaster</Damage_Type>
  <Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <Targeting_Max_Attack_Distance>120</Targeting_Max_Attack_Distance>
  <Projectile_Types>Shoot_Proj_Blaster, Shoot_Proj_Rocket</Projectile_Types>
  <Projectile_Fire_Recharge_Seconds>2</Projectile_Fire_Recharge_Seconds>
  <Projectile_Fire_Pulse_Count>1</Projectile_Fire_Pulse_Count>
  <Projectile_Fire_Pulse_Delay_Seconds>.2</Projectile_Fire_Pulse_Delay_Seconds>
  <Fire_Weapon_When_In_Rocket_Attack_Mode>No</Fire_Weapon_When_In_Rocket_Attack_Mode>
  <Unit_Abilities_Data SubObjectList="Yes">
    <Unit_Ability><Type>BARRAGE</Type><Expiration_Seconds>3</Expiration_Seconds>
      <Projectile_Types_Override>Shoot_Proj_Rocket</Projectile_Types_Override>
      <Targeting_Fire_Inaccuracy_Fixed_Radius_Override>4</Targeting_Fire_Inaccuracy_Fixed_Radius_Override>
    </Unit_Ability>
    <Unit_Ability><Type>SHIELD_FLARE</Type><Recharge_Seconds>9</Recharge_Seconds>
      <GUI_Activated_Ability_Name>Shoot_Pulse</GUI_Activated_Ability_Name></Unit_Ability>
  </Unit_Abilities_Data>
  <Abilities SubObjectList="Yes">
    <Shield_Flare_Ability Name="Shoot_Pulse"><Activation_Style>User_Input</Activation_Style>
      <Charge_Up_Seconds>0.5</Charge_Up_Seconds><Damage_Radius>42</Damage_Radius>
      <Owner_Particle_Effect>Shoot_Bubble</Owner_Particle_Effect><Owner_Particle_Bone_Name>Core, Hull</Owner_Particle_Bone_Name>
      <Owner_Light_Effect_Type>Color_Flash</Owner_Light_Effect_Type><Owner_Light_Effect_Color>0, 0.5, 0.25</Owner_Light_Effect_Color>
      <Owner_Light_Effect_Duration>1.5</Owner_Light_Effect_Duration><Owner_Light_Effect_Pulse_Count />
      <SFXEvent_Activate>Shoot_Hum</SFXEvent_Activate>
      <Max_Damage_Per_Victim>6</Max_Damage_Per_Victim></Shield_Flare_Ability>
    <Permanent_Weapon_Swap_Ability Name="Shoot_Swap">
      <Activation_Style>Ground_Automatic</Activation_Style><Weapon_Index>1</Weapon_Index>
      <Initially_Enabled>Yes</Initially_Enabled>
    </Permanent_Weapon_Swap_Ability>
  </Abilities>
</Props_Generic>
<MiscObject Name="Dummy_Barrage_Target"><LandBehavior>MARKER</LandBehavior>
  <Ranged_Target_Z_Adjust>4</Ranged_Target_Z_Adjust>
</MiscObject>
<Props_Generic Name="Shoot_Bad_Swap_Gun"><LandBehavior>LAND_OBSTACLE</LandBehavior>
  <Land_Model_Name>test_frigate</Land_Model_Name><Scale_Factor>1</Scale_Factor>
  <Tactical_Health>80</Tactical_Health><Armor_Type>Armor_Tank</Armor_Type><Damage_Type>Damage_Blaster</Damage_Type>
  <Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <Targeting_Max_Attack_Distance>120</Targeting_Max_Attack_Distance>
  <Projectile_Types>Shoot_Proj_Blaster</Projectile_Types>
  <Projectile_Fire_Recharge_Seconds>2</Projectile_Fire_Recharge_Seconds>
  <Projectile_Fire_Pulse_Count>1</Projectile_Fire_Pulse_Count>
  <Projectile_Fire_Pulse_Delay_Seconds>.2</Projectile_Fire_Pulse_Delay_Seconds>
  <Unit_Abilities_Data SubObjectList="Yes">
    <Unit_Ability><Type>MAXIMUM_FIREPOWER</Type><Expiration_Seconds>1</Expiration_Seconds>
      <Mod_Multiplier>WEAPON_DELAY_MULTIPLIER, 0</Mod_Multiplier>
      <GUI_Activated_Ability_Name>Shoot_Focus</GUI_Activated_Ability_Name>
      <Projectile_Types_Override>Shoot_Proj_Rocket</Projectile_Types_Override></Unit_Ability>
    <Unit_Ability><Type>BARRAGE</Type><Expiration_Seconds>3</Expiration_Seconds>
      <Projectile_Types_Override>Shoot_Proj_Blaster</Projectile_Types_Override></Unit_Ability>
  </Unit_Abilities_Data>
  <Abilities SubObjectList="Yes">
    <Maximum_Firepower_Attack_Ability Name="Shoot_Focus"><Activation_Style>User_Input</Activation_Style>
      <Applicable_Unit_Types>Shoot_Trooper</Applicable_Unit_Types></Maximum_Firepower_Attack_Ability>
    <Permanent_Weapon_Swap_Ability Name="Shoot_Bad_Swap"><Activation_Style>Ground_Automatic</Activation_Style>
      <Weapon_Index>1</Weapon_Index></Permanent_Weapon_Swap_Ability>
  </Abilities>
</Props_Generic>
<GroundCompany Name="Shoot_Infantry_Company">
  <Company_Units>Shoot_Trooper, Shoot_Trooper</Company_Units>
  <Max_Squad_Size>2</Max_Squad_Size><Create_Team_Type>Shoot_Team</Create_Team_Type>
</GroundCompany>
<GroundCompany Name="Shoot_Armor_Company">
  <Company_Units>Shoot_Tank, Shoot_Tank_Mod</Company_Units><Max_Squad_Size>1</Max_Squad_Size>
</GroundCompany>
)xml";
}

const eawr::sim::tactical::DurabilityProfile* durability_row(const eawr::sim::tactical::DurabilityTable& table, const std::string_view id) {
    const auto type = eawr::assets::object_type_crc(id);
    for (const auto& row : table.profiles)
        if (row.type_id == type) return &row;
    return nullptr;
}

// Replaces `from` by `to` in one fixture file.
void respell_file(const std::filesystem::path& path, const std::string& from, const std::string& to) {
    std::string text;
    {
        std::ifstream input(path, std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    }
    for (auto at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) text.replace(at, from.size(), to);
    write(path, text);
}

// AB-73, WLAB-82: the brace of Awakening of the Rebellion as a mod fixture: a LURE that lists no type, with speed and
// weapon-delay penalties and its own Armor_Type. The row loads in both domains, its armor resolves like the object's own,
// and only the ability rows that author an armor type move the content identity.
std::string brace_xml(const std::string_view armor) {
    return R"xml(<Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability>
      <Type>LURE</Type><Effective_Radius>1</Effective_Radius><Target_Types/>
      <Recharge_Seconds>60</Recharge_Seconds><Expiration_Seconds>20</Expiration_Seconds>
      <Is_Pulsing>Yes</Is_Pulsing><Armor_Type>)xml" + std::string(armor) + R"xml(</Armor_Type>
      <Pulse_Frequency_Secs>0.5</Pulse_Frequency_Secs><Max_Number_Of_Pulses>40</Max_Number_Of_Pulses>
      <Mod_Multiplier>SPEED_MULTIPLIER, 0.25f</Mod_Multiplier><Mod_Multiplier>WEAPON_DELAY_MULTIPLIER, 4.0f</Mod_Multiplier>
      <Supports_Autofire>True</Supports_Autofire>
    </Unit_Ability></Unit_Abilities_Data>)xml";
}

void ability_armor_rows() {
    namespace tactical = eawr::sim::tactical;
    const auto space = [&](const std::string_view armor) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const auto begin = xml.find("<Unit_Abilities_Data");
        const auto end = xml.find("</Unit_Abilities_Data>", begin) + std::string_view{"</Unit_Abilities_Data>"}.size();
        if (!armor.empty()) xml.replace(begin, end - begin, brace_xml(armor));
        write_fixture(tree.root, xml);
        respell_file(tree.root / "XML" / "GameConstants.xml", "</GameConstants>",
            "<Damage_To_Armor_Mod> Damage_Turbolaser, Armor_Brace, 0.25 </Damage_To_Armor_Mod></GameConstants>");
        return load_types(tree.root, BattleDomain::space, {"Skirmish_Test_Base", "Test_Frigate"});
    };
    const auto braced = space(" Armor_Brace ");
    if (!braced.tables) return;
    const auto& tables = *braced.tables;
    const auto* frigate = tables.find("Test_Frigate");
    expect(frigate && frigate->abilities.size() == 1 && frigate->abilities[0].armor_type == "Armor_Brace",
        "AB-73: a unit ability's Armor_Type is read");
    const auto types = eawr::units::damage_type_index(tables);
    const auto built = eawr::units::ability_table(tables);
    const auto* profile = built ? built.value().find(eawr::assets::object_type_crc("Test_Frigate")) : nullptr;
    const auto lure = profile ? tactical::ability_slot(*profile, tactical::AbilityKind::lure) : std::nullopt;
    expect(lure && !profile->abilities[*lure].lure && profile->abilities[*lure].armor_type == types.armor("Armor_Brace")
            && profile->abilities[*lure].modifiers.speed == Fixed::from_decimal("0.25").value(),
        "AB-73, WLU-01: the space brace loads with no pulse data, its penalties and its armor type");
    const auto health = eawr::units::durability_table(tables);
    const auto* body = health ? health.value().find(eawr::assets::object_type_crc("Test_Frigate")) : nullptr;
    if (lure && body && health.value().damage) {
        const auto& rules = *health.value().damage;
        const auto turbolaser = types.damage("Damage_Turbolaser");
        auto state = tactical::initial_abilities(*profile);
        state.slots[*lure].active = true;
        const auto armor = tactical::ability_armor_type(*profile, state);
        expect(armor && tactical::armor_multiplier(rules, turbolaser, *armor) == Fixed::from_decimal("0.25").value()
                && tactical::armor_multiplier(rules, turbolaser, body->armor_type) == Fixed::from_decimal("0.5").value(),
            "AB-73: the active brace meets the turbolaser with its own armor row instead of the frigate's");
    }
    // #12595: names match without case, so any spelling of Armor_Default is none.
    for (const std::string_view authored : {"Armor_Default", "armor_default", "ARMOR_DEFAULT", "Armor_Nowhere"}) {
        const bool none = authored != "Armor_Nowhere";
        const auto other = space(authored);
        std::optional<tactical::AbilityTable> table;
        if (other.tables) if (auto made = eawr::units::ability_table(*other.tables)) table = std::move(made).value();
        const auto* row = table ? table->find(eawr::assets::object_type_crc("Test_Frigate")) : nullptr;
        bool kept = row && row->abilities.size() == 1;
        if (kept && none) kept = !row->abilities[0].armor_type;
        else if (kept) {
            const auto armor = row->abilities[0].armor_type;
            const auto rules = eawr::units::durability_table(*other.tables);
            kept = armor && rules && rules.value().damage
                && tactical::armor_multiplier(*rules.value().damage,
                       eawr::units::damage_type_index(*other.tables).damage("Damage_Turbolaser"), *armor)
                    == Fixed::from_decimal("1").value();
        }
        expect(kept,
            "AB-73: Armor_Default in any case changes nothing; an armor type without a row multiplies by 1: "
                + std::string(authored));
    }
    auto changed = tables;
    const_cast<eawr::units::UnitType*>(changed.find("Test_Frigate"))->abilities[0].armor_type = "Armor_Test";
    expect(eawr::units::content_identity(changed) != eawr::units::content_identity(tables),
        "AB-73: the ability's armor type is part of the content identity");

    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    auto combat = combat_xml();
    const std::string tank = R"(<GroundVehicle Name="Shoot_Tank">)";
    combat.replace(combat.find(tank), tank.size(), tank + brace_xml("Armor_Tank_Brace"));
    xml.insert(xml.rfind("</Objects>"), combat);
    write_fixture(tree.root, xml);
    write(tree.root / "XML" / "MovementClassTypeDefs.xml",
        "<MovementClassType><Infantry>Clear | ModSurface</Infantry><ModHover>Clear | Water</ModHover></MovementClassType>");
    const auto constants = tree.root / "XML" / "GameConstants.xml";
    respell_file(constants, "Object_Max_Speed_Multiplier_Space", "Object_Max_Speed_Multiplier_Land");
    respell_file(constants, "Object_Max_Health_Multiplier_Space", "Object_Max_Health_Multiplier_Land");
    respell_file(constants, "</GameConstants>",
        "<Damage_To_Armor_Mod> Damage_Blaster, Armor_Tank_Brace, 0.5 </Damage_To_Armor_Mod></GameConstants>");
    const auto land = load_types(tree.root, BattleDomain::land, {"Shoot_Infantry_Company", "Shoot_Armor_Company"},
        {"Shoot_Wall", "Shoot_Rocket_Gun", "Shoot_Bad_Swap_Gun"});
    if (!land.tables) return;
    const auto land_types = eawr::units::damage_type_index(*land.tables);
    std::vector<eawr::core::Diagnostic> notes;
    const auto land_built = eawr::units::land_ability_table(*land.tables, eawr::units::ContentErrors::strict, &notes);
    const auto* held = land_built ? land_built.value().find(eawr::assets::object_type_crc("Shoot_Tank")) : nullptr;
    const auto land_lure = held ? tactical::ability_slot(*held, tactical::AbilityKind::lure) : std::nullopt;
    expect(land_lure && !held->abilities[*land_lure].lure
            && held->abilities[*land_lure].armor_type == land_types.armor("Armor_Tank_Brace")
            && land_types.armor("Armor_Tank_Brace") != tactical::no_type_index,
        "WLAB-82: the land brace loads with its armor type");
    const auto land_health = eawr::units::durability_table(*land.tables);
    expect(land_lure && land_health && land_health.value().damage
            && tactical::armor_multiplier(*land_health.value().damage, land_types.damage("Damage_Blaster"),
                   *held->abilities[*land_lure].armor_type) == Fixed::from_decimal("0.5").value(),
        "WLAB-82: the land brace's armor row is in the land damage rules");
}

void land_clearance_rows() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), combat_xml() + R"xml(
<GroundVehicle Name="Mod_Fly"><Variant_Of_Existing_Type>Shoot_Tank</Variant_Of_Existing_Type>
  <LandBehavior>reveal, flying_locomotor</LandBehavior><Hover_Offset>17.5</Hover_Offset>
  <Hover_Height>31</Hover_Height></GroundVehicle>
<GroundVehicle Name="Mod_Float"><Variant_Of_Existing_Type>Mod_Fly</Variant_Of_Existing_Type>
  <LandBehavior>IDLE, WALK_LOCOMOTOR</LandBehavior>
  <Scale_Factor>0.5</Scale_Factor><Overall_Length>64</Overall_Length><Overall_Width>24</Overall_Width></GroundVehicle>
<GroundVehicle Name="Mod_Zero"><Variant_Of_Existing_Type>Mod_Float</Variant_Of_Existing_Type>
  <Hover_Height>0</Hover_Height></GroundVehicle>
<GroundVehicle Name="Mod_Jump"><Variant_Of_Existing_Type>Shoot_Tank</Variant_Of_Existing_Type>
  <LandBehavior>FLYING_LOCOMOTOR, WALK_LOCOMOTOR</LandBehavior><Hover_Offset>23</Hover_Offset>
  <Uses_Multiple_Locomotors>Yes</Uses_Multiple_Locomotors><Primary_Locomotor_Name>WALK_LOCOMOTOR</Primary_Locomotor_Name>
  <Secondary_Locomotor_Name>FLYING_LOCOMOTOR</Secondary_Locomotor_Name></GroundVehicle>
<GroundVehicle Name="Mod_Strike"><Variant_Of_Existing_Type>Mod_Fly</Variant_Of_Existing_Type>
  <LandBehavior>LANDBOMBER_LOCOMOTOR</LandBehavior></GroundVehicle>
<GroundCompany Name="Mod_Flight"><Company_Units>Mod_Fly, Mod_Float, Mod_Zero, Mod_Jump, Mod_Strike</Company_Units>
  <Max_Squad_Size>1</Max_Squad_Size></GroundCompany>
)xml");
    write_fixture(tree.root, xml);
    write(tree.root / "XML" / "MovementClassTypeDefs.xml", "<MovementClassType><ModHover>Clear | Water</ModHover></MovementClassType>");
    const auto constants = tree.root / "XML" / "GameConstants.xml";
    respell_file(constants, "Object_Max_Speed_Multiplier_Space", "Object_Max_Speed_Multiplier_Land");
    respell_file(constants, "Object_Max_Health_Multiplier_Space", "Object_Max_Health_Multiplier_Land");
    const std::vector<std::string> selected{"Mod_Flight"};
    auto loaded = load_types(tree.root, BattleDomain::land, selected, {});
    expect(loaded.tables && loaded.tables->land_companies.size() == 1, "the mixed land flight company loads");
    if (!loaded.tables || loaded.tables->land_companies.size() != 1) return;
    auto& tables = *loaded.tables;
    eawr::skirmish::LandContentInputs inputs;
    inputs.unverified_passability_bits = {{"Clear", 1}, {"Water", 16}};
    inputs.collision_class_order = {{"Vehicle", 9}};
    inputs.contacts = {100, 5, Fixed{}, Fixed{}};
    const auto bound = eawr::skirmish::build_land_bindings(tables, selected, inputs);
    expect(bound && bound.value().land.companies.size() == 1, "ordinary land clearance binds");
    if (!bound || bound.value().land.companies.size() != 1) return;
    const auto& rows = bound.value().land.companies.front().company.locomotion;
    expect(rows.size() == 5 && rows[0].clearance == Fixed::from_decimal("17.5").value()
        && !rows[0].clearance_from_water && rows[1].clearance == Fixed::from_integer(31).value()
        && rows[1].clearance_from_water && rows[2].clearance == Fixed{}
        && !rows[3].clearance && !rows[4].clearance,
        "ordinary locomotor selects inherited unscaled height, excluding secondary and strike flight");
    if (rows.size() != 5) return;
    expect(rows[1].overall_length == Fixed::from_integer(32).value() && rows[1].overall_width == Fixed::from_integer(12).value()
        && rows[2].overall_width == rows[1].overall_width && !rows[0].overall_width, "walk spans inherit and scale once");
    tables.land_companies.front().locomotion[2].clearance.reset();
    const auto absent = eawr::skirmish::build_land_bindings(tables, selected, inputs);
    expect(absent && absent.value().identity != bound.value().identity,
        "explicit zero and absent clearance both stay grounded but have distinct land identities");
    tables.land_movement_classes.front().passabilities = {"Clear"};
    const auto dry = eawr::skirmish::build_land_bindings(tables, selected, inputs);
    expect(dry && absent && dry.value().identity != absent.value().identity
        && !dry.value().land.companies.front().company.locomotion[1].clearance_from_water,
        "removing Water membership removes the walk water base without changing the locomotor");
}

void land_selection_rows() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), R"xml(
<GroundInfantry Name="Mod_Selectable_Member">
  <Behavior>SELECTABLE</Behavior><LandBehavior>LAND_TEAM_INFANTRY_LOCOMOTOR</LandBehavior>
  <Max_Speed>1</Max_Speed><Mouse_Collide_Override_Sphere_Radius>7</Mouse_Collide_Override_Sphere_Radius>
</GroundInfantry>
<GroundInfantry Name="Mod_Stationary_Member"><Variant_Of_Existing_Type>Mod_Selectable_Member</Variant_Of_Existing_Type>
  <Max_Speed>0</Max_Speed></GroundInfantry>
<GroundVehicle Name="Mod_Land_Selectable"><LandBehavior>SELECTABLE, HOVER_LOCOMOTOR</LandBehavior>
  <SpaceBehavior>DUMMY_TOOLTIP</SpaceBehavior><Max_Speed>2</Max_Speed></GroundVehicle>
<GroundVehicle Name="Mod_Unselectable"><Variant_Of_Existing_Type>Mod_Land_Selectable</Variant_Of_Existing_Type>
  <LandBehavior>HOVER_LOCOMOTOR</LandBehavior></GroundVehicle>
<GroundStructure Name="Mod_Selectable_Structure"><Behavior>SELECTABLE</Behavior></GroundStructure>
)xml");
    write_fixture(tree.root, xml);
    const auto loaded = load_types(tree.root, BattleDomain::land,
        {"Mod_Selectable_Member", "Mod_Stationary_Member", "Mod_Land_Selectable", "Mod_Unselectable", "Mod_Selectable_Structure"}, {});
    if (!loaded.tables) return;
    const auto& tables = *loaded.tables;
    const auto* member = tables.find("Mod_Selectable_Member");
    const auto* stationary = tables.find("Mod_Stationary_Member");
    const auto* vehicle = tables.find("Mod_Land_Selectable");
    const auto* unselectable = tables.find("Mod_Unselectable");
    const auto* structure = tables.find("Mod_Selectable_Structure");
    expect(member && stationary && vehicle && unselectable && structure, "land selection fixture types load");
    if (!member || !stationary || !vehicle || !unselectable || !structure) return;
    expect(member->selectable && member->mouse_sensitive && member->bar_admitted && member->locomotion
        && member->movement.max_speed == Fixed::from_integer(1).value()
        && member->mouse_collide_sphere_radius == Fixed::from_integer(7).value(),
        "WSU-10/13/21: land members publish shared SELECTABLE, locomotor, speed and pick sphere");
    expect(stationary->selectable && stationary->mouse_sensitive && stationary->locomotion
        && stationary->movement.max_speed == Fixed{}, "WSU-21: inherited land selection is independent of zero speed");
    expect(vehicle->selectable && vehicle->mouse_sensitive && vehicle->locomotion,
        "land selection also reads LandBehavior");
    expect(!unselectable->selectable && !unselectable->mouse_sensitive && unselectable->locomotion,
        "a mod can remove land selection; SpaceBehavior never admits a land pick");
    expect(structure->selectable && structure->mouse_sensitive && !structure->locomotion,
        "WSU-21: land structures remain direct-click targets outside mobile box selection");
}

void land_surface_rows() {
    using State = eawr::sim::tactical::LandSurfaceState;
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), R"xml(
<GroundInfantry Name="Surface_Base">
  <LandBehavior>REVEAL, surface_fx</LandBehavior><SurfaceFX_Name>Foot, Mod_A, Other</SurfaceFX_Name>
</GroundInfantry>
<GroundInfantry Name="Surface_Child"><Variant_Of_Existing_Type>Surface_Base</Variant_Of_Existing_Type>
  <SurfaceFX_Name>TBD</SurfaceFX_Name></GroundInfantry>
<GroundInfantry Name="Surface_Override"><Variant_Of_Existing_Type>Surface_Child</Variant_Of_Existing_Type>
  <LandBehavior>IDLE</LandBehavior><SpaceBehavior>SURFACE_FX</SpaceBehavior>
  <SurfaceFX_Name>Other</SurfaceFX_Name></GroundInfantry>
<GroundVehicle Name="Surface_Absent"><Behavior>SURFACE_FX</Behavior></GroundVehicle>
<GroundCompany Name="Surface_Direct"><LandBehavior>WALKER_LOCOMOTOR, SURFACE_FX</LandBehavior>
  <MovementClass>Walker</MovementClass><SurfaceFX_Name>Unknown</SurfaceFX_Name></GroundCompany>
<Props_Generic Name="Surface_Static"><SurfaceFX_Name> , </SurfaceFX_Name></Props_Generic>
)xml");
    write_fixture(tree.root, xml);
    const std::vector<std::string> types{"Surface_Child", "Surface_Override", "Surface_Absent", "Surface_Direct"};
    const auto without = load_types(tree.root, BattleDomain::land, types, {"Surface_Static"});
    const auto space_without = load_types(tree.root, BattleDomain::space, types);
    write(tree.root / "XML" / "Enum" / "SurfaceFXTriggerType.xml", R"xml(<EnumDefinition>
  <MOD_A>0</MOD_A><OTHER>0x55</OTHER><Foot>3</Foot><Duplicate>7</Duplicate><Bad>abc</Bad>
  <Alias>8</Alias><Collision>8</Collision><Repeat>1</Repeat><REPEAT>2</REPEAT>
</EnumDefinition>)xml");
    write(tree.root / "XML" / "SurfaceFX.xml", R"xml(<SurfaceEffects>
  <SurfaceFX name="mod_a">
    <Surface_Settings Name=" GOOD_ground "><Defense_Mod>0</Defense_Mod><Damage_Mod>1.75f</Damage_Mod>
      <Speed_Mod>5</Speed_Mod></Surface_Settings>
    <Surface_Settings Name="High_Ground"><Fire_Range_Mod>-.125</Fire_Range_Mod></Surface_Settings>
    <Surface_Settings Name="Water"><Speed_Mod>-.375</Speed_Mod></Surface_Settings>
    <Surface_Settings Name="Slow_Ground"><Speed_Mod>2</Speed_Mod></Surface_Settings>
    <Surface_Settings Name="Mud"><Speed_Mod>-.875</Speed_Mod></Surface_Settings>
    <Surface_Settings Name="Damage_Ground"><Terrain_Damage>6.25</Terrain_Damage>
      <Terrain_Damage_Delay>0</Terrain_Damage_Delay></Surface_Settings>
    <Surface_Settings Name="Lava"><Terrain_Damage>0</Terrain_Damage>
      <Terrain_Damage_Delay>.375</Terrain_Damage_Delay></Surface_Settings>
  </SurfaceFX>
  <SurfaceFX Name="Other">
    <Surface_Settings Name="HIGH_GROUND"><Fire_Range_Mod>oops</Fire_Range_Mod>
      <FOW_Reveal_Range_Mod>0</FOW_Reveal_Range_Mod><fow_reveal_range_mod>1</fow_reveal_range_mod></Surface_Settings>
    <Surface_Settings Name="water"><Speed_Mod>1</Speed_Mod></Surface_Settings>
    <Surface_Settings Name="WATER"><Speed_Mod>2</Speed_Mod></Surface_Settings>
    <Surface_Settings Name="Lava"><Terrain_Damage>9</Terrain_Damage><Terrain_Damage_Delay>TBD</Terrain_Damage_Delay></Surface_Settings>
  </SurfaceFX>
  <SurfaceFX Name="Duplicate"/><SurfaceFX Name="DUPLICATE"/>
  <SurfaceFX Name="Orphan"><Surface_Settings Name="water"><Speed_Mod>1</Speed_Mod></Surface_Settings></SurfaceFX>
</SurfaceEffects>)xml");
    const auto loaded = load_types(tree.root, BattleDomain::land, types, {"Surface_Static"});
    if (!loaded.tables || !without.tables) return;
    const auto& tables = *loaded.tables;
    const auto* child = tables.land_surface_selector("SURFACE_CHILD");
    const auto* replacement = tables.land_surface_selector("Surface_Override");
    const auto* absent = tables.land_surface_selector("Surface_Absent");
    const auto* direct = tables.land_surface_selector("Surface_Direct");
    const auto* placed = tables.land_surface_selector("Surface_Static");
    expect(child && child->surface_fx && child->state == State::authored
        && child->names == std::vector<std::string>{"Foot", "Mod_A", "Other"},
        "LC-16: a placeholder preserves the effective ordered profile list and land behaviour");
    expect(replacement && !replacement->surface_fx && replacement->names == std::vector<std::string>{"Other"}
        && absent && absent->surface_fx && absent->state == State::missing && absent->names.empty(),
        "WLEN-36: an override replaces the list, behaviour and profile presence are independent");
    expect(direct && direct->surface_fx && direct->names == std::vector<std::string>{"Unknown"}
        && placed && placed->state == State::malformed, "direct and placed selectors survive without a unit row");
    const auto* profile = tables.land_surface_profile("Mod_A");
    const auto* other = tables.land_surface_profile("other");
    expect(profile && profile->trigger == 0U && other && other->trigger == 85U, "mounted decimal and hex trigger ids");
    if (!profile || !other) return;
    const auto* good = profile->row(12).settings;
    const auto* high = profile->row(13).settings;
    expect(good && good->defense_mod.state == State::authored && good->defense_mod.value == Fixed{}
        && good->damage_mod.value == Fixed::from_decimal("1.75").value() && !good->speed_mod.value
        && high && high->fire_range_mod.value == Fixed::from_decimal("-.125").value()
        && high->fow_reveal_range_mod.state == State::missing, "LC-17/18: keep zero, signs, missing and surface scope");
    const auto* damage = profile->row(15).settings;
    const auto* lava = profile->row(8).settings;
    expect(damage && damage->terrain_damage.value == Fixed::from_decimal("6.25").value()
        && damage->terrain_damage_delay_seconds.value == Fixed{} && lava && lava->terrain_damage.value == Fixed{}
        && lava->terrain_damage_delay_seconds.value == Fixed::from_decimal(".375").value(),
        "LC-20: damage and delay stay independent, no implicit frames or positive floor");
    const auto one = Fixed::from_integer(1).value();
    eawr::sim::tactical::LandTerrainInput input;
    input.width = input.height = 2;
    input.spacing = one;
    input.heights = {Fixed{}, one, one, one};
    input.surfaces = {12, 14, 6, 99};
    input.passability.resize(4);
    input.water = eawr::sim::tactical::LandWaterPlane{one, 1};
    const auto field = eawr::sim::tactical::LandTerrain::build(std::move(input));
    expect(bool(field), "WLEN-33: synthetic terrain built");
    if (!field) return;
    const auto at = [&](Fixed x, Fixed y) { return profile->row(field.value().surface_at(x, y)).settings; };
    const auto* water = at({}, {});
    const auto* slow = at(one, {});
    expect(water && water->speed_mod.value == Fixed::from_decimal("-.375").value()
        && slow && slow->speed_mod.value == Fixed::from_integer(2).value()
        && !at({}, one) && !at(one, one) && !at(Fixed::from_integer(-1).value(), {}),
        "LC-19: logical plane overrides good ground, no mud, custom or off-grid fallback");
    const auto* invalid = other->row(13).settings;
    const auto* partial = other->row(8).settings;
    expect(invalid && invalid->fire_range_mod.state == State::malformed && !invalid->fire_range_mod.value
        && invalid->fow_reveal_range_mod.state == State::ambiguous && !invalid->fow_reveal_range_mod.value
        && other->row(4).state == State::ambiguous && !other->row(4).settings
        && partial && partial->terrain_damage.value == Fixed::from_integer(9).value()
        && partial->terrain_damage_delay_seconds.state == State::missing, "bad fields and rows are isolated per profile");
    const auto unresolved = [&](std::string_view name, State state) {
        const auto* item = tables.land_surface_profile(name);
        return item && item->row(4).state == state && !item->row(4).settings;
    };
    expect(unresolved("Foot", State::missing) && unresolved("Orphan", State::missing)
        && unresolved("Duplicate", State::ambiguous) && unresolved("Repeat", State::ambiguous)
        && unresolved("Bad", State::malformed) && unresolved("Alias", State::ambiguous)
        && unresolved("Collision", State::ambiguous) && !tables.land_surface_profile("Unknown"),
        "unknown, missing, malformed and ambiguous trigger and definition links never supply a row");
    expect(without.tables->land_surface_profiles.empty()
        && eawr::units::content_identity(*without.tables) == eawr::units::content_identity(tables),
        "unconsumed profiles leave the land identity alone");
    const auto space = load_types(tree.root, BattleDomain::space, types);
    expect(space.tables && space_without.tables && space.tables->land_surface_profiles.empty()
        && space.tables->land_surface_selectors.empty()
        && eawr::units::content_identity(*space_without.tables) == eawr::units::content_identity(*space.tables),
        "space reads neither selectors nor surface tables and keeps the same identity");
    write(tree.root / "XML" / "SurfaceFX.xml", "<WrongRoot/>");
    const auto broken = load_types(tree.root, BattleDomain::land, types, {});
    const auto* broken_profile = broken.tables ? broken.tables->land_surface_profile("Mod_A") : nullptr;
    expect(broken_profile && broken_profile->row(4).state == State::malformed && !broken_profile->row(4).settings,
        "a malformed table stays distinct from a missing profile");
}

void land_payload_rows() {
    using namespace eawr::sim::tactical;
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), R"xml(
<GroundVehicle Name="Test_Sprayer"><LandBehavior>HOVER_LOCOMOTOR</LandBehavior>
  <Unit_Abilities_Data SubObjectList="Yes">
    <Unit_Ability><Type>SELF_DESTRUCT</Type><Expiration_Seconds>2</Expiration_Seconds></Unit_Ability>
    <Unit_Ability><Type>RADIOACTIVE_CONTAMINATE</Type><GUI_Activated_Ability_Name>Test_Spray</GUI_Activated_Ability_Name>
      <Recharge_Seconds>5</Recharge_Seconds></Unit_Ability>
  </Unit_Abilities_Data>
  <Abilities SubObjectList="Yes"><Radioactive_Contaminate_Ability Name="Test_Spray">
    <Contamination_Object_Name>Test_Hazard</Contamination_Object_Name><Spray_Time_In_Secs>2</Spray_Time_In_Secs>
    <Activation_Max_Range>80</Activation_Max_Range>
  </Radioactive_Contaminate_Ability></Abilities>
</GroundVehicle>
<GroundVehicle Name="Test_Hazard">
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>SELF_DESTRUCT</Type>
    <Expiration_Seconds>2.1</Expiration_Seconds></Unit_Ability></Unit_Abilities_Data>
  <Abilities SubObjectList="Yes"><Force_Healing_Ability Name="Test_Pulse">
    <Heal_Amount>-2</Heal_Amount><Heal_Range>20</Heal_Range><Heal_Interval_In_Secs>0.7</Heal_Interval_In_Secs>
  </Force_Healing_Ability></Abilities>
</GroundVehicle>
<Projectile Name="Test_Bomb">
  <Projectile_Category>GRENADE</Projectile_Category><Max_Speed>9</Max_Speed><Projectile_Damage>1</Projectile_Damage>
  <Projectile_Max_Flight_Distance>300</Projectile_Max_Flight_Distance><Projectile_Grenade_Gravity>2</Projectile_Grenade_Gravity>
  <Projectile_Grenade_Gravity_Lob_Mod>0.5</Projectile_Grenade_Gravity_Lob_Mod>
  <Projectile_Grenade_Sticks_On_Collision>Yes</Projectile_Grenade_Sticks_On_Collision>
  <Projectile_Blast_Area_Damage>40</Projectile_Blast_Area_Damage><Projectile_Blast_Area_Range>25</Projectile_Blast_Area_Range>
</Projectile>
<Projectile Name="Test_Mine_Blast">
  <Max_Speed>6</Max_Speed><Projectile_Damage>0</Projectile_Damage>
  <Projectile_Max_Flight_Distance>0</Projectile_Max_Flight_Distance>
  <Projectile_Blast_Area_Damage>20</Projectile_Blast_Area_Damage><Projectile_Blast_Area_Range>30</Projectile_Blast_Area_Range>
</Projectile>
<MiscObject Name="Test_Mine"><Land_Model_Name>test_turret</Land_Model_Name>
  <Behavior>SELECTABLE, PROXIMITY_MINE</Behavior><LandBehavior>DAMAGE_TRACKING, HIDE_WHEN_FOGGED</LandBehavior>
  <Tactical_Health>1</Tactical_Health><Death_Explosions> Test_Mine_Blast </Death_Explosions>
  <Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living></MiscObject>
<MiscObject Name="Test_Pebble"><Land_Model_Name>test_turret</Land_Model_Name><Tactical_Health>1</Tactical_Health></MiscObject>
<GroundVehicle Name="Test_Miner"><LandBehavior>HOVER_LOCOMOTOR, dummy_ground_structure</LandBehavior>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>PROXIMITY_MINES</Type>
    <GUI_Activated_Ability_Name>Test_Mines</GUI_Activated_Ability_Name><Recharge_Seconds>80</Recharge_Seconds>
    <Area_Effect_Decal_Distance>50</Area_Effect_Decal_Distance></Unit_Ability></Unit_Abilities_Data>
  <Abilities SubObjectList="Yes"><Proximity_Mines_Ability Name="Test_Mines">
    <Activation_Max_Range>70</Activation_Max_Range><Mine_Type>Test_Mine</Mine_Type><Trigger_Radius>30</Trigger_Radius>
    <Number_Of_Mines>6</Number_Of_Mines><Activation_Time_In_Seconds>2.1</Activation_Time_In_Seconds>
    <Activate_SFX>Test_Mine_Armed</Activate_SFX></Proximity_Mines_Ability></Abilities>
</GroundVehicle>
<GroundVehicle Name="Test_Pebbler"><LandBehavior>HOVER_LOCOMOTOR</LandBehavior>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>PROXIMITY_MINES</Type>
    <GUI_Activated_Ability_Name>Test_Pebbles</GUI_Activated_Ability_Name></Unit_Ability>
    <Unit_Ability><Type>SUMMON</Type><GUI_Activated_Ability_Name>Test_Call</GUI_Activated_Ability_Name></Unit_Ability>
  </Unit_Abilities_Data>
  <Abilities SubObjectList="Yes"><Proximity_Mines_Ability Name="Test_Pebbles">
    <Mine_Type>Test_Pebble</Mine_Type><Trigger_Radius>30</Trigger_Radius><Number_Of_Mines>6</Number_Of_Mines>
  </Proximity_Mines_Ability>
  <Summon_Ability Name="Test_Call"><Object_Type>Test_Thrower</Object_Type>
    <Creation_Delay_In_Seconds>2.1</Creation_Delay_In_Seconds></Summon_Ability>
  <Spawn_Ability Name="Test_Spawn"><Activation_Style>Special_Attack</Activation_Style>
    <Object_Type>Test_Thrower</Object_Type><Explosion_Type>Test_Mine_Blast</Explosion_Type>
    <Self_Destruct_Radius>30</Self_Destruct_Radius><Creation_Delay_In_Seconds>0.7</Creation_Delay_In_Seconds>
    <Recharge_Time_In_Seconds>2.1</Recharge_Time_In_Seconds></Spawn_Ability></Abilities>
</GroundVehicle>
<GroundVehicle Name="Test_Thrower"><LandBehavior>HOVER_LOCOMOTOR</LandBehavior>
  <Land_Model_Name>test_turret</Land_Model_Name><Scale_Factor>2</Scale_Factor>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>STICKY_BOMB</Type>
    <GUI_Activated_Ability_Name>Test_Throw</GUI_Activated_Ability_Name><Recharge_Seconds>5</Recharge_Seconds></Unit_Ability>
  </Unit_Abilities_Data>
  <Abilities SubObjectList="Yes"><Grenade_Attack_Ability Name="Test_Throw">
    <Grenade_Type>Test_Bomb</Grenade_Type><Grenade_Spawn_Bone>FP_F-L_00</Grenade_Spawn_Bone>
    <Grenade_Spawn_Frame>12</Grenade_Spawn_Frame><Grenade_Explode_Timer_In_Secs>2.1</Grenade_Explode_Timer_In_Secs>
    <Activation_Max_Range>80</Activation_Max_Range>
  </Grenade_Attack_Ability></Abilities>
</GroundVehicle>
<Projectile Name="Test_Drop">
  <Projectile_Category>STATIC_BOMB</Projectile_Category><Max_Speed>0</Max_Speed><Projectile_Damage>1</Projectile_Damage>
  <Projectile_Blast_Area_Damage>35</Projectile_Blast_Area_Damage><Projectile_Blast_Area_Range>45</Projectile_Blast_Area_Range>
</Projectile>
<GroundVehicle Name="Test_Dropper"><LandBehavior>HOVER_LOCOMOTOR</LandBehavior>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>UNTARGETED_STICKY_BOMB</Type>
    <Spawned_Object_Type>Test_Drop</Spawned_Object_Type><Bomb_Countdown_Seconds>1.25</Bomb_Countdown_Seconds>
    <Recharge_Seconds>6</Recharge_Seconds></Unit_Ability></Unit_Abilities_Data>
</GroundVehicle>
)xml");
    write_fixture(tree.root, xml);
    const auto loaded = load_types(tree.root, BattleDomain::land, {"Test_Sprayer", "Test_Thrower", "Test_Dropper", "Test_Miner", "Test_Pebbler"}, {});
    expect(static_cast<bool>(loaded.tables), "land payload fixture loads");
    if (!loaded.tables) return;
    const auto* structure = loaded.tables->find("Test_Miner");
    const auto* vehicle = loaded.tables->find("Test_Sprayer");
    expect(structure && structure->ground_structure && vehicle && !vehicle->ground_structure,
        "PU-06: a land body keeps the ground-structure role of its behaviour lists");
    const auto table = eawr::units::land_ability_table(*loaded.tables);
    const auto* carrier = table ? table.value().find(eawr::assets::object_type_crc("Test_Sprayer")) : nullptr;
    const auto self = carrier ? ability_slot(*carrier, AbilityKind::self_destruct) : std::nullopt;
    const auto spray = carrier ? ability_slot(*carrier, AbilityKind::radioactive_contaminate) : std::nullopt;
    expect(self && carrier->abilities[*self].expiration_frames == 2 * logical_frames_per_second
        && carrier->abilities[*self].land_payload && !carrier->abilities[*self].spawned,
        "LR11-09: an expiration-only self-destruct binds without an explosion");
    expect(spray && carrier->abilities[*spray].land_payload
        && carrier->abilities[*spray].land_payload->fuse == 62
        && carrier->abilities[*spray].land_payload->interval == 21,
        "WLAB-64: the hazard expires on the object's timer, independently of spray duration");
    const auto* thrower = table ? table.value().find(eawr::assets::object_type_crc("Test_Thrower")) : nullptr;
    const auto sticky = thrower ? ability_slot(*thrower, AbilityKind::sticky_bomb) : std::nullopt;
    const auto* bomb = sticky && thrower->abilities[*sticky].spawned ? &*thrower->abilities[*sticky].spawned : nullptr;
    expect(bomb && bomb->flight && bomb->flight->kind == FlightKind::grenade && bomb->flight->sticks()
        && bomb->flight->gravity() == Fixed::from_integer(1).value() && bomb->speed == Fixed::from_integer(9).value()
        && bomb->blast.damage == Fixed::from_integer(40).value() && bomb->blast.radius == Fixed::from_integer(25).value()
        && thrower->abilities[*sticky].land_payload && thrower->abilities[*sticky].land_payload->delay == 12
        && thrower->abilities[*sticky].land_payload->fuse == 62,
        "WLAB-41, WPJ-44: a sticky bomb binds its projectile's arc, blast and sticking");
    const auto* dropper = table ? table.value().find(eawr::assets::object_type_crc("Test_Dropper")) : nullptr;
    const auto drop = dropper ? ability_slot(*dropper, AbilityKind::untargeted_sticky_bomb) : std::nullopt;
    const auto* charge = drop && dropper->abilities[*drop].spawned ? &*dropper->abilities[*drop].spawned : nullptr;
    expect(charge && charge->type == eawr::assets::object_type_crc("Test_Drop") && !charge->flight
        && charge->blast.damage == Fixed::from_integer(35).value() && charge->blast.radius == Fixed::from_integer(45).value()
        && charge->countdown_frames == 38 && dropper->abilities[*drop].recharge_frames == 6 * logical_frames_per_second,
        "WLAB-25/26: a dropped bomb binds its own object, blast and rounded countdown");
    const auto* miner = table ? table.value().find(eawr::assets::object_type_crc("Test_Miner")) : nullptr;
    const auto field = miner ? ability_slot(*miner, AbilityKind::proximity_mines) : std::nullopt;
    const auto* mines = field && miner->abilities[*field].land_payload ? &*miner->abilities[*field].land_payload : nullptr;
    expect(mines && mines->object == eawr::assets::object_type_crc("Test_Mine") && mines->count == 6
        && mines->delay == 62 && mines->trigger_radius == Fixed::from_integer(30).value()
        && mines->scatter == Fixed::from_integer(50).value() && mines->max_range == Fixed::from_integer(70).value(),
        "WLAB-70: the mine field binds its count, arming time, trigger radius, range and scatter");
    const auto* mine = loaded.tables->find("Test_Mine");
    expect(mine && mine->hull == Fixed::from_integer(1).value() && mine->living_projectile_collision
        && mine->death_projectiles == std::vector<std::string>{"Test_Mine_Blast"}, "WLAB-70: the mine loads as a body with a blast");
    const auto bodies = eawr::units::combat_table(*loaded.tables);
    const auto* mine_body = bodies ? bodies.value().find(eawr::assets::object_type_crc("Test_Mine")) : nullptr;
    expect(mine_body && mine_body->death_projectiles.size() == 1
        && mine_body->death_projectiles.front().blast.damage == Fixed::from_integer(20).value()
        && mine_body->death_projectiles.front().blast.radius == Fixed::from_integer(30).value(),
        "WLAB-70: the mine's death projectile carries the authored blast");
    const auto* source = loaded.tables->find("Test_Pebbler");
    expect(source && source->spawn_attack && source->spawn_attack->delay == 21 && source->spawn_attack->interval == 62,
        "TC-05: spawn attack delay and recharge use binary32 products");
    expect(source && std::any_of(source->abilities.begin(), source->abilities.end(), [](const auto& ability) {
        return ability.type == "SUMMON" && ability.land_payload && ability.land_payload->delay == 62;
    }), "TC-05: summoned units use a truncated binary32 delay");
    const auto* pebbler = table ? table.value().find(eawr::assets::object_type_crc("Test_Pebbler")) : nullptr;
    const auto pebbles = pebbler ? ability_slot(*pebbler, AbilityKind::proximity_mines) : std::nullopt;
    expect(pebbles && !pebbler->abilities[*pebbles].land_payload, "WLAB-70: a type without the PROXIMITY_MINE behaviour is no mine");
    // The bone lies 2 along the model's x axis, which is the unit's own side, under a scale of 2.
    expect(bomb && bomb->hand.y == Fixed::from_integer(4).value(), "WLAB-66: the bomb leaves the authored spawn bone");
}

// WLAB-70: the squad lays its mines from the container's row, so that row alone must move the content identity.
void land_team_mine_identity() {
    const auto mines = [](const std::string& count, const std::string& scatter) {
        return R"xml(
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>PROXIMITY_MINES</Type>
    <GUI_Activated_Ability_Name>Test_Mines</GUI_Activated_Ability_Name><Recharge_Seconds>80</Recharge_Seconds>
    <Area_Effect_Decal_Distance>)xml" + scatter + R"xml(</Area_Effect_Decal_Distance></Unit_Ability></Unit_Abilities_Data>
  <Abilities SubObjectList="Yes"><Proximity_Mines_Ability Name="Test_Mines">
    <Activation_Max_Range>70</Activation_Max_Range><Mine_Type>Test_Mine</Mine_Type><Trigger_Radius>30</Trigger_Radius>
    <Number_Of_Mines>)xml" + count + R"xml(</Number_Of_Mines><Activation_Time_In_Seconds>3</Activation_Time_In_Seconds>
  </Proximity_Mines_Ability></Abilities>)xml";
    };
    const auto load = [&](const std::string& count, const std::string& scatter) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        xml.insert(xml.rfind("</Objects>"), R"xml(
<MiscObject Name="Test_Mine"><LandBehavior>PROXIMITY_MINE</LandBehavior><Tactical_Health>1</Tactical_Health></MiscObject>
<GroundInfantry Name="Test_Merc"><MovementClass>Infantry</MovementClass>
  <LandBehavior>IDLE, LAND_TEAM_INFANTRY_LOCOMOTOR</LandBehavior><Max_Speed>1</Max_Speed>)xml" + mines("6", "60") + R"xml(
</GroundInfantry>
<Container Name="Test_Merc_Team"><LandBehavior>LAND_TEAM_CONTAINER_LOCOMOTOR</LandBehavior><Max_Speed>1</Max_Speed>)xml"
            + mines(count, scatter) + R"xml(
</Container>
<GroundCompany Name="Test_Merc_Company"><Company_Units>Test_Merc, Test_Merc</Company_Units>
  <Max_Squad_Size>2</Max_Squad_Size><Create_Team_Type>Test_Merc_Team</Create_Team_Type></GroundCompany>
)xml");
        write_fixture(tree.root, xml);
        return load_types(tree.root, BattleDomain::land, {"Test_Merc_Company"}).tables;
    };
    const auto stock = load("6", "60"), again = load("6", "60"), more = load("10", "60"), closer = load("6", "40");
    expect(stock && again && more && closer, "WLAB-70: the squads with their own mine rows load");
    if (!stock || !again || !more || !closer) return;
    const auto payload = [](const eawr::units::UnitTables& tables) -> const eawr::sim::tactical::LandPayloadProfile* {
        if (tables.land_companies.size() != 1 || tables.land_companies.front().team_abilities.size() != 1) return nullptr;
        const auto& row = tables.land_companies.front().team_abilities.front();
        return row.land_payload ? &*row.land_payload : nullptr;
    };
    const auto *six = payload(*stock), *ten = payload(*more), *tight = payload(*closer);
    expect(six && ten && tight && six->count == 6 && six->scatter == Fixed::from_integer(60).value()
            && ten->count == 10 && tight->scatter == Fixed::from_integer(40).value(),
        "WLAB-70: the container's row binds its own mine count and scatter");
    expect(stock->units == more->units && stock->units == closer->units, "only the container's row differs between the squads");
    const auto identity = eawr::units::content_identity(*stock);
    expect(eawr::units::content_identity(*again) == identity, "WLAB-70: equal squads keep one content identity");
    expect(eawr::units::content_identity(*more) != identity, "WLAB-70: the container's mine count moves the content identity");
    expect(eawr::units::content_identity(*closer) != identity, "WLAB-70: the container's mine scatter moves the content identity");
    if (!six) return;
    // The company's own rows, and every other field of the payload.
    auto own = *stock;
    own.land_companies.front().abilities = own.land_companies.front().team_abilities;
    const auto own_identity = eawr::units::content_identity(own);
    const auto moves = [&](const std::string_view field, const auto& change) {
        for (const bool team : {true, false}) {
            auto changed = own;
            auto& company = changed.land_companies.front();
            change(*(team ? company.team_abilities : company.abilities).front().land_payload);
            expect(eawr::units::content_identity(changed) != own_identity,
                std::string("WLAB-70: the content identity covers the ") + (team ? "container's " : "company's ") + std::string(field));
        }
    };
    moves("mine type", [](auto& row) { ++row.object; });
    moves("least range", [](auto& row) { row.min_range = Fixed::from_raw(row.min_range.raw() + 1); });
    moves("greatest range", [](auto& row) { row.max_range = Fixed::from_raw(row.max_range.raw() + 1); });
    moves("trigger radius", [](auto& row) { row.trigger_radius = Fixed::from_raw(row.trigger_radius.raw() + 1); });
    moves("count", [](auto& row) { ++row.count; });
    moves("arming time", [](auto& row) { ++row.delay; });
    moves("scatter", [](auto& row) { row.scatter = Fixed::from_raw(row.scatter.raw() + 1); });
}

// WLAB-72/73, WSH-06/10 (legacy #3245): the land body keeps the stock healing and hazard shapes with their authored
// amount, percent, range, single target and interval (trunc(seconds x 30 + 0.5)); a space-only healer stays out.
void land_healing_rows() {
    using namespace eawr::sim::tactical;
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    const auto healer = [](const std::string& name, const std::string& style, const std::string& amount,
        const std::string& percent, const std::string& range, const std::string& seconds, const std::string& single) {
        return "<GroundStructure Name=\"" + name + "\"><LandBehavior>TARGETING</LandBehavior><Abilities SubObjectList=\"Yes\">"
            "<Force_Healing_Ability Name=\"" + name + "_Pulse\"><Activation_Style>" + style + "</Activation_Style>"
            "<Heal_Amount>" + amount + "</Heal_Amount><Heal_Percent>" + percent + "</Heal_Percent><Heal_Range>" + range
            + "</Heal_Range><Heal_Interval_In_Secs>" + seconds + "</Heal_Interval_In_Secs><Single_Target_Heal>" + single
            + "</Single_Target_Heal></Force_Healing_Ability></Abilities></GroundStructure>\n";
    };
    xml.insert(xml.rfind("</Objects>"), healer("Heal_Repair_Bay", "Ground_Automatic", "15.0", "0", "150.0", "1.0", "Yes")
        + healer("Heal_Bacta", "Ground_Automatic", "0.0", "0.20", "150.0", "1.0", "Yes")
        + healer("Heal_Self_Repair", "Skirmish_Automatic", "0.0", "0.025", "0.0", "2.5", "Yes")
        + healer("Heal_Burn", "Ground_Automatic", "-2.2", "0", "75.0", ".23", "No")
        + healer("Heal_Spill", "Ground_Automatic", "-1.8", "0", "125.0", ".10", "No")
        + healer("Heal_Space_Only", "Space_Automatic", "15.0", "0", "150.0", "1.0", "Yes"));
    write_fixture(tree.root, xml);
    const std::vector<std::string> names{"Heal_Repair_Bay", "Heal_Bacta", "Heal_Self_Repair", "Heal_Burn", "Heal_Spill",
        "Heal_Space_Only"};
    const auto loaded = load_types(tree.root, BattleDomain::land, names, {});
    expect(static_cast<bool>(loaded.tables), "land healing fixture loads");
    if (!loaded.tables) return;
    const auto table = eawr::units::land_ability_table(*loaded.tables);
    expect(static_cast<bool>(table), "land healing ability table builds");
    if (!table) return;
    const auto pulse = [&](const std::string& name) -> const SpecialAbilityProfile* {
        const auto* carrier = table.value().find(eawr::assets::object_type_crc(name));
        if (carrier == nullptr) return nullptr;
        for (const auto& special : carrier->special) if (special.kind == SpecialAbilityKind::force_healing) return &special;
        return nullptr;
    };
    const auto number = [](const std::int64_t whole, const std::int64_t numerator = 0, const std::int64_t denominator = 1) {
        using Value = eawr::units::Fixed;
        return Value::from_raw(whole * Value::scale + numerator * Value::scale / denominator);
    };
    const auto* bay = pulse("Heal_Repair_Bay");
    expect(bay && bay->style == SpecialActivationStyle::ground_automatic && bay->heal_amount == number(15)
        && bay->heal_range == number(150) && bay->heal_interval_frames == 30 && bay->single_target_heal,
        "WLAB-72: the repair facility shape keeps 15 hull per 30 frames within 150, single target");
    const auto* bacta = pulse("Heal_Bacta");
    expect(bacta && std::abs(bacta->heal_percent.raw() - number(0, 1, 5).raw()) <= 1 && bacta->heal_amount.raw() == 0
        && bacta->heal_interval_frames == 30, "WLAB-72: the bacta shape keeps a fifth of maximum health per 30 frames");
    const auto* self = pulse("Heal_Self_Repair");
    expect(self && self->style == SpecialActivationStyle::skirmish_automatic && self->heal_range.raw() == 0
        && self->heal_interval_frames == 75, "WLAB-72: the structure self repair is Skirmish_Automatic at range 0, 2.5 s = 75 frames");
    const auto* burn = pulse("Heal_Burn");
    expect(burn && std::abs(burn->heal_amount.raw() + number(2, 1, 5).raw()) <= 1 && burn->heal_interval_frames == 7
        && !burn->single_target_heal, "WLAB-73: the burn hazard keeps -2.2 per trunc(0.23 x 30 + 0.5) = 7 frames");
    const auto* spill = pulse("Heal_Spill");
    expect(spill && spill->heal_interval_frames == 3 && spill->heal_range == number(125),
        "WLAB-73: the contamination hazard keeps 0.1 s = 3 frames within 125");
    expect(pulse("Heal_Space_Only") == nullptr, "WSH-10: a Space_Automatic healer never reaches the land body");
}

// PL-20, GA-20 (#12565): a ground type of a land table keeps its own or inherited Tech_Level, and the land AI's type row carries
// it into the tech term of the unit selection.
void land_tech_levels() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    const std::string walker = "<MovementClass>Walker</MovementClass><LandBehavior>WALKER_LOCOMOTOR</LandBehavior>";
    xml.insert(xml.rfind("</Objects>"), "<GroundVehicle Name=\"Tech_Tank\">" + walker + "<Tech_Level>3</Tech_Level></GroundVehicle>\n"
        "<GroundVehicle Name=\"Tech_Tank_Copy\"><Variant_Of_Existing_Type>Tech_Tank</Variant_Of_Existing_Type></GroundVehicle>\n"
        "<GroundVehicle Name=\"Tech_Tank_Late\"><Variant_Of_Existing_Type>Tech_Tank</Variant_Of_Existing_Type>"
        "<Tech_Level>5</Tech_Level></GroundVehicle>\n"
        "<GroundVehicle Name=\"Tech_Tank_Plain\">" + walker + "</GroundVehicle>\n"
        "<GroundInfantry Name=\"Tech_Trooper\"><MovementClass>Infantry</MovementClass><Tech_Level>2</Tech_Level></GroundInfantry>\n"
        "<GroundStructure Name=\"Tech_Turret\"><LandBehavior>TARGETING</LandBehavior><Tech_Level>4</Tech_Level></GroundStructure>\n"
        "<UpgradeObject Name=\"Tech_Card\"><Affiliation>Rebel</Affiliation><Tech_Level>1</Tech_Level></UpgradeObject>\n");
    write_fixture(tree.root, xml);
    const std::array levels{std::pair{"Tech_Tank", 3U}, std::pair{"Tech_Tank_Copy", 3U}, std::pair{"Tech_Tank_Late", 5U},
        std::pair{"Tech_Tank_Plain", 0U}, std::pair{"Tech_Trooper", 2U}, std::pair{"Tech_Turret", 4U}, std::pair{"Tech_Card", 1U}};
    std::vector<std::string> names;
    for (const auto& [name, level] : levels) names.emplace_back(name);
    const auto loaded = load_types(tree.root, BattleDomain::land, names, {});
    expect(static_cast<bool>(loaded.tables), "PL-20: the land tech fixture loads");
    if (!loaded.tables) return;
    eawr::skirmish::SkirmishStart start;
    start.setup.domain = BattleDomain::land;
    const auto setup = eawr::skirmish::ai_setup(start, {}, *loaded.tables);
    for (const auto& [name, level] : levels) {
        const auto* type = loaded.tables->find(name);
        expect(type && type->tech_level == level,
            std::string("PL-20: a land table keeps the authored or inherited Tech_Level, 0 without the tag: ") + name);
        const auto row = std::find_if(setup.content.types.begin(), setup.content.types.end(),
            [&](const auto& entry) { return entry.type_id == eawr::skirmish::type_id(name); });
        expect(row != setup.content.types.end() && row->tech_level == level,
            std::string("PL-20: the land AI weighs the authored tech level: ") + name);
    }
}

// LC-86: the land body reads the reveal behaviour and its authored inputs, each from its own tag.
void land_reveal_rows() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), R"xml(
<GroundInfantry Name="Reveal_Full">
  <LandBehavior>IDLE, REVEAL, HIDE_WHEN_FOGGED, LAND_TEAM_INFANTRY_LOCOMOTOR</LandBehavior>
  <Land_FOW_Reveal_Range> 130 </Land_FOW_Reveal_Range>
  <Dense_FOW_Reveal_Range_Multiplier> 0.25 </Dense_FOW_Reveal_Range_Multiplier>
  <Multisample_FOW_Check>Yes</Multisample_FOW_Check>
  <Custom_Hard_XExtent_Offset>3</Custom_Hard_XExtent_Offset><Custom_Hard_YExtent_Offset>-2</Custom_Hard_YExtent_Offset>
</GroundInfantry>
<GroundStructure Name="Reveal_Shared_List"><Behavior>REVEAL</Behavior><Land_FOW_Reveal_Range>600</Land_FOW_Reveal_Range>
  <Space_FOW_Reveal_Range>999</Space_FOW_Reveal_Range></GroundStructure>
<GroundInfantry Name="Reveal_Without_Range"><LandBehavior>REVEAL, LAND_TEAM_INFANTRY_LOCOMOTOR</LandBehavior></GroundInfantry>
<GroundInfantry Name="Range_Without_Reveal"><LandBehavior>LAND_TEAM_INFANTRY_LOCOMOTOR</LandBehavior>
  <Land_FOW_Reveal_Range>200</Land_FOW_Reveal_Range></GroundInfantry>
<GroundInfantry Name="Space_Range_Only"><LandBehavior>REVEAL, LAND_TEAM_INFANTRY_LOCOMOTOR</LandBehavior>
  <Space_FOW_Reveal_Range>999</Space_FOW_Reveal_Range></GroundInfantry>
<GroundVehicle Name="Hunt_Tank"><LandBehavior>HOVER_LOCOMOTOR, HUNT</LandBehavior>
  <Is_Force_Sensitive>Yes</Is_Force_Sensitive><Land_FOW_Reveal_Range>175</Land_FOW_Reveal_Range>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>HUNT</Type></Unit_Ability></Unit_Abilities_Data>
</GroundVehicle>
<GroundVehicle Name="Hunt_Variant"><Variant_Of_Existing_Type>Hunt_Tank</Variant_Of_Existing_Type>
  <LandBehavior>HOVER_LOCOMOTOR</LandBehavior><SpaceBehavior>HUNT</SpaceBehavior>
</GroundVehicle>
)xml");
    write_fixture(tree.root, xml);
    const auto loaded = load_types(tree.root, BattleDomain::land,
        {"Reveal_Full", "Reveal_Shared_List", "Reveal_Without_Range", "Range_Without_Reveal", "Space_Range_Only",
            "Hunt_Tank", "Hunt_Variant"}, {});
    if (!loaded.tables) return;
    const auto& tables = *loaded.tables;
    const auto* full = tables.find("Reveal_Full");
    const auto* shared = tables.find("Reveal_Shared_List");
    const auto* without_range = tables.find("Reveal_Without_Range");
    const auto* without_reveal = tables.find("Range_Without_Reveal");
    const auto* space_only = tables.find("Space_Range_Only");
    expect(full && shared && without_range && without_reveal && space_only, "LC-86: the reveal fixture types load");
    if (!full || !shared || !without_range || !without_reveal || !space_only) return;
    const auto number = [](const std::int64_t whole) { return Fixed::from_integer(whole).value(); };
    expect(full->reveal && full->fow_reveal_range == std::optional<Fixed>(number(130))
            && eawr::units::sensor_range(*full) == std::optional<Fixed>(number(130)),
        "LC-86: a land REVEAL type reads Land_FOW_Reveal_Range");
    expect(full->dense_fow_multiplier == Fixed::from_decimal("0.25").value() && full->multisample_fow
            && full->fog_box_offset.x == number(3) && full->fog_box_offset.y == number(-2),
        "LC-86: the dense multiplier, multisample flag and fog box offset come from their tags");
    expect(shared->reveal && eawr::units::sensor_range(*shared) == std::optional<Fixed>(number(600)),
        "LC-86: REVEAL in the shared behaviour list reveals in land, and the space range tag is not read");
    expect(shared->dense_fow_multiplier == Fixed::from_raw(Fixed::scale / 2) && !shared->multisample_fow
            && shared->fog_box_offset == eawr::sim::math::Vec3{},
        "LC-86: absent dense, multisample and offset tags keep the type defaults (0.5, off, 0)");
    expect(without_range->reveal && without_range->fow_reveal_range == std::optional<Fixed>(Fixed{})
            && eawr::units::sensor_range(*without_range) == std::optional<Fixed>(Fixed{}),
        "LC-86: a REVEAL type without a range reveals with the type default 0 (the reveal floors it at 10)");
    expect(!without_reveal->reveal && without_reveal->fow_reveal_range == std::optional<Fixed>(number(200))
            && !eawr::units::sensor_range(*without_reveal),
        "LC-86: an authored range without the REVEAL behaviour reveals nothing");
    expect(space_only->reveal && space_only->fow_reveal_range == std::optional<Fixed>(Fixed{}),
        "LC-86: a land load never reads Space_FOW_Reveal_Range");
    using eawr::sim::tactical::AbilityKind;
    const auto abilities = eawr::units::land_ability_table(tables);
    const auto* hunter = abilities ? abilities.value().find(eawr::assets::object_type_crc("Hunt_Tank")) : nullptr;
    const auto* variant = abilities ? abilities.value().find(eawr::assets::object_type_crc("Hunt_Variant")) : nullptr;
    expect(hunter && ability_slot(*hunter, AbilityKind::hunt) && hunter->force_sensitive
        && hunter->hunt_reveal_range == number(175),
        "LR11-04: Hunt binds the land reveal range even without REVEAL");
    expect(variant && variant->force_sensitive && !ability_slot(*variant, AbilityKind::hunt),
        "WLAB-20: the variant loses Hunt with the land behaviour and remains a Force-sensitive candidate");
}

void land_weapon_mounts() {
    using eawr::sim::tactical::object_weapon;
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), combat_xml() + R"xml(
<GroundVehicle Name="Mount_Host">
  <Land_Model_Name>test_frigate</Land_Model_Name><Tactical_Health>90</Tactical_Health>
  <Targeting_Max_Attack_Distance>120</Targeting_Max_Attack_Distance>
  <Hardpoints>Shield, Tail, tail, Ability, Manual, Special, Nose</Hardpoints>
</GroundVehicle>
<GroundVehicle Name="Mount_Variant"><Variant_Of_Existing_Type>Mount_Host</Variant_Of_Existing_Type></GroundVehicle>
<GroundVehicle Name="Parts_Host"><Variant_Of_Existing_Type>Mount_Host</Variant_Of_Existing_Type>
  <HardPoints>Nose, Missing_Mount, Armored, armored, Relay, Backup, Broken_Gun</HardPoints>
  <Should_Be_Destroyed_When_All_Hardpoints_Destroyed>No</Should_Be_Destroyed_When_All_Hardpoints_Destroyed>
</GroundVehicle>
<GroundVehicle Name="Mode_Host"><Variant_Of_Existing_Type>Shoot_Tank</Variant_Of_Existing_Type>
  <Fire_Weapon_When_In_Rocket_Attack_Mode>No</Fire_Weapon_When_In_Rocket_Attack_Mode>
  <Fire_Weapon_When_Deployed>Yes</Fire_Weapon_When_Deployed><Fire_Weapon_When_Undeployed>No</Fire_Weapon_When_Undeployed>
  <HardPoints>Missing_Mount, Incomplete, Wrong_Class, Broken, Missing_Shot, Switch, Mobile_Only</HardPoints>
</GroundVehicle>
<Projectile Name="Mount_Rocket"><Variant_Of_Existing_Type>Shoot_Proj_Blaster</Variant_Of_Existing_Type>
  <Projectile_Category>ROCKET</Projectile_Category><Projectile_Damage>0</Projectile_Damage>
  <Projectile_Blast_Area_Damage>17</Projectile_Blast_Area_Damage><Projectile_Blast_Area_Range>24</Projectile_Blast_Area_Range>
</Projectile>
<Projectile Name="Mount_Torpedo"><Variant_Of_Existing_Type>Shoot_Proj_Blaster</Variant_Of_Existing_Type>
  <Projectile_Category>MPTL_ROCKET</Projectile_Category><Projectile_Rocket_Curve_Distance>45</Projectile_Rocket_Curve_Distance>
  <Projectile_Rocket_Curve_Offset>7</Projectile_Rocket_Curve_Offset>
  <Explode_When_Reached_Target_Radius>True</Explode_When_Reached_Target_Radius>
  <Projectile_Target_Point_On_Terrain>True</Projectile_Target_Point_On_Terrain>
</Projectile>
<GroundVehicle Name="Torpedo_Host"><Variant_Of_Existing_Type>Shoot_Tank</Variant_Of_Existing_Type>
  <Projectile_Types>Mount_Torpedo</Projectile_Types></GroundVehicle>
<Projectile Name="Mount_Grenade"><Variant_Of_Existing_Type>Shoot_Proj_Blaster</Variant_Of_Existing_Type>
  <Projectile_Category>GRENADE</Projectile_Category><Projectile_Grenade_Gravity>3</Projectile_Grenade_Gravity>
  <Projectile_Grenade_Gravity_Lob_Mod>0.5</Projectile_Grenade_Gravity_Lob_Mod>
  <Projectile_Grenade_Can_Lob_Slower>Yes</Projectile_Grenade_Can_Lob_Slower>
</Projectile>
<GroundVehicle Name="Grenade_Host"><Variant_Of_Existing_Type>Shoot_Tank</Variant_Of_Existing_Type>
  <Projectile_Types>Mount_Grenade</Projectile_Types></GroundVehicle>
<Projectile Name="Mount_Weightless"><Variant_Of_Existing_Type>Shoot_Proj_Blaster</Variant_Of_Existing_Type>
  <Projectile_Category>GRENADE</Projectile_Category></Projectile>
<GroundVehicle Name="Weightless_Host"><Variant_Of_Existing_Type>Shoot_Tank</Variant_Of_Existing_Type>
  <Projectile_Types>Mount_Weightless</Projectile_Types></GroundVehicle>
<Projectile Name="Mount_Bomb"><Variant_Of_Existing_Type>Shoot_Proj_Blaster</Variant_Of_Existing_Type>
  <Projectile_Category>BOMB</Projectile_Category><Projectile_Bomb_Fall_Accel_Rate>0.25</Projectile_Bomb_Fall_Accel_Rate></Projectile>
<GroundVehicle Name="Bomb_Host"><Variant_Of_Existing_Type>Shoot_Tank</Variant_Of_Existing_Type>
  <Projectile_Types>Mount_Bomb</Projectile_Types></GroundVehicle>
<Projectile Name="Mount_Default"><Variant_Of_Existing_Type>Shoot_Proj_Blaster</Variant_Of_Existing_Type>
  <Projectile_Category>DEFAULT</Projectile_Category></Projectile>
<GroundVehicle Name="Default_Host"><Variant_Of_Existing_Type>Shoot_Tank</Variant_Of_Existing_Type>
  <Projectile_Types>Mount_Default</Projectile_Types></GroundVehicle>
<Projectile Name="Broken_Projectile"><Max_Speed>9</Max_Speed><Projectile_Does_Shield_Damage>No</Projectile_Does_Shield_Damage>
  <Projectile_Does_Hitpoint_Damage>Yes</Projectile_Does_Hitpoint_Damage></Projectile>
)xml");
    write_fixture(tree.root, xml);
    write(tree.root / "XML" / "MovementClassTypeDefs.xml", "<MovementClassType><ModHover>Clear</ModHover></MovementClassType>");
    const auto constants = tree.root / "XML" / "GameConstants.xml";
    respell_file(constants, "Object_Max_Speed_Multiplier_Space", "Object_Max_Speed_Multiplier_Land");
    respell_file(constants, "Object_Max_Health_Multiplier_Space", "Object_Max_Health_Multiplier_Land");
    const auto gun = [](const std::string& id, const std::string& projectile, const std::string& extra = {}) {
        return "<HardPoint Name=\"" + id + "\"><Type>HARD_POINT_WEAPON_LASER</Type>"
            "<Fire_Projectile_Type>" + projectile + "</Fire_Projectile_Type>"
            "<Fire_Min_Recharge_Seconds>2</Fire_Min_Recharge_Seconds><Fire_Max_Recharge_Seconds>3</Fire_Max_Recharge_Seconds>"
            "<Fire_Pulse_Count>2</Fire_Pulse_Count><Fire_Pulse_Delay_Seconds>.2</Fire_Pulse_Delay_Seconds>"
            "<Fire_Cone_Width>360</Fire_Cone_Width><Fire_Cone_Height>120</Fire_Cone_Height>"
            "<Fire_Range_Distance>270</Fire_Range_Distance><Fire_Category_Restrictions>Fighter</Fire_Category_Restrictions>"
            "<Fire_Inaccuracy_Distance>Corvette, 3</Fire_Inaccuracy_Distance>" + extra + "</HardPoint>";
    };
    const std::string turret = R"xml(
<Model_To_Attach>Test_Turret.alo</Model_To_Attach><Attachment_Bone>HP_F-L_BONE</Attachment_Bone>
<Is_Turret>Yes</Is_Turret><Turret_Bone_Name>Root</Turret_Bone_Name><Fire_Bone_A>FP_F-L_00</Fire_Bone_A>
<Turret_Rotate_Speed>5</Turret_Rotate_Speed><Turret_Rotate_Extent_Degrees>90</Turret_Rotate_Extent_Degrees>
<Turret_Elevate_Extent_Degrees>45</Turret_Elevate_Extent_Degrees>)xml";
    write(tree.root / "XML" / "eawr_hardpoints.xml", R"xml(<HardPoints>
<HardPoint Name="Relay"><Type>HARD_POINT_ENABLE_SPECIAL_ABILITY</Type><Special_Ability_Name>Relay_Mode</Special_Ability_Name>
  <Is_Targetable>Yes</Is_Targetable><Is_Destroyable>Yes</Is_Destroyable><Health>10</Health>
  <Attachment_Bone>Root</Attachment_Bone><Collision_Mesh>Relay_Collision</Collision_Mesh></HardPoint>
<HardPoint Name="Backup"><Type>HARD_POINT_SHIELD_GENERATOR</Type><Is_Destroyable>Yes</Is_Destroyable>
  <Is_Targetable>No</Is_Targetable><Health>8</Health><Attachment_Bone>Root</Attachment_Bone></HardPoint>
<HardPoint Name="Shield"><Type>HARD_POINT_SHIELD_GENERATOR</Type></HardPoint>
<HardPoint Name="Ability"><Type>HARD_POINT_ENABLE_SPECIAL_ABILITY</Type></HardPoint>
<HardPoint Name="Special"><Type>HARD_POINT_WEAPON_SPECIAL</Type><Fire_Projectile_Type>Shoot_Proj_Blaster</Fire_Projectile_Type></HardPoint>
<HardPoint Name="Incomplete"><Type>HARD_POINT_WEAPON_MISSILE</Type><Fire_Projectile_Type>Shoot_Proj_Blaster</Fire_Projectile_Type></HardPoint>
)xml" + gun("Manual", "Shoot_Proj_Blaster", "<Requires_Manual_Target_Assignment>Yes</Requires_Manual_Target_Assignment>")
        + gun("Tail", "Shoot_Proj_Blaster", turret + "<Is_Targetable>No</Is_Targetable><Is_Destroyable>No</Is_Destroyable>")
        + gun("Armored", "Shoot_Proj_Blaster", turret
            + "<Is_Targetable>Yes</Is_Targetable><Is_Destroyable>Yes</Is_Destroyable><Health>40</Health>")
        + gun("Broken_Gun", "Absent", "<Is_Targetable>Yes</Is_Targetable><Is_Destroyable>Yes</Is_Destroyable>"
            "<Health>7</Health><Attachment_Bone>Root</Attachment_Bone>")
        + gun("Nose", "Shoot_Proj_Blaster", "<Fire_Bone_A>Root</Fire_Bone_A>")
        + gun("Switch", "Mount_Rocket", "<Fire_When_In_Normal_Attack_Mode>No</Fire_When_In_Normal_Attack_Mode>"
            "<Fire_When_In_Rocket_Attack_Mode>Yes</Fire_When_In_Rocket_Attack_Mode>"
            "<Fire_When_Deployed>Yes</Fire_When_Deployed><Fire_When_Undeployed>No</Fire_When_Undeployed>")
        + gun("Mobile_Only", "Shoot_Proj_Blaster", "<Fire_When_Deployed>No</Fire_When_Deployed>")
        + gun("Wrong_Class", "Shoot_Tank") + gun("Broken", "Broken_Projectile") + gun("Missing_Shot", "Absent")
        + "</HardPoints>");
    auto loaded = load_types(tree.root, BattleDomain::land, {"Mount_Variant", "Mode_Host", "Parts_Host", "Torpedo_Host",
        "Grenade_Host", "Weightless_Host", "Bomb_Host", "Default_Host"}, {});
    if (!loaded.tables) return;
    const auto& tables = *loaded.tables;
    eawr::skirmish::LandContentInputs inputs;
    inputs.unverified_passability_bits = {{"Clear", 1}};
    inputs.contacts = {100, 5, Fixed{}, Fixed{}};
    const auto built = eawr::skirmish::build_land_bindings(tables, {}, inputs);
    expect(static_cast<bool>(built), "#10864: land mounts bind alongside invalid references");
    if (!built) return;
    const auto& bound = built.value();
    const auto* host = bound.combat.find(eawr::assets::object_type_crc("Mount_Variant"));
    const auto* health = durability_row(bound.durability, "Mount_Variant");
    expect(host && host->hardpoints.empty() && health && health->hardpoints.empty() && health->max_shields == Fixed{},
        "#10864: attached guns add no land targets, health slots or shields");
    expect(host && host->weapons.size() == 2 && host->weapons[0].hardpoint == 1 && host->weapons[1].hardpoint == 6
        && host->weapons[0].manual_turret && host->weapons[0].fire_a != host->weapons[1].fire_a
        && host->weapons[1].fire_axes && host->weapons[1].range == Fixed::from_integer(270).value()
        && host->weapons[1].max_recharge_hundredths == 300 && host->weapons[1].pulse_count == 2U
        && host->weapons[1].category_restrictions == 1 && host->weapons[1].shot && host->weapons[1].shot->inaccuracy.size() == 1,
        "#10864: inherited mounts retain XML order and fire geometry, duplicate and nonautomatic slots stay inert");
    using eawr::sim::tactical::HardpointRole;
    const auto* mixed = bound.combat.find(eawr::assets::object_type_crc("Parts_Host"));
    const auto* parts = durability_row(bound.durability, "Parts_Host");
    expect(mixed && mixed->weapons.size() == 2 && mixed->weapons[0].hardpoint == 0
        && mixed->weapons[1].hardpoint == 2 && mixed->weapons[1].manual_turret
        && mixed->hardpoints.size() == 3 && mixed->hardpoints[0].hardpoint == 2
        && mixed->hardpoints[1].hardpoint == 4 && mixed->hardpoints[2].hardpoint == 6,
        "#10881: sparse target and gun lists keep XML IDs, including the target with a broken projectile");
    expect(parts && !parts->destroyed_with_hardpoints && parts->hardpoints.size() == 7
        && parts->hardpoints[0].role == HardpointRole::weapon && !parts->hardpoints[0].destroyable
        && !parts->hardpoints[1].destroyable && parts->hardpoints[2].max_health == Fixed::from_integer(60).value()
        && !parts->hardpoints[3].destroyable && parts->hardpoints[4].special_ability_name == "Relay_Mode"
        && parts->hardpoints[5].role == HardpointRole::shield_generator && parts->hardpoints[5].destroyable
        && parts->max_shields == Fixed{} && parts->hardpoints[6].destroyable,
        "#10881: scaled part health and passive equipment preserve holes and never invent a shield pool");
    const auto* mode = bound.combat.find(eawr::assets::object_type_crc("Mode_Host"));
    expect(mode && mode->weapons.size() == 2 && mode->weapons[0].hardpoint == 5 && mode->weapons[0].shot
        && mode->weapons[0].shot->damage == Fixed{} && mode->weapons[0].shot->blast.damage == Fixed::from_integer(17).value()
        && mode->weapons[0].shot->flight && mode->weapons[0].shot->flight->kind == eawr::sim::tactical::FlightKind::land_rocket
        && mode->weapons[0].fires_in_mode(true) && !mode->weapons[0].fires_in_mode(false)
        && mode->weapons[1].hardpoint == object_weapon && mode->weapons[1].shot
        && mode->weapons[1].shot->damage == Fixed::from_integer(2).value()
        && !mode->weapons[1].fires_in_mode(true) && mode->weapons[1].fires_in_mode(false),
        "#10864: broken links cannot fire or replace the normal body and its rocket-only mount");
    const auto* torpedo = bound.combat.find(eawr::assets::object_type_crc("Torpedo_Host"));
    const bool bound_torpedo = torpedo && torpedo->weapons.size() == 1 && torpedo->weapons[0].shot
        && torpedo->weapons[0].shot->flight;
    expect(bound_torpedo && torpedo->weapons[0].shot->flight->curve_distance == Fixed::from_integer(45).value()
        && torpedo->weapons[0].shot->flight->curve_offset == Fixed::from_integer(7).value()
        && torpedo->weapons[0].shot->flight->target_radius && !torpedo->weapons[0].shot->homing,
        "RFL-17: on land an MPTL_ROCKET flies a rocket path with its authored curve");
    expect(bound_torpedo && torpedo->weapons[0].shot->flight->kind == eawr::sim::tactical::FlightKind::land_rocket_to_ground,
        "RFL-17: Projectile_Target_Point_On_Terrain ends that path on the ground");
    const auto* grenade = bound.combat.find(eawr::assets::object_type_crc("Grenade_Host"));
    const bool bound_grenade = grenade && grenade->weapons.size() == 1 && grenade->weapons[0].shot && grenade->weapons[0].shot->flight;
    expect(bound_grenade && grenade->weapons[0].shot->flight->kind == eawr::sim::tactical::FlightKind::grenade
        && grenade->weapons[0].shot->flight->gravity() == Fixed::from_raw(Fixed::scale * 3 / 2)
        && grenade->weapons[0].shot->flight->lobs_slower(),
        "WPJ-43: on land a GRENADE falls under its authored gravity times the lob factor");
    const auto* weightless = bound.combat.find(eawr::assets::object_type_crc("Weightless_Host"));
    expect(weightless && weightless->weapons.size() == 1 && weightless->weapons[0].shot && !weightless->weapons[0].shot->flight,
        "WPJ-43: a GRENADE without gravity stays an ordinary shot and keeps its unit");
    const auto* bomb = bound.combat.find(eawr::assets::object_type_crc("Bomb_Host"));
    expect(bomb && bomb->weapons.size() == 1 && bomb->weapons[0].shot && bomb->weapons[0].shot->flight
        && bomb->weapons[0].shot->flight->kind != eawr::sim::tactical::FlightKind::ordinary
        && bomb->weapons[0].shot->flight->curve_distance == Fixed::from_raw(Fixed::scale / 4),
        "WPJ-19: on land a BOMB falls at its authored rate");
    const auto* plain = bound.combat.find(eawr::assets::object_type_crc("Default_Host"));
    expect(plain && plain->weapons.size() == 1 && plain->weapons[0].shot && plain->weapons[0].shot->default_category
        && bomb && !bomb->weapons.empty() && bomb->weapons[0].shot && !bomb->weapons[0].shot->default_category, "LR2-14: only a DEFAULT projectile is marked for the ground exception");
    for (const auto* owner : {"Incomplete", "Mode_Host", "Wrong_Class", "Broken", "Missing_Shot"})
        expect(std::any_of(tables.unresolved.begin(), tables.unresolved.end(), [&](const auto& error) {
            return error.owner == owner;
        }), std::string("#10864: unresolved mount input named for ") + owner);
}

void land_object_turrets() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), combat_xml() + R"xml(
<GroundVehicle Name="Pivot_Tank"><Variant_Of_Existing_Type>Shoot_Tank</Variant_Of_Existing_Type>
  <LandBehavior>HOVER_LOCOMOTOR, WEAPON, tUrReT, pOwErEd</LandBehavior>
  <Energy_Capacity>300</Energy_Capacity><Energy_Refresh_Rate>20</Energy_Refresh_Rate>
  <Land_Model_Name>test_turret</Land_Model_Name><Muzzle_Bone_Name>FP_F-L</Muzzle_Bone_Name>
  <Turret_Bone_Name>root</Turret_Bone_Name><Barrel_Bone_Name>FP_F-L_00</Barrel_Bone_Name>
  <Turret_Rotate_Speed>7</Turret_Rotate_Speed>
</GroundVehicle>
<GroundVehicle Name="Pivot_Mod"><Variant_Of_Existing_Type>Pivot_Tank</Variant_Of_Existing_Type>
  <Turret_Rotate_Extent_Degrees>65</Turret_Rotate_Extent_Degrees>
  <Turret_Elevate_Extent_Degrees>23</Turret_Elevate_Extent_Degrees>
  <Turret_XY_Only>Yes</Turret_XY_Only><Turret_Rest_Angle>0, 0, 17</Turret_Rest_Angle>
  <Turret_Rotate_To_Rest_Delay_Sec>4</Turret_Rotate_To_Rest_Delay_Sec>
</GroundVehicle>
<GroundVehicle Name="Tall_Walker"><Variant_Of_Existing_Type>Pivot_Tank</Variant_Of_Existing_Type>
  <Target_Bones> FP_F-L_00, Absent </Target_Bones>
  <Should_Cause_Limited_Turrets_To_Turn>No</Should_Cause_Limited_Turrets_To_Turn>
</GroundVehicle>
<GroundVehicle Name="Space_Only"><Variant_Of_Existing_Type>Shoot_Tank</Variant_Of_Existing_Type>
  <SpaceBehavior>TURRET, POWERED</SpaceBehavior><Turret_Bone_Name>Root</Turret_Bone_Name><Turret_Rotate_Speed>6</Turret_Rotate_Speed>
</GroundVehicle>
<GroundVehicle Name="No_Pivot"><Variant_Of_Existing_Type>Pivot_Tank</Variant_Of_Existing_Type>
  <Turret_Bone_Name>Absent</Turret_Bone_Name>
</GroundVehicle>
<GroundVehicle Name="No_Speed"><Variant_Of_Existing_Type>Shoot_Tank</Variant_Of_Existing_Type>
  <Behavior>TURRET</Behavior><Turret_Bone_Name>Root</Turret_Bone_Name>
</GroundVehicle>
<GroundStructure Name="Generator"><Tactical_Health>100</Tactical_Health><Land_Model_Name>test_frigate</Land_Model_Name>
  <Abilities SubObjectList="Yes"><Base_Power_Ability Name="Power"><Activation_Style>Ground_Automatic</Activation_Style></Base_Power_Ability></Abilities>
</GroundStructure>
<GroundStructure Name="Palace"><Tactical_Health>100</Tactical_Health><Land_Model_Name>test_frigate</Land_Model_Name>
  <Abilities SubObjectList="Yes"><Base_Power_Ability Name="Power"><Activation_Style>Skirmish_Automatic</Activation_Style></Base_Power_Ability></Abilities>
</GroundStructure>
<GroundStructure Name="Relay"><LandBehavior>LAND_OBSTACLE</LandBehavior><Tactical_Health>100</Tactical_Health><Land_Model_Name>test_frigate</Land_Model_Name>
  <Abilities SubObjectList="Yes"><Base_Power_Ability Name="Power"><Activation_Style>Space_Automatic</Activation_Style></Base_Power_Ability></Abilities>
</GroundStructure>
<GroundStructure Name="Tower">
  <Behavior>TURRET, WEAPON</Behavior><Land_Model_Name>test_frigate</Land_Model_Name><Requires_Base_Power>True</Requires_Base_Power>
  <Turret_Bone_Name>HP_E_BONE</Turret_Bone_Name><Barrel_Bone_Name>Absent</Barrel_Bone_Name>
  <Turret_Rotate_Speed>3</Turret_Rotate_Speed><Targeting_Max_Attack_Distance>200</Targeting_Max_Attack_Distance>
  <Projectile_Types>Shoot_Proj_Blaster</Projectile_Types><Projectile_Fire_Recharge_Seconds>1</Projectile_Fire_Recharge_Seconds>
  <Projectile_Fire_Pulse_Count>1</Projectile_Fire_Pulse_Count><Projectile_Fire_Pulse_Delay_Seconds>0</Projectile_Fire_Pulse_Delay_Seconds>
</GroundStructure>
<GroundStructure Name="Slow_Tower"><Variant_Of_Existing_Type>Tower</Variant_Of_Existing_Type><Land_Model_Anim_Override_Name>Slow.alo</Land_Model_Anim_Override_Name></GroundStructure>
<GroundStructure Name="Bare_Tower"><Variant_Of_Existing_Type>Tower</Variant_Of_Existing_Type><Land_Model_Anim_Override_Name>Bare.alo</Land_Model_Anim_Override_Name></GroundStructure>
<GroundStructure Name="Free_Tower"><Variant_Of_Existing_Type>Tower</Variant_Of_Existing_Type><Requires_Base_Power>No</Requires_Base_Power></GroundStructure>
)xml");
    write_fixture(tree.root, xml);
    for (const auto* clip : {"Test_Frigate_PowerDown_00.ala", "Test_Frigate_PowerUp_00.ala", "Slow_PowerDown_00.ala"})
        write(tree.root / "Art/Models" / clip, socket_clip(41, 0x41f00000U)); // 30 fps
    write(tree.root / "Art/Models/Slow_PowerUp_00.ala", socket_clip(41, 0x41c00000U)); // 24 fps
    write(tree.root / "Art/Models/Bare_PowerUp_00.ala", socket_clip(41, 0x41f00000U)); // no power-down clip
    auto loaded = load_types(tree.root, BattleDomain::land,
        {"Pivot_Tank", "Pivot_Mod", "Tall_Walker", "Space_Only", "No_Pivot", "No_Speed", "Tower", "Slow_Tower", "Bare_Tower", "Free_Tower", "Generator", "Palace", "Relay"}, {});
    if (!loaded.tables) return;
    const auto& tables = *loaded.tables;
    const auto combat = eawr::units::combat_table(tables);
    expect(static_cast<bool>(combat), "land object turrets bind alongside unresolved mod geometry");
    if (!combat) return;
    const auto gun = [&](const char* id) -> const eawr::sim::tactical::WeaponProfile* {
        const auto* host = combat.value().find(eawr::assets::object_type_crc(id));
        if (!host || host->weapons.size() != 1 || !host->weapons.front().shot) return nullptr;
        return &host->weapons.front();
    };
    const auto number = [](int value) { return Fixed::from_integer(value).value(); };
    const auto* tank = gun("Pivot_Tank");
    expect(tank && tank->object_turret_required && tank->object_turret && tank->object_turret->barrel
        && tank->muzzles.size() == 1 && tank->muzzles.front() == tank->object_turret->barrel_pivot
        && tank->muzzles.front().y == number(4) && tank->object_turret->speed == number(7)
        && tank->object_turret->yaw_extent == number(360) && tank->object_turret->pitch_extent == number(180)
        && !tank->object_turret->xy_only && tank->object_turret_rest_delay == eawr::sim::tactical::default_object_turret_rest_delay,
        "land object gun binds the scaled barrel and muzzle with WSW-45 and FC-61 defaults");
    const auto* walker = combat.value().find(eawr::assets::object_type_crc("Tall_Walker"));
    const auto* plain = combat.value().find(eawr::assets::object_type_crc("Pivot_Tank"));
    expect(tank && walker && walker->target_bones == std::vector{tank->object_turret->barrel_pivot} && plain && plain->target_bones.empty(),
        "WWP-50: a land unit is shot at its scaled Target_Bones; an unknown bone is left out");
    expect(walker && !walker->turns_limited_turrets && plain && plain->turns_limited_turrets,
        "LC-31: Should_Cause_Limited_Turrets_To_Turn is read, on by default");
    const auto* mod = gun("Pivot_Mod");
    expect(mod && mod->object_turret && mod->object_turret->speed == number(7) && mod->object_turret->xy_only
        && mod->object_turret->yaw_extent == number(65) && mod->object_turret->pitch_extent == number(23)
        && mod->object_turret->rest.z == number(17) && mod->object_turret_rest_delay == number(4),
        "effective land turret inherits its pivot and speed and uses the variant's limits and rest settings");
    const auto durability = eawr::units::durability_table(tables);
    expect(static_cast<bool>(durability), "land object turrets bind durability");
    if (!durability) return;
    for (const auto* id : {"Pivot_Tank", "Pivot_Mod"}) {
        const auto* pool = durability_row(durability.value(), id);
        expect(pool && pool->powered && pool->max_energy == number(300) && pool->energy_refresh == number(20),
            std::string("EN-01: a POWERED land type keeps its energy pool: ") + id);
    }
    const auto* unpowered = durability_row(durability.value(), "Space_Only");
    expect(unpowered && !unpowered->powered && unpowered->max_energy == Fixed{},
        "EN-01: a space-only POWERED behaviour gives a land type no pool");
    const auto power = [&](const char* id) { const auto* type = tables.find(id); return type && type->provides_base_power; };
    expect(power("Generator") && power("Palace") && !power("Relay") && !power("Tower") && tables.find("Tower")
        && tables.find("Tower")->requires_base_power && !tables.find("Generator")->requires_base_power,
        "BP-01: land reads who needs base power, and who gives it by itself in a land skirmish");
    expect(tables.find("Relay") && tables.find("Relay")->land_obstacle && !tables.find("Generator")->land_obstacle,
        "LC-31: a structure's own row says whether it blocks the ground");
    const auto* tower = gun("Tower");
    expect(tower && tower->object_turret_required && tower->object_turret && !tower->object_turret->barrel
        && has_row(tables.unresolved, "Tower", "Barrel_Bone_Name") && eawr::skirmish::land_combat_field("Barrel_Bone_Name"),
        "shared behavior binds a structure pivot and reports the missing optional barrel as a combat field");
    const auto power_up = [&](const char* id) { const auto* body = gun(id); return body ? std::optional(body->object_turret_power_up_frames) : std::nullopt; };
    expect(power_up("Tower") == 39U && power_up("Slow_Tower") == 49U,
        "FC-61: a tower that needs base power waits until its power-up clip stands on its last shown frame");
    expect(power_up("Bare_Tower") == 0U && power_up("Free_Tower") == 0U, "FC-61: no wait without a power-down clip or without the need for base power");
    for (const auto* id : {"Space_Only", "No_Pivot", "No_Speed"}) {
        const auto* body = gun(id);
        expect(body && !body->object_turret && !body->object_turret_required,
            std::string("ordinary land fire stays available on ") + id);
    }
    auto invalid = tables;
    for (auto& unit : invalid.units) if (unit.id == "Pivot_Tank" && unit.object_turret && unit.object_turret->turret.axes) {
        auto& axes = *unit.object_turret->turret.axes;
        axes[1] = axes[0];
    }
    std::vector<eawr::core::Diagnostic> notes;
    const auto repaired = eawr::units::combat_table(invalid, eawr::units::ContentErrors::skip_object, &notes);
    const auto* kept = repaired ? repaired.value().find(eawr::assets::object_type_crc("Pivot_Tank")) : nullptr;
    expect(kept && kept->weapons.size() == 1 && kept->weapons.front().shot && !kept->weapons.front().object_turret
        && !kept->weapons.front().object_turret_required && !notes.empty()
        && eawr::units::content_identity(invalid) != eawr::units::content_identity(tables),
        "invalid frame changes identity and the lenient binding keeps the shot without a permanent aim gate");
}

void land_special_attack_rows() {
    using Kind = eawr::sim::tactical::AbilityKind;
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    auto body = combat_xml();
    body.insert(body.find("</Projectile>"), R"xml(
    <Projectile_Stun_On_Detonation>Yes</Projectile_Stun_On_Detonation>
    <Causes_Infection>Yes</Causes_Infection>
    <Projectile_Stun_Duration_Frames>45</Projectile_Stun_Duration_Frames>
    <Projectile_Stun_Radius>75</Projectile_Stun_Radius>
    <Projectile_Stun_Victims_Unit_Types>Shoot_Trooper</Projectile_Stun_Victims_Unit_Types>
)xml");
    const auto trooper = body.find("<GroundInfantry Name=\"Shoot_Trooper\">");
    body.insert(body.find("<Unit_Abilities_Data ", trooper),
        "<Destroy_When_Stunned_Over_Water>Yes</Destroy_When_Stunned_Over_Water><Is_Combustible>yes</Is_Combustible>"
        "<Burning_Damage_Per_Second>0.5</Burning_Damage_Per_Second><On_Fire_Speed_Modifier>1.25f</On_Fire_Speed_Modifier>"
        "<Targeting_Allowed_When_Burning>no</Targeting_Allowed_When_Burning>"
        "<Converted_To_Enemy_Die_Time_Seconds>45.5</Converted_To_Enemy_Die_Time_Seconds>");
    body.insert(body.find("</Unit_Abilities_Data>", trooper), R"xml(
    <Unit_Ability><Type>AREA_EFFECT_STUN</Type><Spawned_Object_Type>Shoot_Proj_Blaster</Spawned_Object_Type></Unit_Ability>
    <Unit_Ability><Type>LURE</Type><Target_Types>Shoot_Trooper</Target_Types>
        <Pulse_Frequency_Secs>0.5</Pulse_Frequency_Secs><Max_Number_Of_Pulses>3</Max_Number_Of_Pulses></Unit_Ability>
    <Unit_Ability><Type>STUN</Type><GUI_Activated_Ability_Name>Shock</GUI_Activated_Ability_Name></Unit_Ability>
    <Unit_Ability><Type>DRAIN_LIFE</Type><GUI_Activated_Ability_Name>Gather</GUI_Activated_Ability_Name></Unit_Ability>
    <Unit_Ability><Type>FORCE_LIGHTNING</Type><GUI_Activated_Ability_Name>Bolt</GUI_Activated_Ability_Name></Unit_Ability>
    <Unit_Ability><Type>FLAME_THROWER</Type><GUI_Activated_Ability_Name>Spray</GUI_Activated_Ability_Name></Unit_Ability>
    <Unit_Ability><Type>BERSERKER</Type><GUI_Activated_Ability_Name>Rush</GUI_Activated_Ability_Name></Unit_Ability>
    <Unit_Ability><Type>SABER_THROW</Type><GUI_Activated_Ability_Name>Throw</GUI_Activated_Ability_Name></Unit_Ability>
    <Unit_Ability><Type>INFECTION</Type><GUI_Activated_Ability_Name>Infect</GUI_Activated_Ability_Name></Unit_Ability>
    <Unit_Ability><Type>RADIOACTIVE_CONTAMINATE</Type><GUI_Activated_Ability_Name>Glow</GUI_Activated_Ability_Name></Unit_Ability>
    <Unit_Ability><Type>TACTICAL_BRIBE</Type><GUI_Activated_Ability_Name>Buy</GUI_Activated_Ability_Name></Unit_Ability>
    <Unit_Ability><Type>SUMMON</Type><GUI_Activated_Ability_Name>Call</GUI_Activated_Ability_Name></Unit_Ability>
)xml");
    body.insert(body.find("</Abilities>", trooper), R"xml(
    <Force_Sight_Ability Name="Sight"><Activation_Style>User_Input</Activation_Style>
        <Force_Sight_Duration_In_Secs>2.1</Force_Sight_Duration_In_Secs></Force_Sight_Ability>
    <Stun_Ability Name="Shock"><Activation_Style>User_Input</Activation_Style>
        <Stun_Range>90</Stun_Range><Stun_Time_In_Secs>2.1</Stun_Time_In_Secs>
        <SFXEvent_Activate> Shock_Start </SFXEvent_Activate><SFXEvent_Target_Affected>Shock_Hit</SFXEvent_Target_Affected></Stun_Ability>
    <Stun_Ability Name="Unbound"><SFXEvent_Activate>Never</SFXEvent_Activate></Stun_Ability>
    <Radioactive_Contaminate_Ability Name="Glow"><SFXEvent_Activate>Glow_Start</SFXEvent_Activate>
        <SFXEvent_Radioactive>Glow_Ground</SFXEvent_Radioactive><Spray_Time_In_Secs>2.1</Spray_Time_In_Secs></Radioactive_Contaminate_Ability>
    <Tactical_Bribe_Ability Name="Buy"><SFXEvent_Success>Paid</SFXEvent_Success><SFXEvent_Fail>Poor</SFXEvent_Fail></Tactical_Bribe_Ability>
    <Summon_Ability Name="Call"><SFXEvent_Unit_Summoned>Arrived</SFXEvent_Unit_Summoned></Summon_Ability>
    <Drain_Life_Ability Name="Gather"><Activation_Style>User_Input</Activation_Style>
        <Drain_Radius>100</Drain_Radius><Duration_In_Seconds>2.1</Duration_In_Seconds>
        <Damage_Per_Second>15</Damage_Per_Second><Should_Heal>Yes</Should_Heal></Drain_Life_Ability>
    <Drain_Life_Ability Name="Beam"><Activation_Style>Special_Attack</Activation_Style>
        <Charging_Time_In_Seconds>0.7</Charging_Time_In_Seconds><Max_Drain_Victims>1</Max_Drain_Victims>
        <Drain_Radius>200</Drain_Radius><Duration_In_Seconds>3</Duration_In_Seconds>
        <Damage_Per_Second>30</Damage_Per_Second><Drain_Effect_Name>Spark</Drain_Effect_Name>
        <Drain_Source_Bone_Name>Muzzle_X</Drain_Source_Bone_Name><Drain_Target_Bone_Name>Hip_X</Drain_Target_Bone_Name>
        <SFXEvent_Activate>Zap</SFXEvent_Activate><SFXEvent_Target_Affected>Ouch</SFXEvent_Target_Affected></Drain_Life_Ability>
    <Drain_Life_Ability Name="Invalid"><Activation_Style>Special_Attack</Activation_Style>
        <Charging_Time_In_Seconds>1</Charging_Time_In_Seconds><Max_Drain_Victims>0</Max_Drain_Victims>
        <Drain_Radius>200</Drain_Radius><Duration_In_Seconds>3</Duration_In_Seconds>
        <Damage_Per_Second>30</Damage_Per_Second></Drain_Life_Ability>
    <Force_Lightning_Ability Name="Bolt"><Activation_Style>User_Input</Activation_Style>
        <Lightning_Targets_Radius>125</Lightning_Targets_Radius><Lightning_Max_Targets>3</Lightning_Max_Targets>
        <Lightning_Target_Bone_Name></Lightning_Target_Bone_Name><Start_Lightning_Frame_Number>8</Start_Lightning_Frame_Number>
        <SFXEvent_Activate>Crackle</SFXEvent_Activate><Target_Particle_Effect>Sparks</Target_Particle_Effect>
        <Target_Particle_Bone_Name>Hip_Y, Hip_Z</Target_Particle_Bone_Name>
        <Target_Light_Effect_Type>Color_Flash</Target_Light_Effect_Type><Target_Light_Effect_Color>0.5, 0.25, 1.0</Target_Light_Effect_Color>
        <Target_Light_Effect_Duration>0.5</Target_Light_Effect_Duration>
    </Force_Lightning_Ability>
    <Earthquake_Attack_Ability Name="Quake"><Activation_Style>Special_Attack</Activation_Style>
        <Activation_Chance>0.5</Activation_Chance><Damage_Percentage>0.25</Damage_Percentage>
        <Damage_Interval_In_Secs>0.5</Damage_Interval_In_Secs><SFXEvent_Activate>Rumble</SFXEvent_Activate></Earthquake_Attack_Ability>
    <Generic_Attack_Ability Name="Hit"><Activation_Chance>1</Activation_Chance>
        <Attack_Animation_Speedup>2</Attack_Animation_Speedup><Damage_Frame_Number>5</Damage_Frame_Number>
        <Damage_Amount>42</Damage_Amount></Generic_Attack_Ability>
    <Eat_Attack_Ability Name="Bite"><Activation_Chance>1</Activation_Chance>
        <Attachment_Frame>3</Attachment_Frame><Target_Destruction_Frame>6</Target_Destruction_Frame>
        <Health_Per_Victim>7</Health_Per_Victim><Damage_Type>Damage_Eat</Damage_Type></Eat_Attack_Ability>
    <Arc_Sweep_Attack_Ability Name="Swat"><Activation_Chance>1</Activation_Chance>
        <Arc_Min_Range>10</Arc_Min_Range><Arc_Max_Range>30</Arc_Max_Range>
        <Arc_Width_In_Degrees>180</Arc_Width_In_Degrees><Apply_Damage_Right_To_Left>Yes</Apply_Damage_Right_To_Left>
        <Begin_Applying_Damage_Frame>27</Begin_Applying_Damage_Frame><Attack_Animation_Speedup>0.75</Attack_Animation_Speedup>
        <Damage_Sweep_Time_In_Secs>0.5</Damage_Sweep_Time_In_Secs>
        <Damage_Type> damage_force_whirlwind </Damage_Type></Arc_Sweep_Attack_Ability>
    <Personal_Flame_Thrower_Ability Name="Spray"><Activation_Style>User_Input</Activation_Style>
        <Activation_Max_Range>100</Activation_Max_Range><Damage_Arc_In_Degrees>90</Damage_Arc_In_Degrees>
        <Fire_Time_In_Secs>8</Fire_Time_In_Secs><Damage_Delay_In_Secs>0.5</Damage_Delay_In_Secs>
        <Damage_Amount>225</Damage_Amount></Personal_Flame_Thrower_Ability>
    <Berserker_Ability Name="Rush"><Activation_Style>User_Input</Activation_Style>
        <Berserker_Damage_Range>12</Berserker_Damage_Range><Berserker_Damage>35</Berserker_Damage>
        <Berserker_Speed>5</Berserker_Speed><Berserker_Duration_In_Secs>2.1</Berserker_Duration_In_Secs>
    </Berserker_Ability>
    <Saber_Throw_Ability Name="Throw"><Activation_Style>User_Input</Activation_Style>
        <Saber_Name>Shoot_Proj_Blaster</Saber_Name><Catch_Dist>8</Catch_Dist></Saber_Throw_Ability>
    <Infection_Ability Name="Infect"><Activation_Style>User_Input</Activation_Style>
        <Projectile_Type>Shoot_Proj_Blaster</Projectile_Type><Distance_To_Infect>25</Distance_To_Infect>
        <Duration_Of_Infection>2.1</Duration_Of_Infection><Seconds_To_Infect>0.7</Seconds_To_Infect>
        <Shoot_Anim>BOMBTOSS</Shoot_Anim><Spawn_Frame>3</Spawn_Frame><Damage_Per_Second>7</Damage_Per_Second></Infection_Ability>
    <Arc_Sweep_Attack_Ability Name="Bare"></Arc_Sweep_Attack_Ability>
    <Generic_Attack_Ability Name="Wild"><Activation_Chance>3</Activation_Chance><Damage_Percentage>2</Damage_Percentage>
        <Damage_Amount>-5</Damage_Amount><Activation_Min_Range>-4</Activation_Min_Range></Generic_Attack_Ability>
)xml");
    xml.insert(xml.rfind("</Objects>"), body);
    write_fixture(tree.root, xml);
    write(tree.root / "Art/Models/Test_Frigate_Sword_Throw_00.ala", socket_clip(28, 0x41f00000U));
    write(tree.root / "Art/Models/Test_Frigate_BombToss_00.ala", socket_clip(28, 0x42700000U)); // 60 fps
    write(tree.root / "Art/Models/Test_Frigate_FL_Attack_00.ala", socket_clip(31, 0x42700000U)); // 30 shown frames at 60 fps
    write(tree.root / "XML" / "MovementClassTypeDefs.xml",
        "<MovementClassType><Infantry>Clear | ModSurface</Infantry><ModHover>Clear | Water</ModHover></MovementClassType>");
    const auto constants = tree.root / "XML" / "GameConstants.xml";
    respell_file(constants, "Object_Max_Speed_Multiplier_Space", "Object_Max_Speed_Multiplier_Land");
    respell_file(constants, "Object_Max_Health_Multiplier_Space", "Object_Max_Health_Multiplier_Land");
    const auto land = load_types(tree.root, BattleDomain::land, {"Shoot_Infantry_Company"}, {});
    const auto* unit = land.tables ? land.tables->find("Shoot_Trooper") : nullptr;
    expect(unit && unit->land_attacks.size() == 15, "the land loader rejects an explicit nonpositive victim cap");
    if (!unit || unit->land_attacks.size() != 15) return;
    expect(std::any_of(unit->special_abilities.begin(), unit->special_abilities.end(), [](const auto& special) {
        return special.land_channel && special.land_channel->active_frames == 62;
    }), "TC-05: Force Sight truncates after binary32 multiplication");
    const auto sounds = [&](const Kind kind) {
        const auto row = std::find_if(unit->land_ability_sounds.begin(), unit->land_ability_sounds.end(),
            [&](const auto& item) { return item.kind == kind; });
        return row == unit->land_ability_sounds.end() ? eawr::units::UnitType::AbilitySounds{} : *row;
    };
    expect(unit->land_ability_sounds.size() == 6, "WLAB-85: one row for each bound handler, and none for an unbound one");
    expect(sounds(Kind::stun).look.activate_sfx == "Shock_Start" && sounds(Kind::stun).look.target_sfx == "Shock_Hit",
        "WLAB-85: a handler's own caster and target sounds");
    expect(sounds(Kind::radioactive_contaminate).look.activate_sfx == "Glow_Start"
        && sounds(Kind::radioactive_contaminate).look.object_sfx == "Glow_Ground"
        && sounds(Kind::radioactive_contaminate).loop_frames == 62, "WLAB-85: the ground's sound, and the spray time in whole services");
    expect(sounds(Kind::tactical_bribe).look.success_sfx == "Paid" && sounds(Kind::tactical_bribe).look.fail_sfx == "Poor"
        && sounds(Kind::summon).look.object_sfx == "Arrived" && sounds(Kind::none).look.activate_sfx == "Rumble",
        "WLAB-85: the bribe's answers, the creature's arrival and the attack on structures");
    auto muted = *land.tables;
    for (auto& row : muted.units) row.land_ability_sounds.clear();
    expect(eawr::units::content_identity(muted) == eawr::units::content_identity(*land.tables), "WLAB-85: sounds are no content identity");
    expect(unit->destroy_stunned_over_water, "the stun water destruction flag comes from the victim");
    expect(unit->converted_die_seconds == Fixed::from_ratio(91, 2).value(), "WLAB-83: the converted die time reads as authored");
    expect(unit->burning && unit->burning->damage_per_second == Fixed::from_ratio(1, 2).value()
        && unit->burning->speed == Fixed::from_ratio(5, 4).value() && !unit->burning->targeting && unit->burning->can_stop && !unit->burning->walks,
        "a combustible type keeps its burn rate, speed and targeting rule, an absent stop flag reads yes (WLEN-52), and team "
        "infantry does not walk alone");
    const auto& blast = unit->land_attacks.front();
    expect(blast.kind == Kind::area_effect_stun && blast.duration == 45 && blast.radius == Fixed::from_integer(75).value()
        && blast.filter.applicable_types.size() == 1, "area stun resolves its projectile and victim list");
    expect(std::any_of(unit->abilities.begin(), unit->abilities.end(), [](const auto& ability) {
        return ability.type == "LURE" && ability.target_types.size() == 1 && ability.max_pulses == 3U
            && ability.pulse_frequency_seconds == Fixed::from_ratio(1, 2).value();
    }), "Lure keeps the target list and authored pulse limits");
    const auto rows = std::span{unit->land_attacks}.subspan(1);
    expect(rows[0].kind == Kind::stun && rows[0].duration == 62 && !rows[0].travel
        && rows[0].radius == Fixed::from_integer(90).value(), "Stun truncates duration and defaults to instant travel");
    expect(rows[1].kind == Kind::drain_life && rows[1].heal && !rows[1].max_victims && !rows[1].charge_frames
        && rows[1].duration == 62 && rows[1].amount == Fixed::from_ratio(1, 2).value(),
        "manual Drain keeps the authored heal, uncapped victims and per-frame damage");
    expect(rows[2].look.lightning == "Spark" && rows[2].look.source_bone == "Muzzle_X" && rows[2].look.target_bone == "Hip_X"
        && rows[2].look.activate_sfx == "Zap" && rows[2].look.target_sfx == "Ouch",
        "a drain names its lightning, its bones and its two start sounds");
    expect(rows[2].kind == Kind::drain_life && !rows[2].heal && rows[2].max_victims == 1
        && rows[2].charge_frames == 21 && rows[2].duration == 90 && rows[2].amount == Fixed::from_integer(1).value(),
        "directed Drain decodes its own charge, victim limit and default healing policy");
    expect(rows[3].kind == Kind::force_lightning && rows[3].max_victims == 3
        && rows[3].radius == Fixed::from_integer(125).value(), "Lightning decodes the chain radius and cap");
    expect(!unit->lightning_body_frames, "WLAB-42: a body that outlasts the clip has no value");
    {
        // The 15 frames of the clip are the longest cast. The bodies: persistence and fade, a death clip before them, and none.
        // Everything is authored again on the trooper, whose own type is the body.
        const auto type_file = xml.find("<Death_Fade_Time>3</Death_Fade_Time><Death_Persistence_Duration>5</Death_Persistence_Duration>");
        expect(type_file != std::string::npos, "the fixture authors how long a body stays");
        const auto stays = [&](const std::string& tags, const std::string& category = {}) {
            auto changed = xml;
            const std::string old = "<Death_Fade_Time>3</Death_Fade_Time><Death_Persistence_Duration>5</Death_Persistence_Duration>";
            changed.replace(changed.find(old), old.size(), tags);
            if (!category.empty()) {
                const std::string mask = "<CategoryMask>Fighter</CategoryMask>";
                changed.replace(changed.find(mask, changed.find("<GroundInfantry Name=\"Shoot_Trooper\">")), mask.size(),
                    "<CategoryMask>" + category + "</CategoryMask>");
            }
            write_fixture(tree.root, changed);
            respell_file(constants, "Object_Max_Speed_Multiplier_Space", "Object_Max_Speed_Multiplier_Land");
            respell_file(constants, "Object_Max_Health_Multiplier_Space", "Object_Max_Health_Multiplier_Land");
            respell_file(constants, "</GameConstants>",
                "<Override_Death_Persistence_Duration>0.3</Override_Death_Persistence_Duration></GameConstants>");
            const auto again = load_types(tree.root, BattleDomain::land, {"Shoot_Infantry_Company"}, {});
            const auto* body = again.tables ? again.tables->find("Shoot_Trooper") : nullptr;
            expect(body != nullptr, "the changed trooper loads");
            return body ? body->lightning_body_frames : std::nullopt;
        };
        const std::string brief = "<Death_Fade_Time>0.1</Death_Fade_Time><Death_Persistence_Duration>0.2</Death_Persistence_Duration>";
        const std::string removed = "<Remove_Upon_Death>Yes</Remove_Upon_Death>";
        using Frames = std::optional<std::uint32_t>;
        expect(stays(brief) == Frames{9}, "UA-08: a body fades after its persistence");
        expect(stays(brief + "<Death_Explosions_End>Boom</Death_Explosions_End>") == Frames{6}, "UA-17: a body that explodes does not fade");
        expect(stays("<Death_Fade_Time>0.1</Death_Fade_Time>") == Frames{}, "UA-08: without a persistence the body stays");
        expect(stays(removed) == Frames{0}, "UA-08: without a clip Remove_Upon_Death leaves no body");
        expect(stays(brief, "Infantry") == Frames{12}, "UA-08: the game constant holds the body of infantry");
        expect(stays(brief + "<Death_Clone>Damage_Force_Lightning, No_Such_Type</Death_Clone>") == Frames{},
            "UA-07: the clone of the killing blow is the body, and an unknown one ends no cast");
        write(tree.root / "Art/Models/Test_Frigate_DIE_00.ala", socket_clip(5, 0x41f00000U)); // 4 shown frames at 30 fps
        expect(stays(brief) == Frames{13} && stays(removed) == Frames{}, "UA-08: a death clip plays first, and then nothing removes the body at once");
    }
    expect(rows[3].cast_frames == 15 && rows[3].bolt_frames == 4,
        "WLAB-42: the clip holds the caster, and the authored start frame counts on the clip");
    const auto& look = rows[3].look;
    expect(look.lightning == "Force_Lightning" && look.source_bone == "B_HAND_L" && look.target_bone.empty(),
        "WLAB-87: an absent tag keeps the handler's own name, an empty one names nothing");
    using eawr::sim::tactical::HealingLightKind;
    expect(look.activate_sfx == "Crackle" && look.target_sfx.empty() && look.owner_particle.empty() && look.owner_light.frames == 0
        && look.target_particle == "Sparks" && look.target_bones == std::vector<std::string>{"Hip_Y", "Hip_Z"}
        && look.target_light.kind == HealingLightKind::color_flash && look.target_light.frames == 15
        && look.target_light.colour[1] == Fixed::from_ratio(1, 4).value(), "WLAB-87: the cast's sound, particle and light are read");
    expect(rows[4].kind == Kind::none && rows[4].interval == 15 && rows[4].chance == Fixed::from_ratio(1, 2).value()
        && rows[4].percentage == Fixed::from_ratio(1, 4).value(), "Earthquake decodes its attack roll and cadence");
    using Style = eawr::sim::tactical::LandAttackStyle;
    expect(rows[5].style == Style::generic && rows[5].damage_frame == 3 && rows[5].amount == Fixed::from_integer(42).value(),
        "Generic attack rounds a fractional damage frame up after speedup");
    expect(rows[6].style == Style::eat && rows[6].attach_frame == 3 && rows[6].damage_frame == 6
        && rows[6].heal_amount == Fixed::from_integer(7).value(), "Eat reads attachment, destruction and healing");
    expect(rows[7].style == Style::sweep && rows[7].arc_width == Fixed::from_ratio(1, 2).value()
        && rows[7].arc_min == Fixed::from_integer(10).value() && rows[7].arc_max == Fixed::from_integer(30).value()
        && rows[7].damage_frame == 36 && rows[7].travel == 20 && rows[7].reverse_sweep,
        "sweep reads width in turns, radii, speedup, duration and direction");
    using eawr::sim::tactical::DamageKind;
    expect(rows[5].damage_kind == DamageKind::unspecified && rows[6].damage_kind == DamageKind::eat
        && rows[7].damage_kind == DamageKind::force_whirlwind, "UA-07: a creature attack keeps its authored damage kind");
    expect(rows[8].kind == Kind::flame_thrower && rows[8].arc_width == Fixed::from_ratio(1, 4).value()
        && rows[8].duration == 240 && rows[8].damage_frame == 15 && rows[8].radius == Fixed::from_integer(100).value(),
        "spray uses its activation range, authored cone and delay");
    expect(rows[9].kind == Kind::berserker && rows[9].duration == 62 && rows[9].speed == Fixed::from_integer(5).value()
        && rows[9].radius == Fixed::from_integer(12).value() && rows[9].amount == Fixed::from_integer(35).value(),
        "Berserker truncates its duration and reads speed, radius and damage");
    expect(rows[10].kind == Kind::saber_throw && rows[10].saber_name == "Shoot_Proj_Blaster"
        && rows[10].speed == Fixed::from_integer(11).value()
        && rows[10].damage_frame == 5 && !rows[10].shield_damage && rows[10].projectile_damage == "Damage_Blaster"
        && rows[10].catch_distance == Fixed::from_integer(8).value() && rows[10].amount == Fixed::from_integer(2).value(),
        "Saber Throw keeps the named object for rendering and resolves its speed, damage and catch distance");
    // WLAB-66: Spawn_Frame 3 and the release count clip frames, two per tick here.
    expect(rows[11].kind == Kind::infection && rows[11].damage_frame == 2 && rows[11].duration == 62
        && rows[11].toss_release_frame == 13 && !rows[11].shield_damage
        && rows[11].projectile_damage == "Damage_Blaster"
        && rows[11].interval == 21 && rows[11].radius == Fixed::from_integer(25).value()
        && rows[11].periodic_damage == Fixed::from_integer(7).value(), "Infection resolves projectile and pulse timing");
    // WLAB-48: 180 degrees x 0.75 / (0.5 s x 30) is 9 degrees a service, twenty slices.
    expect(rows[7].arc_step.raw() >= Fixed::from_ratio(1, 40).value().raw() - 1
        && rows[7].arc_step.raw() <= Fixed::from_ratio(1, 40).value().raw() + 1,
        "the sweep pace scales with the animation speedup");
    // WLAB-49: the destruction frame deals a fixed amount, whatever the authored share.
    expect(rows[6].percentage == Fixed{} && rows[6].amount == Fixed::from_integer(999999).value(),
        "Eat destroys its victim with the fixed amount");
    // WLAB-48: an unauthored sweep is certain, 90 degrees wide between 10 and 90, one second long and right to left.
    expect(rows[12].style == Style::sweep && rows[12].chance == Fixed::from_integer(1).value()
        && rows[12].arc_width == Fixed::from_ratio(1, 4).value() && rows[12].arc_min == Fixed::from_integer(10).value()
        && rows[12].arc_max == Fixed::from_integer(90).value() && rows[12].travel == 30 && rows[12].reverse_sweep,
        "an unauthored sweep takes the handler's own defaults");
    // WLAB-48..50: chance and percentage are bounded to one, a negative amount or range to zero.
    expect(rows[13].style == Style::generic && rows[13].chance == Fixed::from_integer(1).value()
        && rows[13].percentage == Fixed::from_integer(1).value() && rows[13].amount == Fixed{}
        && rows[13].range.activation_min == Fixed{}, "creature attacks bound their chance, share, amount and range");
}

void land_combat_rows() {
    using eawr::sim::tactical::object_weapon;
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), combat_xml());
    const auto interval = [&](std::string_view start, std::string_view value) {
        xml.insert(xml.find(start) + start.size(),
            "<MovementPredictionInterval>" + std::string(value) + "</MovementPredictionInterval>");
    };
    interval(R"(<Container Name="Shoot_Team">)", "4");
    interval(R"(<GroundVehicle Name="Shoot_Tank">)", "5");
    write_fixture(tree.root, xml);
    write(tree.root / "XML" / "MovementClassTypeDefs.xml",
        "<MovementClassType><Infantry>Clear | ModSurface</Infantry><ModHover>Clear | Water</ModHover></MovementClassType>");
    const auto constants = tree.root / "XML" / "GameConstants.xml";
    respell_file(constants, "Object_Max_Speed_Multiplier_Space", "Object_Max_Speed_Multiplier_Land");
    respell_file(constants, "Object_Max_Health_Multiplier_Space", "Object_Max_Health_Multiplier_Land");
    respell_file(constants, "</GameConstants>", "<Damage_To_Armor_Mod> Damage_Blaster, Armor_Infantry, 0.8 </Damage_To_Armor_Mod>"
        "<WalkAnimationCutoff>0.6</WalkAnimationCutoff><MoveBlendTime>0.5</MoveBlendTime>"
        "<Garrisoned_Max_Attack_Distance_Multiplier>1.5</Garrisoned_Max_Attack_Distance_Multiplier>"
        "<Force_Ability_Disable_Time>0.5</Force_Ability_Disable_Time>"
        "<Spread_Out_Spacing_Coefficient>1.8</Spread_Out_Spacing_Coefficient>"
        "<MinLandPredictionDistance>70</MinLandPredictionDistance>"
        "<LandPredictionTimeInterval>2</LandPredictionTimeInterval>"
        "<Fleeing_Infantry_Speed_Bonus> 1.5 </Fleeing_Infantry_Speed_Bonus></GameConstants>");
    // LC-110: a mod's own faction, an explicit false and an absent tag. No faction name is special.
    write(tree.root / "XML" / "FactionFiles.xml", "<Faction_Files><File>scatter_factions.xml</File></Faction_Files>");
    write(tree.root / "XML" / "scatter_factions.xml", "<Factions><Faction Name=\"Runners\"><Scatters_From_Crushers> true </Scatters_From_Crushers></Faction>"
        "<Faction Name=\"Stoics\"><Scatters_From_Crushers> false </Scatters_From_Crushers></Faction><Faction Name=\"Silent\"/></Factions>");
    const std::vector<std::string> companies{"Shoot_Infantry_Company", "Shoot_Armor_Company"};
    const auto land = load_types(tree.root, BattleDomain::land, companies, {"Shoot_Wall", "Shoot_Rocket_Gun", "Shoot_Bad_Swap_Gun"});
    if (!land.tables) return;
    const auto& tables = *land.tables;
    const auto constant = [&](const std::string_view tag) -> std::optional<Fixed> {
        for (const auto& row : tables.land_animation_constants) if (row.tag == tag) return row.value;
        return std::nullopt;
    };
    expect(constant("WalkAnimationCutoff") == Fixed::from_decimal("0.6").value()
        && constant("MoveBlendTime") == Fixed::from_decimal("0.5").value(),
        "WLAN-03/06: authored game constants reach the presentation inputs");
    {
        std::optional<Fixed> garrisoned;
        for (const auto& row : tables.constants.scalars) if (row.tag == "Garrisoned_Max_Attack_Distance_Multiplier") garrisoned = row.value;
        expect(garrisoned == Fixed::from_decimal("1.5").value(), "LC-102: a land load reads the garrisoned range multiplier");
    }
    {
        std::optional<Fixed> disable_time;
        for (const auto& row : tables.constants.scalars) if (row.tag == "Force_Ability_Disable_Time") disable_time = row.value;
        expect(disable_time == Fixed::from_decimal("0.5").value(), "WLAB-08: a land load reads the Force disabling time");
    }
    {
        std::optional<Fixed> spread;
        for (const auto& row : tables.constants.scalars) if (row.tag == "Spread_Out_Spacing_Coefficient") spread = row.value;
        expect(spread == Fixed::from_decimal("1.8").value(), "WLAB-13: a land load reads the spread-out spacing coefficient");
    }
    {
        std::optional<Fixed> fleeing;
        for (const auto& row : tables.constants.scalars) if (row.tag == "Fleeing_Infantry_Speed_Bonus") fleeing = row.value;
        expect(fleeing == Fixed::from_decimal("1.5").value(), "LC-112: a land load reads the speed factor of fleeing infantry");
        std::optional<Fixed> distance;
        for (const auto& row : tables.constants.scalars) if (row.tag == "MinLandPredictionDistance") distance = row.value;
        expect(distance == Fixed::from_integer(70).value(), "LC-110: a land load reads how far ahead a crusher is seen");
        const auto has_scalar = [&](std::string_view tag, Fixed value) {
            return std::any_of(tables.constants.scalars.begin(), tables.constants.scalars.end(),
                [&](const auto& row) { return row.tag == tag && row.value == value; });
        };
        expect(has_scalar("LandPredictionTimeInterval", Fixed::from_integer(2).value()), "WLPA-57 reads the route interval");
        expect(std::any_of(tables.land_companies.begin(), tables.land_companies.end(), [](const auto& company) {
            return company.id == "Shoot_Infantry_Company" && company.team_prediction_interval == Fixed::from_integer(4).value();
        }) && std::any_of(tables.land_companies.begin(), tables.land_companies.end(), [](const auto& company) {
            return company.id == "Shoot_Armor_Company" && !company.locomotion.empty()
                && company.locomotion.front().prediction_interval == Fixed::from_integer(5).value();
        }), "WLPA-54 reads movement prediction separately for a team type and an individual");
        expect(tables.land_scattering_factions == std::vector<std::uint64_t>{eawr::assets::object_type_crc("Runners")},
            "LC-110: only a faction that authors Scatters_From_Crushers true scatters");
        const auto combat = eawr::units::combat_table(tables);
        expect(combat && combat.value().land_scattering_factions == tables.land_scattering_factions, "LC-110: the factions reach combat");
    }
    {
        // WLAB-15: STIM_PACK's self-damage share reaches the land ability row; only STIM_PACK carries it.
        const auto* body = tables.find("Shoot_Trooper");
        std::vector<eawr::core::Diagnostic> notes;
        const auto abilities = eawr::units::land_ability_table(tables, eawr::units::ContentErrors::strict, &notes);
        const auto* profile = abilities && body ? abilities.value().find(eawr::assets::object_type_crc(body->id)) : nullptr;
        const auto stim = profile ? eawr::sim::tactical::ability_slot(*profile, eawr::sim::tactical::AbilityKind::stim_pack) : std::nullopt;
        const auto sprint = profile ? eawr::sim::tactical::ability_slot(*profile, eawr::sim::tactical::AbilityKind::sprint) : std::nullopt;
        expect(body && stim && sprint && profile->abilities[*stim].activation_damage == Fixed::from_decimal("0.3").value()
            && profile->abilities[*stim].modifiers.speed == Fixed::from_integer(2).value()
            && profile->abilities[*stim].modifiers.weapon_delay == Fixed::from_decimal("0.5").value()
            && profile->abilities[*sprint].activation_damage == Fixed{},
            "WLAB-15: Damage_Percent_When_Activated and the row multipliers reach the land STIM_PACK profile");
        expect(profile && eawr::sim::tactical::ability_slot(*profile, eawr::sim::tactical::AbilityKind::stealth)
            && eawr::sim::tactical::ability_slot(*profile, eawr::sim::tactical::AbilityKind::force_cloak)
            && profile->special.size() == 2 && profile->special[0].stealth_transition == Fixed::from_decimal("0.25").value()
            && profile->special[1].stealth_transition == Fixed::from_decimal("0.5").value(),
            "WLAB-31/58: the named land cloak handlers retain their individual transitions");
        // WLAB-16: JET_PACK's Effective_Radius reaches its row, and the locomotor names reach the type.
        const auto jet = profile ? eawr::sim::tactical::ability_slot(*profile, eawr::sim::tactical::AbilityKind::jet_pack) : std::nullopt;
        expect(jet && profile->abilities[*jet].effective_radius == Fixed::from_integer(150).value()
            && profile->abilities[*jet].recharge_frames == 45 * 30 && profile->abilities[*jet].expiration_frames == 0,
            "WLAB-16: JET_PACK reads its Effective_Radius and recharges from the switch");
        expect(body && body->uses_multiple_locomotors && body->primary_locomotor_name == "WALK_LOCOMOTOR"
            && body->secondary_locomotor_name == "JETPACK_LOCOMOTOR",
            "WLAB-16: a land type that uses several locomotors keeps their names");
        const auto* tank_body = tables.find("Shoot_Tank");
        expect(tank_body && !tank_body->uses_multiple_locomotors && tank_body->secondary_locomotor_name.empty(),
            "WLAB-16: a type that does not use several keeps no names");
        // WLAB-16 (#7084): the flight tags of a type that uses several locomotors reach its row; a type that does not has none.
        const auto close = [](const Fixed a, const Fixed b) {
            return (a.raw() > b.raw() ? a.raw() - b.raw() : b.raw() - a.raw()) <= Fixed::scale / 1000;
        };
        expect(body && body->land_jump && close(body->land_jump->alternate_max_speed, Fixed::from_decimal("2.5").value())
            && close(body->land_jump->max_lift, Fixed::from_decimal("0.6").value())
            && close(body->land_jump->hover_offset, Fixed::from_integer(16).value())
            && body->land_jump->alternate_rate_of_turn && close(*body->land_jump->alternate_rate_of_turn, Fixed::from_integer(6).value()),
            "WLAB-16: Alternate_Max_Speed, Max_Lift, Hover_Offset and Alternate_Max_Rate_Of_Turn reach the type's flight row");
        expect(tank_body && !tank_body->land_jump, "WLAB-16: a type that does not use several locomotors has no flight row");
    }
    // The companies pull their members in: no second pass over the member names.
    const auto* trooper = tables.find("Shoot_Trooper");
    const auto* tank = tables.find("Shoot_Tank");
    const auto* tank_mod = tables.find("Shoot_Tank_Mod");
    const auto* wall = tables.find("Shoot_Wall");
    expect(wall && wall->ranged_target_z_adjust == Fixed::from_integer(6).value(),
        "WWP-72: a land type that omits Ranged_Target_Z_Adjust is aimed at 6 above its position");
    expect(trooper && tank && tank_mod && wall, "LS-P1: land members and a damageable static load as unit types");
    if (!trooper || !tank || !tank_mod || !wall) return;
    const auto number = [](const std::int64_t whole) { return Fixed::from_integer(whole).value(); };
    expect(trooper->model == "test_frigate" && trooper->model_path == "data/art/models/test_frigate.alo",
        "LS-P1: the land body reads Land_Model_Name through the domain selector");
    expect(trooper->hull == number(48) && trooper->armor_type == "Armor_Infantry" && trooper->shield_armor_type == "Shield_Default"
            && trooper->shield_points == Fixed{} && trooper->damage_type == "Damage_Blaster",
        "LS-P1: infantry health, armor and shield rows");
    expect(trooper->targeting_max_attack_distance == number(150) && trooper->targeting_stickiness_seconds == number(2)
            && trooper->idle_chase_range == number(200) && trooper->guard_chase_range == number(250)
            && trooper->attack_move_response_range == number(300) && trooper->ranged_target_z_adjust == number(3)
            && trooper->targeting_priority_set == "Frigate" && trooper->targeting_priority_set_index != eawr::units::no_index,
        "LS-P1: infantry targeting, chase and aim rows");
    expect(trooper->living_projectile_collision && trooper->dead_projectile_collision && !tank->dead_projectile_collision
            && trooper->death_clones == std::vector<std::string>{"Damage_Blaster, Shoot_Trooper_Death"}
            && trooper->death_fade_time == number(3) && trooper->death_persistence_duration == number(5),
        "LS-P1: infantry projectile collision and death rows");
    expect(trooper->weapon && trooper->weapon->projectile == "Shoot_Proj_Blaster" && trooper->weapon->damage == number(3)
            && trooper->weapon->min_recharge_seconds == Fixed::from_decimal("1.5").value() && trooper->weapon->pulse_count == 2U
            && trooper->weapon->pulse_delay_seconds == Fixed::from_decimal(".2").value() && trooper->weapon->inaccuracy.size() == 1
            && trooper->weapon->projectile_index != eawr::units::no_index,
        "LS-P1: infantry weapon rows (projectile, damage, recharge, pulses, scatter)");
    expect(tank->hull == number(100) && tank->weapon && tank->weapon->pulse_count == 4U && !tank->weapon->damage
            && tank->targeting_max_attack_distance == number(200) && tank->armor_type == "Armor_Tank",
        "LS-P1: tank rows; an object without its own Projectile_Damage keeps the projectile row's");
    expect(wall->hull == number(500) && wall->living_projectile_collision && !wall->weapon,
        "LS-P1: a damageable static loads its durability and collision rows");
    expect(wall->force_disable_range == number(150) && !trooper->force_disable_range && !tank->force_disable_range,
        "WLAB-08: DISABLE_FORCE_ABILITIES with its range makes a Force-disabling carrier row; other types have none");
    // WLAB-18, WLAB-19, WLAB-71 (#3239): the projectile type count, the second projectile, the attack-mode flags of the object
    // weapon and the nested permanent swap decode.
    {
        const auto* gun = tables.find("Shoot_Rocket_Gun");
        const auto* bad = tables.find("Shoot_Bad_Swap_Gun");
        expect(gun != nullptr, "WLAB-19/71: the several-projectile fixture type loads");
        expect(bad != nullptr, "WLAB-71: the single-projectile swap fixture type loads");
        if (gun && bad) {
            expect(gun->projectile_type_count == 2U && gun->alternate_projectile == "Shoot_Proj_Rocket"
                    && gun->alternate_projectile_index != eawr::units::no_index
                    && gun->weapon && gun->weapon->projectile == "Shoot_Proj_Blaster",
                "WLAB-19: a land body keeps its projectile type count and the second projectile; the first stays the weapon's own");
            expect(trooper->projectile_type_count == 1U && trooper->alternate_projectile.empty()
                    && trooper->alternate_projectile_index == eawr::units::no_index,
                "WLAB-19: a land body with one projectile type has no second projectile");
            expect(gun->weapon && !gun->weapon->fire_in_rocket_mode && gun->weapon->fire_in_normal_mode
                    && trooper->weapon && trooper->weapon->fire_in_rocket_mode && trooper->weapon->fire_in_normal_mode,
                "WLAB-18: a land object weapon reads Fire_Weapon_When_In_Rocket_Attack_Mode; both modes default to Yes");
            expect(gun->permanent_weapon_swap && gun->permanent_weapon_swap->name == "Shoot_Swap"
                    && gun->permanent_weapon_swap->weapon_index == 1U && gun->permanent_weapon_swap->initially_enabled
                    && gun->permanent_weapon_swap->automatic && !trooper->permanent_weapon_swap,
                "WLAB-71: the nested Permanent_Weapon_Swap_Ability decodes (Weapon_Index, Initially_Enabled, Ground_Automatic)");
            expect(bad->permanent_weapon_swap && bad->projectile_type_count == 1U,
                "WLAB-71: the decode keeps the row for a type with one projectile type; the content binding drops it");
        }
    }
    const auto* flare_gun = tables.find("Shoot_Rocket_Gun"); // the type that holds the ability and its handler
    const auto flare_sounds = flare_gun ? flare_gun->land_ability_sounds : decltype(flare_gun->land_ability_sounds){};
    const auto flare = std::find_if(flare_sounds.begin(), flare_sounds.end(),
        [](const auto& row) { return row.kind == eawr::sim::tactical::AbilityKind::shield_flare; });
    expect(flare != flare_sounds.end() && flare->look.owner_particle == "Shoot_Bubble"
            && flare->look.owner_bones == std::vector<std::string>{"Core", "Hull"} && flare->look.activate_sfx == "Shoot_Hum"
            && flare->look.owner_light.frames == 45 && flare->look.owner_light.pulses == 1
            && flare->look.owner_light.colour[1] == Fixed::from_ratio(1, 2).value(),
        "WLAB-86: a flare keeps the particle and the light of its handler beside the sound");
    // A tag change reaches the row: the variant changes tags only.
    expect(tank_mod->hull == number(150) && tank_mod->weapon && tank_mod->weapon->damage == number(6)
            && tank_mod->targeting_max_attack_distance == number(250) && tank_mod->weapon->pulse_count == 4U,
        "LS-P1: a variant's changed tags flow to the rows, with no name list");
    const auto projectile = std::find_if(tables.projectiles.begin(), tables.projectiles.end(),
        [](const auto& row) { return row.id == "Shoot_Proj_Blaster"; });
    expect(projectile != tables.projectiles.end() && projectile->max_speed == number(11)
            && projectile->max_flight_distance == number(400) && projectile->damage == number(2)
            && projectile->damage_type == "Damage_Blaster",
        "LS-P1: the blaster projectile row loads by name");

    // The binding turns the rows into the content's durability and combat tables.
    eawr::skirmish::LandContentInputs inputs;
    inputs.unverified_passability_bits = {{"Clear", 1}, {"ModSurface", 8}, {"Water", 4}};
    inputs.collision_class_order = {{"Infantry", 7}, {"Vehicle", 9}};
    inputs.contacts = {100, 5, Fixed{}, Fixed{}};
    const auto built = eawr::skirmish::build_land_bindings(tables, companies, inputs);
    expect(static_cast<bool>(built), "LS-P1: the stock-shaped companies bind");
    if (!built) return;
    const auto& bound = built.value();
    // WLAB-08: the carrier and the window bind into the content. 0.5 s is 15 whole frames on top of the stock three.
    expect(bound.land.force_disablers.size() == 1 && bound.land.force_disablers.front().type == eawr::assets::object_type_crc("Shoot_Wall")
            && bound.land.force_disablers.front().range == number(150) && bound.land.force_disable_frames == 18U,
        "WLAB-08: the carrier row binds with its radius, and an authored time of 0.1 s or more adds its frames to the stock three");
    // WLAB-13, WLAB-16, #3239: the spread-out coefficient, the multi-locomotor types and the ability effects bind into the content.
    expect(bound.land.spread_out_spacing == Fixed::from_decimal("1.8").value()
            && bound.land.multi_locomotor_types == std::vector<eawr::sim::tactical::TypeId>{eawr::assets::object_type_crc("Shoot_Trooper")}
            && bound.land.ability_effects && bound.land.ability_effects->find(eawr::sim::tactical::AbilityKind::jet_pack) != nullptr
            && bound.land.ability_effects->find(eawr::sim::tactical::AbilityKind::deploy) != nullptr,
        "WLAB-13/16: the spacing coefficient, the types with a secondary locomotor and the G2 effects bind");
    // WLAB-16 (#7084): the flight row binds as ratios over the type's Max_Speed (1 here), the hover height and the default take-off
    // wait of 2.5 s (75 whole frames) for a type the measured table does not name.
    {
        const auto near = [](const Fixed a, const Fixed b) {
            return (a.raw() > b.raw() ? a.raw() - b.raw() : b.raw() - a.raw()) <= Fixed::scale / 1000;
        };
        expect(bound.land.jumps.size() == 1 && bound.land.jumps.front().type == eawr::assets::object_type_crc("Shoot_Trooper")
                && near(bound.land.jumps.front().cruise_ratio, Fixed::from_decimal("2.5").value())
                && near(bound.land.jumps.front().lift_ratio, Fixed::from_decimal("0.6").value())
                && near(bound.land.jumps.front().hover, Fixed::from_integer(16).value())
                && bound.land.jumps.front().takeoff_frames == 75U,
            "WLAB-16: the flight row binds as speed and lift ratios over Max_Speed, the hover height and the take-off wait");
    }
    // WLAB-19, WLAB-71: only the type with several projectile types binds a swap row, carrying its permanent index.
    expect(bound.land.weapon_swaps.size() == 1 && bound.land.weapon_swaps.front().type == eawr::assets::object_type_crc("Shoot_Rocket_Gun")
            && bound.land.weapon_swaps.front().permanent == std::optional<std::uint8_t>(std::uint8_t{1})
            && bound.land.ability_effects->find(eawr::sim::tactical::AbilityKind::swap_weapons) != nullptr
            && bound.land.ability_effects->find(eawr::sim::tactical::AbilityKind::rocket_attack) != nullptr,
        "WLAB-19/71: the weapon swap rows and the ROCKET_ATTACK and SWAP_WEAPONS effects bind into the content");
    const auto* modes = bound.abilities.find(eawr::assets::object_type_crc("Shoot_Rocket_Gun"));
    const auto* focus = bound.abilities.find(eawr::assets::object_type_crc("Shoot_Bad_Swap_Gun"));
    expect(modes && modes->abilities.size() == 2 && modes->abilities[0].fixed_inaccuracy == number(4)
            && modes->abilities[1].shield_flare && modes->abilities[1].shield_flare->radius == number(42)
            && modes->abilities[1].shield_flare->max_damage == number(6) && modes->abilities[1].expiration_frames == 15
            && modes->abilities[1].recharge_at_activation && modes->abilities[1].recharge_frames == 270,
        "barrage and named flare settings reach the physical carrier");
    expect(modes && !modes->abilities.empty() && modes->abilities[0].target_z_offset == number(4),
        "WLAB-35: the Barrage mark's authored aim height reaches the land carrier");
    expect(focus && focus->abilities.size() == 2
            && ability_slot(*focus, eawr::sim::tactical::AbilityKind::maximum_firepower) == 0U
            && ability_slot(*focus, eawr::sim::tactical::AbilityKind::barrage) == 1U
            && focus->abilities.front().modifiers.weapon_delay == number(0)
            && focus->special.size() == 1 && focus->special.front().name == "Shoot_Focus",
        "maximum firepower binds its named handler and zero delay");
    const auto check_modes = [&](const auto& bindings, const Fixed barrage_speed) {
        const auto id = eawr::assets::object_type_crc("Shoot_Bad_Swap_Gun");
        const auto* abilities = bindings.abilities.find(id);
        const auto* fire = bindings.combat.find(id);
        expect(abilities && ability_slot(*abilities, eawr::sim::tactical::AbilityKind::maximum_firepower)
                && ability_slot(*abilities, eawr::sim::tactical::AbilityKind::barrage)
                && fire && !fire->weapons.empty() && fire->weapons.front().maximum_firepower_shot
                && fire->weapons.front().maximum_firepower_shot->speed == number(7)
                && fire->weapons.front().barrage_shot && fire->weapons.front().barrage_shot->speed == barrage_speed,
            "both modes keep their own projectile binding even when they share a carrier");
    };
    check_modes(bound, number(11));
    auto shared = tables;
    for (auto& unit : shared.units) if (unit.id == "Shoot_Bad_Swap_Gun" && unit.abilities.size() == 2) {
        unit.abilities[1].projectile_index = unit.abilities[0].projectile_index;
        unit.abilities[1].projectile_override = unit.abilities[0].projectile_override;
    }
    const auto control = eawr::skirmish::build_land_bindings(shared, companies, inputs);
    expect(static_cast<bool>(control), "shared projectile control binds");
    if (control) check_modes(control.value(), number(7));
    const auto* swap_fire = bound.combat.find(eawr::assets::object_type_crc("Shoot_Rocket_Gun"));
    expect(swap_fire && !swap_fire->weapons.empty() && swap_fire->weapons.front().ability_shot
            && swap_fire->weapons.front().ability_shot->speed == number(7),
        "WLAB-71: the second authored projectile reaches the object weapon");
    const auto* trooper_life = durability_row(bound.durability, "Shoot_Trooper");
    const auto* tank_life = durability_row(bound.durability, "Shoot_Tank_Mod");
    // The land health multiplier is the fixture's 1.5.
    expect(trooper_life && trooper_life->max_hull == number(72) && trooper_life->max_shields == Fixed{}
            && tank_life && tank_life->max_hull == number(225) && durability_row(bound.durability, "Shoot_Wall"),
        "LS-P1: durability rows scale health by the land multiplier and carry no shield");
    // LR6-18. Omitted height and explicit zero aim alike for combat but
    // give different flight endpoints before the outbound climb.
    for (const int adjustment : {-1, 0, 6}) {
        auto variant = tables;
        for (auto& unit : variant.units) {
            if (unit.id != "Shoot_Trooper") continue;
            if (adjustment < 0) unit.ranged_target_z_adjust.reset();
            else unit.ranged_target_z_adjust = number(adjustment);
        }
        const auto result = eawr::skirmish::build_land_bindings(variant, companies, inputs);
        const auto* profile = result ? result.value().combat.find(eawr::assets::object_type_crc("Shoot_Trooper")) : nullptr;
        expect(profile && profile->flight_target_adjustment().raw() + number(35).raw() == number(adjustment == 0 ? 35 : 41).raw()
                && profile->ranged_target_z_adjust == number(adjustment < 0 ? 0 : adjustment),
            "LR6-18: missing, zero and six give flight target heights 41, 35 and 41");
    }
    const auto* trooper_fire = bound.combat.find(eawr::assets::object_type_crc("Shoot_Trooper"));
    const auto* tank_fire = bound.combat.find(eawr::assets::object_type_crc("Shoot_Tank_Mod"));
    expect(trooper_fire && trooper_fire->living_projectile_collision && trooper_fire->max_attack_distance == number(150)
            && trooper_fire->ranged_target_z_adjust == number(3) && trooper_fire->weapons.size() == 1
            && trooper_fire->weapons.front().hardpoint == object_weapon && trooper_fire->weapons.front().range == number(150)
            && trooper_fire->weapons.front().min_recharge_hundredths == 150U && trooper_fire->weapons.front().pulse_count == 2U
            && trooper_fire->weapons.front().pulse_delay_frames > 0U && trooper_fire->weapons.front().shot
            && trooper_fire->weapons.front().shot->damage == number(3) && trooper_fire->weapons.front().shot->shield_damage == false
            && trooper_fire->weapons.front().shot->inaccuracy.size() == 1,
        "LS-P1: combat rows carry range, rate, pulses, damage and scatter");
    expect(tank_fire && tank_fire->weapons.size() == 1 && tank_fire->weapons.front().pulse_count == 4U
            && tank_fire->weapons.front().shot && tank_fire->weapons.front().shot->damage == number(6)
            && tank_fire->weapons.front().range == number(250),
        "LS-P1: a tag change flows through to the combat row");
    // The 0.8 table entry is the damage x armor row the shot hits an infantry hull with.
    expect(bound.durability.damage && !bound.durability.damage->armor_mods.empty() && bound.durability.damage->damage_types > 0
            && bound.durability.damage->armor_types > 0,
        "LS-P1: the damage x armor table rides in the durability table");
    expect(bound.static_notes.empty() || std::none_of(bound.static_notes.begin(), bound.static_notes.end(),
            [](const auto& note) { return note.find("skipped unit type") != std::string::npos; }),
        "LS-P1: no stock-shaped type is skipped from the combat table");

    // A second build is the same content; a changed tag moves the binding identity; strict refuses what skip names.
    const auto again = eawr::skirmish::build_land_bindings(tables, companies, inputs);
    expect(again && again.value().identity == bound.identity && again.value().combat == bound.combat,
        "LS-P1: the combat content builds deterministically");
    {
        auto variant = tables;
        const auto factor = Fixed::from_ratio(1, 2).value();
        for (auto& unit : variant.units) if (unit.id == "Shoot_Trooper") unit.land_cover_damage_factor = factor;
        const auto cover = eawr::skirmish::build_land_bindings(variant, companies, inputs);
        const auto type = eawr::assets::object_type_crc("Shoot_Trooper");
        expect(bound.land.cover_damage_factors.empty() && cover && cover.value().land.cover_damage_factors.size() == 1
                && cover.value().land.cover_damage_factors.contains(type) && cover.value().land.cover_damage_factors.at(type) == factor
                && cover.value().identity != bound.identity && eawr::units::content_identity(variant) == eawr::units::content_identity(tables),
            "LC-21: only the land binding hashes the effective factor of a selected body");
        for (auto& unit : variant.units) if (unit.id == "Shoot_Trooper") unit.land_cover_damage_factor = Fixed::from_ratio(1, 4).value();
        const auto stronger = eawr::skirmish::build_land_bindings(variant, companies, inputs);
        expect(stronger && cover && stronger.value().identity != cover.value().identity,
            "LC-21: the bound value itself enters land identity");
        const std::vector<std::string> armor{"Shoot_Armor_Company"};
        const auto without = eawr::skirmish::build_land_bindings(tables, armor, inputs);
        const auto excluded = eawr::skirmish::build_land_bindings(variant, armor, inputs);
        expect(without && excluded && excluded.value().land.cover_damage_factors.empty()
                && excluded.value().identity == without.value().identity,
            "LC-21: an unselected company's factor does not change the binding");
    }
    auto edited = tables;
    for (auto& unit : edited.units)
        if (unit.id == "Shoot_Trooper" && unit.weapon) unit.weapon->damage = number(4);
    const auto moved = eawr::skirmish::build_land_bindings(edited, companies, inputs);
    expect(moved && moved.value().identity != bound.identity, "LS-P1: a weapon row change moves the land content identity");

    auto malformed_static = tables;
    malformed_static.unresolved.push_back({"Shoot_Wall", "Tactical_Health", "bad", "malformed synthetic health"});
    const auto noted_static = eawr::skirmish::build_land_bindings(malformed_static, companies, inputs);
    expect(noted_static && std::any_of(noted_static.value().static_notes.begin(), noted_static.value().static_notes.end(),
        [](const auto& note) { return note.find("Shoot_Wall") != std::string::npos; }),
        "an unresolved static combat row is named in binding notes while its obstacle geometry remains usable");

    // Without a damageable or armed type the binding carries no combat tables (movement-only content).
    auto bare = tables;
    for (auto& unit : bare.units) { unit.hull.reset(); unit.weapon.reset(); }
    const auto bare_bound = eawr::skirmish::build_land_bindings(bare, companies, inputs);
    expect(bare_bound && bare_bound.value().combat.profiles.empty() && bare_bound.value().durability.profiles.empty(),
        "LS-P1: tables without combat rows bind empty combat and durability");

    // Space is untouched by the land rows: a space load of the same data is identical with and without the land objects.
    TempTree space_tree;
    write_fixture(space_tree.root, xml);
    const auto space_with = load_types(space_tree.root, BattleDomain::space, {"Skirmish_Test_Base", "Test_Frigate"});
    TempTree plain;
    write_fixture(plain.root, units_xml("3600", "Unit_Select_Test"));
    const auto space_without = load_types(plain.root, BattleDomain::space, {"Skirmish_Test_Base", "Test_Frigate"});
    expect(space_with.tables && space_without.tables && space_with.tables->projectiles.size() == space_without.tables->projectiles.size()
            && eawr::units::content_identity(*space_with.tables) == eawr::units::content_identity(*space_without.tables),
        "LS-P1: the land combat rows leave the space tables and identity alone");
}

const LandCompany* company(const eawr::units::UnitTables& tables, const std::string_view id) {
    for (const auto& entry : tables.land_companies)
        if (entry.id == id) return &entry;
    return nullptr;
}

std::vector<std::size_t> squad_sizes(const eawr::units::LandCompanyPlan& plan) {
    std::vector<std::size_t> sizes;
    for (const auto& squad : plan.squads) sizes.push_back(squad.members.size());
    return sizes;
}

} // namespace

// L2a (#1450, LC-01..LC-06): land company profiles, the expansion plan and the object-kind routes.
// A raw value times `factor` (the fixture land multiplier 2 times the frame-rate factor), divided by `divisor`.
Fixed converted(const Fixed value, const std::int64_t factor, const std::int64_t divisor = 1) {
    using eawr::sim::math::multiply;
    using eawr::sim::math::divide;
    return divide(multiply(value, Fixed::from_integer(factor).value()).value(), Fixed::from_integer(divisor).value()).value();
}

// LSL-01..11: every land physical tag at -1, 0, a fraction, absent (an empty value reads as absent) and a large value
// binds; none of them refuses the company. The applied meaning per tag is checked where it is defined.
void boundary_values(const eawr::units::UnitTables& tables, const std::span<const std::string> selected,
    const eawr::skirmish::LandContentInputs& inputs) {
    using eawr::units::LandLocomotionData;
    using Field = std::optional<Fixed> LandLocomotionData::*;
    const std::array<std::pair<const char*, Field>, 9> fields{{
        {"OverrideAcceleration", &LandLocomotionData::acceleration}, {"OverrideDeceleration", &LandLocomotionData::deceleration},
        {"Max_Rate_Of_Turn", &LandLocomotionData::rate_of_turn}, {"Stopped_Rate_Of_Turn", &LandLocomotionData::stopped_rate_of_turn},
        {"Scale_Factor", &LandLocomotionData::scale_factor}, {"Custom_Soft_Footprint_Radius", &LandLocomotionData::soft_radius},
        {"Custom_Hard_XExtent", &LandLocomotionData::hard_x}, {"Custom_Hard_YExtent", &LandLocomotionData::hard_y},
        {"FormationSpacing", &LandLocomotionData::formation_spacing}}};
    // LSL-13: 1e11 (inside the fixed range) and the saturated LSL-P1 value (`1e30`, `inf`) bind at the land physical limit.
    const std::array<std::optional<Fixed>, 7> values{Fixed::from_integer(-1).value(), Fixed{}, Fixed::from_decimal("0.5").value(),
        std::nullopt, Fixed::from_integer(100000).value(), Fixed::from_integer(100000000000).value(),
        Fixed::from_raw(std::numeric_limits<std::int64_t>::max())};
    const auto limit = eawr::skirmish::land_physical_limit;
    for (const auto& [tag, field] : fields)
        for (const auto& value : values) {
            auto variant = tables;
            for (auto& member : variant.land_companies.front().locomotion) {
                member.*field = value;
                member.collision_x = Fixed::from_integer(10).value(); member.collision_y = member.collision_x;
            }
            const auto bound = eawr::skirmish::build_land_bindings(variant, selected, inputs);
            expect(static_cast<bool>(bound), std::string("LSL boundary: ") + tag + " binds");
            if (!bound) continue;
            const auto& member = bound.value().land.companies.front().members.front();
            const auto& p = member.locomotion;
            expect(p.maximum_speed >= Fixed{} && p.acceleration >= Fixed{} && p.deceleration >= Fixed{} && p.turn_rate >= Fixed{}
                && p.radius >= Fixed{} && member.hard_x >= Fixed{} && member.hard_y >= Fixed{}
                && member.formation_spacing.value_or(Fixed{}) >= Fixed{}, std::string("LSL boundary: ") + tag + " applies a nonnegative profile");
            expect(p.maximum_speed <= limit && p.acceleration <= limit && p.deceleration <= limit && p.turn_rate <= limit
                && p.radius <= limit && member.hard_x <= limit && member.hard_y <= limit, std::string("LSL-13 boundary: ") + tag + " saturates");
        }
    const auto one_member = [&](auto change) {
        auto variant = tables;
        change(variant.land_companies.front());
        return eawr::skirmish::build_land_bindings(variant, selected, inputs);
    };
    const auto speed = [](const auto& bound) { return bound.value().land.companies.front().members.front().locomotion.maximum_speed; };
    for (const auto& raw : {std::optional<Fixed>{Fixed::from_integer(-1).value()}, std::optional<Fixed>{Fixed{}}}) {
        const auto bound = one_member([&](auto& entry) { for (auto& member : entry.members) member.max_speed = raw; });
        expect(bound && speed(bound) == Fixed{}, "LSL-03: a zero or negative Max_Speed binds an immobile member");
    }
    const auto absent = one_member([](auto& entry) { for (auto& member : entry.members) member.max_speed.reset(); });
    expect(absent && speed(absent) == converted(eawr::skirmish::type_default_max_speed, 60),
        "LSL-02: an absent Max_Speed is the type default 0.25");
    const auto fraction = one_member([](auto& entry) { for (auto& member : entry.members) member.max_speed = Fixed::from_decimal("0.5").value(); });
    expect(fraction && speed(fraction) == Fixed::from_integer(30).value(), "LSL-P1: a fractional Max_Speed converts as authored");
    for (const auto huge : {Fixed::from_integer(100000000000).value(), Fixed::from_raw(std::numeric_limits<std::int64_t>::max())}) {
        const auto bound = one_member([&](auto& entry) { for (auto& member : entry.members) member.max_speed = huge; });
        expect(bound && speed(bound) == eawr::skirmish::land_physical_limit, "LSL-13: a huge or saturated Max_Speed binds at the limit");
    }
    const auto negative_rate = one_member([](auto& entry) { entry.locomotion.front().acceleration = Fixed::from_integer(-1).value(); });
    expect(negative_rate && negative_rate.value().land.companies.front().members.front().locomotion.acceleration
            == converted(Fixed::from_integer(1).value(), 1800), "LSL-09: a negative acceleration takes the maximum-speed rule");
    const auto negative_scale = one_member([](auto& entry) { entry.locomotion.front().scale_factor = Fixed::from_integer(-2).value(); });
    expect(negative_scale && negative_scale.value().land.companies.front().members.front().locomotion.radius == Fixed::from_integer(6).value(),
        "LSL-10: a negative scale sizes the footprint by its magnitude");
    const auto zero_scale = one_member([](auto& entry) { entry.locomotion.front().scale_factor = Fixed{}; });
    expect(zero_scale && zero_scale.value().land.companies.front().members.front().locomotion.radius == Fixed{},
        "LSL-10: a zero scale binds a zero footprint");
    const auto negative_spacing = one_member([](auto& entry) { entry.formation_spacing = Fixed::from_integer(-1).value(); });
    expect(negative_spacing && negative_spacing.value().land.companies.front().formation_spacing == Fixed{}
        && negative_spacing.value().land.companies.front().company.formation_spacing == Fixed::from_integer(-1).value(),
        "LSL-11: a negative company spacing adds no spacing and stays authored in the company data");
    const auto team_zero = one_member([](auto& entry) { entry.team_max_speed = Fixed{}; });
    expect(team_zero && team_zero.value().land.companies.front().effective_team_max_speed == Fixed{},
        "LSL-03: a zero team speed binds an immobile team");
}

// Real mod values: RaW Siege_Tank's -0.4 hard extents and a stationary model prop's 0.0 speed and turn rate, with an
// empty Scale_Factor (Remake turret platforms), a zero soft radius, `1,5` acceleration and Max_Squad_Size -1.
void real_mod_values(const eawr::units::UnitTables& loaded) {
    auto tables = loaded;
    tables.constants.scalars.push_back({"Object_Max_Speed_Multiplier_Land", Fixed::from_raw(2 * Fixed::scale), {}});
    eawr::skirmish::LandContentInputs inputs;
    inputs.unverified_passability_bits = {{"Clear", 1}, {"ModSurface", 8}, {"Water", 4}};
    inputs.collision_class_order = {{"Infantry", 1}, {"Vehicle", 2}};
    inputs.contacts = {100, 5, Fixed{}, Fixed{}};
    const auto* tank = company(tables, "Mod_Siege_Tank_Company");
    expect(tank && tank->locomotion.size() == 1
        && tank->locomotion.front().walk_animation_speed == Fixed::from_decimal("0.3").value()
        && tank->locomotion.front().crouch_animation_speed == Fixed::from_decimal("0.4").value()
        && tank->locomotion.front().rotation_animation_speed == Fixed::from_decimal("0.5").value()
        && tank->locomotion.front().max_rate_of_roll == Fixed::from_integer(2).value()
        && tank->locomotion.front().bank_turn_angle == Fixed::from_integer(35).value(),
        "WLAN-03/05/12: authored animation values reach the land member");
    auto presentation_changed = tables;
    for (auto& entry : presentation_changed.land_companies)
        for (auto& member : entry.locomotion) member.walk_animation_speed = Fixed::from_integer(99).value();
    presentation_changed.land_animation_constants.push_back({"WalkAnimationCutoff", Fixed::from_integer(1).value(), "1"});
    expect(eawr::units::content_identity(presentation_changed) == eawr::units::content_identity(tables),
        "WLAN: presentation-only values do not change simulation content identity");
    expect(tank && tank->locomotion.size() == 1 && tank->locomotion.front().hard_x == Fixed::from_decimal("-0.4").value()
        && tank->locomotion.front().hard_y == tank->locomotion.front().hard_x && !has_row(tables.unresolved, "Mod_Siege_Tank", "Custom_Hard_XExtent"),
        "LSL-04: the loader keeps the authored -0.4 hard extents as parsed");
    expect(tank && tank->locomotion.front().collision_x == Fixed::from_integer(3).value()
        && tank->locomotion.front().collision_y == Fixed::from_integer(5).value()
        && tank->locomotion.front().collision_centre_x == Fixed::from_integer(7).value()
        && tank->locomotion.front().collision_centre_y == Fixed::from_integer(-3).value(),
        "PL-02: the loader keeps where the model's collision box lies, not only its size");
    const std::array<std::string, 1> tank_selected{"Mod_Siege_Tank_Company"};
    const auto tank_bound = eawr::skirmish::build_land_bindings(tables, tank_selected, inputs);
    expect(tank_bound && tank && tank->locomotion.front().collision_x && tank->locomotion.front().collision_y && tank_bound.value().land.companies.front().members.front().hard_x == *tank->locomotion.front().collision_x
        && tank_bound.value().land.companies.front().members.front().hard_y == *tank->locomotion.front().collision_y,
        "LSL-04: RaW Siege_Tank -0.4 hard extents bind with the model collision extents");
    expect(tank_bound && tank_bound.value().land.companies.front().members.front().locomotion.occupation_width == 1,
        "WLPA-06: the authored size class reaches the movement profile, whatever its case and spaces");
    auto resized = tables;
    for (auto& entry : resized.land_companies)
        if (entry.id == tank_selected.front()) entry.locomotion.front().occupation_width = eawr::units::land_occupation_none;
    const auto narrow = eawr::skirmish::build_land_bindings(resized, tank_selected, inputs);
    expect(narrow && tank_bound && narrow.value().identity != tank_bound.value().identity
        && eawr::units::content_identity(resized) != eawr::units::content_identity(tables)
        && narrow.value().land.companies.front().members.front().locomotion.radius
            == tank_bound.value().land.companies.front().members.front().locomotion.radius,
        "grid changes move both identities without changing physical clearance");
    const auto named = [](const auto& bound, const std::string& type) {
        return std::count_if(bound.static_notes.begin(), bound.static_notes.end(),
            [&](const auto& note) { return note.starts_with(type + ": OccupationStyle:"); });
    };
    const std::array<std::string, 1> malformed{"Mod_Bad_Grid_Company"};
    const auto kept_class = eawr::skirmish::build_land_bindings(tables, malformed, inputs);
    expect(has_row(tables.notes, "Mod_Bad_Grid", "OccupationStyle") && !has_row(tables.unresolved, "Mod_Bad_Grid", "OccupationStyle")
        && kept_class && kept_class.value().land.companies.front().members.front().locomotion.occupation_width == 1
        && named(kept_class.value(), "Mod_Bad_Grid") == 0,
        "WLPA-06: an unknown size name leaves a note and a variant keeps the class of its base");
    const auto* gridless = company(tables, "Mod_No_Grid_Company");
    const auto* airborne = company(tables, "Mod_Air_Grid_Company");
    expect(gridless && gridless->locomotion.size() == 3 && airborne && airborne->locomotion.front().occupation_width == 0
        && gridless->locomotion[0].occupation_width == eawr::units::land_occupation_none
        && gridless->locomotion[1].occupation_width == eawr::units::land_occupation_none
        && has_row(tables.notes, "Mod_No_Grid", "OccupationStyle") && has_row(tables.notes, "Mod_Wide_Grid", "OccupationStyle")
        && !has_row(tables.notes, "Mod_Air_Grid", "OccupationStyle"),
        "WLPA-06: None and an unknown name on it give no size class; an aircraft needs none");
    const std::array<std::string, 1> gridless_selected{"Mod_No_Grid_Company"};
    const auto gridless_bound = eawr::skirmish::build_land_bindings(tables, gridless_selected, inputs);
    expect(gridless_bound && named(gridless_bound.value(), "Mod_No_Grid") == 1 && named(gridless_bound.value(), "Mod_Wide_Grid") == 1,
        "WLPA-06: a type without a size class is bound and the start names it once");
    const auto* untagged = company(tables, "Land_Single_Company");
    expect(untagged && untagged->locomotion.front().occupation_width == eawr::units::land_occupation_none
        && has_row(tables.notes, "Land_Walker", "OccupationStyle"), "WLPA-06: a type that authors no size class has none");
    const auto* shared = company(tables, "Mod_Generic_Grid_Company");
    const auto* classless = company(tables, "Land_Generic_Team_Company");
    expect(shared && shared->team_type == "Team" && shared->container_occupation_width == 1
        && classless && classless->container_occupation_width == eawr::units::land_occupation_none
        && !has_row(tables.notes, "Team", "OccupationStyle"),
        "LC-83: the route of a generic team takes the class of its members, not of its container, which authors none");
    const std::array<std::string, 1> shared_selected{"Mod_Generic_Grid_Company"};
    const auto shared_bound = eawr::skirmish::build_land_bindings(tables, shared_selected, inputs);
    expect(shared_bound && named(shared_bound.value(), "Team") == 0 && named(shared_bound.value(), "Land_Trooper") == 1
        && named(shared_bound.value(), "Mod_Grid_Trooper") == 0, "WLPA-06: the start names the member without a class, never the generic container");
    const auto* team = company(tables, "Mod_Blank_Flags_Company");
    expect(team && team->container_occupation_width == 1
        && team->locomotion.front().occupation_width == eawr::units::land_occupation_none, "the container has its own size class");
    // WLPA-90/91: the vehicle's authored corner tags reach its movement profile (a quarter minimum fraction, an eighth of a turn).
    expect(tank && tank->locomotion.front().min_speed_fraction_for_turn == Fixed::from_decimal(".25").value()
        && tank->locomotion.front().close_enough_angle == Fixed::from_integer(45).value()
        && tank_bound && tank_bound.value().land.companies.front().members.front().locomotion.min_speed_fraction_for_turn
            == Fixed::from_decimal(".25").value()
        && tank_bound.value().land.companies.front().members.front().locomotion.close_enough_angle == Fixed::from_ratio(1, 8).value(),
        "WLPA-90/91: a stock-style vehicle carries the authored Min_Speed_Fraction_For_Turn and Close_Enough_Angle_For_Move_Start");
    const auto* guard = company(tables, "Mod_Model_Guard_Company");
    expect(guard && guard->locomotion.size() == 1 && guard->members.front().max_speed == Fixed{}
        && guard->locomotion.front().rate_of_turn == Fixed{} && !guard->locomotion.front().scale_factor
        && guard->locomotion.front().acceleration == Fixed::from_integer(1).value() && !guard->max_squad_size
        && has_row(tables.notes, "Mod_Model_Guard", "OverrideAcceleration"),
        "LSL-P1/P2: 0.0 speed and turn rate, an empty scale, `1,5` and -1 squad size decode as the retail parser reads them");
    // AU-80/81: an empty, blank or TBD boolean is no value, so the inherited or default flag stays and nothing refuses.
    const auto* blank = company(tables, "Mod_Blank_Flags_Company");
    expect(blank && blank->members.size() == 1 && blank->members.front().create_team && !blank->members.front().named_hero
        && !has_row(tables.unresolved, "Mod_Blank_Flags", "Create_Team") && !has_row(tables.unresolved, "Mod_Blank_Flags", "Walk_Transition")
        && !has_row(tables.unresolved, "Mod_Blank_Flags", "Has_Pre_Turn_Anim") && !has_row(tables.unresolved, "Mod_Blank_Flags", "Is_Named_Hero"),
        "AU-80/81: placeholder booleans leave the inherited flags and no unresolved row");
    const std::array<std::string, 1> blank_selected{"Mod_Blank_Flags_Company"};
    expect(static_cast<bool>(eawr::skirmish::build_land_bindings(tables, blank_selected, inputs)),
        "AU-80/81: a member with placeholder booleans binds");
    // LSL-05: an empty or TBD list is LC-01's direct-object path; the company object itself has no locomotor, so the
    // LC-84 formation-admission gate names it instead of an unresolved member list.
    const auto* tbd = company(tables, "Land_TBD_Company");
    expect(tbd && tbd->direct_object && !has_row(tables.unresolved, "Land_TBD_Company", "Company_Units"),
        "AU-81/LSL-05: a TBD member list is no value and takes the direct-object path");
    for (const auto* id : {"Land_Empty_Company", "Land_TBD_Company"}) {
        const std::array<std::string, 1> empty_selected{id};
        const auto empty = eawr::skirmish::build_land_bindings(tables, empty_selected, inputs);
        expect(!empty && empty.error().message.find("no authored locomotor") != std::string::npos,
            "LSL-05/LC-84: a direct-object company without a locomotor is the named formation-admission refusal");
    }
    const std::array<std::string, 1> guard_selected{"Mod_Model_Guard_Company"};
    const auto guard_bound = eawr::skirmish::build_land_bindings(tables, guard_selected, inputs);
    expect(guard_bound && guard_bound.value().land.companies.front().members.front().locomotion.maximum_speed == Fixed{}
        && guard_bound.value().land.companies.front().members.front().locomotion.turn_rate == Fixed{}
        && guard_bound.value().land.companies.front().members.front().locomotion.radius > Fixed{},
        "LSL-02/03/04: a 0.0-speed stationary member binds immobile, with the default scale and model footprint");
}

void land_cover_rows() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), R"xml(
<GroundInfantry Name="Cover_Base"><LandBehavior>LAND_TEAM_INFANTRY_LOCOMOTOR</LandBehavior>
  <Surface_Type_Cover_Damage_Shield>.5</Surface_Type_Cover_Damage_Shield></GroundInfantry>
<GroundInfantry Name="Cover_Inherited"><Variant_Of_Existing_Type>Cover_Base</Variant_Of_Existing_Type>
  <Surface_Type_Cover_Damage_Shield>TBD</Surface_Type_Cover_Damage_Shield></GroundInfantry>
<GroundInfantry Name="Cover_Override"><Variant_Of_Existing_Type>Cover_Base</Variant_Of_Existing_Type>
  <Surface_Type_Cover_Damage_Shield>0.25</Surface_Type_Cover_Damage_Shield></GroundInfantry>
<GroundInfantry Name="Cover_Reset"><Variant_Of_Existing_Type>Cover_Base</Variant_Of_Existing_Type>
  <Surface_Type_Cover_Damage_Shield>1</Surface_Type_Cover_Damage_Shield></GroundInfantry>
<GroundVehicle Name="Cover_Mod"><LandBehavior>HOVER_LOCOMOTOR</LandBehavior>
  <Surface_Type_Cover_Damage_Shield>1.25</Surface_Type_Cover_Damage_Shield></GroundVehicle>
<GroundStructure Name="Cover_Absent"><LandBehavior>GARRISON_STRUCTURE</LandBehavior></GroundStructure>
<SpaceUnit Name="Cover_Space"><Variant_Of_Existing_Type>Test_Frigate</Variant_Of_Existing_Type>
  <Surface_Type_Cover_Damage_Shield>.5</Surface_Type_Cover_Damage_Shield></SpaceUnit>
)xml");
    write_fixture(tree.root, xml);
    const auto loaded = load_types(tree.root, BattleDomain::land,
        {"Cover_Override", "Cover_Inherited", "Cover_Reset", "Cover_Mod", "Cover_Absent", "Cover_Base"}, {});
    expect(bool(loaded.tables), "LC-21: land cover fixture loads");
    if (!loaded.tables) return;
    const auto has_factor = [&](const std::string_view id, const std::string_view expected) {
        const auto* body = loaded.tables->find(id);
        return body && body->land_cover_damage_factor == Fixed::from_decimal(expected).value();
    };
    expect(has_factor("Cover_Base", "0.5") && has_factor("Cover_Inherited", "0.5") && has_factor("Cover_Override", "0.25"),
        "LC-21: each body retains its effective factor through variant inheritance and overrides");
    expect(has_factor("Cover_Reset", "1") && has_factor("Cover_Absent", "1"),
        "LC-21: explicit one cancels inherited cover and a separate garrison structure defaults to one");
    expect(has_factor("Cover_Mod", "1.25"), "LC-21: vehicle factors are independent of stock infantry values");
    const auto space = load_types(tree.root, BattleDomain::space, {"Cover_Space"});
    const auto* ship = space.tables ? space.tables->find("Cover_Space") : nullptr;
    expect(ship && ship->land_cover_damage_factor == Fixed::from_integer(1).value(), "LC-21: space ignores the land factor");
}

// LC-86 (#6183): a placed static candidate (read as an obstacle type) carries the same fog inputs as a land body, whether or
// not it is a LAND_OBSTACLE: a build pad reveals without being an obstacle.
void land_static_reveal_rows() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), R"xml(
<GroundStructure Name="Static_Reveal_Hq"><Behavior>REVEAL, LAND_OBSTACLE</Behavior>
  <Land_FOW_Reveal_Range>300</Land_FOW_Reveal_Range>
  <Dense_FOW_Reveal_Range_Multiplier>0.25</Dense_FOW_Reveal_Range_Multiplier>
  <Multisample_FOW_Check>Yes</Multisample_FOW_Check>
  <Custom_Hard_XExtent>12</Custom_Hard_XExtent><Custom_Hard_YExtent>8</Custom_Hard_YExtent>
  <Custom_Hard_XExtent_Offset>3</Custom_Hard_XExtent_Offset><Custom_Hard_YExtent_Offset>-2</Custom_Hard_YExtent_Offset>
</GroundStructure>
<GroundStructure Name="Static_Reveal_Pad"><Behavior>REVEAL</Behavior><Land_FOW_Reveal_Range>100</Land_FOW_Reveal_Range></GroundStructure>
<GroundStructure Name="Static_Reveal_No_Range"><LandBehavior>REVEAL</LandBehavior></GroundStructure>
<GroundStructure Name="Static_Range_No_Reveal"><Behavior>LAND_OBSTACLE</Behavior><Land_FOW_Reveal_Range>200</Land_FOW_Reveal_Range></GroundStructure>
<GroundStructure Name="Static_Mod_Value"><Behavior>REVEAL</Behavior><Land_FOW_Reveal_Range>450</Land_FOW_Reveal_Range></GroundStructure>
)xml");
    write_fixture(tree.root, xml);
    const auto loaded = load_types(tree.root, BattleDomain::land, {},
        {"Static_Reveal_Hq", "Static_Reveal_Pad", "Static_Reveal_No_Range", "Static_Range_No_Reveal", "Static_Mod_Value"});
    if (!loaded.tables) return;
    const auto find = [&](const std::string_view id) -> const eawr::units::LandStaticObject* {
        for (const auto& row : loaded.tables->land_static_objects)
            if (row.id == id) return &row;
        return nullptr;
    };
    const auto* hq = find("Static_Reveal_Hq");
    const auto* pad = find("Static_Reveal_Pad");
    const auto* bare = find("Static_Reveal_No_Range");
    const auto* range_only = find("Static_Range_No_Reveal");
    const auto* mod = find("Static_Mod_Value");
    expect(hq && pad && bare && range_only && mod, "LC-86: the static reveal fixture rows load");
    if (!hq || !pad || !bare || !range_only || !mod) return;
    const auto number = [](const std::int64_t whole) { return Fixed::from_integer(whole).value(); };
    expect(hq->fog.reveal && hq->fog.range == std::optional<Fixed>(number(300)) && hq->fog.multisample
            && hq->fog.dense_multiplier == Fixed::from_decimal("0.25").value()
            && hq->fog.box_x_offset == number(3) && hq->fog.box_y_offset == number(-2)
            && hq->fog.custom_hard_x == std::optional<Fixed>(number(12)) && hq->fog.custom_hard_y == std::optional<Fixed>(number(8)),
        "LC-86: a static structure reads the reveal range, dense multiplier, multisample flag, box offsets and hard extents");
    expect(pad->fog.reveal && !pad->land_obstacle && pad->fog.range == std::optional<Fixed>(number(100)),
        "LC-86: a static row that is not a LAND_OBSTACLE still reads its REVEAL fog inputs");
    expect(bare->fog.reveal && bare->fog.range == std::optional<Fixed>(Fixed{})
            && bare->fog.dense_multiplier == Fixed::from_raw(Fixed::scale / 2) && !bare->fog.multisample,
        "LC-86: a REVEAL static without a range reads 0 (the reveal floors it) and keeps the default dense multiplier");
    expect(!range_only->fog.reveal && range_only->fog.range == std::optional<Fixed>(number(200)),
        "LC-86: an authored range without the REVEAL behaviour is kept as data but does not reveal");
    expect(mod->fog.reveal && mod->fog.range == std::optional<Fixed>(number(450)),
        "LC-86: a mod-authored range is read as authored, not from a list of stock names");
}

// LE-LOADER: a land build pad decodes its pad rows without a CAPTURE_POINT, with the type-constructor radius default; a pad
// with CAPTURE_POINT keeps its authored capture inputs; a construction child decodes its price, time and constructed type.
void land_pad_rows() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), R"xml(
<GroundBuildable Name="Pad_Faction"><Behavior>TACTICAL_BUILD_OBJECTS, REVEAL</Behavior>
  <Respects_Skirmish_Pre_Build_Bases_Option>No</Respects_Skirmish_Pre_Build_Bases_Option>
  <Capture_Point_Radius>0</Capture_Point_Radius>
  <Minimum_Time_Before_Pad_Can_Build_Again>15</Minimum_Time_Before_Pad_Can_Build_Again>
  <Tactical_Buildable_Objects_Multiplayer>Rebel, UC_Child</Tactical_Buildable_Objects_Multiplayer>
</GroundBuildable>
<GroundBuildable Name="Pad_Structure"><Behavior>TACTICAL_BUILD_OBJECTS</Behavior></GroundBuildable>
<GroundBuildable Name="Pad_Capture"><Behavior>TACTICAL_BUILD_OBJECTS, CAPTURE_POINT</Behavior>
  <Affiliation>Rebel</Affiliation>
  <Initial_State_Visible_Under_FOW>True</Initial_State_Visible_Under_FOW>
  <Last_State_Visible_Under_FOW>True</Last_State_Visible_Under_FOW>
  <Faction_Anim_Subindex>Rebel, 1</Faction_Anim_Subindex><Faction_Anim_Subindex>Neutral, 2</Faction_Anim_Subindex>
  <Hides_When_Built_On>Yes</Hides_When_Built_On><Visible_To_Enemies_When_Empty>Yes</Visible_To_Enemies_When_Empty>
  <Capture_Point_Radius>100</Capture_Point_Radius><Capture_Point_Transition_Time_Seconds>5</Capture_Point_Transition_Time_Seconds>
  <Ownership_Sticks>Yes</Ownership_Sticks>
  <Land_Damage_Thresholds>1</Land_Damage_Thresholds><Land_Damage_Alternates>3</Land_Damage_Alternates>
  <Land_Damage_SFX>null,null,null,null</Land_Damage_SFX></GroundBuildable>
<GroundBuildable Name="Pad_Repeated"><Behavior>TACTICAL_BUILD_OBJECTS, HIDE_WHEN_FOGGED, CAPTURE_POINT</Behavior>
  <Affiliation>Rebel</Affiliation><Capture_Point_Radius>250</Capture_Point_Radius>
  <Capture_Point_Transition_Time_Seconds>5</Capture_Point_Transition_Time_Seconds>
  <Behavior>TACTICAL_BUILD_OBJECTS,REVEAL</Behavior></GroundBuildable>
<GroundBuildable Name="UC_Child"><Behavior>TACTICAL_UNDER_CONSTRUCTION, TACTICAL_SELL</Behavior>
  <Tactical_Buildable_Constructed>Done_Child</Tactical_Buildable_Constructed>
  <Tactical_Build_Cost_Multiplayer>850</Tactical_Build_Cost_Multiplayer>
  <Tactical_Build_Time_Seconds>23</Tactical_Build_Time_Seconds><Tactical_Health>200</Tactical_Health></GroundBuildable>
<GroundStructure Name="Done_Child"><Tactical_Health>200</Tactical_Health>
  <Last_State_Visible_Under_FOW>True</Last_State_Visible_Under_FOW>
  <Land_Damage_Thresholds>1, 0.66, 0.33, 0</Land_Damage_Thresholds><Land_Damage_Alternates>0, 1, 2, 3</Land_Damage_Alternates>
  <Land_Damage_SFX>null,Hit_A, Hit_B,null</Land_Damage_SFX>
  <Behavior>SELECTABLE, TACTICAL_SELL</Behavior><Tactical_Sell_Credits>17</Tactical_Sell_Credits>
  <Abilities SubObjectList="Yes"><Income_Stream_Ability Name="Income"><Base_Income_Value>45</Base_Income_Value>
    <Base_Interval_In_Secs>5</Base_Interval_In_Secs></Income_Stream_Ability></Abilities></GroundStructure>
<GroundStructure Name="Mod_Seller"><LandBehavior>tactical_sell</LandBehavior>
  <Tactical_Sell_Percentage>0.25</Tactical_Sell_Percentage></GroundStructure>
<GroundStructure Name="Space_Seller"><SpaceBehavior>TACTICAL_SELL</SpaceBehavior>
  <Tactical_Sell_Percentage>0.75</Tactical_Sell_Percentage></GroundStructure>
<GroundVehicle Name="Non_Structure"><Behavior>TACTICAL_SELL</Behavior></GroundVehicle>
)xml");
    write_fixture(tree.root, xml);
    write(tree.root / "XML" / "FactionFiles.xml", "<Faction_Files><File>pad_factions.xml</File></Faction_Files>");
    write(tree.root / "XML" / "pad_factions.xml", "<Factions><Faction Name=\"Rebel\" /></Factions>");
    const auto loaded = load_types(tree.root, BattleDomain::land,
        {"Pad_Faction", "Pad_Structure", "Pad_Capture", "Pad_Repeated", "Mod_Seller", "Space_Seller", "Non_Structure"}, {});
    if (!loaded.tables) return;
    const auto number = [](const std::int64_t whole) { return Fixed::from_integer(whole).value(); };
    const auto* faction = loaded.tables->find("Pad_Faction");
    const auto* structure = loaded.tables->find("Pad_Structure");
    const auto* capture = loaded.tables->find("Pad_Capture");
    const auto* child = loaded.tables->find("UC_Child");
    const auto* done = loaded.tables->find("Done_Child");
    expect(faction && structure && capture && child && done, "LE-LOADER: the pads, the construction child and its constructed type load");
    if (!faction || !structure || !capture || !child || !done) return;
    expect(faction->build_pad && !faction->capture_point && faction->capture_radius == std::optional<Fixed>(Fixed{})
            && faction->pad_rebuild_seconds == std::optional<Fixed>(number(15)) && faction->child_persists && !faction->respects_prebuilt_base,
        "LE-LOADER: a land pad without CAPTURE_POINT reads its authored radius (0) and its rebuild time");
    expect(structure->build_pad && !structure->capture_point && structure->capture_radius == std::optional<Fixed>(number(200))
            && structure->capture_seconds == std::optional<Fixed>(number(2)) && structure->respects_prebuilt_base,
        "LE-LOADER: a pad without the radius tag takes the type-constructor default 200 (debug build) and transition time 2");
    expect(capture->capture_point && capture->capture_radius == std::optional<Fixed>(number(100))
            && capture->capture_seconds == std::optional<Fixed>(number(5)) && capture->ownership_sticks && capture->affiliation == "Rebel",
        "LE-LOADER: a pad with CAPTURE_POINT keeps its authored capture inputs");
    const auto* repeated = loaded.tables->find("Pad_Repeated");
    expect(repeated && repeated->build_pad && repeated->capture_point && repeated->capture_radius == std::optional<Fixed>(number(250))
            && repeated->capture_seconds == std::optional<Fixed>(number(5)),
        "ML-27: a pad whose first of two Behavior tags names CAPTURE_POINT is a capture point (#12303)");
    expect(capture->hides_when_built_on && capture->visible_to_enemies_when_empty
            && !structure->hides_when_built_on && !structure->visible_to_enemies_when_empty,
        "land pads read authored built and empty visibility flags and retain absent-tag defaults");
    expect(faction->production.buildable.size() == 1 && faction->production.buildable.front().types.size() == 1
            && faction->production.buildable.front().types.front() == "UC_Child",
        "LE-LOADER: the pad menu lists its construction child under the faction");
    expect(child->under_construction && child->constructed_type == "Done_Child"
            && child->production.build_cost_multiplayer == std::optional<Fixed>(number(850))
            && child->production.build_time_seconds == std::optional<Fixed>(number(23)),
        "LE-LOADER: a construction child reads its price, time and constructed type");
    expect(!done->build_pad && !done->under_construction && !done->capture_point,
        "LE-LOADER: a constructed structure is an ordinary land body");
    expect(done->production.income.size() == 1 && done->production.income.front().base_value == number(45)
            && done->production.income.front().interval_seconds == number(5),
        "LR4-15: a constructed land structure reads its authored income stream");
    expect(capture->damage_stages.size() == 1 && capture->damage_stages[0].health == number(1)
            && capture->damage_stages[0].alternate == 3,
        "WBS-01: an empty pad authors one damage stage at full health");
    expect(done->damage_stages.size() == 4 && done->damage_stages[3].alternate == 3 && done->damage_stages[3].health == Fixed{}
            && done->damage_stage_sfx == std::vector<std::string>({"null", "Hit_A", "Hit_B", "null"}),
        "WBS-01: thresholds pair with alternates and the sounds are read by alternate");
    expect(structure->damage_stages.empty() && structure->damage_stage_sfx.empty(),
        "WBS-02: a type without the tags has no damage stages");
    expect(capture->initial_state_visible_under_fow && capture->last_state_visible_under_fow
            && capture->neutral_fog_animation_index == std::optional<std::uint32_t>(2U),
        "FW-25/30: a land slot reads its fog memory flags and the neutral pose of its copy");
    expect(!done->initial_state_visible_under_fow && done->last_state_visible_under_fow
            && !structure->initial_state_visible_under_fow && !structure->last_state_visible_under_fow,
        "FW-25: a land building keeps its last seen state in the fog, a type without the tags does not");
    expect(!capture->never_fogged && !done->never_fogged, "WNO-45: land objects keep the raw object fog");

    namespace tactical = eawr::sim::tactical;
    using eawr::skirmish::type_id;
    eawr::skirmish::SkirmishStart start;
    start.setup.domain = BattleDomain::land;
    const auto rebel = eawr::skirmish::faction_id("Rebel");
    start.setup.players = {{1, 1, rebel, tactical::player_flag_commandable}};
    auto built = eawr::skirmish::economy_rules(start, {}, *loaded.tables);
    expect(static_cast<bool>(built), "LC-93: the land sale fixture builds economy rules");
    if (!built) return;
    tactical::EconomyRules land;
    eawr::skirmish::merge_land_pad_rules(land, std::move(built).value());
    const auto* sale = land.pad_sale(type_id("Done_Child"));
    const auto* mod = land.pad_sale(type_id("Mod_Seller"));
    expect(sale && sale->percentage == Fixed::from_ratio(1, 2).value() && !done->tactical_sell_percentage,
        "WBP-31: a shared sale behavior uses the project percentage default even with a credits tag");
    expect(mod && mod->percentage == Fixed::from_ratio(1, 4).value(),
        "WBP-31: a land-only sale behavior keeps the authored percentage");
    expect(loaded.tables->find("Space_Seller") && loaded.tables->find("Non_Structure")
            && !land.pad_sale(type_id("Space_Seller")) && !land.pad_sale(type_id("Non_Structure"))
            && !land.pad_sale(type_id("Pad_Faction")) && !land.pad_sale(type_id("UC_Child")),
        "WBP-30: space-only behavior, vehicles, ordinary pads and construction children cannot sell");
    const auto* menu = land.menu(type_id("Pad_Faction"), rebel);
    const auto* option = menu ? menu->find(type_id("UC_Child")) : nullptr;
    const auto* construction = land.pads.child(type_id("UC_Child"));
    expect(option && option->price == number(850) && construction && construction->constructed == type_id("Done_Child"),
        "WBP-31: the owner's parent menu supplies the matching construction price for the sold child");
    tactical::PadState parent{};
    expect(tactical::pad_sale_permission(1, 1, sale != nullptr, &parent)
            && !tactical::pad_sale_permission(2, 1, sale != nullptr, &parent)
            && !tactical::pad_sale_permission(1, 1, land.pad_sale(type_id("Space_Seller")) != nullptr, &parent),
        "WBP-30: only the owner of the authored seller passes admission");
    parent.contents_locked = true;
    expect(!tactical::pad_sale_permission(1, 1, sale != nullptr, &parent), "WBP-30: locked contents prevent sale");
}

// Minimal v1 clip. One tracked socket moves one unit on X per sample under the model root.
std::string socket_clip(const std::uint32_t frames, const std::uint32_t fps_bits, const std::uint32_t height_bits) {
    const auto word = [](const std::uint32_t value) {
        std::string bytes;
        for (unsigned shift = 0; shift < 32; shift += 8)
            bytes.push_back(static_cast<char>((value >> shift) & 0xffU));
        return bytes;
    };
    const auto mini = [](const char tag, const std::string& data) {
        return std::string{tag, static_cast<char>(data.size())} + data;
    };
    const auto chunk = [&](const std::uint32_t tag, const std::string& data, const bool group = false) {
        return word(tag) + word(static_cast<std::uint32_t>(data.size()) | (group ? 0x80000000U : 0U)) + data;
    };
    const auto header = mini(1, word(frames)) + mini(2, word(fps_bits)) + mini(3, word(1));
    const auto zero = word(0), one = word(0x3f800000U);
    const auto track = mini(4, std::string("Socket\0", 7)) + mini(5, word(1)) + mini(6, zero + zero + word(height_bits))
        + mini(7, one + zero + zero) + mini(8, one + one + one) + mini(9, zero + zero + zero);
    std::string positions;
    for (std::uint32_t i = 0; i < frames; ++i) positions += word(i) + std::string(2, '\0');
    const auto samples = chunk(0x1004, positions) + chunk(0x1006, zero + word(0x7fff0000U));
    return chunk(0x1000, chunk(0x1001, header) + chunk(0x1002, chunk(0x1003, track) + samples, true), true);
}

void slow_muzzle_launch(const eawr::units::UnitType& mover) {
    namespace tactical = eawr::sim::tactical;
    using Rig = tactical::LandWeaponAnimation;
    tactical::CombatProfile gun;
    gun.land_rig = mover.land_rig;
    expect(gun.land_rig.data && gun.land_rig.data->clips[Rig::walk].frames == 4
        && gun.land_rig.data->clips[Rig::move].frames == 8, "WLAN-03: load WALKMOVE separately from MOVE");
    if (!gun.land_rig.data) return;
    const auto value = [](int v) { return Fixed::from_integer(v).value(); };
    gun.land_walk_cutoff = Fixed::from_ratio(1, 2).value();
    gun.max_attack_distance = value(100);
    auto& weapon = gun.weapons.emplace_back();
    weapon.muzzles.push_back({});
    weapon.range = value(100);
    weapon.pulse_count = 1;
    auto& shell = weapon.shot.emplace();
    shell.speed = value(10);
    shell.max_travel = value(100);
    tactical::LandMovingMember member;
    member.state = tactical::LandWalkState::moving;
    member.profile.maximum_speed = value(30);
    member.speed = value(10);
    tactical::LandWeaponClock clock;
    clock.clip = Rig::move;
    clock.cursor = value(5);
    clock.step = value(1);
    gun.land_move_blend_ticks = value(-15);
    clock = tactical::session_detail::advance_weapon_clock(gun, &member, &clock, 1, 1, 1, false);
    expect(clock.clip == Rig::walk && clock.cursor == value(3), "MOVE frame six of eight becomes WALKMOVE frame three of four");
    expect(clock.blend_ticks == Fixed{} && clock.blend == Fixed{}, "negative MoveBlendTime leaves no outgoing stride");
    tactical::detail::CombatWorld world;
    const std::array<tactical::SnapshotPlayer, 2> players{{{1, 1, false, false}, {2, 2, false, false}}};
    world.relationships = players;
    tactical::CombatProfile victim;
    auto& target = world.units.emplace_back();
    target.id = 2;
    target.team = 2;
    target.owner = 2;
    target.profile = &victim;
    target.visible_to = 1;
    target.position.x = value(50);
    target.previous_position = target.position;
    target.transform = eawr::sim::math::identity_matrix();
    tactical::CombatState state;
    state.attack_target = target.id;
    state.weapons.emplace_back().pulses_left = 1;
    tactical::detail::CombatUnit body;
    body.id = 1;
    body.owner = 1;
    body.team = 1;
    body.target_prepared = true;
    body.profile = &gun;
    body.combat = &state;
    body.weapon_clock = &clock;
    body.transform = eawr::sim::math::identity_matrix();
    const auto shot = tactical::detail::step_combat(world, body, BattleDomain::land);
    expect(shot && shot.value().events.size() == 1 && shot.value().events.front().origin.z == value(6),
        "a slow shot leaves WALKMOVE at height six after root translation and model scale");
    member.speed = member.profile.maximum_speed;
    clock.step = {};
    gun.land_move_blend_ticks = value(5);
    clock = tactical::session_detail::advance_weapon_clock(gun, &member, &clock, 2, 1, 1, false);
    expect(clock.clip == Rig::move && clock.cursor == value(6) && clock.blend_ticks == value(5),
        "crossing up uses MoveBlendTime and the same stride fraction");
}

void land_deployed_construction_rows() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), R"xml(
<GroundVehicle Name="Field_Mover">
  <LandBehavior>WALK_LOCOMOTOR</LandBehavior><Deploys>Yes</Deploys>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>DEPLOY</Type></Unit_Ability></Unit_Abilities_Data>
  <DeployedBehavior>REVEAL, tactical_build_objects</DeployedBehavior>
  <Tactical_Build_Attachment_Bone_Name> Custom_Socket </Tactical_Build_Attachment_Bone_Name>
  <Capture_Point_Radius>17</Capture_Point_Radius>
  <Tactical_Buildable_Objects_Multiplayer>
    Rebel, Frame_A, No_Link, Broken_Link, Finished, Empire, Frame_B
  </Tactical_Buildable_Objects_Multiplayer>
</GroundVehicle>
<GroundVehicle Name="Field_Variant"><Variant_Of_Existing_Type>Field_Mover</Variant_Of_Existing_Type>
  <Capture_Point_Radius>3</Capture_Point_Radius></GroundVehicle>
<GroundVehicle Name="Mobile"><Variant_Of_Existing_Type>Field_Variant</Variant_Of_Existing_Type>
  <Land_Model_Name>Carrier</Land_Model_Name><Scale_Factor>0.5</Scale_Factor>
  <Land_Model_Anim_Override_Name>Custom.ALO</Land_Model_Anim_Override_Name>
  <MovementClass>Hover</MovementClass><Deployment_Anim_Rate>2</Deployment_Anim_Rate>
</GroundVehicle>
<GroundCompany Name="Pair"><Company_Units>Mobile, Mobile</Company_Units></GroundCompany>
<GroundVehicle Name="Walking_Site"><Variant_Of_Existing_Type>Mobile</Variant_Of_Existing_Type>
  <Fire_Weapon_When_Undeployed>No</Fire_Weapon_When_Undeployed>
  <Max_Dist_Walk_While_Deployed>0.5</Max_Dist_Walk_While_Deployed></GroundVehicle>
<GroundVehicle Name="Battery"><Variant_Of_Existing_Type>Mobile</Variant_Of_Existing_Type>
  <DeployedBehavior>REVEAL</DeployedBehavior>
  <Fire_Weapon_When_Undeployed>No</Fire_Weapon_When_Undeployed>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>DEPLOY</Type>
    <Expiration_Seconds>3</Expiration_Seconds></Unit_Ability></Unit_Abilities_Data>
</GroundVehicle>
<GroundVehicle Name="Manual_Battery"><Variant_Of_Existing_Type>Battery</Variant_Of_Existing_Type>
  <Auto_Deploys>No</Auto_Deploys></GroundVehicle>
<GroundVehicle Name="Short_Clip"><Variant_Of_Existing_Type>Battery</Variant_Of_Existing_Type>
  <Land_Model_Anim_Override_Name>Short.ALO</Land_Model_Anim_Override_Name></GroundVehicle>
<GroundVehicle Name="Siege"><Variant_Of_Existing_Type>Battery</Variant_Of_Existing_Type>
  <Land_Model_Name>Siege</Land_Model_Name>
  <Land_Model_Anim_Override_Name>Siege.ALO</Land_Model_Anim_Override_Name>
  <LandBehavior>WALK_LOCOMOTOR, WEAPON</LandBehavior><Projectile_Types>Siege_Shell</Projectile_Types></GroundVehicle>
<GroundVehicle Name="Fixed_Siege"><Variant_Of_Existing_Type>Siege</Variant_Of_Existing_Type><Deploys>No</Deploys></GroundVehicle>
<GroundVehicle Name="Gun_Mount"><Variant_Of_Existing_Type>Fixed_Siege</Variant_Of_Existing_Type>
  <LandBehavior>WEAPON</LandBehavior></GroundVehicle>
<GroundVehicle Name="Busy_Mount"><Variant_Of_Existing_Type>Gun_Mount</Variant_Of_Existing_Type>
  <Land_Model_Anim_Override_Name>Busy.ALO</Land_Model_Anim_Override_Name></GroundVehicle>
<GroundVehicle Name="Only_Deploy"><Variant_Of_Existing_Type>Field_Mover</Variant_Of_Existing_Type>
  <DeployedBehavior>TACTICAL_BUILD_OBJECTS_EXTRA</DeployedBehavior></GroundVehicle>
<GroundVehicle Name="Cannot_Deploy"><Variant_Of_Existing_Type>Field_Mover</Variant_Of_Existing_Type>
  <Deploys>No</Deploys></GroundVehicle>
<GroundVehicle Name="No_Switch"><Variant_Of_Existing_Type>Field_Mover</Variant_Of_Existing_Type>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>SPRINT</Type></Unit_Ability></Unit_Abilities_Data>
</GroundVehicle>
<GroundBuildable Name="Shared_Pad"><Behavior>TACTICAL_BUILD_OBJECTS</Behavior>
  <Tactical_Buildable_Objects_Multiplayer>Rebel, Frame_A</Tactical_Buildable_Objects_Multiplayer></GroundBuildable>
<GroundBuildable Name="No_Link"><Behavior>TACTICAL_UNDER_CONSTRUCTION</Behavior></GroundBuildable>
<GroundBuildable Name="Broken_Link"><Variant_Of_Existing_Type>No_Link</Variant_Of_Existing_Type>
  <Tactical_Buildable_Constructed>Missing_Result</Tactical_Buildable_Constructed></GroundBuildable>
<GroundBuildable Name="Frame_A"><Variant_Of_Existing_Type>No_Link</Variant_Of_Existing_Type>
  <Tactical_Build_Cost_Multiplayer>43</Tactical_Build_Cost_Multiplayer><Tactical_Build_Time_Seconds>7</Tactical_Build_Time_Seconds>
  <Tactical_Buildable_Constructed>finished</Tactical_Buildable_Constructed></GroundBuildable>
<GroundBuildable Name="Frame_B"><Variant_Of_Existing_Type>Frame_A</Variant_Of_Existing_Type>
  <Tactical_Buildable_Constructed>Other_Result</Tactical_Buildable_Constructed></GroundBuildable>
<GroundStructure Name="Finished"><Behavior>TACTICAL_SELL</Behavior>
  <Tactical_Sell_Percentage>0.25f</Tactical_Sell_Percentage></GroundStructure>
<GroundStructure Name="Other_Result"/>
<GroundVehicle Name="Bad_Terms"><Variant_Of_Existing_Type>Field_Mover</Variant_Of_Existing_Type>
  <Capture_Point_Radius>bad</Capture_Point_Radius>
  <Tactical_Buildable_Objects_Multiplayer>Rebel, Bad_Cost, Free_Frame, Bad_Time</Tactical_Buildable_Objects_Multiplayer>
</GroundVehicle>
<GroundBuildable Name="Bad_Cost"><Variant_Of_Existing_Type>Frame_A</Variant_Of_Existing_Type>
  <Tactical_Build_Cost_Multiplayer>broken</Tactical_Build_Cost_Multiplayer></GroundBuildable>
<GroundBuildable Name="Free_Frame"><Variant_Of_Existing_Type>Frame_A</Variant_Of_Existing_Type>
  <Tactical_Build_Cost_Multiplayer>0</Tactical_Build_Cost_Multiplayer></GroundBuildable>
<GroundBuildable Name="Bad_Time"><Variant_Of_Existing_Type>Frame_A</Variant_Of_Existing_Type>
  <Tactical_Build_Time_Seconds>7junk</Tactical_Build_Time_Seconds></GroundBuildable>
)xml");
    write_fixture(tree.root, xml);
    write(tree.root / "XML" / "FactionFiles.xml", "<Faction_Files><File>pad_factions.xml</File></Faction_Files>");
    write(tree.root / "XML" / "pad_factions.xml", R"(<Factions><Faction Name="Rebel"/><Faction Name="Empire"/></Factions>)");
    eawr::data::Catalog catalog;
    const auto loaded = load_types(tree.root, BattleDomain::land,
        {"Field_Variant", "Only_Deploy", "Cannot_Deploy", "No_Switch", "Shared_Pad", "Bad_Terms"}, {}, &catalog);
    if (!loaded.tables) return;
    const auto& tables = *loaded.tables;
    const auto* mover = tables.find("Field_Variant");
    const auto* pad = tables.find("Shared_Pad");
    expect(mover && mover->locomotion && !mover->build_pad && !mover->reveal && mover->abilities.size() == 1
            && mover->abilities.front().type == "DEPLOY" && pad && pad->build_pad,
        "WLAB-17: deployed roles stay off the moving body and the fixed pad keeps its role");
    const auto bad = load_land_deployed_construction(catalog, tables, "Bad_Terms");
    expect(bad && !bad->capture_radius && bad->offers.size() == 3 && !bad->offers[0].valid_terms
            && bad->offers[1].valid_terms && !bad->offers[2].valid_terms,
        "an explicit free product is distinct from numeric recovery of a malformed price, duration or radius");
    const auto site = load_land_deployed_construction(catalog, tables, "field_variant");
    expect(site && site->attachment_bone == "Custom_Socket" && site->capture_radius == Fixed::from_integer(3).value()
            && !site->child_persists.has_value() && !site->deployment_anim_rate,
        "a deployed site inherits its attachment, overrides radius and leaves missing inputs unset");
    expect(site && site->offers.size() == 2 && site->offers[0].faction == "Rebel"
            && site->offers[0].unfinished_type == "Frame_A" && site->offers[0].constructed_type == "Finished"
            && site->offers[1].faction == "Empire" && site->offers[1].unfinished_type == "Frame_B"
            && site->offers[1].constructed_type == "Other_Result",
        "WBP-06: keep faction order and resolved replacements, skipping absent, unresolved and ordinary entries");
    for (const auto* id : {"Only_Deploy", "Cannot_Deploy", "No_Switch", "Shared_Pad"})
        expect(tables.find(id) && !load_land_deployed_construction(catalog, tables, id),
            std::string("no deployed construction for ") + id);

    TempTree overlay;
    write(tree.root / "Art/Models/Custom_Deploy_00.ala", socket_clip(6, 0x41f00000U)); // 30 fps
    write(overlay.root / "Art/Models/Custom_Deploy_00.ala", socket_clip(10, 0x41700000U)); // 15 fps
    write(overlay.root / "Art/Models/Custom_Undeploy_00.ala", socket_clip(11, 0x41c00000U)); // 24 fps
    write(overlay.root / "Art/Models/Siege_Deploy_00.ala", socket_clip(10, 0x41700000U));
    write(overlay.root / "Art/Models/Siege_Idle_00.ala", socket_clip(2, 0x41700000U)); // one shown frame: the bone stands still
    write(overlay.root / "Art/Models/Siege_Move_00.ala", socket_clip(9, 0x41f00000U, 0x40000000U)); // height 2
    write(overlay.root / "Art/Models/Siege_WalkMove_00.ala", socket_clip(5, 0x41f00000U, 0x41000000U)); // height 8
    write(overlay.root / "Art/Models/Busy_Idle_00.ala", socket_clip(10, 0x41700000U));
    write(overlay.root / "Art/Models/Short_Deploy_00.ala", socket_clip(10, 0x41700000U));
    write(overlay.root / "Art/Models/Short_Undeploy_00.ala", socket_clip(1, 0x41c00000U));
    const std::array mounts{eawr::vfs::MountSpec{"mod", overlay.root, "data", {}},
                            eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
    const auto mounted = eawr::vfs::Vfs::mount(mounts);
    const auto base = eawr::vfs::Vfs::mount(std::span(mounts).last(1));
    expect(mounted && base, "deployment overlay and base mount");
    if (!mounted || !base) return;
    auto actor = model("data/art/models/carrier.alo", {bone("Root", -1, {0, 2, 4}),
        bone("CUSTOM_SOCKET", 0, {60, 0, 0})});
    const auto siege_model = model("data/art/models/siege.alo", {bone("Root", -1, {0, 2, 4}),
        bone("MUZZLEA_00", 0, {60, 0, 0}, true)});
    eawr::units::LoadInput input;
    input.catalog = &catalog;
    input.domain = BattleDomain::land;
    input.types = {"Pair", "Shared_Pad", "Walking_Site", "Battery", "Manual_Battery", "Short_Clip", "Siege", "Fixed_Siege", "Gun_Mount", "Busy_Mount"};
    input.filesystem = &mounted.value();
    input.model = [&](std::string_view path) -> const eawr::assets::Model* {
        return path == actor.source.logical_path ? &actor : path == siege_model.source.logical_path ? &siege_model : nullptr;
    };
    const auto pair = eawr::units::load_unit_tables(input);
    expect(static_cast<bool>(pair), "two independent producers load");
    if (!pair) return;
    const auto& rows = pair.value();
    const auto* siege = rows.find("Siege");
    const auto* fixed_siege = rows.find("Fixed_Siege");
    if (fixed_siege) slow_muzzle_launch(*fixed_siege);
    expect(siege && siege->weapon && siege->muzzle_bones.size() == 1 && siege->muzzle_bones.front().position == point(raw(60), raw(2), raw(4))
            && siege->deployed_weapon && siege->deployed_weapon->muzzle_bones.size() == 1
            && siege->deployed_weapon->muzzle_bones.front().position == point(raw(8), raw(2), raw(4))
            && siege->muzzle_bones.front().axes && siege->deployed_weapon->muzzle_bones.front().axes
            && *siege->muzzle_bones.front().axes != *siege->deployed_weapon->muzzle_bones.front().axes
            && (*siege->deployed_weapon->muzzle_bones.front().axes)[0] == point(raw(1), raw(0), raw(0)),
        "WDP-07: a deployed body fires from the last DEPLOY frame, position and direction");
    expect(fixed_siege && fixed_siege->weapon && !fixed_siege->deployed_weapon, "WDP-07: a body that cannot deploy keeps its bind bones");
    const auto* mount = rows.find("Gun_Mount");
    const auto* busy = rows.find("Busy_Mount");
    expect(mount && mount->muzzle_bones.size() == 1 && mount->muzzle_bones.front().position == point(raw(0), raw(2), raw(4))
            && mount->muzzle_bones.front().axes && (*mount->muzzle_bones.front().axes)[0] == point(raw(1), raw(0), raw(0)),
        "WDP-08: a gun that never moves fires from its idle pose, position and direction");
    expect(fixed_siege && fixed_siege->muzzle_bones.size() == 1
            && fixed_siege->muzzle_bones.front().position == point(raw(60), raw(2), raw(4)),
        "WDP-08: a body that can walk keeps its bind bones, even with an idle clip");
    expect(busy && busy->muzzle_bones.size() == 1 && busy->muzzle_bones.front().position == point(raw(60), raw(2), raw(4)),
        "WDP-08: an idle clip that moves the muzzle leaves the bind bones");
    const auto* battery = rows.find("Battery");
    const auto* short_clip = rows.find("Short_Clip");
    expect(battery && short_clip, "LC-31: both stationary fire variants load");
    if (battery && short_clip) {
        const auto abilities = eawr::units::land_ability_table(rows);
        const auto* profile = abilities ? abilities.value().find(eawr::skirmish::type_id(battery->id)) : nullptr;
        const auto slot = profile ? eawr::sim::tactical::ability_slot(*profile, eawr::sim::tactical::AbilityKind::deploy)
                                  : std::nullopt;
        const auto valid = eawr::units::load_land_fire_deployment(input, *battery);
        const auto unsupported = eawr::units::load_land_fire_deployment(input, *short_clip);
        expect(slot && !profile->abilities[*slot].expiration_frames && valid && valid->clocks,
            "WLAB-09: XML expiration does not time the DEPLOY slot or replace the mounted clock");
        expect(unsupported && !unsupported->clocks && !unsupported->body.mobile && unsupported->body.deployed,
            "LC-31: a single stored exit sample leaves only the authored gates");
        const auto* by_hand = rows.find("Manual_Battery");
        const auto held = by_hand ? eawr::units::load_land_fire_deployment(input, *by_hand) : std::nullopt;
        expect(valid && valid->auto_deploys && held && held->clocks && !held->auto_deploys,
            "WLAB-90: Auto_Deploys is Yes unless the type turns it off");
        auto stationary = *battery;
        stationary.locomotion = false;
        const auto gates = eawr::units::load_land_fire_deployment(input, stationary);
        expect(gates && !gates->clocks && !gates->body.mobile && gates->body.deployed,
            "LC-31: lack of a locomotor cannot open a deployed-only body");
    }
    const auto* walking = rows.find("Walking_Site");
    const auto site_fire = walking ? eawr::units::load_land_fire_deployment(input, *walking) : std::nullopt;
    expect(site_fire && !site_fire->clocks && !site_fire->body.mobile && site_fire->body.deployed,
        "LC-31: construction without a bound seller retains its weapon restrictions");
    expect(eawr::units::load_land_deployed_construction(catalog, rows, "Walking_Site").has_value()
            && !eawr::units::load_land_deployment(input, rows, "Walking_Site"),
        "LR13-25: a moving deployed variant keeps its data but has no stationary binding");
    const auto* carrier_company = company(rows, "Pair");
    expect(carrier_company && carrier_company->members.size() == 2 && !carrier_company->members.front().create_team,
        "the two mobile bodies have no team container");
    const auto sellers = eawr::skirmish::bind_land_deployed_sellers(rows, input);
    const auto id = eawr::skirmish::type_id("Mobile");
    expect(sellers.size() == 1 && sellers.contains(id), "only the independent member type receives a seller");
    if (!sellers.contains(id)) return;
    const auto& seller = sellers.at(id);
    expect(seller.deploy.stored_frames == 10 && seller.deploy.fps.raw() == raw(15)
            && seller.deploy.almost_finished_ticks == 6 && seller.deploy.held_ticks == 8
            && seller.undeploy.stored_frames == 11 && seller.undeploy.fps.raw() == raw(24)
            && seller.undeploy.almost_finished_ticks == 5 && seller.undeploy.held_ticks == 6,
        "LR13-19: winning override clips keep separate clocks and the rate lead in clip frames");
    expect(seller.offers.size() == 2 && seller.offers.front().faction == eawr::skirmish::faction_id("Rebel")
            && seller.offers.front().unfinished == eawr::skirmish::type_id("Frame_A")
            && seller.offers.front().replacement == eawr::skirmish::type_id("Finished")
            && seller.offers.front().credits == Fixed::from_integer(43).value()
            && seller.offers.front().seconds == Fixed::from_integer(7).value(),
        "deployed offer carries the unfinished terms and explicit replacement");
    expect(seller.offers.size() == 2 && seller.offers.front().valid_terms && seller.offers.front().sale
            && seller.offers.front().sale->type == seller.offers.front().replacement
            && seller.offers.front().sale->percentage == Fixed::from_ratio(1, 4).value()
            && !seller.offers.back().sale, "only an explicit sale result supplies its own sale terms");
    eawr::sim::tactical::UnitState first, second;
    first.type_id = second.type_id = id;
    first.entity_id = 1; second.entity_id = 2;
    first.position = point(raw(20), raw(10), raw(1));
    second.position = point(raw(1), raw(2), raw(3));
    second.rotation = {Fixed{}, Fixed{}, Fixed::from_integer(1).value(), Fixed{}};
    expect(seller.attachment == point(raw(-1), raw(4), raw(2))
            && seller.attachment_at(first) == point(raw(19), raw(14), raw(3))
            && seller.attachment_at(second) == point(raw(2), raw(-2), raw(5)),
        "WBP-13: held sample, root, scale and model turn precede each member's own rotation and position");
    second.type_id = eawr::skirmish::type_id("Pair");
    expect(!seller.attachment_at(second) && seller.attachment_at(first) == point(raw(19), raw(14), raw(3)),
        "no company pose or sibling state leaks into member placement");
    input.filesystem = &base.value();
    expect(eawr::skirmish::bind_land_deployed_sellers(rows, input).empty(), "missing UNDEPLOY refuses the seller");
    input.filesystem = &mounted.value();
    actor.bones.back().name = "Wrong";
    expect(eawr::skirmish::bind_land_deployed_sellers(rows, input).empty(), "missing attachment refuses the seller");
    actor.bones.back().name = "Custom_Socket";
    actor.bones.push_back(bone("Extra", 0, {}));
    expect(eawr::skirmish::bind_land_deployed_sellers(rows, input).empty(), "UA-14 refuses mismatched clip tracks");
}

// LC-31: the same squad contains an ordinary gun with an unrelated DEPLOY
// switch and a body/mount pair whose permissions are complementary.
void land_squad_fire_permissions() {
    using namespace eawr;
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), combat_xml() + R"xml(
<GroundInfantry Name="Ordinary"><Variant_Of_Existing_Type>Shoot_Trooper</Variant_Of_Existing_Type>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>DEPLOY</Type></Unit_Ability></Unit_Abilities_Data>
</GroundInfantry>
<GroundInfantry Name="Paired"><Variant_Of_Existing_Type>Ordinary</Variant_Of_Existing_Type>
  <Deploys>Yes</Deploys><HardPoints>Mobile_Gun</HardPoints>
  <Fire_Weapon_When_Undeployed>No</Fire_Weapon_When_Undeployed>
  <Fire_Weapon_When_Deployed>Yes</Fire_Weapon_When_Deployed>
</GroundInfantry>
<GroundCompany Name="Battery_Team"><Company_Units>Ordinary, Paired</Company_Units>
  <Max_Squad_Size>2</Max_Squad_Size><Create_Team_Type>Shoot_Team</Create_Team_Type></GroundCompany>
)xml");
    write_fixture(tree.root, xml);
    write(tree.root / "XML/MovementClassTypeDefs.xml", "<MovementClassType><Infantry>Clear</Infantry></MovementClassType>");
    write(tree.root / "XML/eawr_hardpoints.xml", R"xml(<HardPoints>
<HardPoint Name="Mobile_Gun"><Type>HARD_POINT_WEAPON_LASER</Type><Fire_Bone_A>Root</Fire_Bone_A>
  <Fire_Projectile_Type>Shoot_Proj_Blaster</Fire_Projectile_Type><Fire_Range_Distance>150</Fire_Range_Distance>
  <Fire_Min_Recharge_Seconds>2</Fire_Min_Recharge_Seconds><Fire_Max_Recharge_Seconds>2</Fire_Max_Recharge_Seconds>
  <Fire_Pulse_Count>1</Fire_Pulse_Count><Fire_Pulse_Delay_Seconds>0</Fire_Pulse_Delay_Seconds>
  <Fire_Cone_Width>360</Fire_Cone_Width><Fire_Cone_Height>120</Fire_Cone_Height>
  <Fire_When_Undeployed>Yes</Fire_When_Undeployed><Fire_When_Deployed>No</Fire_When_Deployed>
</HardPoint></HardPoints>)xml");
    const auto constants = tree.root / "XML/GameConstants.xml";
    respell_file(constants, "Object_Max_Speed_Multiplier_Space", "Object_Max_Speed_Multiplier_Land");
    respell_file(constants, "Object_Max_Health_Multiplier_Space", "Object_Max_Health_Multiplier_Land");
    data::Catalog catalog;
    const auto loaded = load_types(tree.root, BattleDomain::land, {"Battery_Team"}, {}, &catalog);
    if (!loaded.tables) return;
    const auto& tables = *loaded.tables;
    const auto* team = company(tables, "Battery_Team");
    const auto plan = team ? units::plan_land_company(*team) : std::nullopt;
    expect(plan && plan->forms_squads, "LC-31: the deploy holders form a squad");
    skirmish::Fixture fixture;
    fixture.map = "data/custommaps/battery.ted"; fixture.map_sha256 = std::string(64, 'b'); fixture.seed = 17;
    fixture.slots = {{1, "Dawn", 0, true, {}}, {2, "Dusk", 1, true, {}}};
    skirmish::LandStartInputs inputs;
    auto& common = inputs.common;
    common.tables = &tables; common.map = fixture.map; common.map_sha256 = fixture.map_sha256;
    common.match_defaults.max_tech = 5;
    common.land_fog_cell_size = Fixed::from_raw(raw(15)); common.land_fog_regrow_seconds = Fixed::from_raw(raw(6));
    common.factions = {{"Dawn", true, true, false}, {"Dusk", true, true, false}, {"Neutral", false, true, true}};
    common.lobby_colours = {{"first", {1, 0, 0}}, {"second", {2, 0, 0}}};
    inputs.map.kind = assets::MapKind::land;
    inputs.map.lobby.capacity = 2; inputs.map.lobby.new_markers = true;
    inputs.map.lobby.start_positions = std::vector<assets::Vec2f>{{0, 0}, {1, 1}};
    auto& ground = inputs.map.terrain.emplace();
    ground.width = ground.height = 48; ground.materials.emplace_back(); ground.samples.resize(48 * 48);
    for (int i = 0; i < 48 * 48; ++i)
        inputs.map.raw_passability.insert(inputs.map.raw_passability.end(), {std::byte{1}, {}, {}, {}});
    for (std::uint32_t i = 0; i < 2; ++i) {
        skirmish::MapPlacement spawn;
        spawn.record = i; spawn.marker = true; spawn.orientation_degrees.emplace();
        spawn.type = i ? "Team_01_Spawn_Point_Marker" : "Team_00_Spawn_Point_Marker";
        spawn.position = point(raw(i ? 550 : 150), raw(150), 0);
        common.placements.push_back(spawn);
        skirmish::LandFactionStart faction;
        faction.faction = i ? "Dusk" : "Dawn"; faction.forces = {"Battery_Team"};
        faction.company_cap = sim::galactic::parse_income_curve("0,12, 1,12, 8,5").value();
        inputs.factions.push_back(faction);
    }
    units::LoadInput mounted;
    mounted.domain = BattleDomain::land; mounted.catalog = &catalog;
    skirmish::LandDeployedSellers sellers;
    const auto gates = skirmish::authored_land_content_inputs(tables).value();
    const auto start = skirmish::build_land_start(fixture, inputs, gates, mounted, sellers);
    if (!start) { expect(false, start.error().message); return; }
    const auto& content = start.value().content;
    const auto ordinary = skirmish::type_id("Ordinary"), paired = skirmish::type_id("Paired");
    const auto& policies = content.land.fire_deployments;
    const auto* gun = content.combat.find(ordinary);
    const auto* profile = content.abilities.find(ordinary);
    expect(profile && sim::tactical::ability_slot(*profile, sim::tactical::AbilityKind::deploy)
            && gun && gun->weapons.size() == 1 && !policies.contains(ordinary),
        "LC-31: a mounted DEPLOY holder without Deploys or permissions keeps ordinary fire");
    const auto* pair = content.combat.find(paired);
    const auto found = policies.find(paired);
    // #10881: the holder's form is known in the battle, so a mount whose deployment policy differs from the body's is bound too.
    expect(pair && pair->weapons.size() == 2 && pair->weapons[0].hardpoint == 0 && pair->weapons[0].shot
            && pair->weapons[1].hardpoint == sim::tactical::object_weapon && found != policies.end() && !found->second.clocks
            && !found->second.body.mobile && found->second.body.deployed && found->second.mounts.size() == 1
            && found->second.mounts.front().mobile && !found->second.mounts.front().deployed,
        "LC-31: a squad without phase clips gates the body gun to deployed and the mount slot to mobile");
}

// #8608 P8 (LSA-P1): Tactical_Build_Time_Seconds is an unsigned integer tag, so a land company's fraction truncates toward zero
// as a space production row's does: `12.5` builds in 12 seconds and leaves a note.
void land_company_build_time_fraction() {
    for (const auto& [text, expected] : {std::pair<std::string_view, std::int64_t>{"12.5", 12}, {"25", 25}}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        xml.insert(xml.rfind("</Objects>"), combat_xml());
        xml.insert(xml.rfind("</Objects>"), R"xml(
<GroundStructure Name="Shoot_Factory"><Land_Model_Name>test_frigate</Land_Model_Name><Tactical_Health>200</Tactical_Health>
  <Tactical_Buildable_Objects_Multiplayer>Rebel, Shoot_Timed_Company</Tactical_Buildable_Objects_Multiplayer>
</GroundStructure>
<GroundCompany Name="Shoot_Timed_Company">
  <Company_Units>Shoot_Tank, Shoot_Tank</Company_Units><Max_Squad_Size>1</Max_Squad_Size>
  <Population_Value>2</Population_Value>
  <Tactical_Build_Time_Seconds>)xml" + std::string(text) + R"xml(</Tactical_Build_Time_Seconds>
</GroundCompany>
)xml");
        write_fixture(tree.root, xml);
        write(tree.root / "XML" / "FactionFiles.xml", "<Faction_Files><File>pad_factions.xml</File></Faction_Files>");
        write(tree.root / "XML" / "pad_factions.xml", "<Factions><Faction Name=\"Rebel\" /></Factions>");
        write(tree.root / "XML" / "MovementClassTypeDefs.xml",
            "<MovementClassType><Infantry>Clear | ModSurface</Infantry><ModHover>Clear | Water</ModHover></MovementClassType>");
        const auto constants = tree.root / "XML" / "GameConstants.xml";
        respell_file(constants, "Object_Max_Speed_Multiplier_Space", "Object_Max_Speed_Multiplier_Land");
        respell_file(constants, "Object_Max_Health_Multiplier_Space", "Object_Max_Health_Multiplier_Land");
        const auto loaded = load_types(tree.root, BattleDomain::land, {"Shoot_Factory"}, {});
        const std::string label = "land company build time [" + std::string(text) + "]: ";
        expect(loaded.tables.has_value(), label + "the land content loads");
        if (!loaded.tables) continue;
        const auto& tables = *loaded.tables;
        const LandCompany* timed = nullptr;
        for (const auto& row : tables.land_companies) if (row.id == "Shoot_Timed_Company") timed = &row;
        expect(timed != nullptr, label + "the company is decoded with its structure's menu");
        if (!timed) continue;
        expect(timed->production.build_time_seconds == std::optional<Fixed>(Fixed::from_integer(expected).value()),
            label + "the build time keeps its whole part (a fraction truncates toward zero)");
        const bool fractional = text.find('.') != std::string_view::npos;
        expect(has_row(tables.notes, "Shoot_Timed_Company", "Tactical_Build_Time_Seconds") == fractional,
            label + "exactly a coerced fraction leaves a note");
        expect(!has_row(tables.unresolved, "Shoot_Timed_Company", "Tactical_Build_Time_Seconds"),
            label + "never an unresolved row");
    }
}

// #6993 (LR4-05/06): a completed structure that authors a production menu reads its menu rows, the companies the menu names are
// decoded with it, and each company carries its own price, time, queue, limits and prerequisites. A company the land content
// cannot bind is left out of an optional binding with a note, and never refuses the content.
void land_producer_rows() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), combat_xml());
    xml.insert(xml.rfind("</Objects>"), R"xml(
<GroundStructure Name="Shoot_Factory"><Land_Model_Name>test_frigate</Land_Model_Name><Tactical_Health>200</Tactical_Health>
  <LandBehavior>CAPTURE_POINT</LandBehavior><Affiliation>Rebel</Affiliation>
  <Tactical_Buildable_Objects_Multiplayer>Rebel, Shoot_Priced_Company, Shoot_Free_Company, Test_Capture, Test_Mixed, Test_Double, Test_Deploy, Test_Bounty, Test_Weather, Test_Weather_More, Test_Shield, Test_Shield_Mixed, Test_Bombard</Tactical_Buildable_Objects_Multiplayer>
</GroundStructure>
<GroundStructure Name="Other_Point"><Land_Model_Name>test_frigate</Land_Model_Name>
  <LandBehavior>CAPTURE_POINT</LandBehavior>
  <Tactical_Buildable_Objects_Multiplayer>Rebel, Shoot_Priced_Company, Test_Mixed</Tactical_Buildable_Objects_Multiplayer>
</GroundStructure>
<GroundStructure Name="No_Menu"><LandBehavior>CAPTURE_POINT</LandBehavior></GroundStructure>
<UpgradeObject Name="Test_Capture">
  <Affiliation>Rebel</Affiliation>
  <Tactical_Build_Cost_Multiplayer>400</Tactical_Build_Cost_Multiplayer>
  <Tactical_Build_Time_Seconds>6</Tactical_Build_Time_Seconds>
  <Tactical_Production_Queue>Tactical_Upgrades</Tactical_Production_Queue>
  <Build_Limit_Current_For_All_Allies>1</Build_Limit_Current_For_All_Allies>
  <Abilities SubObjectList="Yes"><Battlefield_Modifier_Ability Name="Quick">
    <Activation_Style>Ground_Automatic</Activation_Style>
    <Apply_To_All_Allies>Yes</Apply_To_All_Allies><Stacking_Category>17</Stacking_Category>
    <Capture_Point_Time_Multiplier>0.5</Capture_Point_Time_Multiplier>
  </Battlefield_Modifier_Ability></Abilities>
</UpgradeObject>
<UpgradeObject Name="Test_Double">
  <Variant_Of_Existing_Type>Test_Capture</Variant_Of_Existing_Type>
  <Abilities SubObjectList="Yes">
    <Battlefield_Modifier_Ability Name="One">
      <Activation_Style>Ground_Automatic</Activation_Style><Capture_Point_Time_Multiplier>0.5</Capture_Point_Time_Multiplier>
    </Battlefield_Modifier_Ability>
    <Battlefield_Modifier_Ability Name="Two">
      <Activation_Style>Ground_Automatic</Activation_Style><Capture_Point_Time_Multiplier>0.75</Capture_Point_Time_Multiplier>
    </Battlefield_Modifier_Ability>
  </Abilities>
</UpgradeObject>
<UpgradeObject Name="Test_Mixed">
  <Variant_Of_Existing_Type>Test_Capture</Variant_Of_Existing_Type>
  <Abilities SubObjectList="Yes"><Battlefield_Modifier_Ability Name="Mixed">
    <Activation_Style>Ground_Automatic</Activation_Style>
    <Capture_Point_Time_Multiplier>0.5</Capture_Point_Time_Multiplier>
    <FOW_Reveal_Range_Multiplier>2</FOW_Reveal_Range_Multiplier>
  </Battlefield_Modifier_Ability></Abilities>
</UpgradeObject>
<UpgradeObject Name="Test_Deploy">
  <Variant_Of_Existing_Type>Test_Capture</Variant_Of_Existing_Type>
  <Abilities SubObjectList="Yes"><Battlefield_Modifier_Ability Name="Faster">
    <Activation_Style>Ground_Automatic</Activation_Style>
    <Apply_To_All_Allies>Yes</Apply_To_All_Allies>
    <Reinforcement_Deploy_Time_Multiplier>0.75</Reinforcement_Deploy_Time_Multiplier>
    <Disable_Reinforcement_Vulnerability>True</Disable_Reinforcement_Vulnerability>
  </Battlefield_Modifier_Ability></Abilities>
</UpgradeObject>
<UpgradeObject Name="Test_Shield">
  <Variant_Of_Existing_Type>Test_Capture</Variant_Of_Existing_Type>
  <Abilities SubObjectList="Yes"><Battlefield_Modifier_Ability Name="Enhanced">
    <Activation_Style>Ground_Automatic</Activation_Style>
    <Apply_To_All_Allies>Yes</Apply_To_All_Allies><Stacking_Category>0</Stacking_Category>
    <Base_Shield_Upgrade>Yes</Base_Shield_Upgrade>
  </Battlefield_Modifier_Ability></Abilities>
</UpgradeObject>
<UpgradeObject Name="Test_Shield_Mixed">
  <Variant_Of_Existing_Type>Test_Capture</Variant_Of_Existing_Type>
  <Abilities SubObjectList="Yes"><Battlefield_Modifier_Ability Name="Both">
    <Activation_Style>Ground_Automatic</Activation_Style>
    <Base_Shield_Upgrade>Yes</Base_Shield_Upgrade>
    <Capture_Point_Time_Multiplier>0.5</Capture_Point_Time_Multiplier>
  </Battlefield_Modifier_Ability></Abilities>
</UpgradeObject>
<UpgradeObject Name="Test_Bombard">
  <Variant_Of_Existing_Type>Test_Capture</Variant_Of_Existing_Type>
  <Behavior>DUMMY_UPGRADE, DUMMY_DESTROY_AFTER_PLANETARY_BOMBARD</Behavior>
  <Abilities SubObjectList="Yes"><Battlefield_Modifier_Ability Name="Orbit">
    <Activation_Style>Ground_Automatic</Activation_Style>
    <Apply_To_All_Allies>No</Apply_To_All_Allies>
    <Enable_Planetary_Bombardment>Yes</Enable_Planetary_Bombardment>
  </Battlefield_Modifier_Ability></Abilities>
</UpgradeObject>
<UpgradeObject Name="Test_Weather">
  <Variant_Of_Existing_Type>Test_Capture</Variant_Of_Existing_Type>
  <Abilities SubObjectList="Yes"><Weatherproof_Ability Name="Dry">
    <Activation_Style>Ground_Automatic</Activation_Style><Apply_To_All_Allies>Yes</Apply_To_All_Allies>
    <Applicable_Unit_Categories>Infantry</Applicable_Unit_Categories>
  </Weatherproof_Ability></Abilities>
</UpgradeObject>
<UpgradeObject Name="Test_Weather_More">
  <Variant_Of_Existing_Type>Test_Capture</Variant_Of_Existing_Type>
  <Abilities SubObjectList="Yes"><Weatherproof_Ability Name="Dry">
    <Activation_Style>Ground_Automatic</Activation_Style><Unknown_Effect>2</Unknown_Effect>
  </Weatherproof_Ability></Abilities>
</UpgradeObject>
<UpgradeObject Name="Test_Bounty">
  <Variant_Of_Existing_Type>Test_Capture</Variant_Of_Existing_Type>
  <Abilities SubObjectList="Yes"><Bounty_On_Faction_Ability Name="Pay">
    <Activation_Style>Ground_Automatic</Activation_Style>
    <Bounty_Percentage_Amount>1.2</Bounty_Percentage_Amount><Target_Faction_Names>Rebel</Target_Faction_Names>
  </Bounty_On_Faction_Ability></Abilities>
</UpgradeObject>
<GroundCompany Name="Shoot_Priced_Company">
  <Company_Units>Shoot_Tank, Shoot_Tank</Company_Units><Max_Squad_Size>1</Max_Squad_Size>
  <Population_Value>2</Population_Value>
  <Tactical_Build_Cost_Multiplayer>900</Tactical_Build_Cost_Multiplayer>
  <Tactical_Build_Time_Seconds>25</Tactical_Build_Time_Seconds>
  <Tactical_Production_Queue>Tactical_Units</Tactical_Production_Queue>
  <Tactical_Build_Prerequisites>Shoot_Upgrade</Tactical_Build_Prerequisites>
  <Build_Limit_Current_Per_Player>3</Build_Limit_Current_Per_Player>
</GroundCompany>
<GroundCompany Name="Shoot_Free_Company">
  <Company_Units>Shoot_Tank_Mod</Company_Units><Max_Squad_Size>1</Max_Squad_Size>
</GroundCompany>
)xml");
    write_fixture(tree.root, xml);
    write(tree.root / "XML" / "FactionFiles.xml", "<Faction_Files><File>pad_factions.xml</File></Faction_Files>");
    write(tree.root / "XML" / "pad_factions.xml", "<Factions><Faction Name=\"Rebel\" /></Factions>");
    write(tree.root / "XML" / "MovementClassTypeDefs.xml",
        "<MovementClassType><Infantry>Clear | ModSurface</Infantry><ModHover>Clear | Water</ModHover></MovementClassType>");
    const auto constants = tree.root / "XML" / "GameConstants.xml";
    respell_file(constants, "Object_Max_Speed_Multiplier_Space", "Object_Max_Speed_Multiplier_Land");
    respell_file(constants, "Object_Max_Health_Multiplier_Space", "Object_Max_Health_Multiplier_Land");
    const auto loaded = load_types(tree.root, BattleDomain::land, {"Shoot_Factory", "Shoot_Infantry_Company"}, {});
    if (!loaded.tables) return;
    const auto& tables = *loaded.tables;
    const auto number = [](const std::int64_t whole) { return Fixed::from_integer(whole).value(); };
    const auto* factory = tables.find("Shoot_Factory");
    expect(factory && factory->production.buildable.size() == 1 && factory->production.buildable.front().types.size() == 12
            && factory->production.buildable.front().types.front() == "Shoot_Priced_Company",
        "LR4-01: a completed land structure that authors a menu reads it (it is neither a pad nor a construction child)");
    {
        using namespace eawr::skirmish;
        SkirmishStart start; start.setup.domain = BattleDomain::land;
        StartInputs source; source.tables = &tables;
        const auto built = economy_rules(start, source, tables, false);
        const auto* menu = built ? built.value().menu(type_id("Shoot_Factory"), faction_id("Rebel")) : nullptr;
        const auto* offer = menu ? menu->find(type_id("Test_Capture")) : nullptr;
        const auto* duplicate = menu ? menu->find(type_id("Test_Double")) : nullptr;
        expect(duplicate && !duplicate->available && !built.value().upgrade(duplicate->type),
            "two separate capture handlers never sell as one");
        const auto* mixed = menu ? menu->find(type_id("Test_Mixed")) : nullptr;
        const auto* capture = offer ? built.value().capture_upgrade(offer->type) : nullptr;
        expect(offer && offer->available && offer->price == number(400) && offer->requirements.current_allies == 1U
                && capture && capture->all_allies && capture->bonus.stacking_category == 17
                && capture->capture_delta == Fixed::from_ratio(-1, 2).value(),
            "a ground automatic capture purchase binds the signed player delta and authored allied limit");
        eawr::sim::tactical::CaptureProfile point;
        point.radius = number(100);
        point.transition_seconds = number(5);
        point.affiliation = {faction_id("Rebel")};
        expect(capture && capture_time_improves(point, faction_id("Rebel"), capture->capture_delta)
                && !capture_time_improves(point, faction_id("Empire"), capture->capture_delta),
            "the loaded capture bonus shortens capture only for a faction admitted by the point");
        expect(mixed && !mixed->available && !mixed->disabled_reason.empty() && !built.value().upgrade(mixed->type),
            "a second unsupported effect in the same handler prevents charging for partial research");
        const auto* faster = menu ? menu->find(type_id("Test_Deploy")) : nullptr;
        const auto* deploy = faster ? built.value().deploy_upgrade(faster->type) : nullptr;
        expect(faster && faster->available && deploy && deploy->all_allies && !built.value().capture_upgrade(faster->type)
                && deploy->deploy_delta == Fixed::from_ratio(-1, 4).value() && deploy->spares_landed_squads,
            "LR5-10/23: the deployment card binds its signed unload modifier and the vulnerability switch");
        const auto* orbit = menu ? menu->find(type_id("Test_Bombard")) : nullptr;
        const auto* bombard = orbit ? built.value().upgrade(orbit->type) : nullptr;
        expect(orbit && orbit->available && bombard && bombard->bombard_term && !bombard->bombard_all_allies
                && bombard->consume_after_bombard && !built.value().capture_upgrade(orbit->type)
                && !built.value().deploy_upgrade(orbit->type),
            "LC-68: the bombardment card is sold on land, adds its owner's term and is used up by the bombardment");
        const auto* bounty = menu ? menu->find(type_id("Test_Bounty")) : nullptr;
        const auto* held = bounty ? built.value().upgrade(bounty->type) : nullptr;
        expect(bounty && bounty->available && held && held->bounties.size() == 1
                && held->bounties.front().percentage.raw() > Fixed::scale
                && held->bounties.front().factions.size() == 1 && held->bounties.front().factions.front() == faction_id("Rebel")
                && !built.value().bounty_values.empty(),
            "WGCH-164: the land bounty card binds its rows and the victims' multiplayer values");
        const auto* dry = menu ? menu->find(type_id("Test_Weather")) : nullptr;
        const auto* more = menu ? menu->find(type_id("Test_Weather_More")) : nullptr;
        const auto* proof = dry ? built.value().upgrade(dry->type) : nullptr;
        expect(dry && dry->available && proof && proof->weatherproof, "WLEN-21: the weatherproof card is sold with its effect");
        expect(more && !more->available && !built.value().upgrade(more->type), "a card with a field we do not read is not sold");
        const auto* enhanced = menu ? menu->find(type_id("Test_Shield")) : nullptr;
        const auto* shield = enhanced ? built.value().base_shield_upgrade(enhanced->type) : nullptr;
        expect(enhanced && enhanced->available && shield && shield->all_allies && shield->base_shield_upgrade
                && !built.value().capture_upgrade(enhanced->type) && !built.value().deploy_upgrade(enhanced->type),
            "LBS-04: the base shield card binds its held switch for the buyer and its allies");
        const auto* both = menu ? menu->find(type_id("Test_Shield_Mixed")) : nullptr;
        expect(both && !both->available && !both->disabled_reason.empty() && !built.value().base_shield_upgrade(both->type)
                && !built.value().capture_upgrade(both->type),
            "LBS-04: a handler with the shield switch and a second effect is not sold as either card");

        const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
        const auto mounted = eawr::vfs::Vfs::mount(mounts);
        if (!mounted) { expect(false, "placed producer fixture mounts"); return; }
        const auto catalog = eawr::data::load_catalog(mounted.value(), eawr::data::Profile::foc);
        if (!catalog) { expect(false, "placed producer fixture catalog loads"); return; }
        eawr::units::LoadInput load;
        load.domain = BattleDomain::land; load.catalog = &catalog.value().catalog; load.filesystem = &mounted.value();
        LandStartInputs placed;
        const std::vector<std::string> names{"Other_Point", "No_Menu", "Shoot_Factory"};
        placed.static_tables = eawr::units::load_land_static_tables(*load.catalog, names);
        for (const auto& id : names) {
            MapPlacement placement; placement.type = id; placement.marker = id == "Shoot_Factory";
            placed.common.placements.push_back(placement);
        }
        const auto empty = eawr::units::content_identity(placed.pad_tables);
        const auto original_rows = placed.static_tables.land_static_objects;
        expect(load_land_capture_menus(placed, load) && eawr::units::content_identity(placed.pad_tables) == empty,
            "unrelated companies, mixed handlers, absent tags and marker-only candidates leave pad data unchanged");
        placed.common.placements.back().marker = false;
        load.campaign_scene = true;
        expect(load_land_capture_menus(placed, load) && eawr::units::content_identity(placed.pad_tables) == empty,
            "the placed multiplayer menu path stays off for campaigns");
        load.campaign_scene = false;
        expect(load_land_capture_menus(placed, load) && placed.pad_tables.units.size() == 1
            && placed.static_tables.units.size() == 1 && placed.static_tables.find("Shoot_Factory")
            && placed.pad_tables.find("Test_Capture") && placed.pad_tables.land_companies.empty(),
            "a placed producer contributes only its menu and isolated card");
        auto physical = eawr::units::UnitTables{};
        physical.domain = BattleDomain::land;
        physical.land_static_objects = original_rows;
        merge_land_pad_types(physical, placed.pad_tables);
        expect(placed.static_tables.land_static_objects == original_rows && !physical.find("Shoot_Factory")
            && !physical.find("Other_Point"), "no new physical producer or change to static capture and sensor rows");
        auto existing = tables;
        merge_land_pad_types(existing, placed.pad_tables);
        expect(existing == tables, "existing combat, durability, sensor and collision rows survive menu discovery");
        const auto filtered = economy_rules(start, source, placed.pad_tables, false, nullptr, placed.static_tables.units);
        const auto* seller = filtered ? filtered.value().menu(type_id("Shoot_Factory"), faction_id("Rebel")) : nullptr;
        expect(seller && seller->station_producer && seller->options.size() == 1
            && seller->options.front().type == type_id("Test_Capture") && seller->options.front().available
            && !filtered.value().menu(type_id("Other_Point"), faction_id("Rebel")),
            "only the supported faction offer reaches the placed producer menu");
    }
    const auto company = [&](const std::string_view id) -> const LandCompany* {
        for (const auto& row : tables.land_companies) if (row.id == id) return &row;
        return nullptr;
    };
    const auto* priced = company("Shoot_Priced_Company");
    const auto* free = company("Shoot_Free_Company");
    expect(priced && free, "LR4-01: the companies of a structure's menu are decoded with it");
    if (!priced || !free) return;
    expect(priced->production.build_cost_multiplayer == std::optional<Fixed>(number(900))
            && priced->production.build_time_seconds == std::optional<Fixed>(number(25))
            && priced->production.production_queue == "Tactical_Units"
            && priced->production.prerequisites == std::vector<std::string>{"Shoot_Upgrade"}
            && priced->production.current_player == std::optional<std::uint32_t>(3U) && !priced->production.lifetime_player
            && priced->population_value == std::optional<std::uint32_t>(2U),
        "LR4-05/06: a company reads its own price, time, queue, limit and prerequisites");
    expect(!free->production.build_cost_multiplayer && !free->production.build_time_seconds && free->production.prerequisites.empty()
            && free->production.production_queue.empty(),
        "LR4-05/06: an absent purchase tag stays absent (no default price or time)");
    auto repriced = tables;
    for (auto& row : repriced.land_companies)
        if (row.id == "Shoot_Priced_Company") row.production.build_cost_multiplayer = number(901);
    expect(eawr::units::content_identity(repriced) != eawr::units::content_identity(tables),
        "a company's price moves the land table identity");

    eawr::skirmish::LandContentInputs inputs;
    inputs.unverified_passability_bits = {{"Clear", 1}, {"ModSurface", 8}, {"Water", 4}};
    inputs.collision_class_order = {{"Infantry", 7}, {"Vehicle", 9}};
    inputs.contacts = {100, 5, Fixed{}, Fixed{}};
    const std::vector<std::string> selected{"Shoot_Infantry_Company"};
    const std::vector<std::string> offered{"Shoot_Priced_Company", "No_Such_Company"};
    const auto built = eawr::skirmish::build_land_bindings(tables, selected, inputs, offered);
    expect(static_cast<bool>(built), "an offered company that cannot be bound does not refuse the content");
    if (!built) return;
    const auto bound_types = [&](const eawr::skirmish::LandStartBindings& value) {
        std::vector<std::string> names;
        for (const auto& row : value.land.companies) names.push_back(row.company.id);
        return names;
    };
    expect(bound_types(built.value()) == std::vector<std::string>{"Shoot_Infantry_Company", "Shoot_Priced_Company"},
        "an offered company that binds follows the selected ones");
    expect(std::any_of(built.value().static_notes.begin(), built.value().static_notes.end(),
            [](const auto& note) { return note.find("No_Such_Company not offered") != std::string::npos; }),
        "an offered company that is absent is named in the binding notes");
    expect(durability_row(built.value().durability, "Shoot_Tank") != nullptr,
        "an offered company's members get durability rows");
    // A company whose collision class the ordering gate lacks is refused as a selected one, and only left out when offered.
    auto narrow = inputs;
    narrow.collision_class_order = {{"Infantry", 7}};
    const auto left_out = eawr::skirmish::build_land_bindings(tables, selected, narrow, offered);
    expect(left_out && bound_types(left_out.value()) == std::vector<std::string>{"Shoot_Infantry_Company"}
            && std::any_of(left_out.value().static_notes.begin(), left_out.value().static_notes.end(),
                [](const auto& note) { return note.find("Shoot_Priced_Company not offered") != std::string::npos; }),
        "an offered company the gate cannot order is left out with a note");
    const std::vector<std::string> required{"Shoot_Infantry_Company", "Shoot_Priced_Company"};
    expect(!eawr::skirmish::build_land_bindings(tables, required, narrow),
        "the same company is still refused when it is selected");
    const auto plain = eawr::skirmish::build_land_bindings(tables, selected, inputs);
    expect(plain && bound_types(plain.value()) == selected, "a build without offered companies binds the selected ones only");
}

// SOS-01/47: a non-pad structure inherits the script independently of its physical body.
void land_object_scripts() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), land_xml() + R"xml(
<SecondaryStructure Name="Fixture_Source">
  <Lua_Script>Scripted_Reward</Lua_Script><LandBehavior>CAPTURE_POINT, SPAWN_SQUADRON</LandBehavior>
  <Tactical_Health>41</Tactical_Health>
  <Starting_Spawned_Units_Tech_0>Fixture_Prize, 2</Starting_Spawned_Units_Tech_0>
</SecondaryStructure>
<SecondaryStructure Name="Fixture_Placed"><Variant_Of_Existing_Type>Fixture_Source</Variant_Of_Existing_Type></SecondaryStructure>
<SecondaryStructure Name="Fixture_Empty"><LandBehavior>CAPTURE_POINT</LandBehavior></SecondaryStructure>
<GroundCompany Name="Fixture_Prize"><Company_Units>Land_Trooper</Company_Units></GroundCompany>
)xml");
    write_fixture(tree.root, xml);
    const auto loaded = load_types(tree.root, BattleDomain::land, {"Fixture_Placed"}, {"Fixture_Placed", "Fixture_Empty"});
    if (!loaded.tables) return;
    const auto& tables = *loaded.tables;
    const auto& statics = tables.land_static_objects;
    expect(statics.size() == 2 && statics.front().lua_script == "Scripted_Reward" && statics.back().lua_script.empty(),
        "a placed variant inherits the object script and a bare point has no attachment");
    const auto* body = tables.find("Fixture_Placed");
    expect(body && body->lua_script == "Scripted_Reward" && body->capture_point && !body->build_pad && body->hull == Fixed::from_integer(41).value()
            && body->spawner && body->spawner->starting.size() == 1
            && body->spawner->starting.front().squadron == "Fixture_Prize" && body->spawner->starting.front().count == 2,
        "an ordinary capture structure carries its health and authored spawn behaviour without a pad menu");
    expect(std::any_of(tables.land_companies.begin(), tables.land_companies.end(),
        [](const auto& company) { return company.id == "Fixture_Prize"; }), "the scripted reward pulls in the company");
}

// WGT-103 (legacy #3231): a placed spawner reads its list and tags (absent ones take the debug build's defaults) and pulls in the
// placement company of each listed body; an unplaced type with the behaviour reads nothing.
void land_indigenous_spawners() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), land_xml() + R"xml(
<SecondaryStructure Name="Fixture_Den">
  <LandBehavior>SPAWN_INDIGENOUS_UNITS</LandBehavior><Tactical_Health>50</Tactical_Health>
  <Spawned_Indigenous_Units_Type>Land_Trooper</Spawned_Indigenous_Units_Type>
  <Spawned_Indigenous_Units_Quantity>7</Spawned_Indigenous_Units_Quantity>
  <Spawned_Indigenous_Units_Delay_Seconds>2.5</Spawned_Indigenous_Units_Delay_Seconds>
  <Spawn_Indigenous_Units_In_Packs>Yes</Spawn_Indigenous_Units_In_Packs>
  <Spawned_Indigenous_Pack_Type>Fixture_Pack</Spawned_Indigenous_Pack_Type>
  <Spawn_Indigenous_Units_Radius>80</Spawn_Indigenous_Units_Radius>
  <Spawn_Indigenous_Units_Chance>0.5</Spawn_Indigenous_Units_Chance>
  <Max_Distance_From_Spawner>150</Max_Distance_From_Spawner>
</SecondaryStructure>
<SecondaryStructure Name="Fixture_Plain_Den"><LandBehavior>SPAWN_INDIGENOUS_UNITS</LandBehavior><Tactical_Health>50</Tactical_Health>
</SecondaryStructure>
<SecondaryStructure Name="Fixture_Unplaced"><Variant_Of_Existing_Type>Fixture_Den</Variant_Of_Existing_Type></SecondaryStructure>
<GroundVehicle Name="Fixture_Bantha"><Variant_Of_Existing_Type>Land_Walker</Variant_Of_Existing_Type>
  <LandBehavior>WALKER_LOCOMOTOR, INDIGENOUS_UNIT</LandBehavior><Can_Indigenous_Unit_Stop>No</Can_Indigenous_Unit_Stop>
  <Death_Explosions>Fixture_Smoke, Fixture_Blast</Death_Explosions>
</GroundVehicle>
<GroundVehicle Name="Fixture_Tauntaun"><Variant_Of_Existing_Type>Land_Walker</Variant_Of_Existing_Type>
  <LandBehavior>WALKER_LOCOMOTOR, INDIGENOUS_UNIT</LandBehavior><Death_Explosions>Fixture_Smoke</Death_Explosions>
</GroundVehicle>
<Particle Name="Fixture_Blast"><Behavior>PARTICLE, EXPLOSION</Behavior></Particle>
<Particle Name="Fixture_Smoke"><Behavior>PARTICLE</Behavior></Particle>
)xml");
    write_fixture(tree.root, xml);
    write(tree.root / "XML/MovementClassTypeDefs.xml", "<MovementClassType><Infantry>Clear</Infantry></MovementClassType>");
    const auto constants = tree.root / "XML" / "GameConstants.xml";
    respell_file(constants, "Object_Max_Speed_Multiplier_Space", "Object_Max_Speed_Multiplier_Land");
    respell_file(constants, "Object_Max_Health_Multiplier_Space", "Object_Max_Health_Multiplier_Land");
    const auto loaded = load_types(tree.root, BattleDomain::land,
        {"Fixture_Den", "Fixture_Plain_Den", "Fixture_Unplaced", "Fixture_Bantha", "Fixture_Tauntaun"}, {"Fixture_Den", "Fixture_Plain_Den"});
    if (!loaded.tables) return;
    const auto& tables = *loaded.tables;
    const auto* bantha = tables.find("Fixture_Bantha");
    const auto* tauntaun = tables.find("Fixture_Tauntaun");
    expect(bantha && bantha->wander && !bantha->wander->can_stop && tauntaun && tauntaun->wander && tauntaun->wander->can_stop,
        "WLEN-46/52: INDIGENOUS_UNIT makes a type wander; an absent Can_Indigenous_Unit_Stop reads yes");
    expect(bantha && bantha->death_blast && bantha->death_blast->count == 2
            && bantha->death_blast->fleeing == std::vector<std::uint32_t>{1} && tauntaun && !tauntaun->death_blast,
        "WLEN-48: a death explosion scares only when its object has the EXPLOSION behaviour");
    const auto* den = tables.find("Fixture_Den");
    expect(den && den->indigenous_spawner && den->indigenous_spawner->units == std::vector<std::string>{"Land_Trooper"}
            && den->indigenous_spawner->quantity == 7 && den->indigenous_spawner->delay_seconds == Fixed::from_ratio(5, 2).value()
            && den->indigenous_spawner->packs && den->indigenous_spawner->pack == "Fixture_Pack"
            && den->indigenous_spawner->radius == Fixed::from_integer(80).value()
            && den->indigenous_spawner->chance == Fixed::from_ratio(1, 2).value()
            && den->indigenous_spawner->leash == Fixed::from_integer(150).value(),
        "WGT-103: a placed spawner reads its list and tags");
    const auto* plain = tables.find("Fixture_Plain_Den");
    expect(plain && plain->indigenous_spawner && plain->indigenous_spawner->units.empty() && plain->indigenous_spawner->quantity == 1
            && plain->indigenous_spawner->delay_seconds == Fixed::from_integer(5).value() && !plain->indigenous_spawner->packs
            && plain->indigenous_spawner->pack.empty() && plain->indigenous_spawner->radius == Fixed::from_integer(200).value()
            && plain->indigenous_spawner->chance == Fixed::from_integer(1).value()
            && plain->indigenous_spawner->leash == Fixed::from_integer(500).value(),
        "WGT-103: absent tags read the debug build's defaults");
    const auto* unplaced = tables.find("Fixture_Unplaced");
    expect(!unplaced || !unplaced->indigenous_spawner, "WGT-103: a type that is not placed reads no spawner");
    const auto placement = std::find_if(tables.land_companies.begin(), tables.land_companies.end(), [](const auto& company) {
        return company.direct_object && company.members.size() == 1 && company.members.front().type == "Land_Trooper";
    });
    expect(placement != tables.land_companies.end(), "WGT-104: a listed body gets its placement company");
    if (placement == tables.land_companies.end()) return;
    eawr::skirmish::LandContentInputs inputs;
    inputs.unverified_passability_bits = {{"Clear", 1}, {"Water", 4}};
    inputs.collision_class_order = {{"Infantry", 7}, {"Vehicle", 9}};
    inputs.contacts = {100, 5, Fixed{}, Fixed{}};
    const std::vector<std::string> none, offered{placement->id};
    const auto built = eawr::skirmish::build_land_bindings(tables, none, inputs, offered);
    expect(static_cast<bool>(built), built ? "the spawner content binds" : built.error().message.c_str());
    if (!built) return;
    const auto& rows = built.value().land.indigenous_spawners;
    const auto bound = std::find_if(built.value().land.companies.begin(), built.value().land.companies.end(),
        [&](const auto& row) { return row.company.id == placement->id; });
    using eawr::assets::object_type_crc;
    const auto* den_row = built.value().land.indigenous_spawner(object_type_crc("Fixture_Den"));
    const auto* plain_row = built.value().land.indigenous_spawner(object_type_crc("Fixture_Plain_Den"));
    expect(rows.size() == 2 && bound != built.value().land.companies.end() && den_row && plain_row
            && den_row->units == std::vector<eawr::sim::tactical::TypeId>{bound->type} && den_row->quantity == 7 && den_row->delay_frames == 75
            && den_row->packs && den_row->radius == Fixed::from_integer(80).value() && plain_row->units.empty()
            && plain_row->delay_frames == 150 && !plain_row->packs,
        "WGT-103: the session row names the bound placement company and the delay in frames");
}

void land_unique_ground_member() {
    using eawr::assets::object_type_crc;
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), combat_xml() + R"xml(
<UniqueUnit Name="Mounted_Body"><Variant_Of_Existing_Type>Shoot_Tank_Mod</Variant_Of_Existing_Type>
  <LandBehavior>HOVER_LOCOMOTOR, REVEAL, GARRISON_UNIT</LandBehavior>
  <Land_FOW_Reveal_Range>90</Land_FOW_Reveal_Range>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>SPRINT</Type>
    <Expiration_Seconds>8</Expiration_Seconds><Recharge_Seconds>40</Recharge_Seconds>
  </Unit_Ability></Unit_Abilities_Data>
</UniqueUnit>
<HeroUnit Name="Commander"><Is_Named_Hero>Yes</Is_Named_Hero><Max_Speed>9</Max_Speed>
  <MovementClass>Absent</MovementClass><Unique_Ground_Unit> mounted_BODY </Unique_Ground_Unit>
</HeroUnit>
<HeroCompany Name="Command"><Company_Units>Commander</Company_Units><Population_Value>3</Population_Value></HeroCompany>
<HeroUnit Name="Dangling"><Unique_Ground_Unit>Unknown</Unique_Ground_Unit></HeroUnit>
<HeroUnit Name="Loop"><Unique_Ground_Unit>Loop</Unique_Ground_Unit></HeroUnit>
<HeroUnit Name="Nested"><Unique_Ground_Unit>Commander</Unique_Ground_Unit></HeroUnit>
<HeroUnit Name="Building"><Unique_Ground_Unit>Shoot_Wall</Unique_Ground_Unit></HeroUnit>
<HeroUnit Name="Foot"><Unique_Ground_Unit>Shoot_Trooper</Unique_Ground_Unit></HeroUnit>
<HeroUnit Name="Passenger"><Variant_Of_Existing_Type>Commander</Variant_Of_Existing_Type>
  <Stay_In_Transport_During_Ground_Battle>Yes</Stay_In_Transport_During_Ground_Battle></HeroUnit>
<GroundVehicle Name="Cargo"><Variant_Of_Existing_Type>Shoot_Tank</Variant_Of_Existing_Type>
  <Stay_In_Transport_During_Ground_Battle>Yes</Stay_In_Transport_During_Ground_Battle></GroundVehicle>
<HeroUnit Name="Carried"><Unique_Ground_Unit>Cargo</Unique_Ground_Unit></HeroUnit>
<HeroUnit Name="Ambiguous"><Variant_Of_Existing_Type>Commander</Variant_Of_Existing_Type>
  <Land_Model_Name>test_frigate</Land_Model_Name></HeroUnit>
)xml");
    const std::array bad{"Dangling", "Loop", "Nested", "Building", "Foot", "Passenger", "Carried", "Ambiguous"};
    std::vector<std::string> requested{"Command"};
    for (const auto* name : bad) {
        requested.push_back(std::string(name) + "_Company");
        xml.insert(xml.rfind("</Objects>"), "<HeroCompany Name=\"" + requested.back()
            + "\"><Company_Units>Commander, " + name + "</Company_Units></HeroCompany>");
    }
    write_fixture(tree.root, xml);
    write(tree.root / "XML" / "MovementClassTypeDefs.xml",
        "<MovementClassType><ModHover>Clear</ModHover></MovementClassType>");
    const auto constants = tree.root / "XML" / "GameConstants.xml";
    respell_file(constants, "Object_Max_Speed_Multiplier_Space", "Object_Max_Speed_Multiplier_Land");
    respell_file(constants, "Object_Max_Health_Multiplier_Space", "Object_Max_Health_Multiplier_Land");
    const auto loaded = load_types(tree.root, BattleDomain::land, requested, {});
    if (!loaded.tables) return;
    const auto& tables = *loaded.tables;
    for (const auto* name : bad)
        expect(!company(tables, std::string(name) + "_Company") && has_row(tables.unresolved, name, "Unique_Ground_Unit"),
            std::string("LC-43: no partial company after invalid unique ground member ") + name);
    const auto* row = company(tables, "Command");
    const auto* body = tables.find("Mounted_Body");
    expect(row && row->members.size() == 1 && row->population_value == 3U && tables.find("Commander")
        && body && body->reveal && body->weapon && !body->named_hero, "LC-43: distinct hero and equipped body rows");
    if (!row || row->members.size() != 1 || !body) return;
    const auto& source = row->members.front();
    {
        // #10887: the console places transport-only members; one without a land model still drops its company.
        eawr::units::UnitTables mounted, paid, pads;
        eawr::units::UnitType carrier;
        carrier.id = "Test_Transport_Body";
        carrier.model_path = "test.alo";
        auto hidden = carrier;
        hidden.id = "Test_Modelless_Body";
        hidden.model_path.clear();
        mounted.units = {carrier, hidden};
        eawr::units::LandCompanyMember member;
        member.type = carrier.id;
        member.locomotor = "WALK_LOCOMOTOR";
        member.movement_class = "Infantry";
        member.stay_in_transport = true;
        eawr::units::LandCompany held;
        held.id = "Test_Transport_Team";
        held.members = {member};
        auto unseen = held;
        unseen.id = "Test_Modelless_Team";
        unseen.members.front().type = hidden.id;
        mounted.land_companies = {held, unseen};
        eawr::skirmish::admit_land_console_companies(mounted, {}, paid, pads, {});
        expect(mounted.land_companies.size() == 1 && mounted.land_companies.front().id == held.id
                && !mounted.land_companies.front().members.front().stay_in_transport,
            "a transport-only member with a land model is offered to the console and placed");
    }
    eawr::units::UnitTables console;
    console.domain = BattleDomain::land;
    eawr::skirmish::merge_land_console_types(console, tables);
    expect(console.find(source.type) && console.find(source.body_type()) && company(console, row->id),
        "the optional console load retains both the rider and the distinct model row");
    const auto plan = eawr::units::plan_land_company(*row);
    expect(source.type == "Commander" && source.named_hero && source.body_type() == "Mounted_Body"
        && source.movement_class == "ModHover" && source.locomotor == "HOVER_LOCOMOTOR"
        && source.max_speed == body->movement.max_speed && plan && plan->members.size() == 1
        && plan->members.front().type == body->id && !plan->forms_squads,
        "LC-43: the hero retains its identity and uses the effective variant's movement and layout");
    auto gates = eawr::skirmish::authored_land_content_inputs(tables);
    if (!gates) { expect(false, gates.error().message); return; }
    const auto bound = eawr::skirmish::build_land_bindings(tables, {}, gates.value(), requested);
    if (!bound) { expect(false, bound.error().message); return; }
    const auto& result = bound.value();
    const auto id = object_type_crc(body->id);
    const auto& models = result.land.flame_models;
    expect(std::binary_search(models.begin(), models.end(), id)
        && !std::binary_search(models.begin(), models.end(), object_type_crc("Commander")),
        "LR11-25: a mounted hero exposes the resolved body as a flame victim");
    const auto* life = result.durability.find(id);
    const auto* gun = result.combat.find(id);
    expect(result.land.companies.size() == 1 && result.land.companies.front().type == object_type_crc("Command")
        && result.land.companies.front().members.front().type == id
        && result.land.companies.front().members.front().hard_x == Fixed::from_integer(12).value()
        && life && life->max_hull == Fixed::from_integer(225).value() && gun && !gun->weapons.empty()
        && result.abilities.find(id) && !result.abilities.find(object_type_crc("Commander"))
        && std::any_of(result.land.garrisons.begin(), result.land.garrisons.end(),
            [&](const auto& entry) { return entry.type == id && entry.data.entrant; }),
        "LC-43: the optional company binds the body's footprint, hull, gun, ability and garrison role");
    {
        // LC-31: a building a pad offers has a unit row only; its type still blocks the ground.
        auto offered = tables;
        auto factory = *body;
        factory.id = "Raised_Factory";
        factory.land_obstacle = true;
        offered.units.push_back(factory);
        const auto later = eawr::skirmish::build_land_bindings(offered, {}, gates.value(), requested);
        const eawr::sim::tactical::TypeId type = object_type_crc("Raised_Factory");
        expect(later && later.value().land.obstacle_types == std::vector{type} && later.value().identity != result.identity
            && std::ranges::find(later.value().land.static_objects, type) == later.value().land.static_objects.end()
            && result.land.obstacle_types.empty() && eawr::units::content_identity(offered) != eawr::units::content_identity(tables),
            "LC-31: a building raised during the battle is an obstacle by its type");
        auto plain = offered;
        plain.units.back().land_obstacle = false;
        expect(eawr::units::content_identity(plain) != eawr::units::content_identity(offered),
            "LC-31: LAND_OBSTACLE is part of the content identity");
    }
    auto missing = tables;
    std::erase_if(missing.units, [&](const auto& unit) { return unit.id == body->id; });
    const std::array<std::string, 1> required{"Command"};
    expect(!eawr::skirmish::build_land_bindings(missing, required, gates.value()),
        "LC-43: a required company cannot bind a stripped body");
    auto model_less = tables;
    for (auto& unit : model_less.units) if (unit.id == body->id) unit.model_path.clear();
    expect(!eawr::skirmish::build_land_bindings(model_less, required, gates.value()),
        "LC-43: authored hard extents cannot replace an unavailable vehicle model");
    auto changed = tables;
    changed.land_companies.front().members.front().type = "Another_Commander";
    expect(eawr::units::content_identity(changed) != eawr::units::content_identity(tables),
        "LC-43: the retained hero participates in content identity");
}

// LDU-01 (#12282): a clash pair registers however its two heroes enter: both in the starting force, one of them only in a
// production menu, or one of them only in the console's load.
void land_duel_pairs() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), combat_xml());
    for (const std::string name : {"Duel_A", "Duel_B", "Duel_C", "Duel_Odd"}) {
        xml.insert(xml.rfind("</Objects>"), "<HeroUnit Name=\"" + name + R"xml("><Variant_Of_Existing_Type>Shoot_Tank</Variant_Of_Existing_Type>
  <Is_Named_Hero>Yes</Is_Named_Hero><Land_Model_Anim_Override_Name>)xml" + name + R"xml(.ALO</Land_Model_Anim_Override_Name></HeroUnit>
<HeroCompany Name=")xml" + name + "_Company\"><Company_Units>" + name + "</Company_Units></HeroCompany>\n<GroundStructure Name=\""
            + name + R"xml(_Yard"><Land_Model_Name>test_frigate</Land_Model_Name><Tactical_Health>200</Tactical_Health>
  <LandBehavior>CAPTURE_POINT</LandBehavior><Affiliation>Rebel</Affiliation>
  <Tactical_Buildable_Objects_Multiplayer>Rebel, )xml" + name + R"xml(_Company</Tactical_Buildable_Objects_Multiplayer></GroundStructure>
)xml");
        for (const std::string clip : {"strike_00", "strike_01", "fall_00", "fall_01"})
            write(tree.root / "Art/Models" / (name + "_" + clip + ".ala"),
                socket_clip(name == "Duel_Odd" ? 9 : clip.ends_with("1") ? 20 : 12, 0x41f00000U));
    }
    write_fixture(tree.root, xml);
    write(tree.root / "XML" / "FactionFiles.xml", "<Faction_Files><File>pad_factions.xml</File></Faction_Files>");
    write(tree.root / "XML" / "pad_factions.xml", "<Factions><Faction Name=\"Rebel\" /></Factions>");
    write(tree.root / "XML" / "MovementClassTypeDefs.xml", "<MovementClassType><ModHover>Clear</ModHover></MovementClassType>");
    const auto constants = tree.root / "XML" / "GameConstants.xml";
    respell_file(constants, "Object_Max_Speed_Multiplier_Space", "Object_Max_Speed_Multiplier_Land");
    respell_file(constants, "Object_Max_Health_Multiplier_Space", "Object_Max_Health_Multiplier_Land");
    std::string clashes = "<Hero_Clashes>";
    const auto clash = [&](const std::string& first, const std::string& second, const int range) {
        clashes += "<Hero_Clash><Clash_Type>Melee_Duel</Clash_Type><First_Hero_Type>" + first + "</First_Hero_Type><Second_Hero_Type>"
            + second + "</Second_Hero_Type><Clash_Range>" + std::to_string(range) + R"xml(</Clash_Range><Combat_Distance>7</Combat_Distance>
  <Damage_Amount>3</Damage_Amount><Damage_Percentage>0.25</Damage_Percentage>
  <First_Hero_Damage_Multiplier>1</First_Hero_Damage_Multiplier><Second_Hero_Damage_Multiplier>2</Second_Hero_Damage_Multiplier>
  <First_Hero_Win_Exchange_Chance>0.5</First_Hero_Win_Exchange_Chance><Second_Hero_Win_Exchange_Chance>0.5</Second_Hero_Win_Exchange_Chance>
  <First_Hero_Win_Anim_Type>Strike</First_Hero_Win_Anim_Type><Second_Hero_Lose_Anim_Type>Fall</Second_Hero_Lose_Anim_Type>
  <First_Hero_Lose_Anim_Type>Fall</First_Hero_Lose_Anim_Type><Second_Hero_Win_Anim_Type>Strike</Second_Hero_Win_Anim_Type>
</Hero_Clash>)xml";
    };
    clash("Duel_C", "duel_a", 40);
    clash("Duel_A", "Duel_B", 50);
    clash("Duel_B", "Duel_C", 60);
    clash("Duel_A", "Duel_Odd", 70); // clips of unequal length
    clash("Duel_A", "Absent", 80);
    write(tree.root / "XML" / "HeroClash.xml", clashes + "</Hero_Clashes>");

    const auto start = [&](std::vector<std::string> types) {
        for (auto& type : types) type += "_Company";
        return load_types(tree.root, BattleDomain::land, std::move(types), {}).tables;
    };
    const auto menu = [&](std::vector<std::string> types) {
        for (auto& type : types) type += "_Yard";
        return load_types(tree.root, BattleDomain::land, types, types).tables;
    };
    const auto refused = [](const eawr::units::UnitTables& tables) { return has_row(tables.unresolved, "Hero_Clash", "Melee_Duel", "Duel_A"); };
    const auto whole = start({"Duel_A", "Duel_B", "Duel_C", "Duel_Odd"});
    if (!whole) return;
    const auto& pairs = whole->land_duels;
    expect(pairs.size() == 3 && pairs[0].heroes == std::array<std::string, 2>{"Duel_C", "Duel_A"}
            && pairs[1].heroes == std::array<std::string, 2>{"Duel_A", "Duel_B"}
            && pairs[2].heroes == std::array<std::string, 2>{"Duel_B", "Duel_C"} && refused(*whole)
            && pairs[0].rule.exchanges[0].size() == 2 && pairs[0].rule.exchanges[1].size() == 2 && pairs[0].rule.exchanges[2].empty(),
        "LDU-01: one load registers every usable pair in database order and refuses unequal clips");
    if (pairs.size() != 3) return;

    for (const bool swapped : {false, true}) {
        const std::string first = swapped ? "Duel_B" : "Duel_A", second = swapped ? "Duel_A" : "Duel_B";
        const auto force = start({first});
        const auto offered = menu({second});
        if (!force || !offered) return;
        expect(force->find(first) && !force->find(second) && !offered->find(first) && offered->find(second)
                && force->land_duels.empty() && offered->land_duels.empty() && !refused(*force) && !refused(*offered),
            "LDU-01: neither load holds both heroes");
        const std::vector expected{pairs[1]};
        auto merged = *force;
        eawr::skirmish::merge_land_pad_types(merged, *offered);
        expect(merged.land_duels == expected, "LDU-01: a pair registers with " + second + " only in a production menu");
        auto console = *force;
        const auto placed = start({second});
        if (!placed) return;
        eawr::skirmish::merge_land_console_types(console, *placed);
        expect(console.land_duels == expected, "LDU-01: a pair registers with " + second + " only in the console's load");
        auto gates = eawr::skirmish::authored_land_content_inputs(merged);
        if (!gates) { expect(false, gates.error().message); return; }
        const auto bound = eawr::skirmish::build_land_bindings(merged, {}, gates.value(),
            std::vector<std::string>{"Duel_A_Company", "Duel_B_Company"});
        if (!bound) { expect(false, bound.error().message); return; }
        using eawr::assets::object_type_crc;
        const auto& rules = bound.value().land.duels;
        expect(rules.size() == 1 && rules.front().types[0] == object_type_crc("Duel_A")
                && rules.front().types[1] == object_type_crc("Duel_B") && rules.front().range == Fixed::from_integer(50).value()
                && bound.value().land.companies.size() == 2,
            "LDU-01: the battle content holds the pair and both heroes");
    }

    std::vector<std::string> order{"Duel_A", "Duel_B", "Duel_C", "Duel_Odd"};
    do {
        const auto force = start({order[0]});
        const auto offered = menu({order[1], order[2]});
        const auto placed = start({order[3]});
        if (!force || !offered || !placed) return;
        auto merged = *force;
        eawr::skirmish::merge_land_pad_types(merged, *offered);
        eawr::skirmish::merge_land_console_types(merged, *placed);
        expect(merged.land_duels == pairs && refused(merged),
            "LDU-01: the pairs do not depend on the order of entry: " + order[0] + ", " + order[1] + ", " + order[2] + ", " + order[3]);
        const auto once = merged;
        eawr::skirmish::merge_land_pad_types(merged, *offered);
        expect(merged.land_duels == once.land_duels && merged.unresolved == once.unresolved, "LDU-01: a repeated merge adds nothing");
    } while (std::next_permutation(order.begin(), order.end()));
}

// WLEN-57: exercise the two loads and the same optional bindings as a map start.
void land_starting_units() {
    TempTree tree;
    write_fixture(tree.root, R"xml(<Objects>
<SecondaryStructure Name="Factory_A">
  <Lua_Script>Release</Lua_Script><LandBehavior>CAPTURE_POINT, SPAWN_SQUADRON</LandBehavior>
  <Starting_Spawned_Units_Tech_0>Scout, 3</Starting_Spawned_Units_Tech_0>
  <Starting_Spawned_Units_Tech_0>Pair, 2</Starting_Spawned_Units_Tech_0>
  <Starting_Spawned_Units_Tech_0>scout, 1</Starting_Spawned_Units_Tech_0>
  <Starting_Spawned_Units_Tech_0>Other, 0</Starting_Spawned_Units_Tech_0>
  <Starting_Spawned_Units_Tech_0>Pair, -1</Starting_Spawned_Units_Tech_0>
  <Starting_Spawned_Units_Tech_0>Missing, 3</Starting_Spawned_Units_Tech_0>
  <Starting_Spawned_Units_Tech_0>Factory_B, 1</Starting_Spawned_Units_Tech_0>
  <Starting_Spawned_Units_Tech_0>Orbiter, 2</Starting_Spawned_Units_Tech_0>
</SecondaryStructure>
<SecondaryStructure Name="Factory_B"><Variant_Of_Existing_Type>Factory_A</Variant_Of_Existing_Type>
  <Starting_Spawned_Units_Tech_0>Skimmer, 4</Starting_Spawned_Units_Tech_0>
</SecondaryStructure>
<UniqueUnit Name="Scout">
  <LandBehavior>WALK_LOCOMOTOR, GARRISON_UNIT</LandBehavior><MovementClass>Walker</MovementClass>
  <Land_Model_Name>test_frigate</Land_Model_Name><UnitCollisionClass>Large Vehicle</UnitCollisionClass>
  <Tactical_Health>42</Tactical_Health><Armor_Type>Armor_Test</Armor_Type><Damage_Type>Damage_Turbolaser</Damage_Type>
  <Tactical_Build_Cost_Multiplayer>20</Tactical_Build_Cost_Multiplayer><Tactical_Build_Time_Seconds>3</Tactical_Build_Time_Seconds>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>SPRINT</Type><Expiration_Seconds>8</Expiration_Seconds>
    <Recharge_Seconds>40</Recharge_Seconds></Unit_Ability></Unit_Abilities_Data>
</UniqueUnit>
<GroundVehicle Name="Skimmer">
  <LandBehavior>HOVER_LOCOMOTOR</LandBehavior><MovementClass>Hover</MovementClass>
  <Land_Model_Name>test_frigate</Land_Model_Name><UnitCollisionClass>Vehicle</UnitCollisionClass>
</GroundVehicle>
<GroundCompany Name="Pair"><Company_Units>Skimmer, Skimmer</Company_Units></GroundCompany>
<GroundVehicle Name="Other"><Variant_Of_Existing_Type>Skimmer</Variant_Of_Existing_Type></GroundVehicle>
<GroundVehicle Name="EAWR_LAND_ROOT_Scout"><Variant_Of_Existing_Type>Skimmer</Variant_Of_Existing_Type></GroundVehicle>
<SecondaryStructure Name="Factory_C">
  <Lua_Script>Release</Lua_Script><LandBehavior>CAPTURE_POINT, SPAWN_SQUADRON</LandBehavior>
  <Starting_Spawned_Units_Tech_0>SYNTH_QLU1MOI5PTT3, 5</Starting_Spawned_Units_Tech_0>
</SecondaryStructure>
<GroundVehicle Name="SYNTH_QLU1MOI5PTT3"><Variant_Of_Existing_Type>Skimmer</Variant_Of_Existing_Type></GroundVehicle>
<GroundVehicle Name="EAWR_LAND_ROOT_SYNTH_OIVRHNPFF4K4"><Variant_Of_Existing_Type>Skimmer</Variant_Of_Existing_Type></GroundVehicle>
<SpaceUnit Name="Orbiter"><SpaceBehavior>SPACE_LOCOMOTOR</SpaceBehavior></SpaceUnit>
</Objects>)xml");
    write(tree.root / "XML" / "MovementClassTypeDefs.xml",
        "<MovementClassType><Walker>Clear</Walker><Hover>Clear</Hover></MovementClassType>");
    const auto constants = tree.root / "XML" / "GameConstants.xml";
    respell_file(constants, "Object_Max_Speed_Multiplier_Space", "Object_Max_Speed_Multiplier_Land");
    respell_file(constants, "Object_Max_Health_Multiplier_Space", "Object_Max_Health_Multiplier_Land");
    const auto base = load_types(tree.root, BattleDomain::land, {"Scout", "Factory_A", "Other", "EAWR_LAND_ROOT_Scout"}, {});
    const auto pads = load_types(tree.root, BattleDomain::land, {"Factory_A", "Factory_B"}, {"Factory_A", "Factory_B"});
    if (!base.tables || !pads.tables) return;
    expect(base.tables->land_companies.empty(), "an unplaced script or ordinary ground body adds no reward bindings");
    eawr::skirmish::LandStartInputs inputs;
    inputs.pad_tables = *pads.tables;
    auto merged = *base.tables;
    merged.land_static_objects = pads.tables->land_static_objects;
    eawr::skirmish::merge_land_pad_types(merged, inputs.pad_tables);
    const auto* source = merged.find("Factory_A");
    expect(source && source->lua_script == "Release" && source->spawner && source->spawner->starting.size() == 8
            && source->spawner->starting[0].squadron_index == 0 && source->spawner->starting[2].squadron_index == 0
            && source->spawner->starting[1].squadron_index == eawr::units::no_index,
        "a reused placement remaps direct references to the original body while a real company has no body index");
    const auto offered = eawr::skirmish::land_offered_companies(inputs, {});
    expect(offered.size() == 3 && merged.land_companies.size() == 3 && !merged.find("Missing") && !merged.find("Orbiter"),
        "only positive, resolved starting units and companies are offered once");
    auto gates = eawr::skirmish::authored_land_content_inputs(*base.tables);
    if (!gates) { expect(false, gates.error().message); return; }
    gates.value().content_errors = eawr::units::ContentErrors::strict;
    const auto omitted = eawr::skirmish::build_land_bindings(merged, {}, gates.value(), offered);
    expect(omitted && omitted.value().land.starting_garrisons.empty(), "a missing collision rank still refuses an optional release");
    eawr::skirmish::add_offered_collision_classes(gates.value(), inputs, offered);
    const auto bound = eawr::skirmish::build_land_bindings(merged, {}, gates.value(), offered);
    if (!bound) { expect(false, bound.error().message); return; }
    using eawr::assets::object_type_crc;
    const auto scout = object_type_crc("Scout"), skimmer = object_type_crc("Skimmer"), pair = object_type_crc("Pair");
    const auto a = object_type_crc("Factory_A"), b = object_type_crc("Factory_B");
    const auto& land = bound.value().land;
    const auto& rows = land.starting_garrisons;
    const auto direct_root = [&](const auto member) {
        for (const auto& binding : land.companies)
            if (binding.company.direct_object && binding.members.size() == 1 && binding.members.front().type == member)
                return binding.type;
        return eawr::sim::tactical::TypeId{};
    };
    const auto scout_root = direct_root(scout), skimmer_root = direct_root(skimmer);
    expect(scout_root && skimmer_root && scout_root != skimmer_root && scout_root != object_type_crc("EAWR_LAND_ROOT_Scout"),
        "distinct direct roots avoid an authored mod name loaded only with the faction");
    expect(rows.size() == 4 && rows[0].type == a && rows[0].company == scout_root && rows[0].count == 3
            && rows[1].type == a && rows[1].company == pair && rows[1].count == 2
            && rows[2].type == a && rows[2].company == scout_root && rows[2].count == 1
            && rows[3].type == b && rows[3].company == skimmer_root && rows[3].count == 4,
        "two placements keep their own positive entries in data order including repeated references");
    expect(land.companies.size() == 3 && gates.value().collision_class_order.size() == 2
            && durability_row(bound.value().durability, "Scout") && bound.value().abilities.profiles.size() == 1
            && bound.value().abilities.profiles.front().type_id == scout,
        "both offered collision classes bind and only the scout body has the ability");
    for (const auto type : {scout_root, static_cast<eawr::sim::tactical::TypeId>(scout)})
        expect(std::any_of(land.garrisons.begin(), land.garrisons.end(),
            [&](const auto& row) { return row.type == type && row.data.entrant; }),
            "the garrison service can look up the entrant by command root and by body");
    for (const auto& binding : land.companies) {
        if (binding.type == pair) {
            expect(!binding.company.direct_object && binding.members.size() == 2 && binding.members[0].type == skimmer
                    && binding.members[1].type == skimmer, "a real company retains all members");
        } else {
            expect(binding.company.direct_object && binding.type == object_type_crc(binding.company.id)
                    && binding.members.size() == 1 && binding.members.front().type != binding.type
                    && merged.find(binding.company.members.front().type)
                    && std::none_of(merged.units.begin(), merged.units.end(),
                        [&](const auto& unit) { return object_type_crc(unit.id) == binding.type; })
                    && !binding.company.production.build_cost_multiplayer && !binding.company.production.build_time_seconds,
                "a direct root resolves only as a company, with no unit slot or purchase data");
        }
    }
    auto changed = merged;
    for (auto& unit : changed.units) if (unit.id == "Factory_A" && unit.spawner && !unit.spawner->starting.empty())
        ++unit.spawner->starting.front().count;
    const auto updated = eawr::skirmish::build_land_bindings(changed, {}, gates.value(), offered);
    expect(updated && updated.value().identity != bound.value().identity, "the release count participates in land content identity");
    auto collision = merged;
    for (const auto& row : merged.land_companies)
        if (object_type_crc(row.id) == scout_root) collision.units.emplace_back().id = row.id;
    const auto refused = eawr::skirmish::build_land_bindings(collision, {}, gates.value(), offered);
    expect(refused && refused.value().land.starting_garrisons.size() == 2
            && refused.value().land.starting_garrisons.front().company == pair
            && refused.value().land.starting_garrisons.back().company == skimmer_root
            && std::none_of(refused.value().land.garrisons.begin(), refused.value().land.garrisons.end(),
                [&](const auto& row) { return row.type == scout_root; }),
        "a late unresolved unit collision suppresses only that optional root, including its garrison profile");
    const std::vector<std::string> selected{"Pair"};
    const auto rest = eawr::skirmish::land_offered_companies(inputs, selected);
    const auto shared = eawr::skirmish::build_land_bindings(merged, selected, gates.value(), rest);
    expect(rest.size() == 2 && shared && shared.value().land.companies.size() == 3
            && shared.value().land.starting_garrisons.size() == 4 && shared.value().land.starting_garrisons[1].company == pair,
        "a selected company is reused without a second offer or a lost starting entry");
    const auto reordered = load_types(tree.root, BattleDomain::land, {"Factory_C", "Factory_B", "Factory_A"},
        {"Factory_A", "Factory_B", "Factory_C"});
    if (!reordered.tables) return;
    for (const auto& original : pads.tables->land_companies)
        expect(company(*reordered.tables, original.id) != nullptr, "changing discovery order preserves each root key");
    // Equal-length colliding suffixes from the unit/obstacle CRC fixture retain their collision after a common prefix.
    const auto reserved = object_type_crc("EAWR_LAND_ROOT_SYNTH_OIVRHNPFF4K4");
    expect(reserved == object_type_crc("EAWR_LAND_ROOT_SYNTH_QLU1MOI5PTT3")
            && std::any_of(reordered.tables->land_companies.begin(), reordered.tables->land_companies.end(), [&](const auto& row) {
                return row.direct_object && row.members.size() == 1 && row.members.front().type == "SYNTH_QLU1MOI5PTT3"
                    && object_type_crc(row.id) != reserved;
            }), "a different mod name with the candidate CRC is reserved even outside both loads");
}

// A placed CAPTURE_POINT structure that omits the radius or the transition time (the stock Secondary_* structures) keeps the type
// constructor defaults of the debug build, 200 and 2, and still loads (it used to be refused as a missing required tag).
void land_static_capture_defaults() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), R"xml(
<Marker Name="Static_Capture_Bare"><Behavior>CAPTURE_POINT, LAND_OBSTACLE</Behavior></Marker>
<Marker Name="Static_Capture_Authored"><Behavior>CAPTURE_POINT, LAND_OBSTACLE</Behavior>
  <Capture_Point_Radius>150</Capture_Point_Radius><Capture_Point_Transition_Time_Seconds>7</Capture_Point_Transition_Time_Seconds>
  <LandBehavior>HIDE_WHEN_FOGGED, DUMMY_TOOLTIP</LandBehavior><Immune_To_Damage>Yes</Immune_To_Damage><Is_Valid_Target>No</Is_Valid_Target>
</Marker>
)xml");
    write_fixture(tree.root, xml);
    const auto loaded = load_types(tree.root, BattleDomain::land, {}, {"Static_Capture_Bare", "Static_Capture_Authored"});
    if (!loaded.tables) return;
    const eawr::units::LandStaticObject* bare = nullptr;
    const eawr::units::LandStaticObject* authored = nullptr;
    for (const auto& row : loaded.tables->land_static_objects) {
        if (row.id == "Static_Capture_Bare") bare = &row;
        if (row.id == "Static_Capture_Authored") authored = &row;
    }
    expect(bare && authored, "a capture-point static without a radius still loads");
    if (!bare || !authored) return;
    const auto number = [](const std::int64_t whole) { return Fixed::from_integer(whole).value(); };
    expect(bare->capture_point && bare->capture_radius == std::optional<Fixed>(number(200))
            && bare->capture_seconds == std::optional<Fixed>(number(2)),
        "a capture-point static without a radius or transition time keeps the type constructor defaults 200 and 2");
    expect(authored->capture_radius == std::optional<Fixed>(number(150)) && authored->capture_seconds == std::optional<Fixed>(number(7)),
        "an authored radius and transition time are read as authored");
    expect(authored->hide_when_fogged && authored->dummy_tooltip && authored->immune_to_damage && !authored->valid_target,
        "land static behavior and combat flags are read from the effective type");
    expect(!bare->hide_when_fogged && !bare->dummy_tooltip && !bare->immune_to_damage && bare->valid_target,
        "land static flags retain their defaults when absent");
}

// LE-OCCUPY (WLPA-66): a placed pad's authored collision class and hard extents are read as data for any placed static; an
// unknown class name leaves the class absent (a mod may author any engine-fixed name, never a new one).
// LBS-01/02: BASE_SHIELD reads its radius, always-off and power switches with their type defaults; an always-off type and a
// type without the behaviour bind no shield row; the recovery wait is logical FPS x Base_Shield_Delay_Time. LBS-07/08:
// AFFECTED_BY_SHIELD reads the penetration particle and binds with the two factors of a crossing unit.
void land_base_shield_rows() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), combat_xml() + R"xml(
<SpecialStructure Name="Test_Generator"><Behavior>BASE_SHIELD</Behavior>
  <Land_Model_Name>test_frigate</Land_Model_Name><Tactical_Health>300</Tactical_Health><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <Base_Shield_Radius>740</Base_Shield_Radius><Shield_Requires_Base_Power>No</Shield_Requires_Base_Power>
</SpecialStructure>
<SpecialStructure Name="Test_Generator_Plain"><LandBehavior>BASE_SHIELD</LandBehavior>
  <Land_Model_Name>test_frigate</Land_Model_Name><Tactical_Health>300</Tactical_Health><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
</SpecialStructure>
<SpecialStructure Name="Test_Shield_Pad"><Behavior>BASE_SHIELD</Behavior>
  <Land_Model_Name>test_frigate</Land_Model_Name><Tactical_Health>300</Tactical_Health><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <Base_Shield_Radius>740</Base_Shield_Radius><Base_Shield_Always_Off>Yes</Base_Shield_Always_Off>
</SpecialStructure>
<SpecialStructure Name="Test_Crosser"><LandBehavior>AFFECTED_BY_SHIELD</LandBehavior>
  <Land_Model_Name>test_frigate</Land_Model_Name><Tactical_Health>300</Tactical_Health><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <Base_Shield_Penetration_Particle> Test_Spark </Base_Shield_Penetration_Particle>
</SpecialStructure>
)xml");
    write_fixture(tree.root, xml);
    write(tree.root / "XML" / "MovementClassTypeDefs.xml",
        "<MovementClassType><Infantry>Clear | ModSurface</Infantry><ModHover>Clear | Water</ModHover></MovementClassType>");
    const auto constants = tree.root / "XML" / "GameConstants.xml";
    respell_file(constants, "Object_Max_Speed_Multiplier_Space", "Object_Max_Speed_Multiplier_Land");
    respell_file(constants, "Object_Max_Health_Multiplier_Space", "Object_Max_Health_Multiplier_Land");
    respell_file(constants, "</GameConstants>", "<Base_Shield_Delay_Time>2.5</Base_Shield_Delay_Time>"
        "<Base_Shield_Speed_Modifier>0.75f</Base_Shield_Speed_Modifier><Base_Shield_Vulnerability_Modifier>1.5f</Base_Shield_Vulnerability_Modifier>"
        "</GameConstants>");
    const std::vector<std::string> companies{"Shoot_Infantry_Company"};
    const auto land = load_types(tree.root, BattleDomain::land, companies,
        {"Shoot_Wall", "Test_Generator", "Test_Generator_Plain", "Test_Shield_Pad", "Test_Crosser"});
    if (!land.tables) return;
    const auto& tables = *land.tables;
    const auto number = [](const std::int64_t whole) { return Fixed::from_integer(whole).value(); };
    const auto* generator = tables.find("Test_Generator");
    const auto* plain = tables.find("Test_Generator_Plain");
    const auto* pad = tables.find("Test_Shield_Pad");
    const auto* wall = tables.find("Shoot_Wall");
    expect(generator && plain && pad && wall, "LBS-01: the shield fixture types load");
    if (!generator || !plain || !pad || !wall) return;
    using Shield = eawr::units::UnitType::BaseShield;
    expect(generator->base_shield == std::optional<Shield>(Shield{number(740), false, false, {}}),
        "LBS-01: Behavior BASE_SHIELD reads the radius and the power switch");
    expect(plain->base_shield == std::optional<Shield>(Shield{Fixed{}, false, true, {}}),
        "LBS-01: LandBehavior BASE_SHIELD with nothing authored keeps radius 0, not always-off, needs power");
    expect(pad->base_shield && pad->base_shield->always_off && !wall->base_shield,
        "LBS-01: the always-off switch reads; a type without the behaviour has no shield");
    std::optional<Fixed> delay;
    for (const auto& row : tables.constants.scalars) if (row.tag == "Base_Shield_Delay_Time") delay = row.value;
    expect(delay == Fixed::from_decimal("2.5").value(), "LBS-02: a land load reads the shield recovery wait");
    const auto* crosser = tables.find("Test_Crosser");
    expect(crosser && crosser->affected_by_shield && crosser->base_shield_penetration_particle == "Test_Spark"
            && !generator->affected_by_shield && generator->base_shield_penetration_particle.empty(),
        "LBS-07/09: LandBehavior AFFECTED_BY_SHIELD reads the penetration particle; a type without it has neither");

    eawr::skirmish::LandContentInputs inputs;
    inputs.unverified_passability_bits = {{"Clear", 1}, {"ModSurface", 8}, {"Water", 4}};
    inputs.collision_class_order = {{"Infantry", 7}, {"Vehicle", 9}};
    inputs.contacts = {100, 5, Fixed{}, Fixed{}};
    const auto built = eawr::skirmish::build_land_bindings(tables, companies, inputs);
    expect(static_cast<bool>(built), "LBS-01: the shield fixture binds");
    if (!built) return;
    const auto& shields = built.value().land.base_shields;
    const auto has = [&](const std::string_view id) {
        return std::any_of(shields.begin(), shields.end(),
            [&](const auto& row) { return row.type == eawr::assets::object_type_crc(id); });
    };
    expect(shields.size() == 2 && has("Test_Generator") && has("Test_Generator_Plain") && !has("Test_Shield_Pad")
            && std::is_sorted(shields.begin(), shields.end(), [](const auto& a, const auto& b) { return a.type < b.type; })
            && std::none_of(shields.begin(), shields.end(), [](const auto& row) { return row.dome; }),
        "LBS-01/05: only types that can rise bind, in type order; a model without a shield mesh has no dome");
    const auto needs_power = [&](const std::string_view id) {
        const auto row = std::find_if(shields.begin(), shields.end(),
            [&](const auto& candidate) { return candidate.type == eawr::assets::object_type_crc(id); });
        return row != shields.end() && row->requires_power;
    };
    expect(!needs_power("Test_Generator") && needs_power("Test_Generator_Plain"),
        "LBS-03: the bound row carries Shield_Requires_Base_Power");
    expect(built.value().land.base_shield_delay_frames == Fixed::from_raw(75 * Fixed::scale),
        "LBS-02: 2.5 s is 75 logical frames");
    expect(built.value().land.shield_affected == std::vector<eawr::sim::tactical::TypeId>{eawr::assets::object_type_crc("Test_Crosser")}
            && built.value().land.base_shield_speed == Fixed::from_decimal("0.75").value()
            && built.value().land.base_shield_vulnerability == Fixed::from_decimal("1.5").value(),
        "LBS-07/08: the AFFECTED_BY_SHIELD types bind with the speed and vulnerability factors");
}

void land_static_pad_collision() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), R"xml(
<GroundBuildable Name="Pad_Hard"><Behavior>TACTICAL_BUILD_OBJECTS</Behavior>
  <UnitCollisionClass>Build Pad</UnitCollisionClass>
  <Custom_Hard_XExtent>10.0</Custom_Hard_XExtent><Custom_Hard_YExtent>6.0</Custom_Hard_YExtent></GroundBuildable>
<GroundBuildable Name="Pad_Soft"><Behavior>TACTICAL_BUILD_OBJECTS</Behavior><UnitCollisionClass>Infantry</UnitCollisionClass></GroundBuildable>
<GroundBuildable Name="Pad_Odd"><Behavior>TACTICAL_BUILD_OBJECTS</Behavior><UnitCollisionClass>Not A Class</UnitCollisionClass></GroundBuildable>
<GroundBuildable Name="Pad_Bare"><Behavior>TACTICAL_BUILD_OBJECTS</Behavior></GroundBuildable>
)xml");
    write_fixture(tree.root, xml);
    const auto loaded = load_types(tree.root, BattleDomain::land, {}, {"Pad_Hard", "Pad_Soft", "Pad_Odd", "Pad_Bare"});
    if (!loaded.tables) return;
    const auto find = [&](const std::string_view id) -> const eawr::units::LandStaticObject* {
        for (const auto& row : loaded.tables->land_static_objects) if (row.id == id) return &row;
        return nullptr;
    };
    const auto* hard = find("Pad_Hard");
    const auto* soft = find("Pad_Soft");
    const auto* odd = find("Pad_Odd");
    const auto* bare = find("Pad_Bare");
    expect(hard && soft && odd && bare, "LE-OCCUPY: the placed pads load");
    if (!hard || !soft || !odd || !bare) return;
    const auto number = [](const std::int64_t whole) { return Fixed::from_integer(whole).value(); };
    expect(hard->collision_class == std::optional(eawr::units::LandCollisionGroup::build_pad)
            && hard->fog.custom_hard_x == std::optional<Fixed>(number(10)) && hard->fog.custom_hard_y == std::optional<Fixed>(number(6)),
        "LE-OCCUPY: a pad reads its authored collision class and hard extents");
    expect(soft->collision_class == std::optional(eawr::units::LandCollisionGroup::infantry),
        "LE-OCCUPY: the authored class is read as authored, whatever it is");
    expect(!odd->collision_class && !bare->collision_class && !bare->fog.custom_hard_x && !bare->fog.custom_hard_y,
        "LE-OCCUPY: an unknown or absent class and absent extents stay absent");
}

// LR5-05/09/18 (#6219): the landing and takeoff clips are read by the same naming rule as the movement clips: an authored
// Land_Model_Anim_Override_Name replaces the model stem. The transport below has its clips only under the override stem.
std::string one_frame_clip() {
    const auto u32 = [](std::string& out, const std::uint32_t value) {
        for (unsigned shift = 0; shift < 32; shift += 8) out.push_back(static_cast<char>((value >> shift) & 0xffU));
    };
    const auto mini = [&](std::string& out, const std::uint8_t type, const std::uint32_t value) {
        out.push_back(static_cast<char>(type)); out.push_back(4); u32(out, value);
    };
    std::string info;
    mini(info, 1, 1); mini(info, 2, 0x41f00000U /* 30.0f */); mini(info, 3, 0);
    std::string root; u32(root, 0x1001); u32(root, static_cast<std::uint32_t>(info.size())); root += info;
    std::string out; u32(out, 0x1000); u32(out, static_cast<std::uint32_t>(root.size()) | 0x80000000U); out += root;
    return out;
}

void land_landing_clip_override() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), land_xml() + R"xml(
<GroundVehicle Name="Tall_Walker"><Variant_Of_Existing_Type>Land_Walker</Variant_Of_Existing_Type>
  <Land_Model_Name>test_frigate</Land_Model_Name><Scale_Factor>2</Scale_Factor></GroundVehicle>
<GroundVehicle Name="Ovr_Transport"><Landing_Transport_Variant>Ovr_Lander</Landing_Transport_Variant></GroundVehicle>
<GroundVehicle Name="Ovr_Lander"><Hover_Offset>7</Hover_Offset><Layer_Z_Adjust>-3</Layer_Z_Adjust><Land_Model_Name>test_frigate</Land_Model_Name>
  <Land_Model_Anim_Override_Name>Ovr_Stem.ALO</Land_Model_Anim_Override_Name><Is_Valid_Target>Yes</Is_Valid_Target></GroundVehicle>
<GroundVehicle Name="Plain_Transport"><Hover_Offset>7</Hover_Offset><Layer_Z_Adjust>-3</Layer_Z_Adjust>
  <Use_Transported_Object_Bounds_For_Landing_Z>No</Use_Transported_Object_Bounds_For_Landing_Z><Land_Model_Name>test_frigate</Land_Model_Name><Is_Valid_Target>No</Is_Valid_Target></GroundVehicle>
<GroundCompany Name="Ovr_Company"><Company_Transport_Unit>Ovr_Transport</Company_Transport_Unit><Company_Units>Tall_Walker</Company_Units></GroundCompany>
<GroundCompany Name="Plain_Company"><Company_Transport_Unit>Plain_Transport</Company_Transport_Unit><Company_Units>Tall_Walker</Company_Units></GroundCompany>
)xml");
    write_fixture(tree.root, xml);
    write(tree.root / "Art" / "Models" / "Ovr_Stem_Land_00.ala", one_frame_clip());
    write(tree.root / "Art" / "Models" / "Ovr_Stem_Takeoff_00.ala", one_frame_clip());
    const auto loaded = load_types(tree.root, BattleDomain::land, {"Ovr_Company", "Plain_Company"}, {});
    expect(loaded.tables.has_value(), "LR5-05: landing variant fixture loads");
    if (!loaded.tables) return;
    const auto* overridden = company(*loaded.tables, "Ovr_Company");
    const auto* plain = company(*loaded.tables, "Plain_Company");
    expect(overridden && plain && overridden->landing.present && plain->landing.present, "LR5-05: both landing companies load their transport");
    if (!overridden || !plain) return;
    expect(overridden->landing.hover_offset == Fixed::from_integer(45).value()
            && plain->landing.hover_offset == Fixed::from_integer(4).value(),
        "LR5-03, LZ-01: apply layer adjustment after scaled cargo height or just hover when disabled");
    expect(overridden->landing.landing_clip_frames == 1 && overridden->landing.takeoff_clip_frames == 1
            && overridden->landing.landing_clip_fps.raw() > 0 && overridden->landing.takeoff_clip_fps.raw() > 0
            && overridden->landing.valid_target,
        "LR5-09/18: an override-only asset supplies the landing and takeoff clips (the override stem replaces the model stem)");
    expect(!plain->landing.valid_target && plain->landing.landing_clip_frames == 0 && plain->landing.takeoff_clip_frames == 0,
        "LR5-05: without the override the model stem names no clip and the phases are skipped");
    expect(loaded.tables->land_landing_targets.empty(), "LC-51: clips and a true flag alone never supply a target");
}

void land_protected_landing_targets() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    std::string objects = combat_xml() + R"xml(
<GroundVehicle Name="Lander">
  <Land_Model_Name>test_frigate</Land_Model_Name><Land_Model_Anim_Override_Name>Flight</Land_Model_Anim_Override_Name>
  <LandBehavior>HIDE_WHEN_FOGGED, SHIELDED</LandBehavior><Multisample_FOW_Check>Yes</Multisample_FOW_Check>
  <Custom_Hard_XExtent>7</Custom_Hard_XExtent><Custom_Hard_YExtent_Offset>3</Custom_Hard_YExtent_Offset>
  <Scale_Factor>2</Scale_Factor><Tactical_Health>40</Tactical_Health><Armor_Type>Armor_Air</Armor_Type>
  <Shield_Points>11</Shield_Points><Shield_Refresh_Rate>2</Shield_Refresh_Rate>
  <CategoryMask>Transport</CategoryMask><Property_Flags>NotOpportunityTarget</Property_Flags>
  <Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living><Ranged_Target_Z_Adjust>5</Ranged_Target_Z_Adjust>
  <Mouse_Collide_Override_Sphere_Radius>8</Mouse_Collide_Override_Sphere_Radius>
  <Projectile_Types>Shoot_Proj_Rocket</Projectile_Types><Targeting_Priority_Set>Unused</Targeting_Priority_Set>
</GroundVehicle>
<TransportUnit Name="DualModel">
  <Land_Model_Name>test_frigate</Land_Model_Name><Space_Model_Name>test_station</Space_Model_Name>
  <Land_Model_Anim_Override_Name>Flight</Land_Model_Anim_Override_Name><LandBehavior>HIDE_WHEN_FOGGED</LandBehavior>
  <Tactical_Health>40</Tactical_Health><Armor_Type>Armor_Air</Armor_Type><CategoryMask>Transport</CategoryMask>
  <Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living><Is_Valid_Target>Yes</Is_Valid_Target>
  <HardPoints>UnusedMount</HardPoints><Projectile_Types>Shoot_Proj_Rocket</Projectile_Types>
</TransportUnit>
<TransportUnit Name="DualDisabled"><Variant_Of_Existing_Type>DualModel</Variant_Of_Existing_Type>
  <Is_Valid_Target>No</Is_Valid_Target></TransportUnit>
<GroundVehicle Name="Enabled"><Variant_Of_Existing_Type>Lander</Variant_Of_Existing_Type>
  <Is_Valid_Target>Yes</Is_Valid_Target><Tactical_Health>80</Tactical_Health><Immune_To_Damage>Yes</Immune_To_Damage></GroundVehicle>
<GroundVehicle Name="Inherited"><Variant_Of_Existing_Type>Enabled</Variant_Of_Existing_Type></GroundVehicle>
<GroundVehicle Name="Disabled"><Variant_Of_Existing_Type>Enabled</Variant_Of_Existing_Type><Is_Valid_Target>No</Is_Valid_Target></GroundVehicle>
<GroundVehicle Name="StockLike"><Variant_Of_Existing_Type>Disabled</Variant_Of_Existing_Type></GroundVehicle>
<GroundVehicle Name="Carrier"><Is_Valid_Target>No</Is_Valid_Target><Landing_Transport_Variant>Enabled</Landing_Transport_Variant></GroundVehicle>
<GroundVehicle Name="Veto"><Variant_Of_Existing_Type>Enabled</Variant_Of_Existing_Type>
  <Landing_Transport_Variant>Disabled</Landing_Transport_Variant></GroundVehicle>
<GroundVehicle Name="Fallback"><Variant_Of_Existing_Type>Lander</Variant_Of_Existing_Type>
  <Landing_Transport_Variant>Missing</Landing_Transport_Variant></GroundVehicle>
<GroundVehicle Name="NoArmor"><Land_Model_Name>test_frigate</Land_Model_Name>
  <Land_Model_Anim_Override_Name>Flight</Land_Model_Anim_Override_Name><LandBehavior>HIDE_WHEN_FOGGED</LandBehavior>
  <Tactical_Health>40</Tactical_Health><CategoryMask>Transport</CategoryMask>
  <Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living></GroundVehicle>
)xml";
    const auto variant = [&](const std::string& id, const std::string& override_tags) {
        objects += "<GroundVehicle Name=\"" + id + "\"><Variant_Of_Existing_Type>Lander</Variant_Of_Existing_Type>"
            + override_tags + "</GroundVehicle>";
    };
    variant("NoHull", "<Tactical_Health>0</Tactical_Health>");
    variant("NoContact", "<Collidable_By_Projectile_Living>No</Collidable_By_Projectile_Living>");
    variant("NoBox", "<Land_Model_Name>test_station</Land_Model_Name>");
    variant("NoMask", "<CategoryMask>Transport | Unknown</CategoryMask>");
    variant("NoFog", "<LandBehavior>REVEAL</LandBehavior>");
    variant("NoClip", "<Land_Model_Anim_Override_Name>Absent</Land_Model_Anim_Override_Name>");
    variant("BadFlag", "<Is_Valid_Target>Invalid</Is_Valid_Target>");
    variant("NoVolume", "<Scale_Factor>0</Scale_Factor>");
    variant("PickOnly", "<LandBehavior>HIDE_WHEN_FOGGED, SELECTABLE</LandBehavior><Is_Valid_Target>No</Is_Valid_Target>");
    variant("PickNoContact", "<LandBehavior>HIDE_WHEN_FOGGED, DUMMY_TOOLTIP</LandBehavior>"
        "<Collidable_By_Projectile_Living>No</Collidable_By_Projectile_Living>");
    std::vector<std::string> companies;
    for (const std::string id : {"Carrier", "Enabled", "Inherited", "Lander", "Fallback", "DualModel", "DualDisabled", "Veto", "StockLike",
            "NoHull", "NoContact", "NoBox", "NoMask", "NoFog", "NoClip", "BadFlag", "NoArmor", "NoVolume",
            "PickOnly", "PickNoContact"}) {
        companies.push_back(id + "_Company");
        objects += "<GroundCompany Name=\"" + companies.back() + "\"><Company_Transport_Unit>" + id
            + "</Company_Transport_Unit><Company_Units>Shoot_Tank</Company_Units></GroundCompany>";
    }
    xml.insert(xml.rfind("</Objects>"), objects);
    write_fixture(tree.root, xml);
    write(tree.root / "Art" / "Models" / "Flight_Land_00.ala", one_frame_clip());
    write(tree.root / "Art" / "Models" / "Flight_Takeoff_00.ala", one_frame_clip());
    write(tree.root / "XML" / "MovementClassTypeDefs.xml", "<MovementClassType><ModHover>Clear</ModHover></MovementClassType>");
    const auto constants = tree.root / "XML" / "GameConstants.xml";
    respell_file(constants, "Object_Max_Speed_Multiplier_Space", "Object_Max_Speed_Multiplier_Land");
    respell_file(constants, "Object_Max_Health_Multiplier_Space", "Object_Max_Health_Multiplier_Land");
    const auto loaded = load_types(tree.root, BattleDomain::land, companies, {});
    if (!loaded.tables) return;
    const auto& tables = *loaded.tables;
    expect(tables.land_landing_targets.size() == 6 && !tables.find("Enabled") && !tables.find("Lander") && !tables.find("DualModel")
        && std::all_of(tables.land_landing_targets.begin(), tables.land_landing_targets.end(),
            [](const auto& row) { return !row.weapon && row.hardpoints.empty(); })
        && std::none_of(tables.projectiles.begin(), tables.projectiles.end(), [](const auto& row) { return row.id == "Shoot_Proj_Rocket"; }),
        "LC-51: each candidate decodes once before scale validation, outside ordinary unit and projectile admission");
    eawr::skirmish::LandContentInputs inputs;
    inputs.unverified_passability_bits = {{"Clear", 1}};
    inputs.collision_class_order = {{"Vehicle", 9}};
    const auto built = eawr::skirmish::build_land_bindings(tables, companies, inputs);
    expect(built && built.value().land.companies.size() == companies.size(), "LC-51: unsupported targets still land");
    if (!built || built.value().land.companies.size() != companies.size()) return;
    const auto& bound = built.value();
    const auto& rows = bound.land.companies;
    const auto& target = rows[0].protected_landing_target;
    const auto& contact = rows[0].company.landing.contact;
    const auto number = [](const std::int64_t whole) { return Fixed::from_integer(whole).value(); };
    const auto type = eawr::assets::object_type_crc("Enabled");
    expect(target && target == rows[1].protected_landing_target && target->combat.type_id == type
        && target->max_hull == number(120) && target->armor_type == "Armor_Air" && target->max_shields == number(11)
        && target->shield_refresh == number(2) && contact.type_immune_to_damage,
        "LC-51: chosen variant shares the scaled land hull, effective shields and type immunity");
    expect(target && target->combat.valid_target && target->combat.living_projectile_collision
        && target->combat.collision && target->combat.collision->max.z == number(48) && !target->combat.meshes.empty()
        && target->combat.ranged_target_z_adjust == number(5) && target->combat.category_bits == 4 && target->property_bits == 2
        && target->combat.weapons.empty() && contact.mouse_sensitive && !contact.selectable
        && contact.mouse_collide_sphere_radius == number(8) && target->fog.hide_when_fogged && !target->fog.reveals
        && target->fog.multisample && target->fog.half_extents.x == number(14) && target->fog.box_offset.y == number(6),
        "LC-51: real geometry, pick flags, masks and visibility inputs survive without arming the transport");
    const auto priority = bound.combat.find_priority_set("Frigate");
    expect(target && priority && *priority == 0 && *priority < target->priorities.size() && !target->priorities[*priority]
        && !bound.combat.find(type) && !bound.durability.find(type), "LC-51: shooter exclusion survives outside active tables");
    expect(rows[2].protected_landing_target && rows[2].protected_landing_target->max_hull == number(120)
        && rows[3].protected_landing_target && rows[3].protected_landing_target->max_hull == number(60)
        && !rows[3].company.landing.contact.type_immune_to_damage
        && rows[4].protected_landing_target && rows[4].company.landing.type == "Fallback",
        "LC-51: inherited true, omitted true and unresolved variant fallback use the effective body");
    const auto& dual = rows[5].protected_landing_target;
    expect(dual && dual->combat.type_id == eawr::assets::object_type_crc("DualModel") && dual->max_hull == number(60)
        && dual->combat.weapons.empty() && !rows[6].company.landing.valid_target
        && rows[6].company.landing.contact.living_projectile_collision,
        "LC-51: a transport with both models uses its land body and respects an explicit target veto");
    for (std::size_t i = 6; i < rows.size(); ++i)
        expect(!rows[i].protected_landing_target, "LC-51: excluded transport " + rows[i].company.id);
    const auto& veto = rows[7].company.landing;
    const auto& pick = rows[rows.size() - 2].company.landing;
    const auto& tooltip = rows.back().company.landing;
    expect(!veto.valid_target && veto.contact.living_projectile_collision && !veto.contact.mouse_sensitive
        && !pick.valid_target && pick.contact.living_projectile_collision && pick.contact.selectable && pick.contact.mouse_sensitive
        && tooltip.valid_target && !tooltip.contact.living_projectile_collision && tooltip.contact.mouse_sensitive,
        "LC-51: living collision, independent mouse behaviours and hostile assignment remain separate");

    auto merged = tables;
    merged.land_companies.clear();
    merged.land_landing_targets.clear();
    eawr::skirmish::merge_land_pad_types(merged, tables);
    const std::array offered{companies.front()};
    const auto menu = eawr::skirmish::build_land_bindings(merged, {}, inputs, offered);
    expect(menu && menu.value().land.companies.size() == 1 && menu.value().land.companies.front().protected_landing_target,
        "LC-51: a factory-only company keeps its effective transport");
    merged.land_landing_targets.clear();
    for (auto& company_row : merged.land_companies) company_row.landing.contact = {};
    const auto without = eawr::skirmish::build_land_bindings(merged, companies, inputs);
    expect(without && without.value().identity == bound.identity && without.value().combat == bound.combat
        && eawr::units::content_identity(merged) == eawr::units::content_identity(tables),
        "LC-51: unconsumed profiles leave ordinary combat and content identity unchanged");

    const auto both = load_types(tree.root, BattleDomain::land, {"Enabled", "Carrier_Company"}, {});
    expect(both.tables && both.tables->find("Enabled") && both.tables->find("Enabled")->weapon
        && both.tables->land_landing_targets.size() == 1 && !both.tables->land_landing_targets.front().weapon,
        "LC-51: an independently loaded body of the same type keeps its own weapon");
}

void land_capture_influence() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), R"xml(
<GroundInfantry Name="Capture_Enabled"><LandBehavior>LAND_TEAM_INFANTRY_LOCOMOTOR</LandBehavior></GroundInfantry>
<GroundInfantry Name="Capture_Disabled"><LandBehavior>LAND_TEAM_INFANTRY_LOCOMOTOR</LandBehavior><Influences_Capture_Point>No</Influences_Capture_Point></GroundInfantry>
<GroundCompany Name="Capture_Direct"><MovementClass>Infantry</MovementClass><Influences_Capture_Point>No</Influences_Capture_Point></GroundCompany>
<SpecialStructure Name="Parked_Host"><LandBehavior>GARRISON_VEHICLE</LandBehavior></SpecialStructure>
)xml");
    write_fixture(tree.root, xml);
    const auto loaded = load_types(tree.root, BattleDomain::land, {"Capture_Enabled", "Capture_Disabled", "Capture_Direct"}, {});
    if (!loaded.tables) return;
    const auto find = [&](const std::string_view id) -> const eawr::units::UnitType* {
        for (const auto& unit : loaded.tables->units) if (unit.id == id) return &unit;
        return nullptr;
    };
    const auto* enabled = find("Capture_Enabled");
    const auto* disabled = find("Capture_Disabled");
    expect(enabled && disabled && enabled->influences_capture && !disabled->influences_capture,
        "LC-53: land bodies read the capture flag and retain its true default");
    const auto direct = std::find_if(loaded.tables->land_static_objects.begin(), loaded.tables->land_static_objects.end(),
        [](const auto& row) { return row.id == "Capture_Direct"; });
    expect(direct != loaded.tables->land_static_objects.end() && !direct->influences_capture,
        "LC-53: a direct company retains the flag of its physical object");
    const auto parked = load_types(tree.root, BattleDomain::land, {}, {"Parked_Host"});
    expect(parked.tables && parked.tables->land_static_objects.size() == 1
        && parked.tables->land_static_objects.front().garrison.host
        && !parked.tables->land_static_objects.front().garrison.structure,
        "LC-53: static placement does not promote a vehicle host to a garrison structure");
}

// #13249: a mod authors an empty starting list for every faction. The land start then loads the shared rows and no type,
// not the pinned space fleet that an empty selection otherwise means.
void land_start_without_companies() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), combat_xml());
    write_fixture(tree.root, xml);
    write(tree.root / "XML" / "MovementClassTypeDefs.xml",
        "<MovementClassType><Infantry>Clear</Infantry><ModHover>Clear | Water</ModHover></MovementClassType>");
    respell_file(tree.root / "XML" / "GameConstants.xml", "Object_Max_Speed_Multiplier_Space", "Object_Max_Speed_Multiplier_Land");
    const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
    const auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "an empty land start: the fixture mounts");
    if (!mounted) return;
    const auto catalog = eawr::data::load_catalog(mounted.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(catalog), "an empty land start: the catalog loads");
    if (!catalog) return;
    const auto assets = models(-40.0F);
    eawr::units::LoadInput load;
    load.domain = BattleDomain::land; load.catalog = &catalog.value().catalog; load.filesystem = &mounted.value();
    load.model = [&](const std::string_view path) -> const eawr::assets::Model* {
        const auto found = assets.find(std::string(path));
        return found == assets.end() ? nullptr : &found->second;
    };
    eawr::skirmish::LandStartInputs inputs;
    for (const auto* name : {"Rebel", "Empire"}) {
        eawr::skirmish::LandFactionStart row;
        row.faction = name;
        inputs.factions.push_back(std::move(row));
    }
    const auto none = eawr::skirmish::load_land_start_tables(inputs, load);
    expect(none && none.value().domain == BattleDomain::land && load.types.empty(), "an empty land start loads its tables");
    if (!none) return;
    expect(none.value().land_companies.empty() && none.value().units.empty() && none.value().obstacles.empty(),
        "an empty land start selects no company, unit or obstacle");
    expect(none.value().land_movement_classes.size() == 2 && eawr::skirmish::land_speed_multiplier(none.value()),
        "an empty land start still has the movement classes and the land speed scale");
    expect(eawr::skirmish::authored_land_content_inputs(none.value()).has_value(), "an empty land start has its content gates");
    inputs.factions.back().forces = {"Shoot_Armor_Company"};
    const auto one = eawr::skirmish::load_land_start_tables(inputs, load);
    expect(one && company(one.value(), "Shoot_Armor_Company") && one.value().find("Shoot_Tank"),
        "one faction's company loads with its member");
}

void land_companies() {
    land_clearance_rows();
    land_start_without_companies();
    {
        eawr::units::UnitType briber, target;
        target.tactical_bribe_cost = Fixed::from_integer(400).value();
        briber.bribe_corrupted_modifier = Fixed::from_decimal("0.75").value();
        briber.bribe_uncorrupted_modifier = Fixed::from_decimal("1.25").value();
        expect(eawr::units::tactical_bribe_cost(briber, target, true).value() == Fixed::from_integer(300).value(),
            "WGCH-205: corrupted bribe applies the authored 0.75 modifier");
        expect(eawr::units::tactical_bribe_cost(briber, target, false).value() == Fixed::from_integer(500).value()
            && eawr::units::tactical_bribe_cost(briber, target).value() == Fixed::from_integer(400).value(),
            "WGCH-205: uncorrupted pair and no-parent branch stay distinct");
        for (const auto raw : {-Fixed::scale, std::int64_t{0}, Fixed::scale}) {
            target.tactical_bribe_cost = Fixed::from_raw(raw);
            expect(eawr::units::tactical_bribe_cost(briber, target, true).value() == Fixed{},
                "WGCH-205: target bribe cost must exceed one");
        }
        target.tactical_bribe_cost.reset();
        expect(eawr::units::tactical_bribe_cost(briber, target, true).value() == Fixed{}, "missing target price is not bribable");
        target.tactical_bribe_cost = Fixed::from_integer(400).value();
        briber.bribe_corrupted_modifier.reset();
        expect(eawr::units::tactical_bribe_cost(briber, target, true).value() == *target.tactical_bribe_cost,
            "missing briber modifier is neutral");
        briber.bribe_corrupted_modifier = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
        expect(!eawr::units::tactical_bribe_cost(briber, target, true), "bribe-cost overflow refuses without wrapping");
    }
    using eawr::units::plan_land_company;
    {
        eawr::units::LandGarrisonData host, entrant;
        host.categories = {"Infantry", "Vehicle"}; entrant.categories = {"vehicle"};
        expect(eawr::units::land_garrison_compatible(host, entrant), "G-02: category comparison ignores case");
        entrant.categories = {"Air"};
        expect(!eawr::units::land_garrison_compatible(host, entrant), "G-02: disjoint categories are refused");
        entrant.categories.clear();
        expect(eawr::units::land_garrison_compatible(host, entrant), "G-02: an empty mask is unrestricted");
        const std::array<std::uint32_t, 2> used{2, 2};
        expect(eawr::units::land_garrison_has_capacity(5, used, 1)
            && !eawr::units::land_garrison_has_capacity(5, used, 2), "G-03: capacity charges occupant values");
    }
    TempTree tree;
    const auto base_xml = units_xml("3600", "Unit_Select_Test");
    auto with_land = base_xml;
    with_land.insert(with_land.rfind("</Objects>"), land_xml() + class_xml());
    write_fixture(tree.root, with_land);
    write(tree.root / "XML" / "MovementClassTypeDefs.xml",
        "<MovementClassType><Infantry>Clear | ModSurface</Infantry><ModHover>Clear | Water</ModHover></MovementClassType>");
    // LCGA-01: a mod-style structure uses either spelling and resolved authored order.
    struct AliasCase { std::string_view fields; std::string_view expected; };
    for (const auto& test : std::array<AliasCase, 7>{{
        {"<Garrison_Category>Infantry</Garrison_Category>", "Infantry"},
        // Minimal category authoring observed in an installed space-structure mod sample.
        {"<Space_Or_Garrison_Category>Capital</Space_Or_Garrison_Category>", "Capital"},
        {"<Space_Or_Garrison_Category>Vehicle</Space_Or_Garrison_Category>", "Vehicle"},
        {"<Garrison_Category>Infantry</Garrison_Category><Space_Or_Garrison_Category>Vehicle</Space_Or_Garrison_Category>", "Vehicle"},
        {"<Space_Or_Garrison_Category>Vehicle</Space_Or_Garrison_Category><Garrison_Category>Infantry</Garrison_Category>", "Infantry"},
        {"<Space_Or_Garrison_Category>Vehicle</Space_Or_Garrison_Category><Garrison_Category>TBD</Garrison_Category>", "Vehicle"},
        {"<Variant_Of_Existing_Type>Mod_Static</Variant_Of_Existing_Type><Space_Or_Garrison_Category>Vehicle</Space_Or_Garrison_Category>", "Vehicle"},
    }}) {
        auto xml = with_land;
        xml.insert(xml.rfind("</Objects>"), "<SpecialStructure Name=\"Mod_Alias_Host\"><LandBehavior>GARRISON_STRUCTURE</LandBehavior>"
            + std::string(test.fields) + "</SpecialStructure>");
        write_fixture(tree.root, xml);
        const auto loaded = load_types(tree.root, BattleDomain::land, {}, {"Mod_Alias_Host"});
        expect(loaded.tables && loaded.tables->land_static_objects.size() == 1,
            "LCGA-01: mod alias host loads");
        if (loaded.tables && loaded.tables->land_static_objects.size() == 1)
            expect(loaded.tables->land_static_objects.front().garrison.categories == std::vector<std::string>{std::string(test.expected)},
                "LCGA-01: both spellings share scalar order, placeholders and variant precedence");
    }
    {
        auto xml = with_land;
        xml.insert(xml.rfind("</Objects>"), R"(<Props_Generic Name="Mod_Default_Scale">
            <LandBehavior>LAND_OBSTACLE</LandBehavior><Land_Model_Name>test_frigate</Land_Model_Name>
            </Props_Generic>)");
        write_fixture(tree.root, xml);
        const auto loaded = load_types(tree.root, BattleDomain::land, {}, {"Mod_Default_Scale"});
        expect(loaded.tables && loaded.tables->land_static_objects.size() == 1, "LSL-02: unscaled obstacle loads");
        if (loaded.tables && loaded.tables->land_static_objects.size() == 1) {
            const auto& object = loaded.tables->land_static_objects.front();
            eawr::skirmish::LandStaticGate gate; gate.type = object.id; gate.primary_passability = 2;
            const auto bound = eawr::skirmish::build_land_static_binding(*loaded.tables, object, gate, {});
            const auto n = [](std::int64_t value) { return Fixed::from_integer(value).value(); };
            expect(!object.scale_factor && bound && bound.value().scale_factor == n(1)
                && bound.value().width == n(10) && bound.value().height == n(6)
                && bound.value().x_offset == n(-5) && bound.value().y_offset == n(-3)
                && bound.value().z_extent == n(7) && !bound.value().collision_meshes.empty(),
                "LSL-02: an omitted scale leaves the loaded model at unit scale with exchanged XY bounds");
        }
    }
    write_fixture(tree.root, with_land);
    const auto land = load_types(tree.root, BattleDomain::land, land_types);
    if (!land.tables) return;
    const auto& tables = *land.tables;
    const auto loaded_briber = std::find_if(tables.units.begin(), tables.units.end(), [](const auto& row) { return row.id == "Land_Hero"; });
    const auto loaded_target = std::find_if(tables.units.begin(), tables.units.end(), [](const auto& row) { return row.id == "Land_Walker"; });
    expect(loaded_briber != tables.units.end() && loaded_target != tables.units.end()
        && eawr::units::tactical_bribe_cost(*loaded_briber, *loaded_target, true).value() == Fixed::from_integer(300).value(),
        "WGCH-205: ground target cost and hero modifiers feed the query without a production menu");
    // WLAB-69: only a User_Input block named by the bribe button gives its owner a bribe range.
    for (const bool user_input : {true, false}) {
        TempTree bribe_tree;
        auto bribe_xml = with_land;
        bribe_xml.insert(bribe_xml.rfind("</Objects>"), "<HeroUnit Name=\"Land_Briber\">"
            "<Variant_Of_Existing_Type>Land_Walker</Variant_Of_Existing_Type>"
            "<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>TACTICAL_BRIBE</Type>"
            "<GUI_Activated_Ability_Name>Test_Bribe</GUI_Activated_Ability_Name><Recharge_Seconds>50</Recharge_Seconds>"
            "</Unit_Ability></Unit_Abilities_Data><Abilities SubObjectList=\"Yes\"><Tactical_Bribe_Ability Name=\"Test_Bribe\">"
            "<Activation_Style>" + std::string(user_input ? "User_Input" : "Take_Damage") + "</Activation_Style>"
            "<Activation_Min_Range>5</Activation_Min_Range><Activation_Max_Range>100</Activation_Max_Range>"
            "</Tactical_Bribe_Ability></Abilities></HeroUnit>");
        const std::string_view team = "<Container Name=\"Land_Trooper_Team\">";
        bribe_xml.insert(bribe_xml.find(team) + team.size(), "<Tactical_Bribe_Cost>600</Tactical_Bribe_Cost>");
        write_fixture(bribe_tree.root, bribe_xml);
        const auto bribers = load_types(bribe_tree.root, BattleDomain::land, {"Land_Briber", "Land_Infantry_Company"});
        const auto* briber = bribers.tables ? bribers.tables->find("Land_Briber") : nullptr;
        const auto range = std::pair{Fixed::from_integer(5).value(), Fixed::from_integer(100).value()};
        expect(briber && briber->tactical_bribe_cost == Fixed::from_integer(400).value()
                && briber->land_bribe.has_value() == user_input && (!user_input || *briber->land_bribe == range),
            "WLAB-69: a named User_Input bribe block gives the hero its authored range, another style gives none");
        expect(bribers.tables && std::any_of(bribers.tables->land_companies.begin(), bribers.tables->land_companies.end(),
                [](const auto& row) { return row.id == "Land_Infantry_Company"
                    && row.team_bribe_cost == Fixed::from_integer(600).value(); }),
            "WLAB-69: a company member is priced by its team container");
    }
    auto repriced_bribe = tables;
    repriced_bribe.units.front().tactical_bribe_cost = Fixed::from_integer(99).value();
    expect(eawr::units::content_identity(repriced_bribe) != eawr::units::content_identity(tables),
        "bribe prices bind into content identity");
    expect(tables.land_static_objects.size() == 3, "land scene object types decode separately from companies");
    if (tables.land_static_objects.size() == 3) {
        const auto& prop = tables.land_static_objects[0];
        expect(prop.garrison.host && prop.garrison.structure && prop.garrison.slots == 7 && prop.garrison.guns == 3
            && prop.garrison.categories.size() == 2 && prop.garrison.radius == Fixed::from_integer(9).value()
            && prop.garrison.enter_distance == Fixed::from_integer(4).value()
            && prop.garrison.exit_distance == Fixed::from_integer(12).value(),
            "G-01: static host retains authored containment values");
        auto vehicle = tables;
        vehicle.land_static_objects.front().garrison.structure = false;
        expect(eawr::units::content_identity(vehicle) != eawr::units::content_identity(tables),
            "LC-53: the structure role alone changes the same host's land identity");
        expect(prop.garrison.bones.size() == 2 && prop.garrison.bones[0].position
            && prop.garrison.bones[1].position
            && prop.garrison.bones[1].position->x == Fixed::from_integer(10).value(),
            "G-01: host bones retain model-space bind positions in authored order");
        const auto& proxy = tables.land_static_objects[1];
        expect(prop.land_obstacle && prop.width == Fixed::from_integer(60).value() && prop.height == Fixed::from_integer(100).value()
            && proxy.width == prop.width && proxy.x_offset == prop.x_offset,
            "WLPA-07 authored ordinary and proxy obstacle geometry decode without class/name exceptions");
        expect(prop.collision_bounds && prop.collision_bounds->min.z == Fixed::from_integer(10).value()
            && prop.collision_bounds->max.z == Fixed::from_integer(24).value()
            && prop.scale_factor == Fixed::from_integer(2).value() && !prop.collision_meshes.empty()
            && proxy.collision_bounds == prop.collision_bounds && proxy.scale_factor == prop.scale_factor && proxy.model_present,
            "WLPA-61/64: existing model loader retains XYZ bounds and collision triangles for selected proxy geometry");
        expect(!prop.flight_bounds && proxy.flight_bounds && proxy.flight_bounds->top >= Fixed::from_integer(24).value()
            && proxy.flight_bounds->scale == Fixed::from_integer(4).value()
            && proxy.flight_bounds->half_x == Fixed::from_integer(9).value()
            && proxy.flight_bounds->half_y == Fixed::from_integer(12).value(),
            "LR6-16: the avoidance layer uses the building's own model and scale even with a ground proxy");
        eawr::skirmish::LandStaticGate gate; gate.type = "Mod_Bad_Static"; gate.primary_passability = 2;
        const auto& bad = tables.land_static_objects[2];
        expect(bad.width == Fixed{} && !has_row(tables.unresolved, "Mod_Bad_Static", "Obstacle_Width")
            && has_row(tables.notes, "Mod_Bad_Static", "Obstacle_Width"),
            "LSL-P1: a width with no leading number reads 0 (the model fallback) with a note, never an unresolved row");
        const auto empty = eawr::skirmish::build_land_static_binding(tables, bad, gate, {});
        expect(empty && empty.value().scale_factor == Fixed::from_integer(1).value()
            && empty.value().width == Fixed{} && empty.value().height == Fixed{} && !empty.value().model_present,
            "LSL-02: default scale leaves a model-less obstacle with zero geometry");
        gate.primary_passability = 0;
        const auto refused = eawr::skirmish::build_land_static_binding(tables, bad, gate, {});
        expect(!refused && refused.error().message.find("unverified-passability-bits") != std::string::npos,
            "default scale still requires obstacle passability bits");
    }

    {
        using namespace eawr;
        const auto n = [](std::int64_t value) { return Fixed::from_raw(value * Fixed::scale); };
        units::LandStaticObject object;
        object.id = "Mod_Unequal_Static"; object.land_obstacle = true;
        object.behaviors = {"LAND_OBSTACLE", "IDLE"}; object.scale_factor = n(2);
        // Off-centre XYZ bounds: only half extents, never centre, enter the accessors.
        object.collision_bounds = units::CollisionBounds{{n(4), n(-8), n(10)}, {n(10), n(2), n(24)}};
        object.model_present = true;
        skirmish::LandStaticGate gate; gate.type = object.id;
        const std::array<sim::tactical::LandMovementMask, 4> bits{{{"Obstacle", 2}, {"Water", 4}, {"ModOverride", 8}, {"EmpireWall", 16}}};
        const auto resolved = skirmish::build_land_static_binding(tables, object, gate, bits);
        expect(resolved && resolved.value().width == n(20) && resolved.value().height == n(12)
            && resolved.value().x_offset == n(-10) && resolved.value().y_offset == n(-6)
            && resolved.value().z_extent == n(14) && resolved.value().fine_tune,
            "WLPA-61/62/64: unequal off-centre bounds exchange XY, apply nonunit scale, and default refinement true");
        object.width = Fixed{}; object.height = n(31); object.x_offset = n(9); object.y_offset = Fixed{};
        object.fine_tune = false;
        object.override_passability = "ModOverride"; object.secondary_passability = "Water";
        const auto mixed = skirmish::build_land_static_binding(tables, object, gate, bits);
        expect(mixed && mixed.value().width == n(20) && mixed.value().height == n(31)
            && mixed.value().x_offset == n(9) && mixed.value().y_offset == n(-6) && !mixed.value().fine_tune
            && mixed.value().primary_passability == 8 && mixed.value().secondary_passability == 4,
            "WLPA-61/63: explicit zero falls back independently, nonzero fields pass through unscaled, override and secondary stay separate");
        object.scale_factor.reset();
        const auto scale_missing = skirmish::build_land_static_binding(tables, object, gate, bits);
        expect(scale_missing && scale_missing.value().scale_factor == n(1) && scale_missing.value().width == n(10)
            && scale_missing.value().height == n(31) && scale_missing.value().x_offset == n(9)
            && scale_missing.value().y_offset == n(-3) && scale_missing.value().z_extent == n(7),
            "LSL-02: default scale sizes only the model-derived fields");
        auto reversed = object;
        reversed.collision_bounds->min.x = n(11);
        const auto invalid = skirmish::build_land_static_binding(tables, reversed, gate, bits);
        expect(!invalid && invalid.error().message.find("collision bounds overflow or are reversed") != std::string::npos,
            "default scale does not repair reversed model bounds");
        gate.scale_factor = n(2);
        const auto supplied = skirmish::build_land_static_binding(tables, object, gate, bits);
        expect(supplied && supplied.value().scale_factor == n(2) && supplied.value().width == n(20)
            && supplied.value().height == n(31) && supplied.value().y_offset == n(-6),
            "an explicit scale input wins over the type default");
        expect(static_cast<bool>(skirmish::build_land_static_binding(tables, object, gate, bits)),
            "explicit unverified scale input can qualify an absent scale without overriding authored values");
        object.scale_factor = Fixed{};
        const auto zero_scale = skirmish::build_land_static_binding(tables, object, gate, bits);
        expect(zero_scale && zero_scale.value().scale_factor == Fixed{} && zero_scale.value().width == Fixed{}
            && zero_scale.value().height == n(31), "LSL-10: an authored zero scale binds with zero model geometry");
        object.scale_factor = n(-2);
        const auto negative_scale = skirmish::build_land_static_binding(tables, object, gate, bits);
        expect(negative_scale && negative_scale.value().width == n(20) && negative_scale.value().scale_factor == n(-2),
            "LSL-10: a negative scale sizes the model geometry by its magnitude");
        object.scale_factor = n(2); gate.scale_factor.reset();
        object.width = n(-60);
        const auto negative = skirmish::build_land_static_binding(tables, object, gate, bits);
        expect(negative && negative.value().width == n(-60),
            "LSL-08: a negative authored width is kept as parsed (it rasterizes no cells)");
        object.width = Fixed{};
        object.override_passability = "None"; object.behaviors.push_back("WALL");
        const auto united = skirmish::build_land_static_binding(tables, object, gate, bits);
        expect(united && united.value().primary_passability == 18, "WLPA-63: behavior contributions union before independent secondary occupation");
        object.collision_bounds.reset(); object.width.reset(); object.height.reset(); object.x_offset.reset(); object.y_offset.reset();
        const auto absent = skirmish::build_land_static_binding(tables, object, gate, bits);
        expect(absent && absent.value().width == Fixed{} && absent.value().height == Fixed{}, "WLPA-62: absent model returns zero geometry");
    }

    const auto* infantry = company(tables, "Land_Infantry_Company");
    expect(infantry && infantry->team_garrison.entrant && infantry->team_garrison.value == 2
               && infantry->team_garrison.categories.size() == 1
               && infantry->team_garrison.categories.front() == "Infantry",
           "G-01: the entrant profile belongs to the team container");
    expect(infantry && infantry->members.size() == 18 && !infantry->direct_object && infantry->max_squad_size == 9U
               && infantry->team_type == "Land_Trooper_Team" && infantry->team_max_speed
               && infantry->team_max_speed->raw() == Fixed::from_decimal("0.8").value().raw(),
           "LC-04: the 18-member, size-9 company decodes with its team type and team speed source");
    expect(infantry && infantry->members.front().kind == LandObjectKind::infantry && infantry->members.front().create_team
               && infantry->members.front().locomotor == "LAND_TEAM_INFANTRY_LOCOMOTOR",
           "LC-05: infantry kind and per-member locomotor class come from authored data");
    if (infantry) {
        auto authored_tables = tables;
        authored_tables.constants.scalars.push_back({"Object_Max_Speed_Multiplier_Land", Fixed::from_raw(2 * Fixed::scale), {}});
        eawr::skirmish::LandContentInputs inputs;
        inputs.unverified_passability_bits = {{"Clear", 1}, {"ModSurface", 8}, {"Water", 4}};
        inputs.collision_class_order = {{"Infantry", 7}};
        inputs.contacts = {100, 5, Fixed{}, Fixed{}};
        const std::array<std::string, 1> selected{infantry->id};
        const auto engine_inputs = eawr::skirmish::authored_land_content_inputs(authored_tables);
        expect(static_cast<bool>(engine_inputs), "mod movement XML can be checked against the engine terrain bits");
        if (engine_inputs) {
            const auto refused = eawr::skirmish::build_land_bindings(authored_tables, selected, engine_inputs.value());
            expect(!refused && refused.error().message.find("ModSurface") != std::string::npos,
                "the XML expression Clear | ModSurface is refused as a whole for an unknown terrain name");
        }
        const auto adapted = eawr::skirmish::build_land_bindings(authored_tables, selected, inputs);
        expect(static_cast<bool>(adapted), "L2b: mod-style authored company adapts without a unit-name whitelist");
        if (adapted) {
            expect(std::any_of(adapted.value().land.garrisons.begin(), adapted.value().land.garrisons.end(),
                [](const auto& row) { return row.data.entrant && row.data.value == 2; }),
                "G-01: the land content adapter retains the team entrant profile");
            const auto& binding = adapted.value().land.companies.front();
            const auto& profile = binding.members.front().locomotion;
            expect(profile.maximum_speed == Fixed::from_raw(60 * Fixed::scale)
                && profile.acceleration == Fixed::from_decimal("112.5").value()
                && profile.deceleration == Fixed::from_decimal("225").value()
                && profile.turn_rate == Fixed::from_integer(2).value()
                && profile.radius == Fixed::from_integer(6).value(), "L2b: BF-2 speed, frame acceleration, degrees and scaled footprint convert exactly");
            expect(binding.effective_team_max_speed == eawr::sim::math::multiply(*infantry->team_max_speed, Fixed::from_integer(60).value()).value()
                && binding.company == *infantry && binding.formation_spacing == Fixed::from_decimal(".4").value()
                && binding.members.front().collision_class == 7, "L2b: raw company identity, authored spacing and effective team speed stay distinct");
            expect(profile.collision_class == eawr::units::LandCollisionGroup::infantry,
                "WLPA-73: the adapter carries the authored class on the member profile");
            auto role_tables = authored_tables;
            role_tables.land_companies.front().formation_spacing.reset();
            for (auto& member : role_tables.land_companies.front().locomotion) member.formation_spacing.reset();
            const auto zero_spacing = eawr::skirmish::build_land_bindings(role_tables, selected, inputs);
            expect(zero_spacing && zero_spacing.value().land.companies.front().formation_spacing == Fixed{}
                && zero_spacing.value().land.companies.front().members.front().hard_x > Fixed{},
                "LC-79: absent spacing is zero extra spacing and preserves hard geometry");
            auto no_hard = role_tables;
            no_hard.land_companies.front().locomotion.front().hard_x.reset();
            no_hard.land_companies.front().locomotion.front().collision_x.reset();
            const auto no_hard_binding = eawr::skirmish::build_land_bindings(no_hard, selected, inputs);
            expect(!no_hard_binding && no_hard_binding.error().message.find("hard footprint requires") != std::string::npos,
                "soft radius never substitutes for an absent hard footprint source");
            role_tables.land_companies.front().members.back().max_speed = Fixed::from_decimal(".5").value();
            const auto slow_member = eawr::skirmish::build_land_bindings(role_tables, selected, inputs);
            expect(slow_member && slow_member.value().land.companies.front().effective_team_max_speed == Fixed::from_integer(30).value(),
                "LC-82: container base speed is min(type cap, member base speeds) before the common modifier");
            role_tables.land_companies.front().team_locomotor = "TEAM_LOCOMOTOR";
            const auto generic_binding = eawr::skirmish::build_land_bindings(role_tables, selected, inputs);
            expect(generic_binding && !generic_binding.value().land.companies.front().effective_team_max_speed,
                "LC-81/83: generic path is named and never assigned the raw .25 type speed");
            role_tables.land_companies.front().team_locomotor = "LAND_TEAM_CONTAINER_LOCOMOTOR";
            role_tables.land_companies.front().members.front().stay_in_transport = true;
            const auto transport = eawr::skirmish::build_land_bindings(role_tables, selected, inputs);
            expect(!transport && transport.error().message.find("transport-only") != std::string::npos,
                "LC-84: transport-only members do not enter movable formations");
            role_tables.land_companies.front().members.front().stay_in_transport = false;
            role_tables.land_companies.front().members.front().locomotor.clear();
            const auto immobile = eawr::skirmish::build_land_bindings(role_tables, selected, inputs);
            expect(!immobile && immobile.error().message.find("no authored locomotor") != std::string::npos,
                "LC-84: absent locomotor has no implicit walking fallback");
            expect(adapted.value().movement_masks.front().bits == 9, "WLPA-01: movement memberships combine explicitly bound bits");
            auto missing = authored_tables;
            missing.land_companies.front().locomotion.front().rate_of_turn.reset();
            const auto defaulted = eawr::skirmish::build_land_bindings(missing, selected, inputs);
            expect(defaulted && defaulted.value().land.companies.front().members.front().locomotion.turn_rate
                    == converted(eawr::skirmish::type_default_max_rate_of_turn, 60, 360),
                "LSL-02: an absent Max_Rate_Of_Turn is the type default 2.3");
            // WLPA-90/91: a vehicle profile carries the authored corner and move-start values; unauthored ones are the type
            // default 0 and the game constant (180 degrees); the angle is turns, the fraction is clamped to [0, 1].
            const auto locomotion_of = [&](const std::optional<Fixed>& fraction, const std::optional<Fixed>& angle) {
                auto variant = authored_tables;
                auto& data = variant.land_companies.front().locomotion.front();
                data.min_speed_fraction_for_turn = fraction; data.close_enough_angle = angle;
                const auto bound = eawr::skirmish::build_land_bindings(variant, selected, inputs);
                expect(static_cast<bool>(bound), "WLPA-90/91: the corner tags bind");
                return bound ? bound.value().land.companies.front().members.front().locomotion : eawr::sim::tactical::LandLocomotionProfile{};
            };
            const auto vehicle = locomotion_of(Fixed::from_decimal(".25").value(), Fixed::from_integer(45).value());
            expect(vehicle.min_speed_fraction_for_turn == Fixed::from_decimal(".25").value()
                    && vehicle.close_enough_angle == Fixed::from_ratio(1, 8).value(),
                "WLPA-90/91: a vehicle profile carries Min_Speed_Fraction_For_Turn .25 and a 45 degree move-start angle (an eighth of a turn)");
            const auto unauthored = locomotion_of(std::nullopt, std::nullopt);
            expect(unauthored.min_speed_fraction_for_turn == Fixed{} && unauthored.close_enough_angle == Fixed::from_ratio(1, 2).value(),
                "WLPA-90/91: unauthored tags are the type default 0 and the game constant (half a turn)");
            const auto odd = locomotion_of(Fixed::from_integer(5).value(), Fixed{});
            expect(odd.min_speed_fraction_for_turn == Fixed::from_integer(1).value() && odd.close_enough_angle == Fixed::from_ratio(1, 2).value(),
                "WLPA-90/91: a fraction above one reads as one, a zero angle is the game constant");
            const auto full_turn = locomotion_of(Fixed::from_integer(-1).value(), Fixed::from_integer(360).value());
            expect(full_turn.min_speed_fraction_for_turn == Fixed{} && full_turn.close_enough_angle == Fixed::from_integer(1).value(),
                "WLPA-90/91: a negative fraction reads as zero, 360 degrees is one turn");
            // LR13-17 (#6115): a Walk_Transition member whose MOVESTART clip was read waits whole logical frames: the stored
            // frame count minus 2 frames at the clip rate times Max_Speed / Movement_Animation_Speed, rounded up, one short.
            const auto clip_of = [&](bool walk, bool read, std::uint32_t frames, const std::optional<Fixed>& animation_speed) {
                auto variant = authored_tables;
                variant.land_companies.front().members.front().locomotor = "WALK_LOCOMOTOR";
                auto& data = variant.land_companies.front().locomotion.front();
                data.scale_factor = Fixed::from_integer(2).value();
                data.walk_transition = walk; data.start_clip_read = read; data.start_clip_frames = frames;
                data.start_clip_fps = Fixed::from_integer(30).value(); data.movement_animation_speed = animation_speed;
                const auto bound = eawr::skirmish::build_land_bindings(variant, selected, inputs);
                expect(static_cast<bool>(bound), "LR13-17: the start clip data binds");
                return bound ? bound.value().land.companies.front().members.front().locomotion : eawr::sim::tactical::LandLocomotionProfile{};
            };
            const auto clip = clip_of(true, true, 32, std::nullopt);
            expect(clip.start_clock && clip.start_clip_ticks == 29,
                "LR13-17: a 32 frame MOVESTART clip at 30 frames per second is a one second clip: 30 logical frames less one");
            const auto authored_speed = authored_tables.land_companies.front().members.front().max_speed.value_or(eawr::skirmish::type_default_max_speed);
            expect(authored_speed > Fixed{}, "LR13-17: the fixture member has an authored Max_Speed");
            const auto half_speed = Fixed::from_raw(authored_speed.raw() / 2); // half of the authored per-frame Max_Speed
            const auto fast = clip_of(true, true, 32, half_speed);
            expect(fast.start_clock && fast.start_clip_ticks >= 13 && fast.start_clip_ticks <= 15,
                "LR13-17: Movement_Animation_Speed at half of Max_Speed plays the clip twice as fast");
            // Effective top speed is 2 units per frame. The scaled reference
            // here is 2, so the increment is 2 / 32 per frame, or 56.25/s².
            const auto ramp = clip_of(true, true, 32, Fixed::from_integer(1).value());
            expect(ramp.acceleration == Fixed::from_decimal("56.25").value()
                && clip_of(true, true, 16, Fixed::from_integer(1).value()).acceleration == Fixed::from_decimal("112.5").value()
                && clip_of(false, true, 32, Fixed::from_integer(1).value()).acceleration == profile.acceleration,
                "LR13-24: walker acceleration follows the stored start length, effective speed and scaled animation reference");
            auto stopping = authored_tables;
            stopping.land_companies.front().members.front().locomotor = "WALK_LOCOMOTOR";
            auto& stride = stopping.land_companies.front().locomotion.front();
            stride.walk_transition = stride.start_clip_read = true;
            stride.start_clip_frames = 32;
            stride.start_clip_fps = Fixed::from_integer(30).value();
            stride.scale_factor = Fixed::from_integer(2).value();
            stride.movement_animation_speed = Fixed::from_integer(1).value();
            stride.stopped_rate_of_turn = Fixed::from_integer(1).value();
            stride.has_pre_turn_animation = true;
            stride.rotation_animation_speed = Fixed::from_ratio(1, 2).value();
            stride.pivot_frames = {11, 20, 20, 20, 12, 14, 30, 30, 30, 16};
            stride.pivot_fps.fill(Fixed::from_integer(30).value());
            stride.stride_frames = {32, 32, 16, 0, 0};
            stride.stride_fps.fill(Fixed::from_integer(30).value());
            const auto brakes = eawr::skirmish::build_land_bindings(stopping, selected, inputs);
            expect(brakes && brakes.value().land.companies.front().members.front().locomotion.start_clip_ticks == 30,
                "LR13-17: one initial step plus 29 elapsed frames at unit playback");
            stride.start_clip_fps = Fixed::from_integer(15).value();
            const auto slow_opening = eawr::skirmish::build_land_bindings(stopping, selected, inputs);
            expect(slow_opening && slow_opening.value().land.companies.front().members.front().locomotion.start_clip_ticks == 59,
                "LR13-17: the lookahead is in clip frames even at half the logical frame rate");
            stride.start_clip_frames = 61;
            stride.start_clip_fps = Fixed::from_integer(30).value();
            stride.movement_animation_speed = Fixed::from_ratio(35, 72).value();
            const auto scaled_opening = eawr::skirmish::build_land_bindings(stopping, selected, inputs);
            expect(scaled_opening && scaled_opening.value().land.companies.front().members.front().locomotion.start_clip_ticks == 29,
                "LR13-17: at 72/35 playback the thirtieth step belongs to MOVE");
            expect(brakes && brakes.value().land.companies.front().members.front().walker.frames == stride.stride_frames
                && brakes.value().land.companies.front().members.front().walker.steps[1] == Fixed::from_integer(1).value()
                && brakes.value().land.companies.front().members.front().walker.pivot_rate == Fixed::from_ratio(1, 12).value()
                && brakes.value().land.companies.front().members.front().walker.pivot_ticks[0] == 6
                && brakes.value().land.companies.front().members.front().walker.pivot_ticks[6] == 15
                && brakes.value().land.companies.front().members.front().locomotion.deceleration == Fixed::from_decimal("56.25").value(),
                "LR13-18: the move cycle, stop lengths, stopped turn rate and braking horizon bind together");
            const auto no_clip = clip_of(true, true, 0, std::nullopt);
            expect(no_clip.start_clock && no_clip.start_clip_ticks == 0, "LR13-17: a model without a MOVESTART clip has nothing to wait for");
            expect(!clip_of(true, false, 32, std::nullopt).start_clock && !clip_of(false, true, 32, std::nullopt).start_clock,
                "LR13-17: no clock without a Walk_Transition type or without a clip read");
            missing = authored_tables;
            auto& zero = missing.land_companies.front().locomotion.front();
            zero.soft_radius = Fixed{}; zero.collision_x = Fixed::from_integer(10).value(); zero.collision_y = zero.collision_x;
            const auto zero_radius = eawr::skirmish::build_land_bindings(missing, selected, inputs);
            expect(zero_radius && zero_radius.value().land.companies.front().members.front().locomotion.radius == Fixed::from_integer(20).value(),
                "LSL-04: an authored zero soft radius is the unauthored default, so the model bounds apply");
            boundary_values(authored_tables, selected, inputs);
            auto changed = inputs; changed.unverified_passability_bits[1].bits = 16;
            const auto remasked = eawr::skirmish::build_land_bindings(authored_tables, selected, changed);
            expect(remasked && remasked.value().identity != adapted.value().identity, "L2b: external bit gate is part of content identity");
            changed = inputs; changed.unverified_passability_bits.clear();
            expect(!eawr::skirmish::build_land_bindings(authored_tables, selected, changed), "L2b: raw passability gate cannot be omitted");
            missing = authored_tables; missing.domain = BattleDomain::space;
            expect(!eawr::skirmish::build_land_bindings(missing, selected, inputs), "L2b: space tables cannot run the land adapter");
        }
        const auto plan = plan_land_company(*infantry);
        expect(plan && plan->forms_squads && plan->squad_size_authored && plan->team_type == "Land_Trooper_Team"
                   && squad_sizes(*plan) == std::vector<std::size_t>{9, 9} && plan->members.size() == 18
                   && plan->members.front().source_company == "Land_Infantry_Company",
               "LC-03/04: eighteen members group into two squads of nine, each member keeps its company");
        // LC-01: members 3 and 10 failed; the others keep their order and regroup among themselves.
        std::vector<std::uint8_t> created(18, 1);
        created[3] = 0;
        created[10] = 0;
        const auto partial = plan_land_company(*infantry, created);
        expect(partial && partial->members.size() == 16 && partial->members[3].index == 4
                   && partial->members[9].index == 11 && squad_sizes(*partial) == std::vector<std::size_t>{9, 7},
               "LC-01/03: failed members are skipped without reordering the survivors");
        expect(!plan_land_company(*infantry, std::vector<std::uint8_t>(5, 1)), "plan refuses a created mask of the wrong size");
        const auto none = plan_land_company(*infantry, std::vector<std::uint8_t>(18, 0));
        expect(none && none->members.empty() && none->squads.empty(), "LC-01: a company whose members all failed plans nothing");
        auto first_failed = created;
        first_failed[0] = 0;
        first_failed[1] = 0;
        const auto skip_first = plan_land_company(*infantry, first_failed);
        expect(skip_first && skip_first->forms_squads && skip_first->members.front().index == 2,
               "LC-02: the first created member decides team creation");
    }

    const auto* walkers = company(tables, "Land_Walker_Company");
    expect(walkers && walkers->members.size() == 4 && walkers->members.front().kind == LandObjectKind::vehicle
               && walkers->members.front().locomotor == "WALKER_LOCOMOTOR" && walkers->team_type.empty(),
           "LC-04: a four-vehicle company decodes member by member");
    if (walkers) {
        const auto plan = plan_land_company(*walkers);
        expect(plan && !plan->forms_squads && plan->squads.empty() && plan->members.size() == 4,
               "LC-02: members without Create_Team come back directly");
    }
    const auto* single = company(tables, "Land_Single_Company");
    expect(single && single->members.size() == 1, "LC-04: a one-vehicle company has one member");

    const auto* direct = company(tables, "Land_Direct_Company");
    expect(direct && direct->direct_object && direct->members.size() == 1 && direct->members.front().type == "Land_Direct_Company"
               && direct->members.front().kind == LandObjectKind::vehicle,
           "LC-01: a company with no member list attempts its own object");

    const auto* hero = company(tables, "Land_Hero_Company");
    expect(hero && hero->members.size() == 1 && hero->members.front().kind == LandObjectKind::hero
               && hero->members.front().named_hero && hero->members.front().unique_ground_unit == "Land_Hero_Walker",
           "R8: hero identity and the unique ground container type are kept");

    const auto* generic = company(tables, "Land_Generic_Team_Company");
    expect(generic && generic->team_type == "Team" && generic->team_locomotor == "TEAM_LOCOMOTOR", "LC-03: an unauthored team type is the generic fallback");
    if (generic) {
        const auto plan = plan_land_company(*generic);
        expect(plan && plan->forms_squads && plan->team_type == "Team" && squad_sizes(*plan) == std::vector<std::size_t>{3, 2},
               "LC-03: the generic team groups by Max_Squad_Size too");
    }
    const auto* unsized = company(tables, "Land_Unsized_Company");
    expect(unsized && !unsized->max_squad_size, "an absent Max_Squad_Size stays absent");
    if (unsized) {
        const auto plan = plan_land_company(*unsized);
        expect(plan && plan->forms_squads && !plan->squad_size_authored && squad_sizes(*plan) == std::vector<std::size_t>{4},
               "an unsized team company plans one squad and says the size was not authored");
    }

    // A mod-style company with a new member type works without any name list.
    const auto* mod = company(tables, "Land_Mod_Company");
    expect(mod && mod->members.size() == 3 && mod->members[0].kind == LandObjectKind::vehicle
               && mod->members[0].locomotor == "HOVER_LOCOMOTOR" && mod->members[1].kind == LandObjectKind::structure
               && mod->members[2].type == "Land_Hover_Mod",
           "a mod company with a new member type decodes in order, repeats kept");

    // LSL-05: an empty member list is the empty default, as if absent: the company attempts its own object (LC-01).
    for (const auto id : {"Land_Empty_Company", "Land_Whitespace_Company"}) {
        const auto* empty = company(tables, id);
        expect(empty && empty->direct_object && empty->members.size() == 1 && !has_row(tables.unresolved, id, "Company_Units"),
            "LSL-05: an authored-empty member list takes the direct-object path");
    }
    // LSL-P2/LSL-07: Max_Squad_Size is a signed integer; a fraction truncates, a non-positive size groups as unsized.
    const auto* zero_size = company(tables, "Land_Bad_Size_Company");
    expect(zero_size && !zero_size->max_squad_size && has_row(tables.notes, "Land_Bad_Size_Company", "Max_Squad_Size")
        && !has_row(tables.unresolved, "Land_Bad_Size_Company", "Max_Squad_Size"), "LSL-07: a zero Max_Squad_Size is noted, not refused");
    const auto* fraction = company(tables, "Land_Fractional_Size_Company");
    expect(fraction && fraction->max_squad_size == 2U && has_row(tables.notes, "Land_Fractional_Size_Company", "Max_Squad_Size"),
        "LSL-P2: a fractional Max_Squad_Size truncates toward zero");
    real_mod_values(tables);
    expect(!company(tables, "Land_Bad_Member_Company") && has_row(tables.unresolved, "Land_Bad_Member_Company", "Company_Units"),
           "an unresolved member refuses the company");
    expect(!company(tables, "Land_Bad_Team_Company") && has_row(tables.unresolved, "Land_Bad_Team_Company", "Create_Team_Type"),
           "an unresolved team type refuses the company");
    LandCompany broken;
    broken.id = "hand_built";
    broken.members.emplace_back().create_team = true;
    broken.max_squad_size = 0;
    expect(!plan_land_company(broken), "a hand-built zero squad size plans nothing");

    // WLPA-73: the authored collision class decodes from the fixed name set; absent is None, unknown is reported.
    using eawr::units::LandCollisionGroup;
    const auto* classes = company(tables, "Land_Class_Company");
    expect(classes && classes->locomotion.size() == 12, "WLPA-73: class fixture company decodes");
    if (classes && classes->locomotion.size() == 12) {
        bool in_order = true;
        for (std::size_t i = 0; i < 11; ++i)
            in_order = in_order && classes->locomotion[i].collision_class == static_cast<LandCollisionGroup>(i);
        expect(in_order, "WLPA-73: all eleven names decode, case-insensitive and trimmed, in declaration order");
        expect(classes->locomotion[11].collision_class == LandCollisionGroup::none, "WLPA-73: an absent tag is None");
    }
    expect(eawr::units::land_collision_class_count == 11 && eawr::units::to_string(LandCollisionGroup::giant_vehicle) == "Giant Vehicle"
               && !eawr::units::parse_land_collision_class("Mod Foot") && !eawr::units::parse_land_collision_class(""),
           "WLPA-73: the name set is fixed; unknown and empty names do not parse");
    expect(has_row(tables.notes, "Land_Class_Bad", "UnitCollisionClass") && !has_row(tables.unresolved, "Land_Class_Bad", "UnitCollisionClass"),
        "LSL-06: an unknown class name is noted and leaves the None default");
    {
        eawr::skirmish::LandContentInputs refuse_inputs;
        refuse_inputs.unverified_passability_bits = {{"Clear", 1}, {"ModSurface", 8}, {"Water", 4}};
        refuse_inputs.collision_class_order = {{"Infantry", 1}, {"None", 0}};
        refuse_inputs.contacts = {100, 5, Fixed{}, Fixed{}};
        const std::array<std::string, 1> bad_selected{"Land_Bad_Class_Company"};
        auto bad_tables = tables;
        bad_tables.constants.scalars.push_back({"Object_Max_Speed_Multiplier_Land", Fixed::from_raw(2 * Fixed::scale), {}});
        const auto bad = eawr::skirmish::build_land_bindings(bad_tables, bad_selected, refuse_inputs);
        expect(bad && bad.value().land.companies.front().members.front().locomotion.collision_class == LandCollisionGroup::none,
               "LSL-06: a member with an unknown class name binds with the None class");
    }
    {
        auto reclassed = tables;
        for (auto& entry : reclassed.land_companies)
            if (entry.id == "Land_Infantry_Company")
                for (auto& member : entry.locomotion) member.collision_class = LandCollisionGroup::bike;
        expect(eawr::units::content_identity(reclassed) != eawr::units::content_identity(tables),
               "WLPA-73: re-authoring the class moves the land table identity");
    }

    // LC-05: the dispatch rows.
    using eawr::units::land_kind_route;
    expect(eawr::units::land_kind_routes().size() == 5 && land_kind_route(LandObjectKind::vehicle).deployment_gate
               && land_kind_route(LandObjectKind::structure).immobile && !land_kind_route(LandObjectKind::infantry).immobile
               && land_kind_route(LandObjectKind::hero).authored_behaviors_drive_combat
               && !land_kind_route(LandObjectKind::vehicle).authored_behaviors_drive_combat,
           "LC-05: the object-kind routes carry the kind rules");

    // Space is untouched: a space load never decodes land companies and its identity ignores them.
    const auto space_with = load_types(tree.root, BattleDomain::space, {"Skirmish_Test_Base", "Test_Frigate"});
    TempTree plain;
    write_fixture(plain.root, base_xml);
    const auto space_without = load_types(plain.root, BattleDomain::space, {"Skirmish_Test_Base", "Test_Frigate"});
    expect(space_with.tables && space_without.tables && space_with.tables->land_companies.empty()
               && eawr::units::content_identity(*space_with.tables) == eawr::units::content_identity(*space_without.tables),
           "space tables carry no land companies and keep their identity");
    if (space_with.tables) {
        auto unrelated = *space_with.tables;
        unrelated.land_companies = tables.land_companies;
        unrelated.land_movement_classes = tables.land_movement_classes;
        unrelated.land_static_objects = tables.land_static_objects;
        expect(eawr::units::canonical_encoding(unrelated) == eawr::units::canonical_encoding(*space_with.tables),
            "L2b: space encoding excludes even populated land adapter inputs");
    }
    const auto land_empty = load_types(tree.root, BattleDomain::land, {"Skirmish_Test_Base"});
    expect(land_empty.tables && land_empty.tables->land_companies.empty()
               && eawr::units::content_identity(*land_empty.tables) != eawr::units::content_identity(tables),
           "land company profiles bind into the land table identity");
    auto changed = tables;
    changed.land_companies.front().members.front().locomotor = "OTHER_LOCOMOTOR";
    expect(eawr::units::content_identity(changed) != eawr::units::content_identity(tables),
           "a member locomotor change moves the land table identity");
    land_special_attack_rows();
    land_combat_rows();
    ability_armor_rows();
    land_object_turrets();
    land_weapon_mounts();
    land_selection_rows();
    land_reveal_rows();
    land_payload_rows();
    land_team_mine_identity();
    land_healing_rows();
    land_tech_levels();
    land_cover_rows();
    land_static_reveal_rows();
    land_pad_rows();
    land_deployed_construction_rows();
    land_squad_fire_permissions();
    land_producer_rows();
    land_object_scripts();
    land_indigenous_spawners();
    land_unique_ground_member();
    land_duel_pairs();
    land_starting_units();
    land_surface_rows();
    land_company_build_time_fraction();
    land_static_capture_defaults();
    land_static_pad_collision();
    land_base_shield_rows();
    land_landing_clip_override();
    land_protected_landing_targets();
    land_capture_influence();
}

// Every company object of the installed game decodes in a land load, with no row against it.
void foc_land_companies(eawr::units::LoadInput input) {
    input.domain = BattleDomain::land;
    input.types.clear();
    for (const auto& definition : input.catalog->definitions()) {
        if (!definition.namespace_winner || definition.category != eawr::data::Category::game_object) continue;
        std::string lowered = definition.type_name;
        for (auto& letter : lowered) letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
        if (lowered.ends_with("company")) input.types.push_back(definition.id);
    }
    expect(!input.types.empty(), "L2a: the installed game has company objects");
    const auto loaded = eawr::units::load_unit_tables(input);
    expect(static_cast<bool>(loaded), "L2a: installed land company tables load");
    if (!loaded) return;
    const auto& tables = loaded.value();
    const auto guns = [&](const char* id, const std::size_t count, const bool rocket, const bool turret, const bool damageable = false) {
        const auto* host = tables.find(id);
        std::size_t mounted = 0;
        if (host) for (const auto& mount : host->hardpoints) {
            if (!mount.weapon) continue;
            ++mounted;
            expect(mount.targetable == damageable && mount.destroyable == damageable && mount.fire_a.position
                && mount.weapon->projectile_index < tables.projectiles.size() && mount.weapon->fire_in_rocket_mode
                && mount.weapon->fire_in_normal_mode != rocket && mount.manual_is_turret == turret,
                "#10864: installed land weapon, muzzle and attack modes for " + mount.id);
        }
        expect(host && mounted == count && (rocket ? host->weapon && !host->weapon->fire_in_rocket_mode
            && host->weapon->fire_in_normal_mode : !host->weapon), std::string("#10864: installed land guns on ") + id);
    };
    guns("Lancet_Air_Artillery", 2, false, false);
    const auto* hover = tables.find("Lancet_Air_Artillery");
    expect(hover && std::any_of(hover->land_attacks.begin(), hover->land_attacks.end(), [](const auto& attack) {
        return attack.kind == eawr::sim::tactical::AbilityKind::drain_life && attack.charge_frames != 0 && !attack.look.lightning.empty()
            && !attack.look.source_bone.empty() && !attack.look.activate_sfx.empty();
    }), "#12905: the installed hover craft keeps its directed drain with its lightning and sound");
    // WLAB-55: a building finds its victim with its weapon scan, so it needs the weapon as well as the drain.
    const auto* node = tables.find("Empire_Offensive_Sensor_Node");
    expect(node && node->weapon && node->targeting_max_attack_distance == Fixed::from_integer(240).value()
        && std::any_of(node->land_attacks.begin(), node->land_attacks.end(), [](const auto& attack) {
            return attack.kind == eawr::sim::tactical::AbilityKind::drain_life && attack.charge_frames == 15
                && attack.radius == Fixed::from_integer(240).value() && attack.max_victims == 6;
        }), "#12905: the installed sensor node keeps its weapon and its directed drain");
    guns("Gargantuan_Battle_Platform", 6, false, true, true);
    guns("T4B_Tank", 3, true, false);
    guns("Destroyer_Droid", 3, true, false);
    // LBS-01/05: the stock Empire generator reads radius 740 and its model's hidden dome; the combat profile keeps the dome
    // apart from the generator's own collision bounds.
    [&] {
        auto shield_input = input;
        shield_input.types = {"E_Ground_Base_Shield"};
        const auto shields = eawr::units::load_unit_tables(shield_input);
        expect(static_cast<bool>(shields), "LBS-01: the installed generator loads");
        if (!shields) return;
        const auto* generator = shields.value().find("E_Ground_Base_Shield");
        expect(generator && generator->base_shield && generator->base_shield->radius == Fixed::from_integer(740).value()
                && !generator->base_shield->always_off && !generator->base_shield->dome.triangles.empty(),
            "LBS-01/05: the installed generator has radius 740 and a dome");
        const auto combat = eawr::units::combat_table(shields.value(), eawr::units::ContentErrors::skip_object);
        const auto* row = combat ? combat.value().find(eawr::assets::object_type_crc("E_Ground_Base_Shield")) : nullptr;
        expect(row && row->dome && row->dome_bounds && row->dome_bounds->max.x > Fixed::from_integer(700).value()
                && row->dome_bounds->max.x < Fixed::from_integer(760).value()
                && (!row->mesh_bounds || row->mesh_bounds->max.x < Fixed::from_integer(100).value()),
            "LBS-05: the stock dome spans about the shield radius and stays out of the generator's own mesh bounds");
    }();
    // Keep the all-company closure and refusal count independent of the static structure.
    auto part_input = input;
    part_input.types = {"Gargantuan_Battle_Platform", "U_Ground_Palace", "Lancet_Air_Artillery", "T4B_Tank", "SPMAT_Walker",
        "Dark_Trooper_PhaseIII"};
    const auto installed = eawr::units::load_unit_tables(part_input);
    expect(static_cast<bool>(installed), "#10881: installed land hardpoint hosts load");
    if (installed) {
        // #10881: the guns of the other form are loaded beside the body gun, never as targets.
        for (const auto& [id, count] : {std::pair{"SPMAT_Walker", 4U}, std::pair{"Dark_Trooper_PhaseIII", 6U}}) {
            const auto* host = installed.value().find(id);
            expect(host && host->weapon && host->hardpoints.size() == count
                && std::all_of(host->hardpoints.begin(), host->hardpoints.end(), [&](const auto& mount) {
                    return mount.weapon && mount.weapon->projectile_index < installed.value().projectiles.size() && mount.fire_a.position
                        && !mount.targetable && !mount.destroyable;
                }), std::string("#10881: installed mounts with their own deployment rule are loaded on ") + id);
        }
        using eawr::sim::tactical::HardpointRole;
        const auto health = eawr::units::durability_table(installed.value());
        std::vector<eawr::core::Diagnostic> notes;
        const auto combat = eawr::units::combat_table(installed.value(), eawr::units::ContentErrors::skip_object, &notes);
        expect(health && combat, "#10881: installed land health and combat profiles bind");
        if (health && combat) {
            for (const auto* id : {"Gargantuan_Battle_Platform", "U_Ground_Palace"}) {
                const bool platform = std::string_view(id) == "Gargantuan_Battle_Platform";
                const auto count = platform ? 8U : 2U;
                const auto* parts = durability_row(health.value(), id);
                const auto* host = combat.value().find(eawr::assets::object_type_crc(id));
                expect(parts && host && parts->hardpoints.size() == count && host->hardpoints.size() == count
                    && host->aimed_routes.size() == count && host->weapons.size() == (platform ? 6U : 0U)
                    && parts->destroyed_with_hardpoints == platform
                    && parts->max_shields == Fixed::from_integer(platform ? 900 : 1000).value(),
                    std::string("#10881: installed host keeps its damage, shield and gun policy on ") + id);
                if (!parts || !host || parts->hardpoints.size() != count || host->hardpoints.size() != count
                    || host->aimed_routes.size() != count) continue;
                for (std::uint32_t slot = 0; slot < count; ++slot) {
                    const auto& part = parts->hardpoints[slot];
                    const auto role = !platform ? HardpointRole::special_ability
                        : slot < 2 ? HardpointRole::shield_generator : HardpointRole::weapon;
                    const auto hp = platform ? (slot < 2 ? 200 : slot < 4 ? 150 : 75) : (slot == 0 ? 400 : 450);
                    expect(part.destroyable && part.role == role && part.max_health == Fixed::from_integer(hp).value()
                        && host->hardpoints[slot].hardpoint == slot && host->hardpoints[slot].targetable
                        && host->aimed_routes[slot] == slot
                        && (platform ? slot < 2 || (host->weapons.size() == 6 && host->weapons[slot - 2].hardpoint == slot)
                                     : !part.special_ability_name.empty()),
                        std::string("#10881: installed target, health and damage route on ") + id + " slot " + std::to_string(slot));
                }
            }
            for (const auto* id : {"Lancet_Air_Artillery", "T4B_Tank"}) {
                const auto* host = combat.value().find(eawr::assets::object_type_crc(id));
                const auto* parts = durability_row(health.value(), id);
                expect(host && parts && host->hardpoints.empty() && parts->hardpoints.empty(),
                    std::string("#10881: ordinary installed mounts keep no health or target slots on ") + id);
            }
        }
    }
    std::size_t refused = 0;
    for (const auto& id : input.types) {
        if (company(tables, id)) continue;
        ++refused;
        expect(false, "L2a: installed company decodes: " + id);
    }
    // WLEN-57: a summoned or spawned body adds a generated one-body root of its own; only authored companies count here.
    const auto authored = std::count_if(tables.land_companies.begin(), tables.land_companies.end(),
        [](const auto& row) { return !row.id.starts_with("EAWR_LAND_ROOT_"); });
    expect(refused == 0 && static_cast<std::size_t>(authored) == input.types.size(), "L2a: every installed company decodes once");
    // WBP-06: the company load alone reaches each mover, its menu and the explicit replacement types.
    struct Product { const char* unfinished; const char* target; int credits; int seconds; };
    const auto sellers = eawr::skirmish::bind_land_deployed_sellers(tables, input);
    const auto check_mover = [&](const std::string& faction, const std::array<Product, 3>& products) {
        const auto id = faction + "_Mobile_Defense_Unit";
        const auto bound = sellers.find(eawr::skirmish::type_id(id));
        expect(bound != sellers.end() && bound->second.offers.size() == products.size()
                && bound->second.rate.raw() == raw(2) && bound->second.deploy.held_ticks > 0
                && bound->second.undeploy.held_ticks > 0 && bound->second.blocking_radius == Fixed::from_integer(10).value(),
            "LR13-19: deployed socket and both nonlooping clips resolve for " + id);
        const auto site = load_land_deployed_construction(*input.catalog, tables, id);
        expect(site && site->offers.size() == products.size() && site->attachment_bone == "ATTACH_POINT_00"
                && site->deployment_anim_rate == Fixed::from_integer(2).value()
                && site->capture_radius == Fixed::from_integer(10).value()
                && site->child_persists == false && site->visible_to_enemies_when_empty == true,
            "WLAB-17: deployed construction inputs for " + id);
        if (!site || site->offers.size() != products.size()) return;
        for (std::size_t index = 0; index < products.size(); ++index) {
            const auto& offer = site->offers[index];
            const auto& expected = products[index];
            const auto* child = tables.find(offer.unfinished_type);
            if (bound != sellers.end() && index < bound->second.offers.size()) {
                const auto& sale = bound->second.offers[index];
                expect(sale.faction == eawr::skirmish::faction_id(faction)
                        && sale.unfinished == eawr::skirmish::type_id(expected.unfinished)
                        && sale.replacement == eawr::skirmish::type_id(expected.target)
                        && sale.credits == Fixed::from_integer(expected.credits).value()
                        && sale.seconds == Fixed::from_integer(expected.seconds).value(),
                    "WBP-06: bound offer for " + offer.unfinished_type);
                const auto* final = tables.find(expected.target);
                expect(sale.valid_terms && sale.sale && sale.sale->type == sale.replacement
                        && sale.sale->percentage == Fixed::from_ratio(1, 2).value()
                        && final && final->hull && !final->model_path.empty()
                        && child && child->hull && !child->model_path.empty(),
                    "WBP-13/19/31: both bodies, models and completed sale for " + offer.unfinished_type);
            }
            expect(offer.faction == faction && offer.unfinished_type == expected.unfinished
                    && offer.constructed_type == expected.target && child && child->under_construction
                    && child->production.build_cost_multiplayer == Fixed::from_integer(expected.credits).value()
                    && child->production.build_time_seconds == Fixed::from_integer(expected.seconds).value(),
                "WBP-06: construction target and terms for " + offer.unfinished_type);
        }
    };
    check_mover("Empire", {{{"UC_Empire_EM_Field_Generator", "Empire_EM_Field_Generator", 150, 10},
        {"UC_Empire_Grenade_Mortar", "Empire_Grenade_Mortar", 185, 10},
        {"UC_Empire_Offensive_Sensor_Node", "Empire_Offensive_Sensor_Node", 175, 8}}});
    check_mover("Rebel", {{{"UC_Rebel_Mobile_Shield_Generator", "Rebel_Mobile_Shield_Generator", 200, 12},
        {"UC_Rebel_Buildable_Repair_Facility_MDU", "Rebel_MDU_Repair_Facility", 150, 8},
        {"UC_Rebel_Rapid_Fire_Laser_Turret", "Rebel_Rapid_Fire_Laser_Turret", 125, 7}}});
    check_mover("Underworld", {{{"UC_Underworld_Sensor_Scrambler", "Underworld_Sensor_Scrambler", 100, 5},
        {"UC_Underworld_Ysalamiri_Cage", "Underworld_Ysalamiri_Cage", 150, 8},
        {"UC_Underworld_Rocket_Pod", "Underworld_Rocket_Pod", 200, 5}}});
    const auto* squad = company(tables, "Imperial_Stormtrooper_Squad");
    expect(squad && squad->members.size() == 18 && squad->max_squad_size == 9U, "LC-04: the stock stormtrooper company has 18 members, size 9");
    if (squad) {
        const auto plan = eawr::units::plan_land_company(*squad);
        expect(plan && squad_sizes(*plan) == std::vector<std::size_t>{9, 9}, "LC-04: the stock stormtrooper company plans two squads");
    }
    std::size_t undecoded_class = 0;
    for (const auto& row : tables.unresolved) if (row.field == "UnitCollisionClass") ++undecoded_class;
    for (const auto& row : tables.notes) if (row.field == "UnitCollisionClass") ++undecoded_class;
    expect(undecoded_class == 0, "WLPA-73: every installed company member decodes its collision class");
    // Stock data is unchanged by the retail parse: every stock land value reads exactly as written (LSL-P1/P2).
    std::size_t inexact = 0;
    for (const auto& row : tables.notes)
        if (row.reason.find("(LSL-P") != std::string::npos || row.reason.find("(LSL-07") != std::string::npos) {
            ++inexact; std::cout << "stock retail-parse note: " << row.owner << ' ' << row.field << " '" << row.value << "'\n";
        }
    expect(inexact == 0, "LSL-P1/P2: no installed land value relies on a retail-parse reinterpretation");
    for (const auto& entry : tables.land_companies) {
        if (entry.members.empty() || entry.members.size() != entry.locomotion.size()) continue;
        if (entry.members.front().type == "M1_Repulsor_Tank")
            expect(entry.locomotion.front().collision_class == eawr::units::LandCollisionGroup::vehicle, "WLPA-73: stock repulsor tank is Vehicle");
        if (entry.members.front().type == "AT_AT_Walker")
            expect(entry.locomotion.front().collision_class == eawr::units::LandCollisionGroup::giant_vehicle, "WLPA-73: stock AT-AT is Giant Vehicle");
    }
    const auto* armor = company(tables, "Imperial_Armor_Group");
    expect(armor && armor->members.size() == 4 && armor->max_squad_size == 1U, "LC-04: the stock armor group has four vehicles");
    // WLAB-83: the Emperor's blast converts infantry and vehicles, Mara Jade's infantry only, both within 100; the vehicles author
    // their die time and infantry falls back on the engine's.
    const auto category = [&](const std::string_view name) {
        for (const auto& value : tables.categories)
            if (value.name.size() == name.size() && std::equal(name.begin(), name.end(), value.name.begin(),
                    [](const char x, const char y) { return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); }))
                return value.value;
        return std::uint64_t{};
    };
    const auto* emperor = tables.find("Emperor_Palpatine");
    const auto* mara = tables.find("Mara_Jade");
    expect(emperor && emperor->conversion_blast && emperor->conversion_blast->radius == Fixed::from_integer(100).value()
            && category("Infantry") && category("Vehicle")
            && emperor->conversion_blast->categories == (category("Infantry") | category("Vehicle"))
            && mara && mara->conversion_blast && mara->conversion_blast->radius == Fixed::from_integer(100).value()
            && mara->conversion_blast->categories == category("Infantry"),
        "WLAB-83: the stock corrupt blasts bind their radius and categories");
    for (const auto& [id, seconds] : {std::pair{"T2B_Tank", 45}, std::pair{"AT_ST_Walker", 60}}) {
        const auto* vehicle = tables.find(id);
        expect(vehicle && vehicle->converted_die_seconds == Fixed::from_integer(seconds).value(),
            std::string("WLAB-83: stock converted die time of ") + id);
    }
    const auto* trooper = tables.find("Squad_Stormtrooper");
    expect(trooper && !trooper->converted_die_seconds, "WLAB-83: stock infantry authors no converted die time");
}

} // namespace unit_tables_test_support
