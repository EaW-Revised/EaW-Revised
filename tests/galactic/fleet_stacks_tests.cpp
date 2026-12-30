#include "galactic/fleet_stacks.hpp"
#include "galactic/fleet_member_placement.hpp"
#include "galactic/transit_marker_pick.hpp"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <array>
#include <cassert>
#include <span>
#include <optional>
#include <map>
#include <limits>
#include <string>
#include <vector>

using namespace eawr::viewer::galactic;
using eawr::sim::galactic::ObservedFleet;
using eawr::sim::galactic::ObservedFleetGroup;

namespace {
ObservedFleetGroup group(const std::size_t count, const eawr::sim::galactic::TypeId type,
    const eawr::sim::galactic::FleetId fleet) {
    ObservedFleetGroup row;
    row.count = count; row.type = type; row.fleet = fleet; row.representative = type * 10U;
    return row;
}
ObservedFleet local_card(const eawr::sim::galactic::FleetId fleet, const std::uint8_t slot,
    std::vector<ObservedFleetGroup> groups) {
    ObservedFleet card;
    card.fleet = fleet; card.planet = 101; card.owner = 1; card.orbit_slot = slot; card.local = true;
    for (const auto& row : groups) card.count += row.count;
    card.groups = std::move(groups);
    return card;
}
std::vector<const ObservedFleet*> view(const std::vector<ObservedFleet>& cards) {
    std::vector<const ObservedFleet*> result;
    for (const auto& card : cards) result.push_back(&card);
    return result;
}
}

