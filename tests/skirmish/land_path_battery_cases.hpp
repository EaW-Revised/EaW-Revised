#pragma once

#include <array>
#include <string_view>

namespace land_path_battery {
struct Click {
    std::string_view kind;
    int x;
    int y;
};

struct Point {
    double x;
    double y;
};

struct MapCases {
    std::string_view name;
    Point start;
    std::array<Point, 2> past_buildings;
    std::array<Click, 18> clicks;
};

// Fixed world coordinates, shared by every unit and both builds. A cliff/water order
// crosses restricted cells on a straight line from the map's Team 00 spawn. Choke
// endpoints are walkable cells between restricted cells less than 80 units apart.
// Two further orders pass the nearest and next-nearest authored base buildings.
inline constexpr std::array<MapCases, 3> maps{{
    {"naboo", {1369.92, 3477.11}, {{{1535.99, 3543.98}, {1244.54, 3954.02}}}, {{
        {"short", 1440, 3360}, {"short", 1440, 3640}, {"short", 1500, 3600},
        {"short", 1360, 3300}, {"long", 2060, 3700}, {"long", 1020, 2600},
        {"long", 2500, 3400}, {"long", 2360, 3520}, {"blocked", 1060, 3400},
        {"blocked", 560, 3660}, {"blocked", 2040, 3940}, {"cliff_detour", 920, 2660},
        {"cliff_detour", 740, 3440}, {"terrain_detour", 580, 3600}, {"terrain_detour", 1060, 2580},
        {"choke", 2040, 3780}, {"choke", 1080, 3440}, {"choke", 1020, 3240},
    }}},
    {"tatooine", {858.453, 1617.2}, {{{806.286, 1794.12}, {1038.92, 1318.56}}}, {{
        {"short", 920, 1700}, {"short", 940, 1560}, {"short", 840, 1520},
        {"short", 960, 1480}, {"long", 1520, 1080}, {"long", 700, 2660},
        {"long", 1480, 2280}, {"long", 740, 2460}, {"blocked", 1160, 1700},
        {"blocked", 1160, 2020}, {"blocked", 1220, 1420}, {"cliff_detour", 1460, 1180},
        {"cliff_detour", 1080, 760}, {"terrain_detour", 1900, 1620}, {"terrain_detour", 1740, 1720},
        {"choke", 1140, 1660}, {"choke", 1120, 2400}, {"choke", 1680, 1340},
    }}},
    {"endor", {1020.0, 3140.0}, {{{1553.8, 3001.84}, {881.744, 3255.22}}}, {{
        {"short", 1360, 3200}, {"short", 1380, 3060}, {"short", 1440, 3060},
        {"short", 1280, 3020}, {"long", 720, 3640}, {"long", 1160, 2200},
        {"long", 380, 2840}, {"long", 1860, 2280}, {"blocked", 1840, 2700},
        {"blocked", 1680, 3820}, {"blocked", 920, 2820}, {"cliff_detour", 1680, 4080},
        {"cliff_detour", 2280, 3340}, {"water_detour", 2180, 3260}, {"water_detour", 2100, 3260},
        {"choke", 960, 3560}, {"choke", 1000, 3640}, {"choke", 920, 3720},
    }}},
}};

inline constexpr std::array<std::string_view, 6> companies{
    "Imperial_Stormtrooper_Squad", "Imperial_Heavy_Scout_Squad", "Imperial_Armor_Group",
    "Imperial_Heavy_Assault_Company", "Darth_Team", "Imperial_Light_Scout_Squad"};

// Matched stock orders with the engine terrain bits and authored occupation grids (WLPA-01..11, WLPA-06). Each row follows the map's 18 clicks, then
// the two calculated goals in building-distance order. Within one terrain cell
// use the strict arrival threshold. Otherwise round the recorded error up.
// Keep unfinished orders visible until a reviewed movement change fixes them.
struct ExpectedEnd {
    std::string_view cause;
    double max_distance;
};

struct UnitOrders {
    std::string_view map;
    std::string_view company;
    std::string_view member;
    std::array<ExpectedEnd, 20> ends;
};

inline constexpr ExpectedEnd cell{"ok", 20};
inline constexpr std::array<UnitOrders, 18> expected_orders{{
    {"endor", "Darth_Team", "Darth_Vader", {{
        cell, cell, cell, cell,
        cell, cell, cell, cell,
        {"destination_moved_near/blocked_terrain", 114}, {"destination_moved_far/blocked_terrain", 157},
        {"destination_moved_near/blocked_terrain", 73},
        cell, cell, cell, cell,
        {"ok", 40}, {"destination_moved_near/dynamic_block", 45}, cell,
        cell, cell,
    }}},
    {"endor", "Imperial_Armor_Group", "M1_Repulsor_Tank", {{
        cell, cell, cell, cell,
        cell, cell, cell, cell,
        {"destination_moved_near/blocked_terrain", 114}, {"ok", 29}, {"destination_moved_near/blocked_terrain", 73},
        cell, cell, cell, cell,
        {"destination_moved_near/dynamic_block", 90}, {"destination_moved_near/dynamic_block", 114}, cell,
        cell, cell,
    }}},
    {"endor", "Imperial_Heavy_Assault_Company", "AT_AT_Walker", {{
        cell, cell, cell, cell,
        cell, cell, cell, cell,
        {"destination_moved_near/blocked_terrain", 114}, {"destination_moved_far/blocked_terrain", 157},
        {"destination_moved_near/blocked_terrain", 73},
        cell, cell, cell, cell,
        {"destination_moved_far/dynamic_block", 200}, {"destination_moved_near/dynamic_block", 114}, cell,
        cell, cell,
    }}},
    {"endor", "Imperial_Heavy_Scout_Squad", "AT_ST_Walker", {{
        cell, cell, cell, cell,
        cell, cell, cell, cell,
        {"destination_moved_near/blocked_terrain", 114}, {"destination_moved_far/blocked_terrain", 157},
        {"destination_moved_near/blocked_terrain", 73},
        cell, cell, cell, cell,
        {"destination_moved_near/dynamic_block", 90}, {"destination_moved_near/dynamic_block", 114}, cell,
        cell, cell,
    }}},
    {"endor", "Imperial_Light_Scout_Squad", "Scout_Trooper", {{
        cell, cell, cell, cell,
        cell, cell, cell, cell,
        {"destination_moved_near/blocked_terrain", 114}, {"ok", 29}, {"destination_moved_near/blocked_terrain", 73},
        cell, cell, cell, cell,
        {"destination_moved_near/dynamic_block", 90}, {"destination_moved_near/dynamic_block", 114}, cell,
        cell, cell,
    }}},
    {"endor", "Imperial_Stormtrooper_Squad", "Squad_Stormtrooper", {{
        cell, cell, cell, cell,
        cell, cell, cell, cell,
        {"destination_moved_near/blocked_terrain", 114}, {"destination_moved_far/blocked_terrain", 157},
        {"destination_moved_near/blocked_terrain", 73},
        cell, cell, cell, cell,
        {"ok", 40}, {"destination_moved_near/dynamic_block", 45}, cell,
        cell, cell,
    }}},
    {"naboo", "Darth_Team", "Darth_Vader", {{
        cell, cell, cell, cell,
        cell, cell, cell, cell,
        {"ok", 29}, {"ok", 29}, {"destination_moved_far/blocked_terrain", 160},
        cell, cell, cell, cell,
        cell, cell, {"destination_moved_near/dynamic_block", 64},
        cell, cell,
    }}},
    {"naboo", "Imperial_Armor_Group", "M1_Repulsor_Tank", {{
        cell, cell, {"ok", 40}, cell,
        cell, cell, cell, cell,
        {"ok", 29}, {"ok", 29}, {"destination_moved_far/blocked_terrain", 160},
        cell, cell, cell, cell,
        cell, cell, {"destination_moved_near/dynamic_block", 64},
        {"destination_moved_though_click_legal/open_clear", 88}, cell,
    }}},
    {"naboo", "Imperial_Heavy_Assault_Company", "AT_AT_Walker", {{
        cell, cell, cell, cell,
        cell, cell, cell, cell,
        {"ok", 29}, {"ok", 29}, {"destination_moved_far/blocked_terrain", 241.31},
        cell, cell, cell, cell,
        {"destination_moved_though_click_legal/near_obstacle", 102.58}, cell, {"destination_moved_near/dynamic_block", 64},
        cell, cell,
    }}},
    {"naboo", "Imperial_Heavy_Scout_Squad", "AT_ST_Walker", {{
        cell, cell, cell, cell,
        cell, cell, cell, cell,
        // A walker comes to rest within half a unit of its route end, here 160 from the click.
        {"ok", 29}, {"ok", 29}, {"destination_moved_far/blocked_terrain", 161.1},
        cell, cell, cell, cell,
        cell, cell, {"destination_moved_near/dynamic_block", 64},
        cell, cell,
    }}},
    {"naboo", "Imperial_Light_Scout_Squad", "Scout_Trooper", {{
        cell, cell, cell, cell,
        cell, cell, cell, cell,
        {"ok", 29}, {"ok", 29}, {"destination_moved_far/blocked_terrain", 160},
        cell, cell, cell, cell,
        cell, cell, {"destination_moved_near/dynamic_block", 64},
        cell, cell,
    }}},
    {"naboo", "Imperial_Stormtrooper_Squad", "Squad_Stormtrooper", {{
        cell, cell, cell, cell,
        cell, cell, cell, cell,
        {"ok", 29}, {"ok", 29}, {"destination_moved_far/blocked_terrain", 160},
        cell, cell, cell, cell,
        cell, cell, {"destination_moved_near/dynamic_block", 64},
        cell, cell,
    }}},
    {"tatooine", "Darth_Team", "Darth_Vader", {{
        cell, cell, cell, cell,
        cell, cell, cell, cell,
        {"ok", 29}, {"ok", 29}, {"destination_moved_near/blocked_terrain", 85},
        cell, cell, cell, cell,
        cell, {"destination_moved_near/dynamic_block", 114}, cell,
        cell, cell,
    }}},
    {"tatooine", "Imperial_Armor_Group", "M1_Repulsor_Tank", {{
        cell, cell, cell, cell,
        cell, cell, cell, cell,
        {"ok", 29}, {"ok", 29}, {"destination_moved_near/blocked_terrain", 85},
        cell, cell, cell, cell,
        cell, {"destination_moved_near/dynamic_block", 114}, cell,
        cell, cell,
    }}},
    {"tatooine", "Imperial_Heavy_Assault_Company", "AT_AT_Walker", {{
        cell, cell, cell, cell,
        cell, cell, cell, cell,
        {"ok", 29}, {"ok", 29}, {"destination_moved_near/blocked_terrain", 85},
        cell, cell, cell, cell,
        cell, {"destination_moved_near/dynamic_block", 114}, cell,
        cell, cell,
    }}},
    {"tatooine", "Imperial_Heavy_Scout_Squad", "AT_ST_Walker", {{
        cell, cell, cell, cell,
        cell, cell, cell, cell,
        {"ok", 29}, {"ok", 29}, {"destination_moved_near/blocked_terrain", 85},
        cell, cell, cell, cell,
        cell, {"destination_moved_near/dynamic_block", 114}, cell,
        cell, cell,
    }}},
    {"tatooine", "Imperial_Light_Scout_Squad", "Scout_Trooper", {{
        cell, cell, cell, cell,
        cell, cell, cell, cell,
        {"ok", 29}, {"ok", 29}, {"destination_moved_near/blocked_terrain", 85},
        cell, cell, cell, cell,
        cell, {"destination_moved_near/dynamic_block", 114}, cell,
        cell, cell,
    }}},
    {"tatooine", "Imperial_Stormtrooper_Squad", "Squad_Stormtrooper", {{
        cell, cell, cell, cell,
        cell, cell, cell, cell,
        {"ok", 29}, {"ok", 29}, {"destination_moved_near/blocked_terrain", 85},
        cell, cell, cell, cell,
        cell, {"destination_moved_near/dynamic_block", 114}, cell,
        cell, cell,
    }}},
}};
} // namespace land_path_battery
