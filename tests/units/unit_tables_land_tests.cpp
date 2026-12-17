#include "unit_tables_foc_fixtures.hpp"

#include "eawr/assets/map.hpp"
#include "eawr/units/land_companies.hpp"
#include "eawr/skirmish/land_content.hpp"

#include <array>
#include <cctype>
#include <cstddef>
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
<Props_Generic Name="Mod_Static"><LandBehavior>LAND_OBSTACLE, GARRISON_STRUCTURE</LandBehavior>
  <Garrison_Category>Infantry, Vehicle</Garrison_Category><Num_Garrison_Slots>7</Num_Garrison_Slots>
  <Num_Garrison_Guns>3</Num_Garrison_Guns><Garrison_Radius>9</Garrison_Radius>
  <Garrison_Enter_Dist>4</Garrison_Enter_Dist><Garrison_Exit_Dist>12</Garrison_Exit_Dist>
  <Garrison_Bone_Names>Root, HP_F-L_BONE</Garrison_Bone_Names>
  <Land_Model_Name>test_frigate</Land_Model_Name><Scale_Factor>2</Scale_Factor>
  <Obstacle_Width>60</Obstacle_Width><Obstacle_Height>100</Obstacle_Height>
  <Obstacle_X_Offset>-30</Obstacle_X_Offset><Obstacle_Y_Offset>-50</Obstacle_Y_Offset>
  <Fine_Tune_Occupied_Passability>No</Fine_Tune_Occupied_Passability>
</Props_Generic>
<Props_Generic Name="Mod_Proxy_Static"><LandBehavior>LAND_OBSTACLE</LandBehavior><Obstacle_Proxy_Type>Mod_Static</Obstacle_Proxy_Type>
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
<Container Name="Land_Trooper_Team"><LandBehavior>LAND_TEAM_CONTAINER_LOCOMOTOR, GARRISON_UNIT</LandBehavior><Garrison_Category>Infantry</Garrison_Category><Garrison_Value>2</Garrison_Value><Max_Speed> .8 </Max_Speed></Container>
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
  <Land_Model_Name>test_frigate</Land_Model_Name><Max_Speed>1</Max_Speed><Max_Rate_Of_Turn>2</Max_Rate_Of_Turn>
  <Walk_Animation_Speed>0.3</Walk_Animation_Speed><Crouch_Animation_Speed>0.4</Crouch_Animation_Speed>
  <Rotation_Animation_Speed>0.5</Rotation_Animation_Speed><Max_Rate_Of_Roll>2</Max_Rate_Of_Roll><Bank_Turn_Angle>35</Bank_Turn_Angle>
  <Custom_Hard_XExtent>-0.4</Custom_Hard_XExtent><Custom_Hard_YExtent>-0.4</Custom_Hard_YExtent>
  <Min_Speed_Fraction_For_Turn> .25 </Min_Speed_Fraction_For_Turn><Close_Enough_Angle_For_Move_Start> 45 </Close_Enough_Angle_For_Move_Start>
  <UnitCollisionClass>Vehicle</UnitCollisionClass></GroundVehicle>
<GroundCompany Name="Mod_Siege_Tank_Company"><Company_Units>Mod_Siege_Tank</Company_Units></GroundCompany>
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
    "Mod_Siege_Tank_Company", "Mod_Model_Guard_Company", "Mod_Blank_Flags_Company", "Land_TBD_Company"};

Loaded load_types(const std::filesystem::path& root, const BattleDomain domain, std::vector<std::string> types,
    std::vector<std::string> obstacles = {"Mod_Static", "Mod_Proxy_Static", "Mod_Bad_Static"}) {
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
  </Unit_Abilities_Data>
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
  <Abilities SubObjectList="Yes">
    <Permanent_Weapon_Swap_Ability Name="Shoot_Swap">
      <Activation_Style>Ground_Automatic</Activation_Style><Weapon_Index>1</Weapon_Index>
      <Initially_Enabled>Yes</Initially_Enabled>
    </Permanent_Weapon_Swap_Ability>
  </Abilities>
</Props_Generic>
<Props_Generic Name="Shoot_Bad_Swap_Gun"><LandBehavior>LAND_OBSTACLE</LandBehavior>
  <Land_Model_Name>test_frigate</Land_Model_Name><Scale_Factor>1</Scale_Factor>
  <Tactical_Health>80</Tactical_Health><Armor_Type>Armor_Tank</Armor_Type><Damage_Type>Damage_Blaster</Damage_Type>
  <Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <Targeting_Max_Attack_Distance>120</Targeting_Max_Attack_Distance>
  <Projectile_Types>Shoot_Proj_Blaster</Projectile_Types>
  <Projectile_Fire_Recharge_Seconds>2</Projectile_Fire_Recharge_Seconds>
  <Projectile_Fire_Pulse_Count>1</Projectile_Fire_Pulse_Count>
  <Projectile_Fire_Pulse_Delay_Seconds>.2</Projectile_Fire_Pulse_Delay_Seconds>
  <Abilities SubObjectList="Yes">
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
)xml");
    write_fixture(tree.root, xml);
    const auto loaded = load_types(tree.root, BattleDomain::land,
        {"Reveal_Full", "Reveal_Shared_List", "Reveal_Without_Range", "Range_Without_Reveal", "Space_Range_Only"}, {});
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
}