int case_galactic_fleet_stacks_tests() {
    {
        // #10304: the transit marker pick. Camera at the origin looking down -Z; the viewport centre is the straight-ahead point.
        TransitPickCamera camera;
        camera.eye = {0, 0, 0}; camera.forward = {0, 0, -1}; camera.right = {1, 0, 0}; camera.up = {0, 1, 0};
        camera.tangent = 0.5F; camera.width = 1000; camera.height = 500; camera.near_plane = 1;
        const std::vector<TransitPickMarker> markers{{7, {0, 0, -100}}, {3, {50, 0, -100}}, {9, {0, 0, 100}}};
        // depth 100: scale = 500 / (2 * 100 * 0.5) = 5 px per unit, so fleet 3 sits 250 px right of the centre.
        assert(pick_transit_marker(markers, camera, 500, 250, 24) == std::optional<std::uint64_t>{7});
        assert(pick_transit_marker(markers, camera, 740, 250, 24) == std::optional<std::uint64_t>{3});
        assert(!pick_transit_marker(markers, camera, 600, 250, 24));       // between the two, outside both radii
        assert(!pick_transit_marker(markers, camera, 500, 300, 24));       // 50 px below the marker
        assert(pick_transit_marker(markers, camera, 500, 270, 24) == std::optional<std::uint64_t>{7}); // 20 px below still hits
        // a marker behind the camera is never picked, even where its mirror projection would land.
        assert(!pick_transit_marker(std::vector<TransitPickMarker>{{9, {0, 0, 100}}}, camera, 500, 250, 24));
        // equal distance: the lower fleet id wins whatever the order.
        const std::vector<TransitPickMarker> twins{{8, {0, 0, -100}}, {2, {0, 0, -100}}};
        assert(pick_transit_marker(twins, camera, 500, 250, 24) == std::optional<std::uint64_t>{2});
        assert(!pick_transit_marker({}, camera, 500, 250, 24));
        camera.tangent = 0;
        assert(!pick_transit_marker(markers, camera, 500, 250, 24));
    }
    {
        // GHUD-S97: whole/Ctrl stacks vacate; an ordinary member retains the
        // remainder only when the authored component requests ghost art.
        assert((fleet_drag_counts(9, false, true) == std::pair<std::size_t, std::size_t>{9, 0}));
        assert((fleet_drag_counts(9, true, true) == std::pair<std::size_t, std::size_t>{1, 8}));
        assert((fleet_drag_counts(2, true, true) == std::pair<std::size_t, std::size_t>{1, 1}));
        assert((fleet_drag_counts(1, true, true) == std::pair<std::size_t, std::size_t>{1, 0}));
        assert((fleet_drag_counts(9, true, false) == std::pair<std::size_t, std::size_t>{1, 0}));
        assert((fleet_drag_counts(0, true, true) == std::pair<std::size_t, std::size_t>{0, 0}));
    }
    {
        // GHUD-S87: renamed synthetic types, saved source and destination order.
        namespace ui = eawr::presentation::ui;
        using eawr::sim::EntityId;
        const std::vector<std::optional<ui::FleetCellCoordinate>> cells{
            ui::FleetCellCoordinate{0,0}, ui::FleetCellCoordinate{0,1}, ui::FleetCellCoordinate{0,2},
            ui::FleetCellCoordinate{0,3}, ui::FleetCellCoordinate{1,0}, ui::FleetCellCoordinate{1,1},
            ui::FleetCellCoordinate{1,2}, ui::FleetCellCoordinate{1,3}};
        const std::vector<std::optional<eawr::sim::galactic::TypeId>> types{471, 902, 471};
        const std::vector<ui::FleetCellIcon> kept{{26,26,2,false}, {26,26,3,false}, {26,26,6,false}};
        const ui::FleetCellIcon moving{26,26,{},false};
        const auto join = fleet_member_cell_drop(cells, types, kept, moving, 471, 2);
        assert(join == 2);
        const std::vector<EntityId> incoming{81,82,83}, matching{91,92};
        std::map<EntityId, std::int64_t> indices{{81,0},{82,4},{83,5},{91,2},{92,6},{93,3},{84,0}};
        remember_fleet_member_drop(indices, incoming, matching, *join);
        for (const auto id : {81U,82U,83U,91U,92U}) assert(indices.at(id) == 2);
        assert(indices.at(93) == 3 && indices.at(84) == 0); // other type and source remainder
        namespace gc = eawr::sim::galactic;
        gc::ObserverSetup observer; observer.human_observers = {1}; observer.solo_reference_human = 1;
        observer.players = {{1,false,false,0,0,{}}};
        observer.planets = {{10,1,1,1,1}};
        auto observations = std::make_shared<std::vector<gc::ObservedPlanet>>();
        gc::ObservedPlanet seen; seen.player = 1; seen.planet = 10;
        observations->push_back(seen);
        const gc::GalacticSnapshot snapshot(0, {}, {{1,1,0}}, {{10,{},1}}, {},
            {{11,1,10,{{81,471},{82,471},{83,471},{91,471},{92,471},{93,902}},0},
             {12,1,10,{{84,471}},1}}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, observer, {}, {}, {}, observations);
        const auto bytes = snapshot.canonical_bytes();
        const std::vector<std::pair<EntityId,std::int64_t>> remembered(indices.begin(), indices.end());
        const std::array<gc::FleetDisplayVisibility,1> sight{{{10,true}}};
        const auto projected = gc::observed_fleets(snapshot, 1, {}, 8, sight, {}, remembered);
        assert(projected.cards.size() == 2 && projected.cards[0].groups.size() == 2);
        assert(projected.cards[0].groups[0].type == 471 && projected.cards[0].groups[0].count == 5
            && projected.cards[0].groups[0].gui_index == 2);
        assert(projected.cards[0].groups[1].type == 902 && projected.cards[0].groups[1].gui_index == 3);
        assert(projected.cards[1].groups[0].count == 1 && projected.cards[1].groups[0].gui_index == 0);
        assert(snapshot.canonical_bytes() == bytes);
        const auto free = fleet_member_cell_drop(cells, types, kept, moving, 471, 7);
        assert(free == 7); // explicit safe cell gathers destination type
        // GHUD-S105: an occupied target joins the existing stack, even on a full grid.
        const auto blocked = fleet_member_cell_drop(cells, types, kept, moving, 471, 3);
        assert(blocked == 2);
        assert(fleet_member_cell_drop(cells, types, kept, moving, 999, 3) == 1); // new type: nearest free
        const std::array<ui::FleetCellIcon, 2> full{{{26,26,0,false}, {26,26,1,false}}};
        assert(fleet_member_cell_drop(std::span{cells}.first(2), std::span{types}.first(2), full, moving, 471, 1) == 0);
        indices = {{81,0},{91,2},{92,6},{93,3},{84,0}};
        const std::vector<EntityId> single{81};
        remember_fleet_member_drop(indices, single, matching, *blocked);
        assert(indices.at(81) == 2 && indices.at(91) == 2 && indices.at(92) == 2 && indices.at(93) == 3 && indices.at(84) == 0);
        const std::vector<ui::FleetCellIcon> wide{{52,26,0,false}};
        const std::vector<std::optional<eawr::sim::galactic::TypeId>> wide_type{471};
        const auto anchor = fleet_member_cell_drop(cells, wide_type, wide, wide.front(), 471, 0);
        assert(anchor == 0);
        const auto neighbour = fleet_member_cell_drop(cells, wide_type, wide, moving, 471, 1);
        assert(neighbour == 0); // same-type footprint is reserved
        // The right half of a visible wide stack is its native receive button,
        // not an explicit drop onto the hidden reserved authored neighbour.
        const std::array<ui::PixelRect,3> buttons{{{100,200,52,26},{},{152,200,26,26}}};
        const auto hit = fleet_member_target_cell(1, buttons, {139,213});
        assert(hit == 0);
        const auto linked_join = fleet_member_cell_drop(cells, wide_type, wide, wide.front(), 471, hit);
        assert(linked_join == 0);
        assert(fleet_member_target_cell(2, buttons, {165,213}) == 2); // other visible button
        assert(fleet_member_target_cell(3, buttons, {191,213}) == 3); // empty authored cell
        assert(fleet_member_target_cell(1, {}, {139,213}) == 1); // hidden linked button cannot receive
        assert(!fleet_member_cell_drop(cells, types, kept, moving, 471, cells.size()));
        const auto empty = fleet_member_cell_drop(cells, {}, {}, moving, 471, 5);
        assert(empty == 5);
    }
    // Ranking neither quantizes tiny authored values nor clamps large ones.
    // Integer comparisons agree with native finite binary32 comparisons.
    const std::array<float, 8> values{-std::numeric_limits<float>::max(), -1.0F, -0.0F, 0.0F,
        std::numeric_limits<float>::denorm_min(), 1.0F, 1.0e20F, std::numeric_limits<float>::max()};
    for (const auto first : values) for (const auto second : values) {
        const auto left = stack_health_rank(first), right = stack_health_rank(second);
        assert(left && right);
        assert((*left < *right) == (first < second));
        assert((*left == *right) == (first == second));
    }
    assert(!stack_health_rank(std::nullopt));
    assert(!stack_health_rank(std::numeric_limits<float>::quiet_NaN()));
    assert(!stack_health_rank(std::numeric_limits<float>::infinity()));
    constexpr std::size_t textures = 6; // fleet_empty plus fleet_stacks_01..05
    const std::map<eawr::sim::galactic::TypeId, float> hull{{1000, 9000.0F}, {1002, 2500.0F}, {1003, 40000.0F}};
    const StackHealth health = [&](const eawr::sim::galactic::TypeId type) -> std::optional<float> {
        const auto found = hull.find(type);
        return found == hull.end() ? std::nullopt : std::optional<float>(found->second);
    };

    // WGUI-92: ceiling of count / 5, capped at the last texture.
    assert(stack_texture_index(1, textures) == 1 && stack_texture_index(5, textures) == 1);
    assert(stack_texture_index(6, textures) == 2 && stack_texture_index(25, textures) == 5);
    assert(stack_texture_index(26, textures) == 5 && stack_texture_index(1000, textures) == 5);
    assert(stack_texture_index(0, textures) == 0 && stack_texture_index(3, 0) == 0);

    {
        // Local only: slot s fills icon s. Slot 0 holds two fleets (merged card),
        // slot 1 holds two fleets of which only the first draws.
        std::vector<ObservedFleet> cards;
        cards.push_back(local_card(601, 0, {group(3, 1000, 601), group(1, 1003, 601), group(2, 1002, 605)}));
        cards.push_back(local_card(602, 1, {group(2, 1002, 602), group(4, 1003, 610)}));
        cards.push_back(local_card(603, 2, {group(1, 1000, 603)}));
        auto icons = fleet_stack_icons(view(cards), health, textures);
        assert(icons.size() == 3);
        assert(icons[0].icon == 0 && icons[0].count == 6 && icons[0].texture == 2);
        assert(icons[0].best == eawr::sim::galactic::TypeId{1003}); // greatest hull among the groups
        assert(icons[0].fleet == eawr::sim::galactic::FleetId{601} && icons[0].local);
        assert(icons[1].icon == 1 && icons[1].count == 2 && icons[1].texture == 1);
        assert(icons[1].best == eawr::sim::galactic::TypeId{1002}); // the later fleet 610 is not drawn
        assert(icons[2].icon == 2 && icons[2].count == 1 && icons[2].best == eawr::sim::galactic::TypeId{1000});
        // #10014: the fleets are collected only on request: the ordinary (cached) icon build leaves them empty.
        assert(icons[0].fleets.empty() && icons[1].fleets.empty() && icons[2].fleets.empty());
        icons = fleet_stack_icons(view(cards), health, textures, std::nullopt, {}, true);
        // #10014: the debug ID viewer reads the fleets an icon stands for: a merged slot lists the card's fleet and each group's
        // once; a single-fleet icon names its first fleet only (fleet 610 is not drawn, so it is not named).
        using FleetList = std::vector<eawr::sim::galactic::FleetId>;
        assert((icons[0].fleets == FleetList{601, 605}));
        assert((icons[1].fleets == FleetList{602}));
        assert((icons[2].fleets == FleetList{603}));
    }
    {
        // #6122 (GHUDL-16, the debug build's best-ship helper): with the hero bit set the ranked hero wins the image even
        // against a much larger hull; the lowest Ranking_In_Category wins, the first group on a tie; no hero falls back to health.
        const std::map<eawr::sim::galactic::TypeId, std::int64_t> ranks{{1002, 7}, {1000, 3}, {1004, 3}};
        StackHeroPreference prefer{true, [&](const eawr::sim::galactic::TypeId type) -> std::optional<std::int64_t> {
            const auto found = ranks.find(type);
            return found == ranks.end() ? std::nullopt : std::optional<std::int64_t>(found->second);
        }};
        std::vector<ObservedFleet> cards;
        cards.push_back(local_card(601, 0, {group(2, 1003, 601), group(1, 1002, 601)})); // big ship + hero 1002
        auto icons = fleet_stack_icons(view(cards), health, textures, std::nullopt, {});
        assert(icons[0].best == eawr::sim::galactic::TypeId{1003}); // bit clear: the greatest hull
        icons = fleet_stack_icons(view(cards), health, textures, std::nullopt, prefer);
        assert(icons[0].best == eawr::sim::galactic::TypeId{1002}); // bit set: the hero, though its hull is smaller
        cards[0] = local_card(601, 0, {group(2, 1003, 601), group(1, 1002, 601), group(1, 1000, 601)});
        icons = fleet_stack_icons(view(cards), health, textures, std::nullopt, prefer);
        assert(icons[0].best == eawr::sim::galactic::TypeId{1000}); // lower ranking number wins over a larger hull
        cards[0] = local_card(601, 0, {group(1, 1004, 601), group(1, 1000, 601), group(1, 1003, 601)});
        icons = fleet_stack_icons(view(cards), health, textures, std::nullopt, prefer);
        assert(icons[0].best == eawr::sim::galactic::TypeId{1004}); // equal rank: the first group stays
        cards[0] = local_card(601, 0, {group(2, 1003, 601), group(1, 1005, 601)});
        icons = fleet_stack_icons(view(cards), health, textures, std::nullopt, prefer);
        assert(icons[0].best == eawr::sim::galactic::TypeId{1003}); // no hero in the fleet: the health winner
    }
    {
        // #6745: a hero the observer card publishes as carried (`overview_hero_type`) joins the visible groups' heroes, on a
        // local card and on a foreign one (the original's helper has no owner branch); the bit clear changes nothing.
        const std::map<eawr::sim::galactic::TypeId, std::int64_t> ranks{{1002, 7}, {1000, 3}};
        StackHeroPreference prefer{true, [&](const eawr::sim::galactic::TypeId type) -> std::optional<std::int64_t> {
            const auto found = ranks.find(type);
            return found == ranks.end() ? std::nullopt : std::optional<std::int64_t>(found->second);
        }};
        std::vector<ObservedFleet> cards;
        cards.push_back(local_card(601, 0, {group(2, 1003, 601)})); // a big ship only; a hero rides inside it
        cards[0].overview_hero_type = eawr::sim::galactic::TypeId{1002};
        auto icons = fleet_stack_icons(view(cards), health, textures, std::nullopt, {});
        assert(icons[0].best == eawr::sim::galactic::TypeId{1003}); // bit clear: the greatest hull
        icons = fleet_stack_icons(view(cards), health, textures, std::nullopt, prefer);
        assert(icons[0].best == eawr::sim::galactic::TypeId{1002}); // bit set: the carried hero wins
        cards[0] = local_card(601, 0, {group(2, 1003, 601), group(1, 1000, 601)}); // a visible hero of lower rank number
        cards[0].overview_hero_type = eawr::sim::galactic::TypeId{1002};
        icons = fleet_stack_icons(view(cards), health, textures, std::nullopt, prefer);
        assert(icons[0].best == eawr::sim::galactic::TypeId{1000}); // the lowest ranking wins between group and carried hero
        cards[0] = local_card(601, 0, {group(2, 1003, 601), group(1, 1002, 601)});
        cards[0].overview_hero_type = eawr::sim::galactic::TypeId{1000};
        icons = fleet_stack_icons(view(cards), health, textures, std::nullopt, prefer);
        assert(icons[0].best == eawr::sim::galactic::TypeId{1000}); // the carried hero outranks the visible one
        // A foreign card: the health-ranked overview image, or its hero with the bit set.
        ObservedFleet enemy;
        enemy.planet = 101; enemy.owner = 2; enemy.count = 5;
        enemy.overview_type = eawr::sim::galactic::TypeId{1003};
        enemy.overview_hero_type = eawr::sim::galactic::TypeId{1002};
        std::vector<ObservedFleet> foreign{enemy};
        icons = fleet_stack_icons(view(foreign), health, textures, std::nullopt, {});
        assert(icons.size() == 1 && icons[0].best == eawr::sim::galactic::TypeId{1003});
        icons = fleet_stack_icons(view(foreign), health, textures, std::nullopt, prefer);
        assert(icons.size() == 1 && icons[0].best == eawr::sim::galactic::TypeId{1002});
    }
    {
        // WGUI-92: an icon shows the stealth overlay only when every fleet it merges is all-stealth.
        std::vector<ObservedFleet> cards;
        cards.push_back(local_card(601, 0, {group(1, 1000, 601)}));
        cards.push_back(local_card(602, 1, {group(1, 1002, 602)}));
        cards.push_back(local_card(603, 2, {group(1, 1003, 603)}));
        cards[0].all_stealth = true; cards[2].all_stealth = true;
        auto icons = fleet_stack_icons(view(cards), health, textures);
        assert(icons.size() == 3 && icons[0].stealth && !icons[1].stealth && icons[2].stealth);
        // A second fleet at slot 0 that is not all-stealth (a merged card) clears the overlay.
        cards[0].all_stealth = false;
        icons = fleet_stack_icons(view(cards), health, textures);
        assert(!icons[0].stealth);
        // Another owner present: the right icon merges local slots 0 and 2, so one mixed card clears it.
        cards[0].all_stealth = true;
        ObservedFleet enemy;
        enemy.planet = 101; enemy.owner = 2; enemy.count = 3;
        cards.push_back(enemy);
        icons = fleet_stack_icons(view(cards), health, textures);
        assert(icons.size() == 3 && !icons[0].stealth && icons[2].stealth);
        cards[2].all_stealth = false;
        icons = fleet_stack_icons(view(cards), health, textures);
        assert(!icons[2].stealth);
    }
    {
        // Another owner present: foreign fleets merge into the left icon, local
        // slots 0 and 2 merge into the right one, slot 1 stays the centre.
        std::vector<ObservedFleet> cards;
        cards.push_back(local_card(601, 0, {group(3, 1000, 601)}));
        cards.push_back(local_card(602, 1, {group(1, 1002, 602)}));
        cards.push_back(local_card(603, 2, {group(4, 1003, 603)}));
        ObservedFleet enemy;
        enemy.planet = 101; enemy.owner = 2; enemy.count = 12; // count-only: no identity, no groups
        cards.push_back(enemy);
        const auto icons = fleet_stack_icons(view(cards), health, textures);
        assert(icons.size() == 3);
        assert(icons[0].icon == 0 && icons[0].owner == 2 && !icons[0].local);
        assert(icons[0].count == 12 && icons[0].texture == 3 && !icons[0].best);
        assert(icons[1].icon == 1 && icons[1].count == 1 && icons[1].best == eawr::sim::galactic::TypeId{1002});
        assert(icons[2].icon == 2 && icons[2].owner == 1 && icons[2].count == 7 && icons[2].texture == 2);
        assert(icons[2].best == eawr::sim::galactic::TypeId{1003});
        // GHUD-S76: a count-only stack still has its independent overview
        // representative; the card contents and identities remain hidden.
        cards.back().overview_type = 1000;
        const auto with_image = fleet_stack_icons(view(cards), health, textures);
        assert(with_image[0].best == eawr::sim::galactic::TypeId{1000});
        assert(with_image[0].contents.empty() && !with_image[0].fleet);
    }
    {
        // Unknown hulls fall back to the observer's first typed group; an
        // enemy's strongest-only group still names its ship.
        std::vector<ObservedFleet> cards;
        ObservedFleet enemy;
        enemy.planet = 101; enemy.owner = 2; enemy.count = 30;
        ObservedFleetGroup strongest = group(1, 4242, 0);
        strongest.fleet.reset(); strongest.strongest = true;
        enemy.groups = {strongest};
        cards.push_back(enemy);
        const auto icons = fleet_stack_icons(view(cards), health, textures);
        assert(icons.size() == 1 && icons[0].best == eawr::sim::galactic::TypeId{4242});
        assert(icons[0].texture == 5);
    }
    {
        // A presence-only enemy (no card, count unknown) still flips the planet
        // to the mixed layout: the enemy draws nothing and the local
        // slot 0 fleet moves to the right icon.
        std::vector<ObservedFleet> cards;
        cards.push_back(local_card(601, 0, {group(3, 1000, 601)}));
        const auto icons = fleet_stack_icons(view(cards), health, textures, eawr::sim::galactic::PlayerId{2});
        assert(icons.size() == 1);
        assert(icons[0].icon == 2 && icons[0].owner == 1 && icons[0].local && icons[0].count == 3);
        assert(icons[0].fleet == eawr::sim::galactic::FleetId{601});
        // A carded enemy keeps its own left icon when presence names it too.
        ObservedFleet enemy;
        enemy.planet = 101; enemy.owner = 2; enemy.count = 4;
        cards.push_back(enemy);
        const auto both = fleet_stack_icons(view(cards), health, textures, eawr::sim::galactic::PlayerId{2});
        assert(both.size() == 2 && both[0].count == 4 && both[0].texture == 1 && both[1].icon == 2);
        // Presence with no card at all draws nothing.
        const auto alone = fleet_stack_icons({}, health, textures, eawr::sim::galactic::PlayerId{3});
        assert(alone.empty());
    }
    {
        // Two other owners with cards, no local fleet: one icon each (lowest id left, next right), never one pooled
        // stack. Each icon keeps its owner, count and unit list; the card order does not matter.
        const auto foreign_card = [](const eawr::sim::galactic::PlayerId owner, const eawr::sim::galactic::FleetId fleet,
                                      std::vector<ObservedFleetGroup> groups) {
            ObservedFleet card;
            card.fleet = fleet; card.planet = 101; card.owner = owner;
            for (const auto& row : groups) card.count += row.count;
            card.groups = std::move(groups);
            return card;
        };
        std::vector<ObservedFleet> cards;
        cards.push_back(foreign_card(3, 703, {group(4, 1002, 703)}));
        cards.push_back(foreign_card(2, 702, {group(7, 1000, 702), group(1, 1003, 702)}));
        const auto icons = fleet_stack_icons(view(cards), health, textures);
        assert(icons.size() == 2);
        assert(icons[0].icon == 0 && icons[0].owner == 2 && !icons[0].local && icons[0].count == 8);
        assert(icons[0].fleet == eawr::sim::galactic::FleetId{702});
        assert((icons[0].contents == std::vector<FleetStackEntry>{{1000, 7, false}, {1003, 1, false}}));
        assert(icons[1].icon == 2 && icons[1].owner == 3 && !icons[1].local && icons[1].count == 4);
        assert(icons[1].fleet == eawr::sim::galactic::FleetId{703});
        assert((icons[1].contents == std::vector<FleetStackEntry>{{1002, 4, false}}));
        assert(icons[0].texture == 2 && icons[1].texture == 1);
        // Same cards, reverse arrival order: identical result.
        std::swap(cards[0], cards[1]);
        assert(fleet_stack_icons(view(cards), health, textures) == icons);
        // A presence row for one of them changes nothing.
        assert(fleet_stack_icons(view(cards), health, textures, eawr::sim::galactic::PlayerId{3}) == icons);

        // Plus a local fleet: foreign A left, local centre (every local slot merges), foreign B right.
        cards.push_back(local_card(601, 0, {group(3, 1000, 601)}));
        cards.push_back(local_card(603, 2, {group(2, 1002, 603)}));
        const auto three = fleet_stack_icons(view(cards), health, textures);
        assert(three.size() == 3);
        assert(three[0].icon == 0 && three[0].owner == 2 && three[0].count == 8);
        assert(three[1].icon == 1 && three[1].owner == 1 && three[1].local && three[1].count == 5);
        assert((three[1].contents == std::vector<FleetStackEntry>{{1000, 3, false}, {1002, 2, false}}));
        assert(three[2].icon == 2 && three[2].owner == 3 && three[2].count == 4);
        assert(three[0] == icons[0] && three[2] == icons[1]);

        // Without a local fleet a third owner takes the centre; a fourth merges into it (owner = lowest id of the icon).
        cards.resize(2);
        cards.push_back(foreign_card(5, 705, {group(2, 1000, 705)}));
        cards.push_back(foreign_card(4, 704, {group(1, 1003, 704)}));
        const auto many = fleet_stack_icons(view(cards), health, textures);
        assert(many.size() == 3);
        assert(many[0].owner == 2 && many[1].icon == 1 && many[1].owner == 4 && many[1].count == 3);
        assert(many[2].owner == 3);
        // With a local fleet the third and fourth merge into the right icon with the second owner.
        cards.push_back(local_card(601, 1, {group(3, 1000, 601)}));
        const auto crowded = fleet_stack_icons(view(cards), health, textures);
        assert(crowded.size() == 3 && crowded[1].owner == 1 && crowded[1].local);
        assert(crowded[2].icon == 2 && crowded[2].owner == 3 && crowded[2].count == 7);
    }
    {
        // #3072 drag mapping: the helper names the local slots a drag from an icon carries. Local only: icon s is slot s;
        // one other owner: centre slot 1, right slots 0 and 2; two or more other owners: the centre carries every local
        // slot, the left and right icons are foreign and carry none.
        using Slots = std::vector<std::uint8_t>;
        assert(stack_icon_local_slots(false, false, 0) == Slots{0} && stack_icon_local_slots(false, false, 2) == Slots{2});
        assert(stack_icon_local_slots(false, false, 3).empty());
        assert(stack_icon_local_slots(true, false, 1) == Slots{1} && stack_icon_local_slots(true, false, 2) == (Slots{0, 2}));
        assert(stack_icon_local_slots(true, false, 0).empty());
        assert(stack_icon_local_slots(true, true, 1) == (Slots{0, 1, 2}));
        assert(stack_icon_local_slots(true, true, 0).empty() && stack_icon_local_slots(true, true, 2).empty());
        // The HUD derives the split from the same owner test the icons use: presence rows and locals do not count.
        ObservedFleet one, two, mine = local_card(601, 0, {group(1, 1000, 601)});
        one.planet = 101; one.owner = 2; two.planet = 101; two.owner = 3;
        std::vector<ObservedFleet> cards{mine, one, one};
        assert(foreign_card_owners(view(cards)) == std::vector<eawr::sim::galactic::PlayerId>{2});
        assert(!foreign_sides_split(view(cards)) && !foreign_sides_split({})); // #8832: one owner, however many cards
        cards.push_back(two);
        assert((foreign_card_owners(view(cards)) == std::vector<eawr::sim::galactic::PlayerId>{2, 3}));
        assert(foreign_sides_split(view(cards)));
        assert(foreign_card_owners({}).empty());
        cards = {mine, two}; // a local card is no foreign side
        assert(!foreign_sides_split(view(cards)));
    }
    {
        // One other owner with several fleets stays one left icon (the split applies to two or more owners only).
        std::vector<ObservedFleet> cards;
        for (const eawr::sim::galactic::FleetId fleet : {701U, 702U}) {
            ObservedFleet enemy;
            enemy.fleet = fleet; enemy.planet = 101; enemy.owner = 2; enemy.count = 2;
            enemy.groups = {group(2, 1000, fleet)};
            cards.push_back(enemy);
        }
        const auto icons = fleet_stack_icons(view(cards), health, textures);
        assert(icons.size() == 1 && icons[0].icon == 0 && icons[0].owner == 2 && icons[0].count == 4);
    }
    {
        // WGUI-166 hover contents. Local only: each icon lists every fleet of
        // its slot, also the later slot 1 fleet the icon itself does not draw.
        std::vector<ObservedFleet> cards;
        cards.push_back(local_card(601, 0, {group(3, 1000, 601), group(2, 1002, 605)}));
        cards.push_back(local_card(602, 1, {group(2, 1002, 602), group(4, 1003, 610)}));
        const auto icons = fleet_stack_icons(view(cards), health, textures);
        assert(icons.size() == 2);
        assert((icons[0].contents == std::vector<FleetStackEntry>{{1000, 3, false}, {1002, 2, false}}));
        assert((icons[1].contents == std::vector<FleetStackEntry>{{1002, 2, false}, {1003, 4, false}}));
        assert(icons[1].count == 2); // the drawn stack still counts its first fleet only
    }
    {
        // Mixed layout: the right icon merges local slots 0 and 2 by type in
        // first-seen order; the left icon lists the enemies. A count-only
        // enemy's groups stay anonymous cells (no type, merged only by an equal number), its
        // strongest ship keeps its type.
        std::vector<ObservedFleet> cards;
        cards.push_back(local_card(601, 0, {group(3, 1000, 601), group(1, 1003, 601)}));
        cards.push_back(local_card(603, 2, {group(2, 1000, 603)}));
        ObservedFleet enemy;
        enemy.planet = 101; enemy.owner = 2; enemy.count = 9;
        ObservedFleetGroup hidden_a; hidden_a.count = 4;
        ObservedFleetGroup hidden_b; hidden_b.count = 2;
        ObservedFleetGroup strongest = group(3, 4242, 0);
        strongest.fleet.reset(); strongest.strongest = true;
        enemy.groups = {hidden_a, strongest, hidden_b};
        cards.push_back(enemy);
        const auto icons = fleet_stack_icons(view(cards), health, textures);
        assert(icons.size() == 2 && icons[0].icon == 0 && icons[1].icon == 2);
        assert((icons[0].contents == std::vector<FleetStackEntry>{{std::nullopt, 4, false}, {4242, 3, false}, {std::nullopt, 2, false}}));
        assert((icons[1].contents == std::vector<FleetStackEntry>{{1000, 5, false}, {1003, 1, false}}));
        // Two enemy fleets of one owner merge typed cells across fleets.
        ObservedFleet second = enemy;
        second.groups = {strongest};
        cards.push_back(second);
        const auto merged = fleet_stack_icons(view(cards), health, textures);
        assert((merged[0].contents == std::vector<FleetStackEntry>{{std::nullopt, 4, false}, {4242, 6, false}, {std::nullopt, 2, false}}));
    }
    {
        // GHUD-S104: unknown units of one number add up across the owner's fleets; two numbers stay two cells.
        const auto unknown = [](const std::uint32_t number, const std::size_t count, const std::int32_t population) {
            ObservedFleetGroup row; row.count = count; row.unknown = number; row.look.population = population;
            return row;
        };
        std::vector<ObservedFleet> cards(2);
        for (auto& card : cards) { card.planet = 101; card.owner = 2; card.count = 3; }
        cards[0].groups = {unknown(0, 1, 3), unknown(1, 1, 1)};
        cards[1].groups = {unknown(1, 2, 1), group(1, 4242, 0)};
        const auto icons = fleet_stack_icons(view(cards), health, textures);
        assert(icons.size() == 1 && icons[0].contents.size() == 3);
        const auto& contents = icons[0].contents;
        assert(!contents[0].type && contents[0].unknown == 0U && contents[0].count == 1);
        assert(!contents[1].type && contents[1].unknown == 1U && contents[1].count == 3 && !contents[1].stealth);
        assert(contents[2].type == 4242U && !contents[2].unknown);
        assert(unknown_unit_art(contents[0].look) == "i_button_unknown.tga");
        eawr::sim::galactic::UnknownUnitLook iconless; iconless.no_icon = true;
        assert(unknown_unit_art(iconless) == "i_button_temporary.tga");
        // The population badge totals unknown and named units alike: 3 + 3 x 1 + 5.
        const StackPopulation population = [](const auto) { return std::optional<std::int64_t>{5}; };
        assert(stack_population(contents, population) == 11);
        // A named type without an art row leaves the total unknown: no badge.
        assert(stack_population(contents, [](const auto) { return std::optional<std::int64_t>{}; }) == 0);
        assert(stack_population({}, population) == 0);
    }
    {
        // GHUD-S102: a popup row carries the stealth mark of its type's first listed unit, across fleets. A row that
        // names no type (count-only knowledge) never carries it.
        ObservedFleetGroup cloaked = group(1, 1001, 601);
        cloaked.stealth = true;
        std::vector<ObservedFleet> cards;
        cards.push_back(local_card(601, 0, {cloaked, group(2, 1000, 601)}));
        cards.push_back(local_card(603, 2, {group(3, 1001, 603)}));
        ObservedFleet enemy;
        enemy.planet = 101; enemy.owner = 2; enemy.count = 5;
        ObservedFleetGroup hidden; hidden.count = 4; hidden.stealth = true;
        enemy.groups = {hidden, group(1, 1000, 0)};
        cards.push_back(enemy);
        const auto icons = fleet_stack_icons(view(cards), health, textures);
        assert((icons[0].contents == std::vector<FleetStackEntry>{{std::nullopt, 4, false}, {1000, 1, false}}));
        assert((icons[1].contents == std::vector<FleetStackEntry>{{1001, 4, true}, {1000, 2, false}}));
        // The ordinary unit listed first: the merged row stays unmarked.
        std::swap(cards[0].groups, cards[1].groups);
        const auto swapped = fleet_stack_icons(view(cards), health, textures);
        assert((swapped[1].contents == std::vector<FleetStackEntry>{{1001, 4, false}, {1000, 2, false}}));
    }
    {
        // A presence-only or group-less card has nothing to list: no popup.
        std::vector<ObservedFleet> cards;
        ObservedFleet enemy;
        enemy.planet = 101; enemy.owner = 2; enemy.count = 12;
        cards.push_back(enemy);
        const auto icons = fleet_stack_icons(view(cards), health, textures, eawr::sim::galactic::PlayerId{2});
        assert(icons.size() == 1 && icons[0].contents.empty());
        const auto alone = fleet_stack_icons({}, health, textures, eawr::sim::galactic::PlayerId{3});
        assert(alone.empty());
    }
    {
        // Stealth mark art (icon_fleet0n alternate): only an all-stealth card with an authored alternate gets one.
        const std::vector<std::string> alternates{"stealth.tga", "raid.tga"};
        assert(stealth_mark_art(true, alternates) == "stealth.tga");
        assert(stealth_mark_art(false, alternates).empty() && stealth_mark_art(true, {}).empty());
    }
    assert(fleet_stack_icons({}, health, textures).empty());
    return 0;
}