void land_combat_rows() {
    using eawr::sim::tactical::object_weapon;
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), combat_xml());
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
        "<Spread_Out_Spacing_Coefficient>1.8</Spread_Out_Spacing_Coefficient></GameConstants>");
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
            && bound.land.weapon_swaps.front().permanent == std::optional<std::uint8_t>(1)
            && bound.land.ability_effects->find(eawr::sim::tactical::AbilityKind::swap_weapons) != nullptr
            && bound.land.ability_effects->find(eawr::sim::tactical::AbilityKind::rocket_attack) != nullptr,
        "WLAB-19/71: the weapon swap rows and the ROCKET_ATTACK and SWAP_WEAPONS effects bind into the content");
    const auto* trooper_life = durability_row(bound.durability, "Shoot_Trooper");
    const auto* tank_life = durability_row(bound.durability, "Shoot_Tank_Mod");
    // The land health multiplier is the fixture's 1.5.
    expect(trooper_life && trooper_life->max_hull == number(72) && trooper_life->max_shields == Fixed{}
            && tank_life && tank_life->max_hull == number(225) && durability_row(bound.durability, "Shoot_Wall"),
        "LS-P1: durability rows scale health by the land multiplier and carry no shield");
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
    const std::array<std::string, 1> tank_selected{"Mod_Siege_Tank_Company"};
    const auto tank_bound = eawr::skirmish::build_land_bindings(tables, tank_selected, inputs);
    expect(tank_bound && tank && tank->locomotion.front().collision_x && tank->locomotion.front().collision_y && tank_bound.value().land.companies.front().members.front().hard_x == *tank->locomotion.front().collision_x
        && tank_bound.value().land.companies.front().members.front().hard_y == *tank->locomotion.front().collision_y,
        "LSL-04: RaW Siege_Tank -0.4 hard extents bind with the model collision extents");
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
  <Hides_When_Built_On>Yes</Hides_When_Built_On><Visible_To_Enemies_When_Empty>Yes</Visible_To_Enemies_When_Empty>
  <Capture_Point_Radius>100</Capture_Point_Radius><Capture_Point_Transition_Time_Seconds>5</Capture_Point_Transition_Time_Seconds>
  <Ownership_Sticks>Yes</Ownership_Sticks></GroundBuildable>
<GroundBuildable Name="UC_Child"><Behavior>TACTICAL_UNDER_CONSTRUCTION</Behavior>
  <Tactical_Buildable_Constructed>Done_Child</Tactical_Buildable_Constructed>
  <Tactical_Build_Cost_Multiplayer>850</Tactical_Build_Cost_Multiplayer>
  <Tactical_Build_Time_Seconds>23</Tactical_Build_Time_Seconds><Tactical_Health>200</Tactical_Health></GroundBuildable>
<GroundStructure Name="Done_Child"><Tactical_Health>200</Tactical_Health>
  <Abilities SubObjectList="Yes"><Income_Stream_Ability Name="Income"><Base_Income_Value>45</Base_Income_Value>
    <Base_Interval_In_Secs>5</Base_Interval_In_Secs></Income_Stream_Ability></Abilities></GroundStructure>
)xml");
    write_fixture(tree.root, xml);
    write(tree.root / "XML" / "FactionFiles.xml", "<Faction_Files><File>pad_factions.xml</File></Faction_Files>");
    write(tree.root / "XML" / "pad_factions.xml", "<Factions><Faction Name=\"Rebel\" /></Factions>");
    const auto loaded = load_types(tree.root, BattleDomain::land, {"Pad_Faction", "Pad_Structure", "Pad_Capture"}, {});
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
  <Tactical_Buildable_Objects_Multiplayer>Rebel, Shoot_Priced_Company, Shoot_Free_Company</Tactical_Buildable_Objects_Multiplayer>
</GroundStructure>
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
    expect(factory && factory->production.buildable.size() == 1 && factory->production.buildable.front().types.size() == 2
            && factory->production.buildable.front().types.front() == "Shoot_Priced_Company",
        "LR4-01: a completed land structure that authors a menu reads it (it is neither a pad nor a construction child)");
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
<GroundVehicle Name="Ovr_Transport"><Landing_Transport_Variant>Ovr_Lander</Landing_Transport_Variant></GroundVehicle>
<GroundVehicle Name="Ovr_Lander"><Land_Model_Name>test_frigate</Land_Model_Name>
  <Land_Model_Anim_Override_Name>Ovr_Stem.ALO</Land_Model_Anim_Override_Name><Is_Valid_Target>Yes</Is_Valid_Target></GroundVehicle>
<GroundVehicle Name="Plain_Transport"><Land_Model_Name>test_frigate</Land_Model_Name><Is_Valid_Target>No</Is_Valid_Target></GroundVehicle>
<GroundCompany Name="Ovr_Company"><Company_Transport_Unit>Ovr_Transport</Company_Transport_Unit><Company_Units>Land_Walker</Company_Units></GroundCompany>
<GroundCompany Name="Plain_Company"><Company_Transport_Unit>Plain_Transport</Company_Transport_Unit><Company_Units>Land_Walker</Company_Units></GroundCompany>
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
    expect(overridden->landing.landing_clip_frames == 1 && overridden->landing.takeoff_clip_frames == 1
            && overridden->landing.landing_clip_fps.raw() > 0 && overridden->landing.takeoff_clip_fps.raw() > 0
            && overridden->landing.valid_target,
        "LR5-09/18: an override-only asset supplies the landing and takeoff clips (the override stem replaces the model stem)");
    expect(!plain->landing.valid_target && plain->landing.landing_clip_frames == 0 && plain->landing.takeoff_clip_frames == 0,
        "LR5-05: without the override the model stem names no clip and the phases are skipped");
}

void land_capture_influence() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), R"xml(
<GroundInfantry Name="Capture_Enabled"><LandBehavior>LAND_TEAM_INFANTRY_LOCOMOTOR</LandBehavior></GroundInfantry>
<GroundInfantry Name="Capture_Disabled"><LandBehavior>LAND_TEAM_INFANTRY_LOCOMOTOR</LandBehavior><Influences_Capture_Point>No</Influences_Capture_Point></GroundInfantry>
<GroundCompany Name="Capture_Direct"><MovementClass>Infantry</MovementClass><Influences_Capture_Point>No</Influences_Capture_Point></GroundCompany>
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
}

void land_companies() {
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
    auto repriced_bribe = tables;
    repriced_bribe.units.front().tactical_bribe_cost = Fixed::from_integer(99).value();
    expect(eawr::units::content_identity(repriced_bribe) != eawr::units::content_identity(tables),
        "bribe prices bind into content identity");
    expect(tables.land_static_objects.size() == 3, "land scene object types decode separately from companies");
    if (tables.land_static_objects.size() == 3) {
        const auto& prop = tables.land_static_objects[0];
        expect(prop.garrison.host && prop.garrison.slots == 7 && prop.garrison.guns == 3
            && prop.garrison.categories.size() == 2 && prop.garrison.radius == Fixed::from_integer(9).value()
            && prop.garrison.enter_distance == Fixed::from_integer(4).value()
            && prop.garrison.exit_distance == Fixed::from_integer(12).value(),
            "G-01: static host retains authored containment values");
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
                auto& data = variant.land_companies.front().locomotion.front();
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
    land_combat_rows();
    land_selection_rows();
    land_reveal_rows();
    land_static_reveal_rows();
    land_pad_rows();
    land_producer_rows();
    land_object_scripts();
    land_starting_units();
    land_company_build_time_fraction();
    land_static_capture_defaults();
    land_static_pad_collision();
    land_landing_clip_override();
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
    std::size_t refused = 0;
    for (const auto& id : input.types) {
        if (company(tables, id)) continue;
        ++refused;
        expect(false, "L2a: installed company decodes: " + id);
    }
    expect(refused == 0 && tables.land_companies.size() == input.types.size(), "L2a: every installed company decodes once");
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
}

} // namespace unit_tables_test_support
