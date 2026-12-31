// #82 P2-19: battle picking, click, box, type and control-group selection, the tactical overview,
// and the replay contract that selection never reaches the simulation. The Godot half (events,
// drag box, brackets) runs in the viewer (tests/presentation/renderer/test_battle_input.py).

#include "eawr/presentation/live/land_minimap_input.hpp"
#include "eawr/presentation/ui/minimap.hpp"
#include "eawr/presentation/ui/ping_arrow.hpp"
#include "eawr/presentation/camera/overview.hpp"
#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/presentation/ui/beacon_placement.hpp"
#include "eawr/presentation/ui/input_routing.hpp"
#include "eawr/presentation/ui/interface_visibility.hpp"
#include "eawr/presentation/ui/key_map.hpp"
#include "eawr/presentation/ui/pads.hpp"
#include "eawr/presentation/ui/selection.hpp"
#include "eawr/presentation/ui/tether_camera.hpp"
#include "eawr/presentation/ui/world_ui.hpp"
#include "eawr/sim/tactical/motion.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/sim/world.hpp"
#include "ui_test_support.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace allocation_probe {
bool armed{};
std::size_t count{};
}

void* operator new(const std::size_t size) {
    if (allocation_probe::armed) ++allocation_probe::count;
    if (void* memory = std::malloc(size == 0 ? 1 : size)) return memory;
    throw std::bad_alloc();
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace {
using namespace eawr;
namespace ui = presentation::ui;
namespace camera = presentation::camera;
namespace tactical = sim::tactical;
using test::ui::expect;

constexpr ui::ScreenRect viewport{0.0F, 0.0F, 1280.0F, 720.0F};

bool close_to(const float a, const float b, const float tolerance = 1.0e-3F) { return std::abs(a - b) <= tolerance; }

// A unit box of half size `half` at `at`, turned `yaw` degrees about +Z.
ui::UnitBox box_at(const ui::Vec3f at, const float half, const float yaw_degrees = 0.0F, const float scale = 1.0F) {
    const float radians = yaw_degrees * 3.14159265358979323846F / 180.0F;
    const float c = std::cos(radians) * scale;
    const float s = std::sin(radians) * scale;
    ui::UnitBox box;
    box.model_to_world = {c, -s, 0.0F, at[0], s, c, 0.0F, at[1], 0.0F, 0.0F, scale, at[2]};
    box.low = {-half, -half * 0.5F, -half * 0.25F};
    box.high = {half, half * 0.5F, half * 0.25F};
    return box;
}

ui::BattleUnit unit(const sim::EntityId entity, const tactical::TypeId type, const bool own, const ui::Vec3f at,
                    const std::optional<std::array<float, 2>> screen, const bool hostile = false) {
    ui::BattleUnit result;
    result.entity = entity;
    result.type = type;
    result.own = own;
    result.hostile = hostile;
    result.box = box_at(at, 10.0F);
    result.position = at;
    result.screen = screen;
    return result;
}

// Straight down from above the point.
ui::PickRay down_at(const float x, const float y) { return {{x, y, 500.0F}, {0.0F, 0.0F, -1.0F}}; }

void neutral_props() {
    // WSU-13/50/63: stock empty satellite and asteroid data admit a mouse contact, not a bar or attack.
    for (const auto type : {tactical::TypeId{90}, tactical::TypeId{91}}) {
        auto prop = unit(1, type, false, {}, std::array{640.0F, 360.0F});
        prop.neutral = true;
        prop.selectable = false;
        const std::array units{prop};
        expect(ui::pick_unit(down_at(0.0F, 0.0F), units) == prop.entity,
            "WSU-13: the impassable-asteroid/build-pad mouse contact remains available");
        expect(ui::right_click(ui::OrderMode::attack, &prop, false) == ui::RightClick::disarm,
            "WHZ-51: hovering a neutral prop cannot make it an attack target");
        ui::Selection selected;
        selected.click(prop.entity, {}, units, viewport);
        expect(selected.empty(), "WSU-16: neutral satellite/asteroid cannot enter selection");
        ui::BarUnit bar;
        bar.hovered = true; bar.has_health = true; bar.health = 1.0F; bar.shielded = true;
        bar.admitted = prop.selectable;
        auto shown = ui::bar_visibility(bar);
        expect(!shown.health && !shown.shield, "WSU-50: a nonselectable prop has no hover health or shield bar");
        prop.selectable = true;
        bar.admitted = true; bar.neutral = true;
        shown = ui::bar_visibility(bar);
        expect(!shown.health && !shown.shield, "WSU-63: neutral selectable station keeps no combat bars");
        prop.neutral = false; prop.own = true;
        bar.neutral = false;
        const std::array captured{prop};
        selected.click(prop.entity, {}, captured, viewport);
        shown = ui::bar_visibility(bar);
        expect(selected.contains(prop.entity) && shown.health && shown.shield,
            "WSU-16/50: captured selectable station resumes ordinary selection and bars");
    }
    auto decoration = unit(2, 92, false, {}, std::nullopt);
    decoration.mouse_sensitive = false;
    auto enemy = unit(3, 93, false, {0.0F, 0.0F, -20.0F}, std::nullopt, true);
    const std::array volumes{decoration, enemy};
    expect(ui::pick_unit(down_at(0.0F, 0.0F), volumes) == enemy.entity,
        "WSU-13: a non-mouse-sensitive prop cannot mask an eligible hover target beneath it");
}

void picking() {
    // A 20 x 10 x 5 box turned 90 degrees: its long side runs along Y.
    const ui::UnitBox turned = box_at({100.0F, 0.0F, 0.0F}, 10.0F, 90.0F);
    expect(ui::ray_box_contact(down_at(100.0F, 9.0F), turned).has_value(), "the ray hits the turned box's long side");
    expect(!ui::ray_box_contact(down_at(109.0F, 0.0F), turned), "and misses beyond its short side");
    const auto top = ui::ray_box_contact(down_at(100.0F, 0.0F), turned);
    expect(top && close_to((*top)[2], 2.5F), "the contact is the box's top face");
    const ui::UnitBox scaled = box_at({0.0F, 0.0F, 0.0F}, 10.0F, 0.0F, 2.0F);
    expect(ui::ray_box_contact(down_at(19.0F, 0.0F), scaled).has_value(), "the model scale grows the box");
    const ui::PickRay slanted{{-100.0F, 0.0F, 100.0F}, {1.0F, 0.0F, -1.0F}};
    const auto side = ui::ray_box_contact(slanted, box_at({0.0F, 0.0F, 0.0F}, 10.0F));
    expect(side && close_to((*side)[0], -2.5F) && close_to((*side)[2], 2.5F), "a slanted ray enters through the top face");
    expect(!ui::ray_box_contact({{0.0F, 0.0F, 500.0F}, {0.0F, 0.0F, 1.0F}}, box_at({0.0F, 0.0F, 0.0F}, 10.0F)),
           "a box behind the ray's origin is not hit");

    // Stacked units: FoC keeps the highest contact.
    std::vector<ui::BattleUnit> units{unit(4, 1, true, {0.0F, 0.0F, 0.0F}, std::nullopt),
                                      unit(9, 1, false, {0.0F, 0.0F, 30.0F}, std::nullopt, true),
                                      unit(2, 1, true, {50.0F, 0.0F, 0.0F}, std::nullopt)};
    expect(ui::pick_unit(down_at(0.0F, 0.0F), units) == sim::EntityId{9}, "the highest contact wins");
    expect(ui::pick_unit(down_at(50.0F, 0.0F), units) == sim::EntityId{2}, "a lone unit is picked");
    expect(!ui::pick_unit(down_at(300.0F, 0.0F), units), "empty space picks nothing");

    // #6992: a squad standing on an owned land pad. The pad is a wide flat plate; the trooper's volume rises above it, so the
    // highest contact is the trooper over its own footprint and the pad everywhere else on the plate.
    {
        ui::BattleUnit pad = unit(20, 50, true, {200.0F, 0.0F, -1.0F}, std::nullopt); // plate top at z 1.5
        ui::BattleUnit trooper = unit(21, 51, true, {200.0F, 0.0F, 2.5F}, std::nullopt);
        trooper.box = box_at({200.0F, 0.0F, 2.5F}, 3.0F); // top at z 3.25: a margin of 1.75 over the plate
        const std::vector<ui::BattleUnit> stood{pad, trooper};
        expect(ui::pick_unit(down_at(200.0F, 0.0F), stood) == sim::EntityId{21}, "a trooper standing on a pad is picked over the pad");
        expect(ui::pick_unit(down_at(208.0F, 0.0F), stood) == sim::EntityId{20}, "the rest of the pad plate picks the pad");
        const std::vector<ui::BattleUnit> reversed{trooper, pad};
        expect(ui::pick_unit(down_at(200.0F, 0.0F), reversed) == sim::EntityId{21}, "the pick does not depend on the unit order");
    }

    // #6992: a pad that carries a structure yields the click to the structure only while the structure has a pick volume.
    {
        const auto drawn = [](const sim::EntityId id) { return id == sim::EntityId{31}; };
        expect(ui::pad_yields_to_structure(sim::invalid_entity_id, 31, drawn), "a drawn finished structure takes the click from its pad");
        expect(ui::pad_yields_to_structure(31, sim::invalid_entity_id, drawn), "a drawn construction takes the click from its pad");
        expect(!ui::pad_yields_to_structure(sim::invalid_entity_id, 32, drawn), "a structure with no pick volume leaves the pad as the target");
        expect(!ui::pad_yields_to_structure(32, 33, drawn), "neither entity drawn: the pad stays pickable");
        expect(!ui::pad_yields_to_structure(sim::invalid_entity_id, sim::invalid_entity_id, drawn), "an empty pad is its own target");
        expect(ui::pad_yields_to_structure(32, 31, drawn), "the finished structure counts when the construction is not drawn");
    }

    const auto plane = ui::battle_plane_point({{10.0F, 20.0F, 100.0F}, {1.0F, 0.0F, -2.0F}});
    expect(plane && close_to((*plane)[0], 60.0F) && close_to((*plane)[1], 20.0F) && (*plane)[2] == 0.0F,
           "the order point is where the ray meets Z = 0");
    expect(!ui::battle_plane_point({{0.0F, 0.0F, 10.0F}, {1.0F, 0.0F, 0.0F}}), "a ray along the plane has none");
}

std::vector<ui::BattleUnit> fleet() {
    return {unit(1, 7, true, {0.0F, 0.0F, 0.0F}, std::array{100.0F, 100.0F}),
            unit(2, 7, true, {40.0F, 0.0F, 0.0F}, std::array{200.0F, 100.0F}),
            unit(3, 8, true, {80.0F, 0.0F, 0.0F}, std::array{300.0F, 100.0F}),
            unit(4, 7, true, {120.0F, 0.0F, 0.0F}, std::array{1500.0F, 100.0F}),  // off screen
            unit(5, 7, true, {160.0F, 0.0F, 0.0F}, std::nullopt),                 // behind the camera
            unit(10, 7, false, {0.0F, 90.0F, 0.0F}, std::array{150.0F, 400.0F}, true)};
}

void clicks_and_boxes() {
    const auto units = fleet();
    ui::Selection selection;
    expect(selection.click(sim::EntityId{1}, {}, units, viewport) && selection.units() == std::vector<sim::EntityId>{1},
           "a click selects an own unit");
    expect(selection.click(sim::EntityId{3}, ui::Modifiers{true, false, false}, units, viewport)
               && selection.units() == std::vector<sim::EntityId>{1, 3}, "Shift adds");
    expect(selection.click(sim::EntityId{1}, ui::Modifiers{true, false, false}, units, viewport)
               && selection.units() == std::vector<sim::EntityId>{3}, "Shift on a selected unit removes it");
    expect(!selection.click(sim::EntityId{10}, {}, units, viewport) && selection.units() == std::vector<sim::EntityId>{3},
           "an enemy is never selected and keeps the selection");
    expect(selection.click(sim::EntityId{2}, ui::Modifiers{false, true, false}, units, viewport)
               && selection.units() == std::vector<sim::EntityId>{3, 1, 2},
           "Ctrl adds every own unit of the type on screen, not those off screen or behind the camera");
    expect(selection.click(std::nullopt, {}, units, viewport) && selection.empty(), "empty space clears");
    expect(!selection.click(std::nullopt, {}, units, viewport), "and then has nothing to clear");

    expect(selection.double_click(sim::EntityId{1}, units, viewport)
               && selection.units() == std::vector<sim::EntityId>{1, 2}, "a double click selects the type on screen");
    expect(!selection.double_click(sim::EntityId{10}, units, viewport), "not on an enemy");

    selection.clear();
    selection.click(sim::EntityId{3}, {}, units, viewport);
    expect(!selection.box({400.0F, 0.0F, 600.0F, 50.0F}, false, units)
               && selection.units() == std::vector<sim::EntityId>{3}, "an empty box keeps the selection");
    expect(selection.box({50.0F, 50.0F, 250.0F, 500.0F}, false, units)
               && selection.units() == std::vector<sim::EntityId>{1, 2}, "a box replaces it with the own units inside");
    expect(selection.box({250.0F, 50.0F, 350.0F, 150.0F}, true, units)
               && selection.units() == std::vector<sim::EntityId>{1, 2, 3}, "Shift adds the box");

    const auto rect = ui::drag_rect({300.0F, 50.0F}, {100.0F, 250.0F});
    expect(rect.min_x == 100.0F && rect.max_x == 300.0F && rect.min_y == 50.0F && rect.max_y == 250.0F,
           "a drag spans its rectangle whichever way it goes");
    expect(ui::drag_extent({0.0F, 0.0F}, {30.0F, -120.0F}) == 120.0F, "a drag is measured by its larger side");
    // A held preview and a release that actually selects are different at the authored threshold.
    constexpr float threshold = 37.0F;
    expect(ui::selection_drag(false, true, 0, threshold) == ui::SelectionDrag::none
        && ui::selection_drag(true, true, threshold, threshold) == ui::SelectionDrag::preview
        && ui::selection_drag(true, false, threshold, threshold) == ui::SelectionDrag::none,
        "a press alone draws nothing and the threshold itself still clicks");
    for (const float dx : {-38.0F, 38.0F}) {
        for (const float dy : {-12.0F, 12.0F}) {
            const std::array<float, 2> start{127.5F, 80.5F}, end{start[0] + dx, start[1] + dy};
            const auto bounds = ui::drag_rect(start, end);
            expect(ui::selection_drag(true, false, ui::drag_extent(start, end), threshold) == ui::SelectionDrag::box
                && bounds.contains_origin({start[0] + dx / 2, start[1] + dy / 2})
                && !bounds.contains_origin({bounds.max_x, bounds.min_y}),
                "all four viewport drag directions preview the same half-open box used on release");
        }
    }

    selection.retain_sorted(std::vector<sim::EntityId>{2, 3});
    expect(selection.units() == std::vector<sim::EntityId>{2, 3}, "destroyed units leave the selection");
}

void box_eligibility_and_icons() {
    auto station = unit(1, 80, true, {}, std::array{200.0F, 200.0F});
    station.locomotion = false;
    auto ship = unit(5, 90, true, {}, std::array{300.0F, 200.0F});
    auto decoration = unit(6, 90, true, {}, std::array{250.0F, 200.0F});
    decoration.decoration = true;
    auto unselectable = ship;
    unselectable.entity = 7;
    unselectable.selectable = false;
    auto edge = ship;
    edge.entity = 8;
    edge.screen = std::array{400.0F, 200.0F};
    auto pad = station;
    pad.entity = 12;
    pad.selectable = false;
    auto construction = station;
    construction.entity = 13;
    auto completed = station;
    completed.entity = 14;
    std::vector<ui::BattleUnit> units{station, ship, decoration, unselectable, edge, pad, construction, completed};
    ui::Selection selection;
    selection.replace(std::array<sim::EntityId, 1>{9});
    expect(selection.box({100, 100, 400, 300}, false, units)
        && selection.units() == std::vector<sim::EntityId>{5},
        "WSU-21: ships plus station/pad/UC/completed structures keeps only mobile non-decoration origins, half-open");
    expect(!selection.box({100, 100, 220, 300}, false, units) && selection.contains(5),
        "WSU-22: a station-only box preserves the previous ship selection");
    selection.clear();
    expect(!selection.box({100, 100, 220, 300}, false, units) && selection.empty(),
        "WSU-22: a station-only box with nothing selected stays empty");
    expect(selection.click(1, {}, units, viewport) && selection.contains(1), "WSU-23: click selects a station");
    selection.clear();
    expect(selection.double_click(1, units, viewport) && selection.contains(1), "WSU-23: station type selection permits stations");
    selection.replace(std::array<sim::EntityId, 1>{9});
    const std::vector<ui::SquadronIcon> icons{
        {2, true, true, {100, 100, 130, 130}}, {3, true, true, {140, 100, 170, 130}},
        {4, false, true, {100, 140, 130, 170}}, {10, true, false, {140, 140, 170, 170}},
        {11, true, true, {180, 100, 220, 130}}};
    expect(selection.box({100, 100, 200, 180}, false, units, icons)
        && selection.units() == std::vector<sim::EntityId>{9, 2, 3},
        "WSU-19: two whole own icon quads add to prior selection; enemy, unselectable and partial quads do not");
    expect(selection.box({100, 100, 400, 300}, false, units, icons)
        && selection.units() == std::vector<sim::EntityId>{5},
        "WSU-19: an eligible craft/model replaces the prior selection and icon pass without Shift");
    expect(selection.box({100, 100, 400, 300}, true, units, icons)
        && selection.units() == std::vector<sim::EntityId>{5, 2, 3, 11}, "WSU-19: Shift keeps icon and model selections");
    selection.clear();
    expect(selection.type_on_screen(90, units, {100, 100, 400, 300})
        && selection.units() == std::vector<sim::EntityId>{5}, "WSU-15: type selection filters decorations and half-open edges");
}

// #4919 (deliberate deviation): an allied structure is inspected, never selected. The selection
// admission keys on `own`, so the inspect flag gives no click, double click, box, Ctrl or select-all
// entry, while own structures and enemies behave as before.
void allied_inspect_is_not_selection() {
    auto ally = unit(40, 90, false, {0.0F, 0.0F, 0.0F}, std::array<float, 2>{50.0F, 50.0F});
    ally.locomotion = false;
    ally.allied_inspectable = true;
    auto own = unit(41, 90, true, {20.0F, 0.0F, 0.0F}, std::array<float, 2>{60.0F, 60.0F});
    own.locomotion = false;
    auto enemy = unit(42, 91, false, {40.0F, 0.0F, 0.0F}, std::array<float, 2>{70.0F, 70.0F}, true);
    enemy.locomotion = false;
    const std::array units{ally, own, enemy};
    const ui::ScreenRect area{0.0F, 0.0F, 200.0F, 200.0F};
    ui::Selection selection;
    expect(!selection.click(ally.entity, {}, units, area) && selection.empty(),
        "#4919: a click never selects an allied structure");
    expect(!selection.click(ally.entity, ui::Modifiers{true, false, false}, units, area)
        && !selection.click(ally.entity, ui::Modifiers{false, true, false}, units, area) && selection.empty(),
        "#4919: Shift and Ctrl clicks do not select it either");
    expect(!selection.double_click(ally.entity, units, area) && selection.empty(),
        "#4919: a double click does not select it or its type");
    expect(!selection.box({0.0F, 0.0F, 55.0F, 55.0F}, false, units, {}) && selection.empty(),
        "#4919: a box never takes it");
    expect(selection.all(std::array{ally, enemy}) == false && selection.empty(), "#4919: select-all skips it");
    expect(selection.click(own.entity, {}, units, area) && selection.units() == std::vector<sim::EntityId>{41},
        "#4919: an own structure still selects");
    expect(!selection.click(enemy.entity, {}, units, area) && selection.units() == std::vector<sim::EntityId>{41},
        "#4919: an enemy structure is unchanged");
    expect(ui::right_click(ui::OrderMode::none, &ally, false) == ui::RightClick::nothing,
        "#4919: a right click on an allied structure still orders nothing");

    // The derivation: alliance and ownership only.
    ui::BattleUnit base;
    base.locomotion = false;
    expect(ui::allied_inspectable(base, true) && !ui::allied_inspectable(base, false),
        "#4919: an allied static structure is inspectable, a non-ally is not");
    auto mutated = [&](auto change) { auto copy = base; change(copy); return ui::allied_inspectable(copy, true); };
    expect(!mutated([](ui::BattleUnit& u) { u.own = true; }) && !mutated([](ui::BattleUnit& u) { u.hostile = true; })
        && !mutated([](ui::BattleUnit& u) { u.neutral = true; }) && !mutated([](ui::BattleUnit& u) { u.locomotion = true; })
        && !mutated([](ui::BattleUnit& u) { u.decoration = true; }) && !mutated([](ui::BattleUnit& u) { u.part = 7; }),
        "#4919: own, hostile, neutral, mobile, decoration and squadron-part units are never inspected");

    // The click branch: a plain click on the flagged unit only.
    ui::BattleUnit marked = ally;
    marked.allied_inspectable = true;
    const std::array marked_units{marked, own, enemy};
    expect(ui::inspect_click(marked_units, marked.entity, false, {}) == &marked_units[0],
        "#4919: a plain click on an allied structure inspects it");
    expect(ui::inspect_click(marked_units, marked.entity, true, {}) == nullptr
        && ui::inspect_click(marked_units, marked.entity, false, ui::Modifiers{true, false, false}) == nullptr
        && ui::inspect_click(marked_units, marked.entity, false, ui::Modifiers{false, true, false}) == nullptr
        && ui::inspect_click(marked_units, marked.entity, false, ui::Modifiers{false, false, true}) == nullptr
        && ui::inspect_click(marked_units, std::nullopt, false, {}) == nullptr
        && ui::inspect_click(marked_units, own.entity, false, {}) == nullptr
        && ui::inspect_click(marked_units, enemy.entity, false, {}) == nullptr
        && ui::inspect_click(marked_units, 999, false, {}) == nullptr,
        "#4919: armed mode, modifiers, empty space, own, enemy and unknown picks never inspect");
}

void script_unselectable_deselects() {
    // TL-15: Set_Selectable(false) deselects the unit (and its team members) at the call, and refuses it afterwards.
    auto first = unit(1, 10, true, {}, std::array{20.0F, 20.0F});
    auto second = unit(2, 10, true, {40.0F, 0.0F, 0.0F}, std::array{60.0F, 20.0F});
    auto third = unit(3, 10, true, {80.0F, 0.0F, 0.0F}, std::array{100.0F, 20.0F});
    std::array units{first, second, third};
    ui::Selection selection;
    selection.replace(std::array<sim::EntityId, 3>{1, 2, 3});
    selection.assign_group(2);
    const std::array<sim::EntityId, 2> refused{2, 3};
    expect(selection.remove_sorted(refused) && selection.units() == std::vector<sim::EntityId>{1}
               && !selection.contains(2) && !selection.contains(3), "TL-15: the flagged units leave the selection");
    expect(selection.group(2).size() == 3, "TL-15: control groups keep their members for when the flag clears");
    expect(!selection.remove_sorted(refused), "TL-15: removing absent units changes nothing");
    units[1].selectable = false;
    ui::Selection clicking;
    expect(!clicking.click(2, {}, units, {0.0F, 0.0F, 800.0F, 600.0F}) && clicking.empty(),
           "TL-15: a click on an unselectable unit selects nothing");
    expect(!clicking.double_click(2, units, {0.0F, 0.0F, 800.0F, 600.0F}) && clicking.empty(),
           "TL-15: a double click on an unselectable unit selects nothing");
}

void selection_denial() {
    auto denied = unit(2, 10, true, {}, std::array{20.0F, 20.0F});
    denied.selection_denied = true;
    const auto allowed = unit(1, 10, true, {40.0F, 0.0F, 0.0F}, std::array{40.0F, 20.0F});
    const std::array units{denied, allowed};
    expect(ui::pick_unit(down_at(0.0F, 0.0F), units) == denied.entity && denied.selectable,
        "SEL-MOD-01: selection denial preserves pointer contact and selectable behavior");
    ui::Selection selection;
    expect(!selection.click(denied.entity, {}, units, viewport) && selection.empty(),
        "SEL-MOD-01: a denied object cannot enter the selection by click");
    selection.click(allowed.entity, {}, units, viewport);
    expect(!selection.click(denied.entity, {.shift = true}, units, viewport) && selection.units() == std::vector<sim::EntityId>{1},
        "SEL-MOD-01: clicking a denied object preserves the prior selection");
    expect(!selection.double_click(denied.entity, units, viewport), "SEL-MOD-01: denied double-click has no selection action");
    const auto only_allowed = [&] { return selection.units() == std::vector<sim::EntityId>{1}; };
    selection.clear(); selection.box(viewport, false, units);
    expect(only_allowed(), "SEL-MOD-01: model box selection excludes denied objects");
    selection.clear(); selection.all(units);
    expect(only_allowed(), "SEL-MOD-01: select-all excludes denied objects");
    selection.clear(); selection.bulk(units, std::nullopt, true);
    expect(only_allowed(), "SEL-MOD-01: optional bulk selection excludes denied objects");
    selection.clear(); selection.type_on_screen(10, units, viewport);
    expect(only_allowed(), "SEL-MOD-01: type selection excludes denied objects");
    auto craft = units;
    for (auto& member : craft) { member.part = member.entity + 10; member.part_type = 20; }
    selection.clear(); selection.craft_type_on_screen(20, craft, viewport);
    expect(only_allowed(), "SEL-MOD-01: craft-type selection excludes denied teams");
}

void select_all() {
    auto units = fleet();
    units[4].mouse_sensitive = false; // keyboard selection needs no pointer contact
    auto station = unit(20, 80, true, {}, std::nullopt);
    station.locomotion = false;
    auto decoration = unit(21, 81, true, {}, std::nullopt);
    decoration.decoration = true;
    auto unselectable = unit(22, 82, true, {}, std::nullopt);
    unselectable.selectable = false;
    auto neutral = unit(23, 83, true, {}, std::nullopt);
    neutral.neutral = true;
    auto craft = unit(30, 84, true, {}, std::nullopt);
    craft.part = 31;
    auto other_craft = craft;
    other_craft.part = 32;
    units.insert(units.end(), {station, decoration, unselectable, neutral, craft, other_craft,
        unit(sim::invalid_entity_id, 85, true, {}, std::nullopt)});
    ui::Selection selection;
    selection.replace(std::array<sim::EntityId, 1>{20});
    selection.assign_group(1);
    expect(selection.all(units) && selection.units() == std::vector<sim::EntityId>({1, 2, 3, 4, 5, 30}),
        "S-5a: all own selectable mobile units, including off screen and behind camera, once per squadron");
    expect(!selection.all(units) && selection.group(1) == std::vector<sim::EntityId>{20},
        "S-5a: repeating select-all preserves membership and control groups");
    expect(selection.all(std::array{station, decoration, unselectable, neutral}) && selection.empty(),
        "S-5a: no eligible units clears the previous selection");
}

// #9031: battle keys come from the key map (docs/ui/keyboard-map.md). A rebound command answers on its new
// chord and not on the old one; an unbound one answers to nothing (KM-B2).
std::optional<ui::BattleKey> battle_key(const ui::PlayerSettings& settings, const std::string_view chord) {
    const auto parsed = ui::parse_key_chord(chord);
    return parsed ? ui::battle_key(settings, *parsed) : std::nullopt;
}

bool battle_key_is(const ui::PlayerSettings& settings, const std::string_view chord, const ui::BattleKeyAction action,
                   const std::size_t group = 0) {
    const auto found = battle_key(settings, chord);
    return found && found->action == action && found->group == group;
}

void beacon_placement_gate() {
    // HCB-12a/12f: the local presentation clock starts at arming, not placement.
    ui::BeaconPlacementGate gate{1.25};
    const ui::PlayerSettings settings;
    const auto press_b = [&](ui::InputFocus focus) {
        const auto key = battle_key(settings, "B");
        return ui::world_accepts(ui::InputClass::key, focus) && key
            && key->action == ui::BattleKeyAction::place_beacon && gate.activate(true);
    };
    expect(!press_b({false, true}) && !gate.armed, "focused text input cannot arm B");
    expect(press_b({}) && gate.armed && gate.remaining == 1.25, "B arms and displays the data delay");
    expect(ui::beacon_cooldown_label(gate.remaining) == 2, "the visible countdown rounds the live gate up");
    gate.advance(1.5); // Unscaled presentation elapsed time, irrespective of simulation pause or speed.
    gate.placed();
    expect(!gate.armed && gate.remaining == 0.0 && press_b({}), "slow placement permits immediate re-arm");
    gate.advance(0.25);
    gate.cancel(); // Escape and right click use the same cancellation path.
    expect(!ui::beacon_cooldown_label(gate.remaining), "a cancelled placement hides the countdown");
    expect(!gate.armed && gate.remaining == 0.0 && press_b({}), "cancellation clears the gate and permits re-arm");
    expect(press_b({}) && !gate.armed && gate.remaining == 0.0, "B again cancels and clears the gate");
    expect(press_b({}), "re-arm after toggle cancellation");
    gate.advance(0.25);
    gate.placed();
    expect(!gate.enabled(true) && gate.remaining == 1.0, "quick placement retains the remaining displayed gate");
    gate.advance(1.0);
    expect(gate.enabled(true), "the presentation clock clears the gate while the sim is paused or sped up");
    const auto authored = sim::math::Fixed::from_raw(sim::math::Fixed::scale * 2);
    using sim::tactical::BattleDomain;
    const auto space_beacon = ui::beacon_display_scale(authored, true, BattleDomain::space);
    const auto land_beacon = ui::beacon_display_scale(authored, true, BattleDomain::land);
    expect(space_beacon && space_beacon->raw() == authored.raw() * 3, "a space beacon model draws at 3 times its authored scale");
    expect(land_beacon && land_beacon->raw() == ui::beacon_land_model_scale.raw() * 2
            && ui::beacon_land_model_scale.raw() == sim::math::Fixed::scale * 12 / 10,
        "a land beacon model draws at 1.2 times its authored scale, 40% of its size in space");
    for (const auto domain : {BattleDomain::space, BattleDomain::land}) {
        const auto ordinary_scale = ui::beacon_display_scale(authored, false, domain);
        expect(ordinary_scale && *ordinary_scale == authored, "ordinary models retain the authored scale");
    }

    // #9426 / owner rule 12-08: a beacon type the presentation catalog lacks costs its model slot, never the battle.
    struct Rule { int player; int type; };
    const std::vector<Rule> rules{{1, 10}, {2, 20}, {3, 10}};
    const auto only_type_10 = ui::plan_beacon_models(rules, [](const Rule& rule) { return rule.type == 10; });
    expect(only_type_10.drawn == std::vector<std::size_t>{0, 2} && only_type_10.missing == std::vector<std::size_t>{1},
        "a rule whose type is absent from the catalog is reported missing; the others keep a slot, in rule order");
    const auto none_known = ui::plan_beacon_models(rules, [](const Rule&) { return false; });
    expect(none_known.drawn.empty() && none_known.missing == std::vector<std::size_t>{0, 1, 2},
        "no catalog type at all draws nothing and still plans every rule (the start continues)");
    expect(ui::plan_beacon_models(std::vector<Rule>{}, [](const Rule&) { return false; }).missing.empty(),
        "no beacon rules plan nothing");
}

void key_map_battle_keys() {
    using Action = ui::BattleKeyAction;
    const ui::PlayerSettings defaults;
    expect(battle_key_is(defaults, "Ctrl+A", Action::select_all), "Ctrl+A selects all");
    expect(battle_key_is(defaults, "3", Action::group_select, 3) && battle_key_is(defaults, "0", Action::group_select, 0)
        && battle_key_is(defaults, "Ctrl+3", Action::group_assign, 3)
        && battle_key_is(defaults, "Shift+3", Action::group_add_to_selection, 3)
        && battle_key_is(defaults, "Alt+3", Action::group_add_selection, 3), "G-1 default group chords");
    expect(battle_key_is(defaults, "S", Action::stop) && battle_key_is(defaults, "A", Action::attack)
        && battle_key_is(defaults, "M", Action::move) && battle_key_is(defaults, "T", Action::attack_move)
        && battle_key_is(defaults, "G", Action::guard) && battle_key_is(defaults, "W", Action::waypoint)
        && battle_key_is(defaults, "Insert", Action::overview), "OR-01 orders and the overview on their defaults");
    expect(!battle_key(defaults, "Ctrl+Shift+3") && !battle_key(defaults, "Shift+A") && !battle_key(defaults, "F"),
        "modifiers are exact; rows without a consumer press nothing");
    expect(!battle_key(defaults, "Up") && !battle_key(defaults, "Shift+O"),
        "camera scroll and ability rows are not battle keys");

    ui::PlayerSettings preset;
    preset.camera_wasd = true;
    expect(battle_key_is(preset, "X", Action::attack) && battle_key_is(preset, "U", Action::waypoint)
        && battle_key_is(preset, "V", Action::stop) && !battle_key(preset, "A") && !battle_key(preset, "W"),
        "ST-K3: the camera preset moves attack, waypoint and stop off W/A/S");

    ui::PlayerSettings rebound;
    rebound.keys["ATTACK"] = "J";
    rebound.keys["GROUP_2_SELECT"] = "F3";
    rebound.keys["TACTICAL_OVERVIEW"] = "Ctrl+O";
    rebound.keys["SELECT_ALL"] = "Alt+A";
    expect(battle_key_is(rebound, "J", Action::attack) && !battle_key(rebound, "A"), "rebound attack: J yes, A no");
    expect(battle_key_is(rebound, "F3", Action::group_select, 2) && !battle_key(rebound, "2")
        && battle_key_is(rebound, "Ctrl+2", Action::group_assign, 2), "rebound group 2 select; its assign keeps Ctrl+2");
    expect(battle_key_is(rebound, "Ctrl+O", Action::overview) && !battle_key(rebound, "Insert"), "rebound overview");
    expect(battle_key_is(rebound, "Alt+A", Action::select_all) && !battle_key(rebound, "Ctrl+A"), "rebound select all");

    ui::PlayerSettings cleared;
    cleared.keys["STOP"] = std::string(ui::unbound_key_text);
    cleared.keys["GROUP_1_SELECT"] = std::string(ui::unbound_key_text);
    expect(!battle_key(cleared, "S") && !battle_key(cleared, "1"), "KM-B2: unbound stop and group 1 press nothing");
    expect(battle_key_is(cleared, "Ctrl+1", Action::group_assign, 1), "the other group 1 rows keep their keys");

    expect(battle_key_is(defaults, "B", Action::place_beacon), "PLACE_BEACON answers on B");
    ui::PlayerSettings beacon_rebound;
    beacon_rebound.keys["PLACE_BEACON"] = "F9";
    expect(battle_key_is(beacon_rebound, "F9", Action::place_beacon) && !battle_key(beacon_rebound, "B"),
        "rebound beacon answers only on its new chord");
    beacon_rebound.keys["PLACE_BEACON"] = std::string(ui::unbound_key_text);
    expect(!battle_key(beacon_rebound, "B") && !battle_key(beacon_rebound, "F9"), "unbound beacon answers on none");

    // TOGGLE_INTERFACE (index 88, owner 12-02): I by default, a rebound key on its new chord only, unbound on none.
    expect(battle_key_is(defaults, "I", Action::toggle_interface), "TOGGLE_INTERFACE answers on I by default");
    expect(!battle_key(defaults, "Ctrl+I") && !battle_key(defaults, "Shift+I"), "the toggle's chord is exact");
    ui::PlayerSettings toggle_rebound;
    toggle_rebound.keys["TOGGLE_INTERFACE"] = "F9";
    expect(battle_key_is(toggle_rebound, "F9", Action::toggle_interface) && !battle_key(toggle_rebound, "I"),
        "rebound TOGGLE_INTERFACE: F9 yes, I no");
    ui::PlayerSettings toggle_unbound;
    toggle_unbound.keys["TOGGLE_INTERFACE"] = std::string(ui::unbound_key_text);
    expect(!battle_key(toggle_unbound, "I"), "KM-B2: an unbound TOGGLE_INTERFACE presses nothing");
    // KM-S5: two commands on one chord: the lower index fires (ATTACK is 70-ish, below 88).
    ui::PlayerSettings toggle_collision;
    toggle_collision.keys["TOGGLE_INTERFACE"] = "A";
    const auto shared = battle_key(toggle_collision, "A");
    expect(shared && shared->action == Action::attack, "KM-S5: a chord shared with a lower index goes to the lower index");
}

// TETHER_CAMERA (ui/tether_camera.hpp, docs/behaviour/tactical-camera-tether.md TT-6..TT-12, debug build, #9832).
void tether_camera() {
    using ui::TetherEnd;
    const std::array<sim::EntityId, 3> selected{7, 8, 9};
    const std::span<const sim::EntityId> none;
    {
        ui::TetherCamera tether;
        expect(!tether.toggle(none, 0) && !tether.active(), "TT-6: the key does nothing without a selection");
        expect(tether.toggle(selected, 0) && tether.object() == 7U, "TT-6: the key tethers the FIRST selected unit");
        expect(tether.frame(selected, true, 0) == 7U, "TT-7: while the first entry stays the object, the camera looks at it");
        expect(tether.frame(selected, true, 0) == 7U && tether.active(), "TT-7: every frame, with no easing state of its own");
        expect(tether.toggle(selected, 0) && !tether.active() && tether.last_end() == TetherEnd::key, "TT-6: pressed again it releases");
        expect(!tether.frame(selected, true, 0), "a released tether asks for no focus");
    }
    {
        ui::TetherCamera tether;
        static_cast<void>(tether.toggle(selected, 4));
        expect(tether.frame(selected, true, 4) && tether.active(), "TT-9: no scroll since the key: it holds");
        expect(!tether.frame(selected, true, 5) && !tether.active() && tether.last_end() == TetherEnd::scrolled,
            "TT-9: a scroll step ends it that frame");
    }
    {
        ui::TetherCamera tether;
        static_cast<void>(tether.toggle(selected, 0));
        tether.minimap_click(false);
        expect(tether.active() && tether.frame(selected, true, 0), "TT-10: a single minimap click does not end it");
        tether.minimap_click(true);
        expect(!tether.active() && tether.last_end() == TetherEnd::minimap_double_click, "TT-10: a double click on the minimap ends it");
    }
    {
        ui::TetherCamera tether;
        static_cast<void>(tether.toggle(selected, 0));
        expect(!tether.frame(selected, false, 0) && tether.last_end() == TetherEnd::object_gone, "TT-12: the object no longer resolves");
        static_cast<void>(tether.toggle(selected, 0));
        expect(!tether.frame(none, true, 0) && tether.last_end() == TetherEnd::selection_empty, "TT-7: an empty selection ends it");
        static_cast<void>(tether.toggle(selected, 0));
        const std::array<sim::EntityId, 2> other{8, 7};
        expect(!tether.frame(other, true, 0) && tether.last_end() == TetherEnd::selection_changed,
            "TT-11: another unit first in the selection ends it");
        static_cast<void>(tether.toggle(selected, 0));
        const std::array<sim::EntityId, 4> more{7, 8, 9, 10};
        expect(tether.frame(more, true, 0) == 7U && tether.active(), "TT-11: adding behind the first entry keeps it");
    }
}

// OPC-20: the follow a script scroll ends with. It tracks like a tether, but a scroll does not end it (TT-9 is the key's).
void script_follow_camera() {
    const std::array<sim::EntityId, 2> selected{7, 8};
    ui::TetherCamera tether;
    tether.follow(7);
    expect(tether.frame(selected, true, 3) == 7U && tether.frame(selected, true, 9) == 7U, "OPC-20: scrolling keeps the follow");
    const std::array<sim::EntityId, 1> other{8};
    expect(!tether.frame(other, true, 9) && tether.last_end() == ui::TetherEnd::selection_changed,
        "OPC-20: it ends by the selection rule of the tether");
    tether.follow(7);
    expect(tether.toggle(selected, 9) && tether.object() == 7U && tether.active(), "TT-6: the key starts its own tether over a follow");
    expect(!tether.frame(selected, true, 10) && tether.last_end() == ui::TetherEnd::scrolled, "TT-9: which a scroll ends");
}

// TOGGLE_INTERFACE (ui/interface_visibility.hpp): the command shell shows only when no reason hides it.
void interface_visibility() {
    using ui::ShellHideReasons;
    expect(ui::command_shell_visible({}), "no reason: the shell shows");
    expect(!ui::command_shell_visible({false, false, true}), "the toggle hides the shell");
    expect(!ui::command_shell_visible({true, false, false}) && !ui::command_shell_visible({false, true, false}),
        "overview and cinematic still hide it");
    // A toggle never un-hides what another reason hides, and leaving that reason restores correctly.
    ui::InterfaceToggle toggle;
    expect(!toggle.hidden() && toggle.toggles() == 0, "a battle starts with the interface shown");
    ShellHideReasons reasons;
    reasons.overview = true;
    expect(!ui::command_shell_visible(reasons), "overview on: hidden");
    reasons.interface_hidden = toggle.toggle();
    expect(!ui::command_shell_visible(reasons), "overview and toggle: hidden");
    reasons.interface_hidden = toggle.toggle();
    expect(!ui::command_shell_visible(reasons), "toggled back while the overview is on: still hidden (never un-hides)");
    reasons.interface_hidden = toggle.toggle();
    reasons.overview = false;
    expect(!ui::command_shell_visible(reasons), "overview left while the toggle holds: still hidden");
    reasons.interface_hidden = toggle.toggle();
    expect(ui::command_shell_visible(reasons) && toggle.toggles() == 4, "second press restores; four presses counted");
    reasons.cinematic = true;
    reasons.interface_hidden = toggle.toggle();
    reasons.cinematic = false;
    expect(!ui::command_shell_visible(reasons), "a movie ended while the toggle holds: still hidden");
    // The pause menu and a resume do not touch the state; the battle's end resets it.
    expect(toggle.hidden(), "the state survives anything but the battle's end");
    toggle.reset();
    expect(!toggle.hidden() && ui::command_shell_visible({}), "reset at the battle's end shows the interface");
    // The drawn rule of the console as a pure function; the console itself (focus, keys, Escape gate) is tested by behavior in
    // tests/presentation/renderer/test_hide_interface.py (HideInterfaceRealWindow).
    expect(ui::console_visible(true, false) && !ui::console_visible(true, true) && !ui::console_visible(false, false)
        && !ui::console_visible(false, true), "the console is drawn only while open and the interface is shown");
}

// BVS-02: the groups of a loaded battle replace the ones of a fresh screen, in their saved order.
void restored_control_groups() {
    const auto units = fleet();
    ui::Selection saved;
    saved.click(sim::EntityId{2}, {}, units, viewport);
    saved.click(sim::EntityId{1}, ui::Modifiers{true, false, false}, units, viewport);
    saved.assign_group(1);
    saved.click(sim::EntityId{3}, {}, units, viewport);
    saved.assign_group(0);

    ui::Selection loaded;
    loaded.click(sim::EntityId{3}, {}, units, viewport);
    loaded.assign_group(7);
    loaded.restore_groups(saved.groups());
    expect(loaded.groups() == saved.groups() && loaded.group(1) == std::vector<sim::EntityId>{2, 1} && loaded.group(7).empty(),
           "a load restores every group in its saved order and leaves no older group");
    expect(loaded.group_of(1) == std::size_t{1} && loaded.group_of(2) == std::size_t{1} && loaded.group_of(3) == std::size_t{0},
           "the restored members show their group number");
    expect(loaded.units() == std::vector<sim::EntityId>{3}, "restoring groups leaves the selection alone");
    expect(!loaded.recall_group(1, false, 10.0, units) && loaded.units() == std::vector<sim::EntityId>{2, 1},
           "the first press after a load selects the group and does not move the camera");
    expect(loaded.recall_group(1, false, 12.0, units).has_value(), "the second press focuses it");

    const std::vector<sim::EntityId> standing{1, 3};
    loaded.retain_sorted(standing);
    expect(loaded.group(1) == std::vector<sim::EntityId>{1} && !loaded.group_of(2), "a member that no longer stands leaves its group");

    ui::Selection::Groups damaged{};
    damaged[2] = {1, 1, sim::invalid_entity_id};
    damaged[4] = {1, 2};
    loaded.restore_groups(damaged);
    expect(loaded.group(2) == std::vector<sim::EntityId>{1} && loaded.group(4) == std::vector<sim::EntityId>{2},
           "a unit is in one group at most, also after a damaged save");
}

void control_groups() {
    auto units = fleet();
    ui::Selection selection;
    selection.box({0.0F, 0.0F, 250.0F, 150.0F}, false, units);  // 1, 2
    selection.assign_group(1);
    selection.click(sim::EntityId{3}, {}, units, viewport);
    selection.assign_group(2);
    expect(selection.group(1) == std::vector<sim::EntityId>{1, 2} && selection.group(2) == std::vector<sim::EntityId>{3},
           "Ctrl+n stores the selection");
    expect(!selection.recall_group(1, false, 300.0, units) && selection.units() == std::vector<sim::EntityId>{1, 2},
           "n selects the group");
    expect(!selection.recall_group(2, true, 306.0, units) && selection.units() == std::vector<sim::EntityId>{1, 2, 3},
           "Shift+n adds it");
    const auto focus = selection.recall_group(2, false, 327.0, units);
    expect(focus && close_to((*focus)[0], 80.0F) && close_to((*focus)[1], 0.0F),
           "the same group again within 30 logical frames focuses the camera");
    expect(!selection.recall_group(2, false, 360.0, units), "31 or more logical frames later it only selects");
    expect(!selection.recall_group(1, false, 375.0, units), "another group does not focus");

    expect(selection.recall_group(1, false, 375.0, units).has_value(),
           "paused logical frame still allows focus regardless of elapsed wall time");
    expect(!selection.recall_group(1, false, 406.0, units), "31 frames expires the focus window");
    expect(selection.recall_group(1, false, 435.0, units).has_value(), "29 frames still focuses");
    expect(!selection.recall_group(1, false, 465.0, units), "exactly 30 frames expires the window");
    expect(!selection.recall_group(1, false, 100.0, units), "rewinding the frame does not focus");

    // A unit is in one group at most.
    selection.clear();
    selection.click(sim::EntityId{2}, {}, units, viewport);
    selection.assign_group(3);
    expect(selection.group(1) == std::vector<sim::EntityId>{1} && selection.group(3) == std::vector<sim::EntityId>{2},
           "assigning takes the unit out of its old group");
    const auto joined = selection.add_to_group(1, 600.0, units);
    expect(!joined && selection.group(1) == std::vector<sim::EntityId>{1, 2} && selection.group(3).empty()
               && selection.units() == std::vector<sim::EntityId>{2, 1}, "Alt+n adds the selection and selects the group");

    // Destroyed members: not selected, not counted in the focus.
    units.erase(units.begin());  // unit 1 is gone
    selection.recall_group(1, false, 900.0, units);
    const auto focus_survivor = selection.recall_group(1, false, 915.0, units);
    expect(selection.units() == std::vector<sim::EntityId>{2} && focus_survivor && close_to((*focus_survivor)[0], 40.0F),
           "only standing members are selected and focused");

    // An owner change (Lua Change_Owner, event 30) takes the unit out of the previous local owner's selection and control
    // groups; another observer's view and a same-owner event change nothing.
    auto changing = fleet();
    ui::Selection owned;
    owned.box({0.0F, 0.0F, 250.0F, 150.0F}, false, changing);  // 1, 2
    owned.assign_group(1);
    owned.owner_changed(1, 1, 3, 2);
    owned.owner_changed(1, 1, 1, 1);
    expect(owned.group(1) == std::vector<sim::EntityId>({1, 2}) && owned.units() == std::vector<sim::EntityId>({1, 2}),
           "an owner change seen by another observer, or to the same owner, keeps the unit");
    owned.owner_changed(1, 1, 3, 1);
    expect(owned.group(1) == std::vector<sim::EntityId>{2} && owned.units() == std::vector<sim::EntityId>{2},
           "the previous owner's selection and control group lose the unit");
}

void overview() {
    // FoC Space_Mode: clicks 10 in 1.8 s, distances 2200 and 2900, FOV 60 and 70, Pitch2 80, no Pitch.
    const std::string xml =
        "<TacticalCameras><TacticalCamera Name=\"Space_Mode\">"
        "<Tactical_Overview_Click_Time>1.8</Tactical_Overview_Click_Time>"
        "<Tactical_Overview_Clicks>10</Tactical_Overview_Clicks>"
        "<Tactical_Overview_Distance>2200.0</Tactical_Overview_Distance>"
        "<Tactical_Overview_Distance2>2900.0</Tactical_Overview_Distance2>"
        "<Tactical_Overview_FOV>60.0</Tactical_Overview_FOV><Tactical_Overview_FOV2>70.0</Tactical_Overview_FOV2>"
        "<Tactical_Overview_Pitch2>80.0</Tactical_Overview_Pitch2>"
        "</TacticalCamera></TacticalCameras>";
    const auto bytes = std::as_bytes(std::span(xml.data(), xml.size()));
    const auto loaded = camera::load_overview_constants({bytes, "data/xml/tacticalcameras.xml", ""}, camera::Mode::space);
    expect(static_cast<bool>(loaded), "the Space_Mode overview tags load");
    if (!loaded) return;
    const camera::OverviewConstants c = loaded.value();
    expect(c.clicks == 10 && close_to(c.click_time, 1.8F) && close_to(c.distance, 2200.0F) && close_to(c.distance2, 2900.0F)
               && close_to(c.fov, 60.0F) && close_to(c.pitch2, 80.0F) && close_to(c.pitch, 62.0F),
           "values as authored; the absent pitch keeps FoC's constructor 62");
    const std::string bad = "<TacticalCameras><TacticalCamera Name=\"Space_Mode\">"
                            "<Tactical_Overview_Clicks>2.5</Tactical_Overview_Clicks></TacticalCamera></TacticalCameras>";
    expect(!camera::load_overview_constants({std::as_bytes(std::span(bad.data(), bad.size())), "x.xml", ""},
                                            camera::Mode::space), "a fractional click count is refused");

    const std::string land_xml = "<TacticalCameras><TacticalCamera Name=\"Land_Mode\">"
                                 "<Tactical_Overview_Clicks>4</Tactical_Overview_Clicks>"
                                 "</TacticalCamera></TacticalCameras>";
    const auto land = camera::load_overview_constants(
        {std::as_bytes(std::span(land_xml.data(), land_xml.size())), "data/xml/tacticalcameras.xml", ""},
        camera::Mode::land);
    expect(land && land.value().clicks == 4, "land keeps FoC's four-click overview count");

    // #413: the project space configs supply five; the FoC XML baseline above stays ten.
    camera::OverviewConstants project = c;
    project.clicks = 5;
    camera::TacticalOverview project_view(project);
    for (int click = 0; click < 4; ++click) project_view.wheel(1.0F, 1900.0F, 1900.0F, click * 0.05);
    expect(project_view.level() == camera::OverviewLevel::off && project_view.pending_clicks() == 4,
           "four space clicks at maximum do not enter the overview");
    project_view.wheel(1.0F, 1900.0F, 1900.0F, 0.2);
    expect(project_view.level() == camera::OverviewLevel::overview,
           "five space clicks enter the overview");
    for (int click = 0; click < 4; ++click) project_view.wheel(1.0F, 1900.0F, 1900.0F, 0.25 + click * 0.05);
    expect(project_view.level() == camera::OverviewLevel::overview && project_view.pending_clicks() == 4,
           "four more space clicks do not enter the map overview");
    project_view.wheel(1.0F, 1900.0F, 1900.0F, 0.45);
    expect(project_view.level() == camera::OverviewLevel::map,
           "five more space clicks enter the map overview");

    camera::TacticalOverview view(c);
    constexpr float max = 1900.0F;
    // Zooming out in range resets the count; clicks at the maximum within the settle time do not count.
    expect(view.wheel(1.0F, 1500.0F, max, 0.0), "in range the wheel zooms the tactical camera");
    view.wheel(1.0F, max, max, 0.5);
    expect(view.pending_clicks() == 0, "clicks right after the zoom reached the maximum do not count");
    for (int click = 0; click < 9; ++click) view.wheel(1.0F, max, max, 1.0 + click * 0.05);
    expect(view.level() == camera::OverviewLevel::off && view.pending_clicks() == 9, "nine clicks are not enough");
    view.advance(1.9);
    expect(view.pending_clicks() == 0, "the count restarts after Tactical_Overview_Click_Time");
    for (int click = 0; click < 10; ++click) view.wheel(1.0F, max, max, 4.0 + click * 0.05);
    expect(view.level() == camera::OverviewLevel::overview, "ten clicks at the maximum enter the overview");
    expect(!view.wheel(1.0F, max, max, 5.0), "the tactical camera no longer zooms");
    for (int click = 0; click < 9; ++click) view.wheel(1.0F, max, max, 5.1);
    expect(view.level() == camera::OverviewLevel::map, "ten more enter the map overview");
    view.wheel(-1.0F, max, max, 6.0);
    expect(view.level() == camera::OverviewLevel::overview, "one click in steps back to the overview");
    view.wheel(-1.0F, max, max, 6.1);
    expect(view.level() == camera::OverviewLevel::off, "and one more leaves it");
    view.toggle();
    view.toggle();
    expect(view.level() == camera::OverviewLevel::map, "the overview key cycles overview and map");
    view.toggle();
    expect(view.level() == camera::OverviewLevel::off && view.transitions() == 7, "and back off");

    camera::TacticalFrame tactical;
    tactical.width = 1280;
    tactical.height = 720;
    tactical.vertical_fov_degrees = 50.0F;
    tactical.near_plane = 10.0F;
    tactical.far_plane = 3000.0F;
    tactical.target = {100.0F, 0.0F, -200.0F};
    tactical.eye = {100.0F, 900.0F, 800.0F};
    const auto off = view.frame(tactical, 30.0F, 6100.0F);
    expect(off && off.value() == tactical, "off: the tactical frame is drawn");
    view.toggle();
    const auto first = view.frame(tactical, 30.0F, 6100.0F);
    const auto length = [](const camera::TacticalFrame& frame) {
        const float x = frame.eye[0] - frame.target[0], y = frame.eye[1] - frame.target[1], z = frame.eye[2] - frame.target[2];
        return std::sqrt(x * x + y * y + z * z);
    };
    expect(first && close_to(length(first.value()), 2200.0F, 0.5F) && close_to(first.value().vertical_fov_degrees,
               2.0F * std::atan(0.75F * std::tan(30.0F * 3.14159265F / 180.0F)) * 180.0F / 3.14159265F)
               && first.value().target == tactical.target && first.value().far_plane >= 4400.0F,
           "the overview frame: Tactical_Overview_Distance and _FOV around the same target");
    expect(first && close_to(first.value().eye[1] - tactical.target[1], 2200.0F * std::sin(62.0F * 3.14159265F / 180.0F), 0.5F),
           "at Tactical_Overview_Pitch");
    view.toggle();
    const auto map = view.frame(tactical, 30.0F, 6100.0F);
    expect(map && close_to(length(map.value()), 2900.0F, 0.5F), "the map overview: Tactical_Overview_Distance2");
    const auto capped = view.frame(tactical, 30.0F, 1000.0F);
    // #515: Tactical_Overview_FOV2 70 as its 4:3 vertical angle (tangent 3/4 of the XML one's).
    expect(capped && close_to(length(capped.value()), 1000.0F / (0.75F * std::tan(35.0F * 3.14159265F / 180.0F)), 0.5F),
           "capped so a small map's half extent fits Tactical_Overview_FOV2");
    expect(map && close_to(map.value().eye[0], tactical.target[0], 0.5F), "at yaw 0");
}

// #350: entering FoC's overview map sets the camera's own yaw to 0; the overview entered
// from the map keeps it; leaving the overview restores the saved tactical yaw.
void overview_yaw() {
    const camera::OverviewConstants c{2200.0F, 2900.0F, 62.0F, 80.0F, 60.0F, 70.0F, 10U, 1.8F};
    camera::TacticalOverview view(c);
    expect(!view.view_yaw(30.0F), "off: no overview yaw");
    view.toggle();
    expect(view.view_yaw(30.0F) == 30.0F, "the overview keeps the tactical yaw");
    view.toggle();
    expect(view.view_yaw(30.0F) == 0.0F, "the map overview draws yaw 0");
    constexpr float max = 1900.0F;
    view.wheel(-1.0F, max, max, 0.0);
    expect(view.level() == camera::OverviewLevel::overview && view.view_yaw(30.0F) == 0.0F,
           "one click in: the overview keeps yaw 0");
    view.wheel(-1.0F, max, max, 0.1);
    expect(view.level() == camera::OverviewLevel::off && !view.view_yaw(30.0F), "leaving restores the tactical yaw");
    view.toggle();
    expect(view.view_yaw(30.0F) == 30.0F, "a new overview takes the tactical yaw again");
}

// #350: in every overview level and at any tactical yaw, a pan moves the target along the drawn
// view's screen axes: right along the screen's right, up along its ground-projected forward.
void overview_pan_follows_the_screen() {
    camera::Constants k;
    k.distance_min = 100.0F;
    k.distance_max = 1900.0F;
    k.distance_default = 1900.0F;
    k.distance_per_mouse_unit = 50.0F;
    k.pitch_min = -10.0F;
    k.pitch_max = 85.0F;
    k.pitch_default = 45.0F;
    k.pitch_when_zoomed_in = 45.0F;
    k.yaw_min = -180.0F;
    k.yaw_max = 180.0F;
    k.yaw_per_mouse_unit = 1.5F;
    k.fov_min = 50.0F;
    k.fov_max = 50.0F;
    k.fov_default = 50.0F;
    k.near_clip = 10.0F;
    k.far_clip = 30000.0F;
    k.tactical_min_scroll_speed = 10.0F;
    k.tactical_max_scroll_speed = 20.0F;
    const camera::OverviewConstants c{2200.0F, 2900.0F, 62.0F, 80.0F, 60.0F, 70.0F, 10U, 1.8F};
    const camera::SourceTargetBounds bounds{-5000.0F, 5000.0F, -5000.0F, 5000.0F, "synthetic.json", "synthetic", "test"};
    const auto check = [](const bool condition, const std::string& message) { expect(condition, message.c_str()); };
    const auto unit = [](std::array<float, 3> v) {
        const float n = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        return std::array<float, 3>{v[0] / n, v[1] / n, v[2] / n};
    };
    const auto dot = [](const std::array<float, 3>& a, const std::array<float, 3>& b) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    for (const float yaw : {0.0F, 30.0F, 135.0F, -90.0F}) {
        // Tactical -> overview -> map -> (one click in) overview again.
        for (const int presses : {1, 2, 3}) {
            const std::string what = "yaw " + std::to_string(static_cast<int>(yaw)) + ", step " + std::to_string(presses);
            auto made = camera::BoundedTacticalController::create(k, bounds, {0.0F, 0.0F, 0.0F}, 1.0F, yaw, 1280, 720);
            check(made.has_value(), what + ": controller");
            if (!made) continue;
            auto controller = made.value();
            camera::TacticalOverview view(c);
            view.toggle();
            if (presses >= 2) view.toggle();
            if (presses == 3) view.wheel(-1.0F, 1900.0F, 1900.0F, 0.0);
            const auto drawn = view.frame(controller.tactical_frame(), controller.yaw_degrees(), 6100.0F);
            check(drawn.has_value(), what + ": drawn frame");
            if (!drawn) continue;
            const auto& f = drawn.value();
            const auto forward = unit({f.target[0] - f.eye[0], f.target[1] - f.eye[1], f.target[2] - f.eye[2]});
            // Screen right = forward x up; screen up on the plane = forward without its height.
            const auto right = unit({forward[1] * f.up[2] - forward[2] * f.up[1], forward[2] * f.up[0] - forward[0] * f.up[2],
                                     forward[0] * f.up[1] - forward[1] * f.up[0]});
            const auto ahead = unit({forward[0], 0.0F, forward[2]});
            for (const auto& [units, axis, name] :
                 {std::tuple{camera::PanDisplacement{10.0F, 0.0F}, right, "right"},
                  std::tuple{camera::PanDisplacement{0.0F, 10.0F}, ahead, "up"}}) {
                auto moved = controller;
                camera::TacticalStep step{};
                step.translate_units = units;
                step.view_yaw_degrees = view.view_yaw(controller.yaw_degrees());
                check(moved.advance(step).has_value(), what + ": " + name + " pan");
                const auto& from = controller.tactical_frame().target;
                const auto& to = moved.tactical_frame().target;
                const auto went = unit({to[0] - from[0], 0.0F, to[2] - from[2]});
                check(dot(went, axis) > 0.9999F, what + ": a " + name + " pan follows the screen");
                check(moved.yaw_degrees() == yaw, what + ": the tactical yaw is kept");
            }
        }
    }
}

// MM-11: the world point comes from a square radar over a rectangular height field.
void land_minimap_orders() {
    using presentation::live::land_minimap_ground;
    using presentation::live::land_minimap_move_allowed;
    const auto fixed = [](int v) { return sim::math::Fixed::from_integer(v).value(); };
    tactical::LandTerrainInput field;
    field.width = 3;
    field.height = 2;
    field.spacing = fixed(10);
    field.heights = {fixed(2), fixed(4), fixed(6), fixed(6), fixed(8), fixed(10)};
    field.surfaces.resize(6);
    field.passability.resize(6);
    const auto terrain = tactical::LandTerrain::build(field).value();
    const auto extents = ui::minimap_extents(0, 20, 0, 10);
    const auto at = [&](double u, double v) {
        const auto xy = ui::minimap_world(extents, {u, v});
        return land_minimap_ground(terrain, fixed(static_cast<int>(xy[0])), fixed(static_cast<int>(xy[1])));
    };
    expect(!at(0, -0.8) && !at(0, 0.8), "MM-11: both padded strips of a rectangular map reject input");
    const auto corner = at(-1, 0.5);
    expect(corner && corner->point.z == fixed(6), "north-west is the last terrain row");
    field.map_bounds = tactical::LandBounds{fixed(2), fixed(1), fixed(18), fixed(9)};
    const auto bounded = tactical::LandTerrain::build(field).value();
    expect(!land_minimap_ground(bounded, fixed(1), fixed(5))
           && land_minimap_ground(bounded, fixed(15), fixed(5)), "an explicit playable rectangle restricts sampled ground");
    const auto pick = at(0.5, 0);
    expect(pick && pick->point == sim::math::Vec3{fixed(15), fixed(5), fixed(7)}
           && pick->entity == sim::invalid_entity_id && !pick->hostile, "radar orders target bilinear ground only");
    if (!pick) return;
    ui::CommandScheduler scheduler(1);
    ui::OrderInput orders(scheduler);
    expect(!orders.world_command(*pick, ui::CommandOrigin::minimap).value(), "empty selection orders nothing");
    orders.set_selection({9, 3});
    for (const auto mode : {ui::OrderMode::none, ui::OrderMode::move}) {
        orders.arm(mode);
        expect(land_minimap_move_allowed(mode, false, false)
               && orders.world_command(*pick, ui::CommandOrigin::minimap).value(), "plain or armed move on land");
        const auto sent = scheduler.take(scheduler.open_tick());
        const auto* move = sent.size() == 1 ? std::get_if<tactical::MovePayload>(&sent.front().payload) : nullptr;
        expect(move && move->destination == pick->point && !move->append && !move->through_hazards && !move->final_yaw
               && sent.front().units == orders.selection() && orders.mode() == ui::OrderMode::none,
               "one ground move for the group consumes Move and carries no unsupported flags");
    }
    for (const auto mode : {ui::OrderMode::attack, ui::OrderMode::guard, ui::OrderMode::attack_move, ui::OrderMode::waypoint})
        expect(!land_minimap_move_allowed(mode, false, false), "unsupported radar modes cannot fall through to a move");
    expect(!land_minimap_move_allowed(ui::OrderMode::none, true, false)
           && !land_minimap_move_allowed(ui::OrderMode::none, true, true)
           && !land_minimap_move_allowed(ui::OrderMode::none, false, true), "no attack-move, guard or queue modifiers on land");
}

// Selection gestures never reach the simulation: a run that selects, boxes and recalls groups
// with no order has the command stream and hashes of an idle run; only the issued orders differ.
// O-1, O-2, O-3 and PR #342's review: a release needs its press, and attack mode is disarmed by any
// right click that is not on an enemy, including one on a selected own unit or an ally.
void right_clicks() {
    expect(ui::right_release(std::nullopt, {300.0F, 200.0F}, 100.0F, 4.0F) == ui::RightRelease::ignored,
           "a right release without a stored press (cancelled or synthetic) is no click");
    // O-2: the larger screen side decides: <= 4 px a click, 4..100 px the compass, 100 px or more a cancel.
    const std::array<float, 2> press{300.0F, 200.0F};
    for (const auto& [release, expected, what] : std::vector<std::tuple<std::array<float, 2>, ui::RightRelease, const char*>>{
             {{300.0F, 200.0F}, ui::RightRelease::click, "no movement"},
             {{303.0F, 203.0F}, ui::RightRelease::click, "3 px"},
             {{304.0F, 200.0F}, ui::RightRelease::click, "exactly 4 px"},
             {{300.0F, 204.0F}, ui::RightRelease::click, "exactly 4 px vertically"},
             {{304.5F, 200.0F}, ui::RightRelease::compass, "past 4 px"},
             {{340.0F, 260.0F}, ui::RightRelease::compass, "60 px"},
             {{399.0F, 200.0F}, ui::RightRelease::compass, "99 px"},
             {{300.0F, 299.9F}, ui::RightRelease::compass, "99.9 px"},
             {{400.0F, 200.0F}, ui::RightRelease::cancel, "exactly 100 px"},
             {{300.0F, 301.0F}, ui::RightRelease::cancel, "101 px"},
             {{300.0F, 200.0F + 400.0F}, ui::RightRelease::cancel, "far away"},
             {{396.0F, 296.0F}, ui::RightRelease::compass, "the larger side, not the diagonal: 96 px each way"},
             {{404.0F, 280.0F}, ui::RightRelease::cancel, "the larger side counts alone: 104 px and 80 px"},
             {{200.0F, 100.0F}, ui::RightRelease::cancel, "dragging up and left counts the same"},
         }) {
        expect(ui::right_release(press, release, 100.0F, 4.0F) == expected,
               (std::string("right drag release: ") + what).c_str());
    }

    // O-2: the facing-only drag turns towards the heading from the press to the release ground point,
    // at the retail 0.1 degree precision, and is empty for a drag that stayed on one point.
    {
        const auto east = ui::facing_point({10.0F, 20.0F, 0.0F}, {15.0F, 20.0F, 0.0F}, 1000.0F);
        expect(east && std::abs((*east)[0] - 1010.0F) < 0.01F && std::abs((*east)[1] - 20.0F) < 0.01F && (*east)[2] == 0.0F,
               "a drag to the east faces due east along a far line from the press point");
        const auto north_west = ui::facing_point({0.0F, 0.0F, 0.0F}, {-3.0F, 3.0F, 0.0F}, 1000.0F);
        expect(north_west && std::abs((*north_west)[0] + 707.1F) < 0.2F && std::abs((*north_west)[1] - 707.1F) < 0.2F,
               "a 135 degree drag faces 135 degrees");
        const auto rounded = ui::facing_point({0.0F, 0.0F, 0.0F}, {100.0F, 0.04F, 0.0F}, 10000.0F);
        // atan2(0.04, 100) = 0.0229 degrees, which rounds to 0.0: the heading is quantised to 0.1 degree.
        expect(rounded && std::abs((*rounded)[1]) < 1.0e-3F, "the heading is rounded to 0.1 degree");
        expect(!ui::facing_point({1.0F, 1.0F, 0.0F}, {1.0F, 1.0F, 0.0F}), "a drag with no direction has no facing");
        expect(!ui::facing_point({0.0F, 0.0F, 0.0F}, {std::numeric_limits<float>::quiet_NaN(), 0.0F, 0.0F}),
               "a non-finite release point has no facing");
    }

    // N2: the target always reaches the simulation inside its coordinate range (a target past it makes the
    // planner stop the ships without a turn), also with the press at a map edge.
    {
        const float sim_limit = static_cast<float>(sim::tactical::max_motion_coordinate);
        expect(ui::facing_target_limit < sim_limit, "the facing target limit is inside the simulation's coordinate range");
        const auto inside = [&](const std::optional<ui::Vec3f>& target) {
            return target && std::abs((*target)[0]) <= ui::facing_target_limit && std::abs((*target)[1]) <= ui::facing_target_limit;
        };
        const auto middle = ui::facing_point({0.0F, 0.0F, 0.0F}, {5.0F, 0.0F, 0.0F});
        expect(middle && std::abs((*middle)[0] - ui::facing_target_range) < 1.0F, "away from the edge the target keeps the full range");
        const auto edge_east = ui::facing_point({180000.0F, 0.0F, 0.0F}, {180005.0F, 0.0F, 0.0F});
        expect(inside(edge_east) && (*edge_east)[0] > 180000.0F + ui::facing_target_min_range - 1.0F,
               "a press near the east edge shortens the range and still turns east");
        // A heading that still has room is cut to stay inside the box; one with none left makes no target.
        for (const auto& [from, to, has_room, what] : std::vector<std::tuple<ui::Vec3f, ui::Vec3f, bool, std::string_view>>{
                 {ui::Vec3f{-190000.0F, 150000.0F, 0.0F}, ui::Vec3f{-190010.0F, 150010.0F, 0.0F}, true, "north-west corner heading north-west"},
                 {ui::Vec3f{150000.0F, -150000.0F, 0.0F}, ui::Vec3f{150010.0F, -149990.0F, 0.0F}, true, "south-east corner heading north-east"},
                 {ui::Vec3f{0.0F, 195000.0F, 0.0F}, ui::Vec3f{3.0F, 195010.0F, 0.0F}, false, "north edge heading north"},
                 {ui::Vec3f{-195000.0F, 0.0F, 0.0F}, ui::Vec3f{-195010.0F, 0.0F, 0.0F}, false, "west edge heading west"}}) {
            const auto target = ui::facing_point(from, to);
            expect(has_room ? inside(target) : !target.has_value(), (std::string("the facing target at the ") + std::string(what)).c_str());
        }
        expect(!ui::facing_point({199990.0F, 0.0F, 0.0F}, {200000.0F, 0.0F, 0.0F}),
               "a press with no room left along the heading makes no facing target");
        expect(!ui::facing_point({250000.0F, 0.0F, 0.0F}, {250010.0F, 0.0F, 0.0F}), "a press outside the limit makes no facing target");
        expect(inside(ui::facing_point({199990.0F, 0.0F, 0.0F}, {189990.0F, 0.0F, 0.0F})),
               "the same press heading inwards still has a full-range target");
    }

    // N1, N3: the compass release is decided on the ground points; no press ground cancels it.
    {
        const ui::Vec3f press{40.0F, 50.0F, 0.0F};
        const ui::Vec3f release{500.0F, 600.0F, 0.0F};
        using Kind = ui::CompassPlan::Kind;
        expect(ui::compass_plan(std::nullopt, release, true, true).kind == Kind::cancel,
               "a press with no ground point cancels the gesture instead of moving to the release point");
        expect(ui::compass_plan(std::nullopt, release, false, false).kind == Kind::cancel, "and so on land");
        const auto moving = ui::compass_plan(press, release, false, true);
        expect(moving.kind == Kind::move && moving.press == press, "a press off the selection moves at the press point");
        const auto turning = ui::compass_plan(press, release, true, true);
        expect(turning.kind == Kind::face && turning.press == press && turning.toward[0] > press[0], "a press on a selected ship in space turns");
        expect(ui::compass_plan(press, release, true, false).kind == Kind::move, "land has no facing-only order: it moves at the press point");
        expect(ui::compass_plan(press, press, true, true).kind == Kind::move, "a drag with no ground direction is just the move");
    }

    const auto own = unit(1, 7, true, {0.0F, 0.0F, 0.0F}, std::nullopt);
    // O-2 / O-6: display delay is independent of order admission; yaw wraps after rounding.
    expect(!ui::compass_visible(std::array<float, 2>{0, 0}, {5, 0}, 0.499, 100.0F, 4.0F), "arrow waits 500 ms");
    expect(ui::compass_visible(std::array<float, 2>{0, 0}, {5, 0}, 0.5, 100.0F, 4.0F), "arrow appears at 500 ms");
    expect(!ui::compass_visible(std::array<float, 2>{0, 0}, {4, 0}, 1, 100.0F, 4.0F), "click threshold has no arrow");
    expect(!ui::compass_visible(std::array<float, 2>{0, 0}, {100, 0}, 1, 100.0F, 4.0F), "cancel threshold hides arrow");
    expect(!ui::compass_visible(std::nullopt, {5, 0}, 1, 100.0F, 4.0F), "cancelled press has no arrow");
    expect(ui::compass_yaw({0, 0, 0}, {1, -1, 0}) == sim::math::Fixed::from_integer(315).value(), "negative heading wraps");
    expect(ui::compass_yaw({0, 0, 0}, {1000, -0.1F, 0}) == sim::math::Fixed{}, "rounding through 360 wraps to zero");
    expect(ui::compass_yaw({0, 0, 0}, {1, 2, 0}) == sim::math::Fixed::from_ratio(634, 10).value(), "heading rounds to a tenth");
    expect(!ui::compass_yaw({0, 0, 0}, {0, 0, 0}), "coincident points have no heading");
    const auto ally = unit(20, 7, false, {0.0F, 0.0F, 0.0F}, std::nullopt);
    const auto enemy = unit(30, 7, false, {0.0F, 0.0F, 0.0F}, std::nullopt, true);
    using ui::OrderMode;
    using ui::RightClick;
    expect(ui::right_click(OrderMode::none, &own, true) == RightClick::nothing, "no mode: a selected own unit takes no order");
    expect(ui::right_click(OrderMode::none, &own, true, true) == RightClick::order,
           "#10195: a face drag released on the selected own ship still orders (the turn)");
    expect(ui::right_click(OrderMode::none, &ally, false, true) == RightClick::nothing, "a face drag released on an ally still orders nothing");
    expect(ui::right_click(OrderMode::none, &own, true, false) == RightClick::nothing, "a plain click on the own selected ship still orders nothing");
    expect(ui::right_click(OrderMode::none, &ally, false) == RightClick::nothing, "no mode: an ally takes no order");
    auto neutral_pad = unit(40, 4, false, {0.0F, 0.0F, 0.0F}, std::nullopt);
    neutral_pad.neutral = true;
    expect(ui::right_click_target(&neutral_pad, true) == nullptr, "#7192: a click over a neutral map object is the ground order under it");
    expect(ui::right_click(OrderMode::none, ui::right_click_target(&neutral_pad, true), false) == RightClick::order,
        "#7192: no mode: a neutral capture point is a move");
    expect(ui::right_click_target(&neutral_pad, false) == &neutral_pad, "a neutral unit that is no map object stays the pick");
    auto owned_neutral = unit(41, 4, true, {0.0F, 0.0F, 0.0F}, std::nullopt);
    owned_neutral.neutral = true;
    expect(ui::right_click_target(&owned_neutral, true) == &owned_neutral, "an owned neutral-faction object stays the pick");
    expect(ui::right_click(OrderMode::none, ui::right_click_target(&owned_neutral, true), true) == RightClick::nothing,
        "a selected owned neutral-faction object still takes no order");
    neutral_pad.hostile = true;
    expect(ui::right_click_target(&neutral_pad, true) == &neutral_pad, "a hostile neutral object stays a target");
    expect(ui::right_click_target(&ally, false) == &ally && ui::right_click_target(nullptr, true) == nullptr, "other picks are unchanged");
    expect(ui::right_click(OrderMode::none, &own, false) == RightClick::order, "no mode: an unselected own unit is a move");
    expect(ui::right_click(OrderMode::none, &enemy, false) == RightClick::order, "no mode: an enemy is an attack");
    expect(ui::right_click(OrderMode::none, nullptr, false) == RightClick::order, "no mode: empty space is a move");
    expect(ui::right_click(OrderMode::attack, &enemy, false) == RightClick::order, "attack mode attacks an enemy");
    for (const auto& [over, selected, what] : std::vector<std::tuple<const ui::BattleUnit*, bool, std::string_view>>{
             {&own, true, "a selected own unit"}, {&own, false, "an own unit"}, {&ally, false, "an ally"}, {nullptr, false, "empty space"}}) {
        expect(ui::right_click(OrderMode::attack, over, selected) == RightClick::disarm,
               (std::string("attack mode is disarmed by a right click on ") + std::string(what)).c_str());
        expect(ui::right_click(OrderMode::move, over, selected) == RightClick::order,
               (std::string("move mode moves on ") + std::string(what)).c_str());
    }
    expect(ui::right_click(OrderMode::move, &enemy, false) == RightClick::order, "move mode moves onto an enemy");

    // The review's repro: A, right click the selected unit, right click empty space: the second click moves.
    ui::CommandScheduler scheduler(1);
    ui::OrderInput input(scheduler);
    input.set_selection(std::vector<sim::EntityId>{1});
    input.arm(OrderMode::attack);
    if (ui::right_click(input.mode(), &own, true) == RightClick::disarm) input.cancel_mode();
    expect(input.mode() == OrderMode::none, "a right click on the selected unit disarms attack mode");
    expect(ui::right_click(input.mode(), nullptr, false) == RightClick::order, "the next right click on empty space orders");
    auto moved = input.world_command({{sim::math::Fixed::from_integer(50).value(), {}, {}}, sim::invalid_entity_id, false, false, false});
    expect(moved && moved.value(), "and the order is a move");
    (void)scheduler.take(scheduler.open_tick());

    // O-2: a compass drag (4..100 px) orders the plain move at the PRESS point; 100 px or more cancels a
    // move; a press on a selected ship turns the ships in place; an attack the release point decides
    // is not touched by any of it.
    const auto fixed = [](const std::int64_t value) { return sim::math::Fixed::from_integer(value).value(); };
    const sim::math::Vec3 release_point{fixed(500), fixed(600), {}};
    const sim::math::Vec3 press_point{fixed(40), fixed(50), {}};
    const sim::math::Vec3 toward{fixed(9000), fixed(50), {}};
    const ui::WorldPick empty_ground{release_point, sim::invalid_entity_id, false, false, false};
    const ui::WorldPick hostile_pick{release_point, 30, true, false, false};
    OrderMode point_order{};
    const auto issue_drag = [&](const ui::WorldPick& pick, const ui::OrderModifiers modifiers, const ui::RightDrag& drag,
                                std::optional<tactical::CommandPayload>& payload) {
        auto issued = input.world_command(pick, ui::CommandOrigin::world_click, modifiers, &drag, &point_order);
        expect(static_cast<bool>(issued), "a right drag command is not refused");
        auto taken = scheduler.take(scheduler.open_tick());
        if (issued && issued.value()) expect(taken.size() == 1, "one gesture issues exactly one group command");
        else expect(taken.empty(), "a cancelled gesture issues no command");
        if (!taken.empty()) expect(taken.front().units == input.selection(), "group members share the one command");
        payload = taken.empty() ? std::nullopt : std::optional<tactical::CommandPayload>(taken.back().payload);
        return issued && issued.value();
    };
    std::optional<tactical::CommandPayload> payload;
    expect(issue_drag(empty_ground, {}, ui::RightDrag{press_point, false, std::nullopt}, payload) && payload,
           "a compass drag orders");
    const auto* press_move = payload ? std::get_if<tactical::MovePayload>(&*payload) : nullptr;
    expect(press_move != nullptr && press_move->destination == press_point && !press_move->append,
           "a compass drag is a plain move at the press point, with no heading");
    const auto yaw = ui::compass_yaw({0, 0, 0}, {1, 2, 0});
    input.set_selection({1, 2, 3});
    expect(issue_drag(empty_ground, {}, ui::RightDrag{press_point, false, {}, yaw}, payload), "space compass move orders once");
    const auto* faced_move = payload ? std::get_if<tactical::MovePayload>(&*payload) : nullptr;
    expect(faced_move && faced_move->destination == press_point && faced_move->final_yaw == yaw,
        "one move carries the press point and quantised final yaw");
    expect(issue_drag(empty_ground, {false, true, false}, ui::RightDrag{press_point, false, {}, yaw}, payload), "queued compass move orders");
    faced_move = payload ? std::get_if<tactical::MovePayload>(&*payload) : nullptr;
    expect(faced_move && faced_move->append && faced_move->final_yaw == yaw, "queued move keeps the heading");
    expect(!issue_drag(empty_ground, {}, ui::RightDrag{press_point, true, {}, yaw}, payload) && !payload,
        "cancel sends no heading or move");
    expect(!issue_drag(empty_ground, {}, ui::RightDrag{{}, true, std::nullopt}, payload) && !payload,
           "a drag of 100 px or more cancels the move and sends nothing");
    expect(point_order == OrderMode::none, "a cancelled move clears destination feedback");
    expect(!issue_drag(empty_ground, ui::OrderModifiers{true, false, false}, ui::RightDrag{{}, true, std::nullopt}, payload) && !payload,
           "and cancels an attack-move too");
    input.arm(OrderMode::move);
    expect(!issue_drag(empty_ground, {}, ui::RightDrag{{}, true, std::nullopt}, payload) && input.mode() == OrderMode::move,
           "a cancelled drag keeps an armed move mode");
    expect(issue_drag(empty_ground, {}, ui::RightDrag{press_point, false, std::nullopt}, payload) && input.mode() == OrderMode::none,
           "a move-mode compass drag moves at the press point and disarms the mode");
    expect(issue_drag(empty_ground, ui::OrderModifiers{true, false, false}, ui::RightDrag{press_point, false, std::nullopt}, payload),
           "an attack-move drag orders");
    const auto* press_attack_move = payload ? std::get_if<tactical::AttackMovePayload>(&*payload) : nullptr;
    expect(press_attack_move != nullptr && press_attack_move->destination == press_point,
           "an attack-move drag attack-moves to the press point");
    expect(issue_drag(empty_ground, {}, ui::RightDrag{press_point, false, toward}, payload), "a facing-only drag orders");
    const auto* turn = payload ? std::get_if<tactical::FacePayload>(&*payload) : nullptr;
    expect(turn != nullptr && turn->target == toward, "a press on a selected ship turns the ships in place: no move");
    // N3: the facing-only drag wins over Ctrl (attack-move) and Alt (queue): it turns in place, never queues.
    for (const auto& modifiers : {ui::OrderModifiers{true, false, false}, ui::OrderModifiers{false, true, false}}) {
        expect(issue_drag(empty_ground, modifiers, ui::RightDrag{press_point, false, toward}, payload), "a modified facing drag orders");
        const auto* modified_turn = payload ? std::get_if<tactical::FacePayload>(&*payload) : nullptr;
        expect(modified_turn != nullptr && modified_turn->target == toward, "Ctrl or Alt does not change a facing-only drag");
    }
    // The release point decides an attack and a guard: no drag rule reaches them.
    for (const auto& drag : {ui::RightDrag{press_point, false, std::nullopt}, ui::RightDrag{{}, true, std::nullopt},
                             ui::RightDrag{press_point, false, toward}}) {
        expect(issue_drag(hostile_pick, {}, drag, payload), "a drag released on an enemy still attacks");
        const auto* attack = payload ? std::get_if<tactical::AttackPayload>(&*payload) : nullptr;
        expect(attack != nullptr && attack->target == 30, "the drag released on an enemy is the same attack");
        expect(issue_drag(empty_ground, ui::OrderModifiers{true, true, false}, drag, payload), "a guard-point drag still guards");
        const auto* guard_point = payload ? std::get_if<tactical::GuardPayload>(&*payload) : nullptr;
        expect(guard_point != nullptr && guard_point->destination == release_point,
               "the guard keeps the release point");
    }
    // OF-06: the guard payload keeps the release even when both visual effects use the press.
    const ui::Vec3f ridge{40, 50, 130}, valley{500, 600, 20};
    for (const bool waypoint : {false, true}) {
        const auto gesture = ui::right_release(std::array{640.F, 360.F}, {waypoint ? 540.F : 600.F, 360.F}, 100, 4);
        const bool cancelled = gesture == ui::RightRelease::cancel;
        expect(cancelled == waypoint, "exercise both the compass and the move cancellation boundary");
        if (waypoint) input.arm(OrderMode::waypoint);
        const ui::RightDrag drag{cancelled ? sim::math::Vec3{} : press_point, cancelled, std::nullopt};
        expect(issue_drag(empty_ground, {true, true}, drag, payload), "a point guard survives both drag distances");
        const auto* guard = payload ? std::get_if<tactical::GuardPayload>(&*payload) : nullptr;
        expect(guard && guard->destination == release_point && point_order == OrderMode::guard,
               "the submitted point guard retains the release destination");
        expect(ui::land_order_feedback_hit(point_order, gesture, ridge, valley) == ridge,
               "a land guard drag acknowledges the press including terrain height");
        expect(!ui::land_order_feedback_hit(point_order, gesture, std::nullopt, valley),
               "a missed press has no substitute destination");
    }
}

// #452 (docs/behaviour/space-orders.md OR-01): Ctrl+right click attack-moves, Ctrl+Alt+right click
// guards an own unit outside the selection or a point, an enemy is still attacked; the T and G
// modes do the same and disarm once used.
void modifier_orders() {
    using ui::OrderMode;
    using ui::RightClick;
    const auto own = unit(2, 7, true, {0.0F, 0.0F, 0.0F}, std::nullopt);
    expect(ui::right_click(OrderMode::attack_move, &own, true) == RightClick::order, "attack-move mode orders on any pick");
    expect(ui::right_click(OrderMode::guard, nullptr, false) == RightClick::order, "guard mode orders on any pick");
    ui::CommandScheduler scheduler(1);
    ui::OrderInput input(scheduler);
    input.set_selection(std::vector<sim::EntityId>{1});
    const sim::math::Vec3 ground{sim::math::Fixed::from_integer(50).value(), sim::math::Fixed::from_integer(60).value(), {}};
    const ui::WorldPick empty{ground, sim::invalid_entity_id, false, false, false};
    const ui::WorldPick friendly{ground, 2, false, true, false};
    const ui::WorldPick selected{ground, 1, false, true, true};
    const ui::WorldPick enemy{ground, 30, true, false, false};
    const ui::OrderModifiers ctrl{true, false};
    const ui::OrderModifiers ctrl_alt{true, true};
    OrderMode point_order{};
    const auto issue = [&](const ui::WorldPick& pick, const ui::OrderModifiers modifiers) {
        auto issued = input.world_command(pick, ui::CommandOrigin::world_click, modifiers, nullptr, &point_order);
        expect(issued && issued.value(), "the modified click issues an order");
        auto taken = scheduler.take(scheduler.open_tick());
        return taken.empty() ? tactical::CommandPayload{} : taken.back().payload;
    };
    const auto attack_moved = issue(empty, ctrl);
    const auto* attack_move = std::get_if<tactical::AttackMovePayload>(&attack_moved);
    expect(attack_move != nullptr && attack_move->destination == ground && attack_move->target == 0,
           "Ctrl on empty space: an attack-move to the point");
    expect(std::holds_alternative<tactical::AttackPayload>(issue(enemy, ctrl)), "Ctrl on an enemy: an attack");
    const auto guarded = issue(friendly, ctrl_alt);
    const auto* guard = std::get_if<tactical::GuardPayload>(&guarded);
    expect(guard != nullptr && guard->target == 2 && guard->destination == sim::math::Vec3{},
           "Ctrl+Alt on an own unit outside the selection: guard it, with no point");
    const ui::Vec3f terrain{50, 60, 12};
    const auto feedback = [&] { return ui::land_order_feedback_hit(point_order, ui::RightRelease::click, std::nullopt, terrain); };
    expect(!feedback(), "OF-06: escorting an unselected unit gives no land destination feedback");
    const auto held = issue(selected, ctrl_alt);
    const auto* point = std::get_if<tactical::GuardPayload>(&held);
    expect(point != nullptr && point->target == 0 && point->destination == ground,
           "Ctrl+Alt on a selected unit: guard the point");
    expect(point_order == OrderMode::guard && feedback() == terrain, "a selected unit still permits a point guard");
    input.arm(OrderMode::waypoint);
    expect(std::holds_alternative<tactical::GuardPayload>(issue(empty, ctrl_alt))
               && point_order == OrderMode::guard && feedback() == terrain, "a waypoint guard click marks the ground");
    expect(std::holds_alternative<tactical::AttackPayload>(issue(enemy, ctrl_alt)) && !feedback(),
           "a waypoint guard resolved to an attack gives no land destination feedback");
    input.cancel_mode();
    expect(std::holds_alternative<tactical::AttackPayload>(issue(enemy, ctrl_alt)), "Ctrl+Alt on an enemy: an attack");
    // #531 (OR-20): a pick that names a hardpoint of the enemy attacks that hardpoint, in every mode
    // that attacks; a pick with none attacks the unit.
    ui::WorldPick reticle = enemy;
    reticle.hardpoint = 3;
    const auto hardpoint_attack = issue(reticle, {});
    const auto* on_hardpoint = std::get_if<tactical::AttackPayload>(&hardpoint_attack);
    expect(on_hardpoint != nullptr && on_hardpoint->target == 30 && on_hardpoint->hardpoint == 3,
           "a click on an enemy's reticle: an attack on that hardpoint");
    const auto unit_attack = issue(enemy, {});
    const auto* on_unit = std::get_if<tactical::AttackPayload>(&unit_attack);
    expect(on_unit != nullptr && on_unit->hardpoint == tactical::attack_hull, "a click on an enemy: an attack on the unit");
    const auto moded_attack = issue(reticle, ctrl);
    const auto* under_ctrl = std::get_if<tactical::AttackPayload>(&moded_attack);
    expect(under_ctrl != nullptr && under_ctrl->hardpoint == 3, "Ctrl on an enemy's reticle: an attack on that hardpoint");
    input.arm(OrderMode::attack);
    const auto armed_attack = issue(reticle, {});
    const auto* armed = std::get_if<tactical::AttackPayload>(&armed_attack);
    expect(armed != nullptr && armed->hardpoint == 3 && input.mode() == OrderMode::none,
           "attack mode on an enemy's reticle: an attack on that hardpoint, then disarmed");
    input.arm(OrderMode::move);
    const auto moved_over = issue(reticle, {});
    expect(std::holds_alternative<tactical::MovePayload>(moved_over), "move mode on an enemy's reticle: still a move");
    input.arm(OrderMode::guard);
    const auto moded = issue(friendly, {});
    expect(std::holds_alternative<tactical::GuardPayload>(moded) && input.mode() == OrderMode::none,
           "guard mode guards and then disarms");
    input.arm(OrderMode::attack_move);
    const auto moded_move = issue(empty, {});
    expect(std::holds_alternative<tactical::AttackMovePayload>(moded_move) && input.mode() == OrderMode::none,
           "attack-move mode attack-moves and then disarms");
    expect(std::holds_alternative<tactical::MovePayload>(issue(empty, {})), "no modifier, no mode: a plain move");
}

void replay_invariance() {
    tactical::TacticalSetup setup;
    setup.seed = 82;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}, {2, 1, 2, tactical::player_flag_commandable}};
    for (const auto& [id, owner] : std::vector<std::pair<sim::EntityId, tactical::PlayerId>>{{1, 1}, {2, 1}, {10, 2}}) {
        tactical::UnitState state;
        state.entity_id = id;
        state.type_id = 7;
        state.owner = owner;
        state.position = {sim::math::Fixed::from_integer(static_cast<std::int64_t>(id) * 10).value(), {}, {}};
        setup.units.push_back(state);
    }
    const auto units = fleet();
    const auto run = [&](const bool orders) {
        std::vector<std::string> hashes;
        auto created = tactical::TacticalSession::create(setup);
        expect(static_cast<bool>(created), "the invariance session is valid");
        if (!created) return hashes;
        auto session = std::move(created).value();
        ui::CommandScheduler scheduler(1);
        ui::OrderInput input(scheduler);
        ui::Selection selection;
        const sim::InlineExecutor executor;
        for (std::uint64_t tick = 0; tick < 6; ++tick) {
            const std::string before = session.state_sha256();
            selection.click(sim::EntityId{1}, {}, units, viewport);
            selection.box({0.0F, 0.0F, 250.0F, 150.0F}, true, units);
            selection.assign_group(1);
            selection.recall_group(1, false, static_cast<double>(tick) * 15.0, units);
            input.set_selection(selection.units());
            if (orders && tick == 2) {
                auto issued = input.world_command({{sim::math::Fixed::from_integer(50).value(), {}, {}}, sim::invalid_entity_id, false, false, false});
                expect(issued && issued.value(), "the order is issued");
            }
            expect(session.state_sha256() == before && session.pending_command_count() == 0,
                   "selecting never touches the session");
            for (auto& command : scheduler.take(session.completed_tick())) {
                expect(static_cast<bool>(session.submit(command)), "the order is accepted");
            }
            auto stepped = session.step(executor);
            expect(static_cast<bool>(stepped), "the tick runs");
            if (!stepped) break;
            hashes.push_back(stepped.value().state_sha256);
        }
        return hashes;
    };
    const auto idle_run = [&] {
        std::vector<std::string> hashes;
        auto session = tactical::TacticalSession::create(setup).value();
        const sim::InlineExecutor executor;
        for (int tick = 0; tick < 6; ++tick) hashes.push_back(session.step(executor).value().state_sha256);
        return hashes;
    }();
    const auto selecting = run(false);
    const auto ordering = run(true);
    expect(selecting == idle_run, "selection alone leaves every tick hash as an idle run");
    expect(ordering.size() == idle_run.size() && ordering[1] == idle_run[1] && ordering.back() != idle_run.back(),
           "an order changes the hashes from its tick on, through its recorded command");
}

} // namespace

// #424: a squadron's craft are pick volumes of one unit, its team container.
void squadrons() {
    std::vector<ui::BattleUnit> units{unit(30, 300, true, {0.0F, 0.0F, 0.0F}, std::array{100.0F, 100.0F}),
                                      unit(30, 300, true, {40.0F, 0.0F, 0.0F}, std::array{130.0F, 100.0F}),
                                      unit(31, 300, true, {400.0F, 0.0F, 0.0F}, std::array{600.0F, 100.0F}),
                                      unit(1, 7, true, {800.0F, 0.0F, 0.0F}, std::array{900.0F, 100.0F})};
    units[0].part = 11;
    units[1].part = 12;
    units[2].part = 21;
    const auto picked = ui::pick_index(down_at(40.0F, 0.0F), units);
    expect(picked == std::size_t{1} && units[*picked].entity == 30 && units[*picked].part == 12,
           "a craft picks its squadron and tells the craft");
    expect(ui::pick_unit(down_at(40.0F, 0.0F), units) == sim::EntityId{30}, "the pick is the squadron's container");
    ui::Selection selection;
    expect(selection.click(sim::EntityId{30}, {}, units, viewport) && selection.units() == std::vector<sim::EntityId>{30},
           "a click on a craft selects its squadron");
    expect(selection.box({0.0F, 0.0F, 700.0F, 200.0F}, false, units)
               && selection.units() == std::vector<sim::EntityId>({30, 31}),
           "a box over two craft of a squadron selects the squadron once");
    selection.clear();
    expect(selection.double_click(sim::EntityId{30}, units, viewport)
               && selection.units() == std::vector<sim::EntityId>({30, 31}),
           "a double click selects the squadrons of that type on screen");
    // WSU-38 (#550): an icon's double click goes by the leader's craft type and the craft on
    // screen: squadron 32 (another squadron type, the same craft type) comes in; squadron 33's
    // craft are off screen, and squadron 34's craft are of another type.
    units[0].part_type = 900;
    units[1].part_type = 900;
    units[2].part_type = 900;
    units.push_back(unit(32, 301, true, {0.0F, 40.0F, 0.0F}, std::array{100.0F, 150.0F}));
    units.back().part = 41;
    units.back().part_type = 900;
    units.push_back(unit(33, 300, true, {0.0F, 900.0F, 0.0F}, std::array{100.0F, 5000.0F}));
    units.back().part = 51;
    units.back().part_type = 900;
    units.push_back(unit(34, 300, true, {0.0F, 80.0F, 0.0F}, std::array{100.0F, 180.0F}));
    units.back().part = 61;
    units.back().part_type = 901;
    selection.clear();
    selection.click(sim::EntityId{30}, {}, units, viewport);
    expect(selection.craft_type_on_screen(900, units, viewport)
               && selection.units() == std::vector<sim::EntityId>({30, 31, 32}),
           "WSU-38: every own squadron with a craft of that type on screen, once each");
    expect(!selection.craft_type_on_screen(900, units, viewport), "WSU-38: nothing new is no change");
}

// A flat rectangle at height z in model space, as two triangles.
ui::PickMesh deck(const float x0, const float x1, const float y0, const float y1, const float z) {
    return ui::make_pick_mesh({{ui::Vec3f{x0, y0, z}, ui::Vec3f{x1, y0, z}, ui::Vec3f{x1, y1, z}},
                               {ui::Vec3f{x0, y0, z}, ui::Vec3f{x1, y1, z}, ui::Vec3f{x0, y1, z}}});
}

// #665 (WSU-10 to WSU-12): a ship is picked by its collision mesh, a craft by its mesh or else by
// its Mouse_Collide_Override_Sphere_Radius sphere; the highest contact wins.
void pick_volumes() {
    // A capital ship: its box spans y -75..75, its hull mesh only y -20..20, at z 30.
    const ui::PickMesh hull = deck(-150.0F, 150.0F, -20.0F, 20.0F, 30.0F);
    ui::BattleUnit ship = unit(1, 7, true, {0.0F, 0.0F, 0.0F}, std::array{300.0F, 300.0F});
    ship.box = box_at({0.0F, 0.0F, 0.0F}, 150.0F);
    ship.mesh = &hull;
    expect(ui::pick_contact(down_at(0.0F, 10.0F), ship) == ui::Vec3f{0.0F, 10.0F, 30.0F},
           "a ship is hit on its collision mesh (WSU-11)");
    expect(!ui::pick_contact(down_at(0.0F, 50.0F), ship), "a ray inside the ship's box but off its mesh misses");
    // P-1: the full drawn bounds contain the effect and cover the unit behind it.
    ui::BattleUnit effect = ship;
    effect.entity = 9;
    ui::PickMesh collider;
    effect.mesh = &collider;
    const auto beam = down_at(0.0F, 10.0F);
    expect(ui::ray_box_contact(beam, effect.box) && !ui::pick_contact(beam, effect),
           "an explicitly empty collider cannot take a click through the effect");
    expect(ui::pick_unit(beam, std::array{effect, ship}) == ship.entity, "the unit behind the effect is picked");
    effect.sphere_radius = 50.0F;
    expect(ui::pick_unit(beam, std::array{ship, effect}) == effect.entity, "an empty mesh still allows the override sphere");
    collider.authored_box = true;
    collider.low = {-5.0F, -15.0F, 0.0F};
    collider.high = {5.0F, 15.0F, 4.0F};
    expect(ui::pick_contact(beam, effect) == ui::Vec3f{0.0F, 10.0F, 4.0F},
           "the authored box takes precedence over the override sphere");
    expect(ui::pick_unit(beam, std::array{effect, ship}) == ship.entity, "the box contact is below the unit");
    effect.sphere_radius = 0.0F;
    expect(!ui::pick_contact(down_at(8.0F, 10.0F), effect), "the authored box does not grow to the visual bounds");
    ui::BattleUnit scaled = ship;
    scaled.box = box_at({0.0F, 0.0F, 0.0F}, 150.0F, 0.0F, 2.0F);
    expect(ui::pick_contact(down_at(0.0F, 30.0F), scaled) == ui::Vec3f{0.0F, 30.0F, 60.0F},
           "the mesh is scaled and placed by the unit's frame");

    // Two X-wings over the hull: small meshes 1 unit above their centres, 50-unit spheres.
    const ui::PickMesh wing = deck(-5.0F, 5.0F, -3.0F, 3.0F, 1.0F);
    ui::BattleUnit craft = unit(2, 8, true, {20.0F, 0.0F, 30.0F}, std::array{320.0F, 300.0F});
    craft.mesh = &wing;
    craft.sphere_radius = 50.0F;
    ui::BattleUnit other = unit(3, 8, true, {-140.0F, 0.0F, 30.0F}, std::array{160.0F, 300.0F});
    other.mesh = &wing;
    other.sphere_radius = 50.0F;
    expect(ui::pick_contact(down_at(20.0F, 0.0F), craft) == ui::Vec3f{20.0F, 0.0F, 31.0F},
           "a ray on the craft's mesh hits the mesh, not the sphere above it (WSU-10)");
    const auto sphere = ui::pick_contact(down_at(20.0F, 15.0F), craft);
    expect(sphere && std::abs((*sphere)[2] - (30.0F + std::sqrt(2500.0F - 225.0F))) < 1.0e-3F,
           "off the mesh, the ray meets the override sphere (WSU-12)");
    const std::vector<ui::BattleUnit> units{ship, craft, other};
    expect(ui::pick_unit(down_at(20.0F, 15.0F), units) == sim::EntityId{2},
           "a fighter in front of a capital ship wins the pick by its sphere (#665)");
    expect(ui::pick_unit(down_at(-60.0F, 0.0F), units) == sim::EntityId{1},
           "a click on the hull between the fighters picks the ship");
    ui::BattleUnit no_sphere = craft;
    no_sphere.sphere_radius = 0.0F;
    expect(ui::pick_unit(down_at(20.0F, 15.0F), std::vector<ui::BattleUnit>{ship, no_sphere}) == sim::EntityId{1},
           "without the sphere the ship under the ray wins");

    // The owner's case: a double click on the fighter adds its type on screen, never the ship.
    ui::Selection selection;
    const auto picked = ui::pick_unit(down_at(20.0F, 15.0F), units);
    selection.click(picked, {}, units, viewport);
    selection.double_click(ui::pick_unit(down_at(20.0F, 15.0F), units), units, viewport);
    expect(selection.units() == std::vector<sim::EntityId>({2, 3}), "a double click on the fighter adds no ship (#665)");
}

// OR-20, WSU-11: an attached hardpoint mesh participates in its ship's pick, but a mesh
// click carries no hardpoint. A reticle is the only input that names one.
void hardpoint_mesh_orders() {
    const auto hull = deck(-20.0F, 20.0F, -20.0F, 20.0F, 10.0F);
    const auto hardpoint = deck(60.0F, 80.0F, -10.0F, 10.0F, 30.0F);
    auto triangles = hull.triangles;
    triangles.insert(triangles.end(), hardpoint.triangles.begin(), hardpoint.triangles.end());
    const auto mesh = ui::make_pick_mesh(std::move(triangles));
    auto ship = unit(30, 7, false, {0.0F, 0.0F, 0.0F}, std::nullopt, true);
    ship.box = box_at({0.0F, 0.0F, 0.0F}, 100.0F);
    ship.mesh = &mesh;
    const std::vector<ui::BattleUnit> units{ship};
    expect(!ui::pick_unit(down_at(40.0F, 0.0F), units),
           "OR-20: the empty gap between hull and hardpoint meshes is not a unit pick");
    ui::CommandScheduler scheduler(1);
    ui::OrderInput input(scheduler);
    input.set_selection(std::vector<sim::EntityId>{1});
    for (const float x : {0.0F, 70.0F}) {
        const auto picked = ui::pick_unit(down_at(x, 0.0F), units);
        expect(picked == ship.entity, "OR-20: hull and attached hardpoint mesh both pick the ship");
        if (!picked) continue;
        const ui::WorldPick pick{{}, *picked, ship.hostile, ship.own, false};
        const auto issued = input.world_command(pick, ui::CommandOrigin::world_click);
        expect(issued && issued.value(), "OR-20: the mesh click issues an attack");
        const auto taken = scheduler.take(scheduler.open_tick());
        const auto* attack = taken.empty() ? nullptr : std::get_if<tactical::AttackPayload>(&taken.back().payload);
        expect(attack != nullptr && attack->target == ship.entity && attack->hardpoint == tactical::attack_hull,
               "OR-20: a hull or hardpoint mesh click attacks the unit without naming a hardpoint");
    }
}

// #1067: the selection before its membership set, kept as the order reference. Every path scans the
// vector linearly, exactly as the old code did; the real Selection must agree with it on units,
// groups and the focus point after each step.
struct LinearSelection {
    std::vector<sim::EntityId> selected;
    std::array<std::vector<sim::EntityId>, ui::control_group_count> groups{};
    std::map<sim::EntityId, std::size_t> numbers;
    std::optional<std::size_t> last_group;
    double last_frame{};

    static const ui::BattleUnit* find(std::span<const ui::BattleUnit> units, const sim::EntityId entity) {
        for (const ui::BattleUnit& candidate : units) {
            if (candidate.entity == entity) return &candidate;
        }
        return nullptr;
    }
    bool has(const sim::EntityId entity) const {
        return std::find(selected.begin(), selected.end(), entity) != selected.end();
    }
    void add(const sim::EntityId entity) {
        if (!has(entity)) selected.push_back(entity);
    }
    bool click(const std::optional<sim::EntityId> picked, const ui::Modifiers modifiers,
               std::span<const ui::BattleUnit> units, const ui::ScreenRect& view) {
        const ui::BattleUnit* picked_unit = picked ? find(units, *picked) : nullptr;
        if (picked_unit == nullptr) {
            if (picked || selected.empty()) return false;
            selected.clear();
            return true;
        }
        if (!picked_unit->own || !picked_unit->selectable || picked_unit->neutral) return false;
        if (modifiers.shift) {
            const auto found = std::find(selected.begin(), selected.end(), picked_unit->entity);
            if (found != selected.end()) selected.erase(found);
            else selected.push_back(picked_unit->entity);
            return true;
        }
        if (modifiers.ctrl) return type_on_screen(picked_unit->type, units, view);
        if (selected.size() == 1 && selected.front() == picked_unit->entity) return false;
        selected.assign(1, picked_unit->entity);
        return true;
    }
    bool box(const ui::ScreenRect& rect, const bool shift, std::span<const ui::BattleUnit> units,
             std::span<const ui::SquadronIcon> icons) {
        bool icon_found = false;
        for (const ui::SquadronIcon& icon : icons) {
            if (!icon.own || !icon.selectable || !rect.contains_quad(icon.rect)) continue;
            add(icon.entity);
            icon_found = true;
        }
        bool found = false;
        for (const ui::BattleUnit& candidate : units) {
            if (!candidate.own || !candidate.selectable || candidate.neutral || !candidate.locomotion
                || candidate.decoration || !candidate.screen || !rect.contains_origin(*candidate.screen)) continue;
            if (!shift && !found) selected.clear();
            found = true;
            add(candidate.entity);
        }
        return found || icon_found;
    }
    bool type_on_screen(const tactical::TypeId type, std::span<const ui::BattleUnit> units, const ui::ScreenRect& view) {
        bool added = false;
        for (const ui::BattleUnit& candidate : units) {
            if (!candidate.own || !candidate.selectable || candidate.neutral || candidate.decoration
                || candidate.type != type || !candidate.screen || !view.contains_origin(*candidate.screen)) continue;
            if (has(candidate.entity)) continue;
            selected.push_back(candidate.entity);
            added = true;
        }
        return added;
    }
    bool craft_type_on_screen(const tactical::TypeId craft_type, std::span<const ui::BattleUnit> units,
                              const ui::ScreenRect& view) {
        bool added = false;
        for (const ui::BattleUnit& candidate : units) {
            if (!candidate.own || !candidate.selectable || candidate.neutral || candidate.decoration
                || candidate.part == sim::invalid_entity_id || candidate.part_type != craft_type) continue;
            if (!candidate.screen || !view.contains_origin(*candidate.screen) || has(candidate.entity)) continue;
            selected.push_back(candidate.entity);
            added = true;
        }
        return added;
    }
    void retain(std::span<const sim::EntityId> alive) {
        const auto gone = [alive](const sim::EntityId entity) {
            return std::find(alive.begin(), alive.end(), entity) == alive.end();
        };
        std::erase_if(selected, gone);
        for (auto& group : groups) {
            std::erase_if(group, [this, &gone](const sim::EntityId entity) {
                if (!gone(entity)) return false;
                numbers.erase(entity);
                return true;
            });
        }
    }
    bool replace(std::span<const sim::EntityId> entities) {
        std::vector<sim::EntityId> next;
        for (const sim::EntityId entity : entities) {
            if (std::find(next.begin(), next.end(), entity) == next.end()) next.push_back(entity);
        }
        if (next == selected) return false;
        selected = std::move(next);
        return true;
    }
    void replace_entity(const sim::EntityId previous, const sim::EntityId replacement) {
        const auto transfer = [=](std::vector<sim::EntityId>& members) {
            std::replace(members.begin(), members.end(), previous, replacement);
            for (auto at = members.begin(); at != members.end(); ++at) {
                members.erase(std::remove(at + 1, members.end(), *at), members.end());
            }
        };
        transfer(selected);
        numbers.clear();
        for (std::size_t group = 0; group < groups.size(); ++group) {
            transfer(groups[group]);
            std::erase_if(groups[group], [this, group](const sim::EntityId entity) {
                return !numbers.emplace(entity, group).second;
            });
        }
    }
    void owner_changed(const sim::EntityId entity, const tactical::PlayerId previous, const tactical::PlayerId current,
                       const tactical::PlayerId observer) {
        if (previous == current || previous != observer) return;
        std::erase(selected, entity);
        for (auto& members : groups) std::erase(members, entity);
        numbers.erase(entity);
    }
    void assign_group(const std::size_t group) {
        for (const auto entity : groups.at(group)) numbers.erase(entity);
        for (auto& members : groups) std::erase_if(members, [this](const sim::EntityId entity) { return has(entity); });
        groups.at(group) = selected;
        for (const auto entity : selected) numbers[entity] = group;
    }
    std::optional<ui::Vec3f> recall_group(const std::size_t group, const bool add_group, const double frame,
                                          std::span<const ui::BattleUnit> alive) {
        if (!add_group) selected.clear();
        return selected_group(group, frame, alive);
    }
    std::optional<ui::Vec3f> add_to_group(const std::size_t group, const double frame,
                                          std::span<const ui::BattleUnit> alive) {
        auto& members = groups.at(group);
        for (const sim::EntityId entity : selected) {
            for (std::size_t other = 0; other < groups.size(); ++other) {
                if (other != group) std::erase(groups[other], entity);
            }
            if (std::find(members.begin(), members.end(), entity) == members.end()) members.push_back(entity);
            numbers[entity] = group;
        }
        return selected_group(group, frame, alive);
    }
    std::optional<ui::Vec3f> selected_group(const std::size_t group, const double frame,
                                            std::span<const ui::BattleUnit> alive) {
        double sum_x = 0.0;
        double sum_y = 0.0;
        std::size_t count = 0;
        for (const sim::EntityId entity : groups.at(group)) {
            const ui::BattleUnit* found = find(alive, entity);
            if (found == nullptr) continue;
            add(entity);
            sum_x += found->position[0];
            sum_y += found->position[1];
            ++count;
        }
        std::optional<ui::Vec3f> focus;
        if (count > 0 && last_group == group && frame >= last_frame && frame - last_frame < ui::control_group_double_tap_frames) {
            focus = ui::Vec3f{static_cast<float>(sum_x / static_cast<double>(count)),
                              static_cast<float>(sum_y / static_cast<double>(count)), 0.0F};
        }
        last_group = group;
        last_frame = frame;
        return focus;
    }
};

bool same_state(const ui::Selection& real, const LinearSelection& reference, const sim::EntityId highest_entity) {
    if (real.units() != reference.selected) return false;
    for (std::size_t group = 0; group < ui::control_group_count; ++group) {
        if (real.group(group) != reference.groups[group]) return false;
    }
    for (sim::EntityId entity = 0; entity <= highest_entity; ++entity) {
        const auto number = reference.numbers.find(entity);
        const std::optional<std::size_t> expected =
            number == reference.numbers.end() ? std::nullopt : std::optional<std::size_t>(number->second);
        if (real.group_of(entity) != expected) return false;
        if (real.contains(entity) != reference.has(entity)) return false;
    }
    return true;
}

// A small deterministic generator so the sequences are the same on every compiler.
struct Lcg {
    std::uint64_t state{0x9E3779B97F4A7C15ULL};
    std::uint32_t next(const std::uint32_t bound) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<std::uint32_t>((state >> 33) % bound);
    }
};

// #1067: selection order and group state equal the linear-scan behaviour through random sequences of
// every path that used to scan the selection.
void membership_order_matches_linear_reference() {
    constexpr sim::EntityId population = 120;
    Lcg random;
    std::vector<ui::BattleUnit> units;
    for (sim::EntityId entity = 1; entity <= population; ++entity) {
        auto each = unit(entity, static_cast<tactical::TypeId>(random.next(4)), random.next(6) != 0, {},
                         std::array{static_cast<float>(random.next(1000)), static_cast<float>(random.next(700))});
        each.position = {static_cast<float>(random.next(500)), static_cast<float>(random.next(500)), 0.0F};
        each.decoration = random.next(15) == 0;
        each.neutral = random.next(20) == 0;
        each.locomotion = random.next(10) != 0;
        each.selectable = random.next(12) != 0;
        if (random.next(5) == 0) {
            each.part = 1000 + entity;
            each.part_type = static_cast<tactical::TypeId>(random.next(3));
        }
        units.push_back(each);
    }
    // Repeated craft volumes of one squadron share its container entity.
    for (sim::EntityId repeat = 0; repeat < 12; ++repeat) units.push_back(units[random.next(population)]);
    std::vector<ui::SquadronIcon> icons;
    for (sim::EntityId index = 0; index < 30; ++index) {
        const float x = static_cast<float>(random.next(900));
        const float y = static_cast<float>(random.next(600));
        icons.push_back({static_cast<sim::EntityId>(1 + random.next(population)), random.next(5) != 0, random.next(8) != 0,
                         {x, y, x + 24.0F, y + 24.0F}});
    }

    ui::Selection real;
    LinearSelection reference;
    bool equal = true;
    std::size_t steps = 0;
    const auto compare = [&] {
        ++steps;
        equal = equal && same_state(real, reference, population + 20);
    };
    double frame = 0.0;
    for (int step = 0; step < 600; ++step) {
        const std::uint32_t kind = random.next(14);
        const float x = static_cast<float>(random.next(900));
        const float y = static_cast<float>(random.next(600));
        const ui::ScreenRect rect{x, y, x + static_cast<float>(40 + random.next(400)), y + static_cast<float>(40 + random.next(300))};
        const auto type = static_cast<tactical::TypeId>(random.next(4));
        const auto group = static_cast<std::size_t>(random.next(ui::control_group_count));
        const auto pick = static_cast<sim::EntityId>(1 + random.next(population + 5)); // some picks name nothing
        frame += random.next(40);
        std::vector<sim::EntityId> some;
        for (std::uint32_t count = random.next(60); count > 0; --count) {
            some.push_back(static_cast<sim::EntityId>(1 + random.next(population)));
        }
        switch (kind) {
        case 0:
        case 1: {
            const bool shift = random.next(2) != 0;
            const bool a = real.box(rect, shift, units, icons);
            const bool b = reference.box(rect, shift, units, icons);
            equal = equal && a == b;
            break;
        }
        case 2: {
            const bool shift = random.next(2) != 0;
            const bool a = real.box(rect, shift, units);
            const bool b = reference.box(rect, shift, units, {});
            equal = equal && a == b;
            break;
        }
        case 3: {
            const bool a = real.type_on_screen(type, units, viewport);
            const bool b = reference.type_on_screen(type, units, viewport);
            equal = equal && a == b;
            break;
        }
        case 4: {
            const bool a = real.craft_type_on_screen(type, units, viewport);
            const bool b = reference.craft_type_on_screen(type, units, viewport);
            equal = equal && a == b;
            break;
        }
        case 5: {
            const ui::Modifiers modifiers{random.next(3) == 0, random.next(3) == 0, false};
            const bool a = real.click(pick, modifiers, units, viewport);
            const bool b = reference.click(pick, modifiers, units, viewport);
            equal = equal && a == b;
            break;
        }
        case 6: {
            const bool a = real.replace(some);
            const bool b = reference.replace(some);
            equal = equal && a == b;
            break;
        }
        case 7: {
            const auto from = static_cast<sim::EntityId>(1 + random.next(population + 10));
            const auto to = static_cast<sim::EntityId>(1 + random.next(population + 10));
            real.replace_entity(from, to);
            reference.replace_entity(from, to);
            break;
        }
        case 8: {
            std::vector<sim::EntityId> alive;
            for (sim::EntityId entity = 1; entity <= population + 10; ++entity) {
                if (random.next(10) != 0) alive.push_back(entity);
            }
            real.retain_sorted(alive);
            reference.retain(alive);
            break;
        }
        case 9:
            real.assign_group(group);
            reference.assign_group(group);
            break;
        case 10: {
            const auto a = real.add_to_group(group, frame, units);
            const auto b = reference.add_to_group(group, frame, units);
            equal = equal && a == b;
            break;
        }
        case 11: {
            const bool add_group = random.next(2) != 0;
            const auto a = real.recall_group(group, add_group, frame, units);
            const auto b = reference.recall_group(group, add_group, frame, units);
            equal = equal && a == b;
            break;
        }
        case 12: {
            const auto entity = static_cast<sim::EntityId>(1 + random.next(population));
            real.owner_changed(entity, 1, 2, 1);
            reference.owner_changed(entity, 1, 2, 1);
            break;
        }
        default:
            real.clear();
            reference.selected.clear();
            break;
        }
        compare();
    }
    expect(steps == 600 && equal, "#1067: every selection path keeps the linear-scan order, groups and focus");
}

// #1067: the counted membership work of a large selection grows with the units touched, not with
// their square. A linear contains over 2000 units is about two million comparisons; every bound
// below is a small multiple of 2000.
void membership_work_is_linear() {
    constexpr sim::EntityId count = 2000;
    std::vector<ui::BattleUnit> units;
    std::vector<sim::EntityId> expected;
    for (sim::EntityId entity = 1; entity <= count; ++entity) {
        // Scrambled IDs, so the selection order is the unit order and not the sorted order.
        const sim::EntityId id = (entity * 7919) % 100003 + 1;
        units.push_back(unit(id, 1 + static_cast<tactical::TypeId>(entity % 2), true, {},
                             std::array{static_cast<float>(entity % 1000), static_cast<float>(entity % 700)}));
        units.back().part = entity % 3 == 0 ? 500000 + entity : sim::invalid_entity_id;
        units.back().part_type = 7;
        expected.push_back(id);
    }
    const auto bound = [&](const std::uint64_t before, const ui::Selection& selection, const std::uint64_t multiple) {
        return selection.membership_operations() - before <= multiple * count;
    };

    ui::Selection selection;
    expect(selection.box({0.0F, 0.0F, 1000.0F, 700.0F}, false, units) && selection.units() == expected,
           "#1067: a 2000-unit box selects in unit order");
    expect(bound(0, selection, 2), "#1067: a 2000-unit box makes at most 2N membership operations");
    std::uint64_t before = selection.membership_operations();
    expect(!selection.type_on_screen(1, units, viewport) && !selection.type_on_screen(2, units, viewport)
               && selection.units() == expected,
           "#1067: type-on-screen over a full selection adds nothing");
    expect(bound(before, selection, 2), "#1067: type-on-screen over 2000 units makes at most 2N operations");
    before = selection.membership_operations();
    expect(!selection.craft_type_on_screen(7, units, viewport) && selection.units() == expected,
           "#1067: craft-type-on-screen over a full selection adds nothing");
    expect(bound(before, selection, 2), "#1067: craft-type-on-screen over 2000 units makes at most 2N operations");

    ui::Selection typed;
    expect(typed.type_on_screen(1, units, viewport) && typed.units().size() == count / 2,
           "#1067: type-on-screen selects every unit of the type");
    expect(bound(0, typed, 1), "#1067: type-on-screen into an empty selection makes at most N operations");

    before = selection.membership_operations();
    selection.assign_group(1);
    expect(selection.group(1) == expected && bound(before, selection, 3), "#1067: assigning a 2000-unit group stays linear");
    before = selection.membership_operations();
    selection.add_to_group(2, 10.0, units);
    expect(selection.group(2) == expected && selection.group(1).empty() && bound(before, selection, 8),
           "#1067: moving 2000 units to another group stays linear");
    before = selection.membership_operations();
    selection.recall_group(2, false, 12.0, units);
    expect(selection.units() == expected && bound(before, selection, 6), "#1067: recalling a 2000-unit group stays linear");

    before = selection.membership_operations();
    selection.replace_entity(expected.front(), expected.back());
    expect(selection.units().size() == count - 1 && bound(before, selection, 8),
           "#1067: a replacement over 2000 members stays linear");
    before = selection.membership_operations();
    std::vector<sim::EntityId> alive = expected;
    alive.pop_back();
    std::sort(alive.begin(), alive.end());
    selection.retain_sorted(alive);
    expect(bound(before, selection, 32), "#1067: retaining stored members uses at most logarithmic alive probes");

    before = selection.membership_operations();
    std::vector<sim::EntityId> doubled = expected;
    doubled.insert(doubled.end(), expected.begin(), expected.end());
    selection.replace(doubled);
    expect(selection.units() == expected && bound(before, selection, 8),
           "#1067: replace de-duplicates 4000 entries in one pass and keeps the first of each");
}

// #1067: liveness refresh must never build temporary alive or selection containers, even on
// the first populated call. The allocation hook observes library allocations independently of
// the production work counter. Sparse IDs keep the budget independent of the largest identity.
void retention_has_no_frame_allocations() {
    std::vector<sim::EntityId> alive;
    for (sim::EntityId id = 1; id <= 32768; ++id) alive.push_back(id * 7919);
    ui::Selection selection;
    const auto measure = [&] {
        allocation_probe::count = 0;
        allocation_probe::armed = true;
        selection.retain_sorted(alive);
        allocation_probe::armed = false;
        return allocation_probe::count;
    };
    const auto empty_work = selection.membership_operations();
    const auto empty_allocations = measure();
    expect(empty_allocations == 0 && selection.membership_operations() == empty_work,
           "#1067: empty selection and groups retain without allocation or membership work");
    const std::array<sim::EntityId, 3> chosen{alive.back(), alive.front(), alive[100]};
    selection.replace(chosen);
    selection.assign_group(1);
    const auto before = selection.membership_operations();
    const auto populated_allocations = measure();
    expect(populated_allocations == 0 && selection.membership_operations() - before <= 6 * 17
               && selection.units() == std::vector<sim::EntityId>(chosen.begin(), chosen.end()),
           "#1067: populated retention probes only six stored memberships without allocation");
    allocation_probe::count = 0;
    allocation_probe::armed = true;
    for (int frame = 0; frame < 100; ++frame) selection.retain_sorted(alive);
    allocation_probe::armed = false;
    expect(allocation_probe::count == 0, "#1067: steady-state retention allocates zero over 100 frames");
    selection.clear(); // Groups survive clear and must still be swept.
    alive.pop_back();
    const auto group_allocations = measure();
    expect(group_allocations == 0 && selection.empty() && !selection.group_of(chosen[0])
               && selection.group(1) == std::vector<sim::EntityId>({chosen[1], chosen[2]}),
           "#1067: group-only retention removes a destroyed member without allocation");
    alive.clear();
    const auto removal_allocations = measure();
    expect(removal_allocations == 0 && selection.group(1).empty() && !selection.group_of(chosen[1]),
           "#1067: empty alive input clears groups without allocation");
}

// ADR-020: the same local model serves space and the eventual land provider.
static void cooperative_control() {
    using namespace eawr;
    namespace tactical = sim::tactical;
    namespace ui = presentation::ui;
    using test::ui::expect;
    for (const auto humans : {2U, 3U, 4U}) {
        std::optional<tactical::BattleControllerPolicy> policy{std::in_place};
        for (std::uint32_t seat = 1; seat <= humans; ++seat) policy->seats.push_back({{seat}, 1, sim::SeatKind::human, true});
        policy->seats.push_back({{humans + 1}, 2, sim::SeatKind::human, true});
        policy->seats.push_back({{humans + 2}, 1, sim::SeatKind::human, false});
        policy->seats.push_back({{humans + 3}, 1, sim::SeatKind::ai, true});
        const auto recipients = ui::gift_recipients({1}, policy);
        expect(recipients.size() == humans - 1 && recipients.front() == sim::SeatId{2}
            && recipients.back() == sim::SeatId{humans}, "gift lists only other active same-side humans in seat order");
        expect(ui::gift_recipients({humans + 2}, policy).empty(), "inactive donor has no recipient list");
        std::vector<tactical::TacticalInstance> instances(tactical::max_units_per_command + 3);
        std::vector<sim::EntityId> selected;
        for (std::size_t i = 0; i < instances.size(); ++i) {
            auto& instance = instances[i];
            instance.entity_id = i + 1; instance.owner = 1;
            instance.control = tactical::UnitControl::mobile; instance.controller_seat = {1};
            selected.push_back(instance.entity_id);
        }
        expect(ui::can_control({1}, instances[0], policy) && !ui::can_control({2}, instances[0], policy),
            "mobile authority follows controller instead of shared faction ownership");
        auto& structure = instances.back(); structure.control = tactical::UnitControl::shared_structure; structure.controller_seat = {};
        expect(ui::can_control({1}, structure, policy) && ui::can_control({2}, structure, policy)
            && !ui::can_control({humans + 1}, structure, policy), "shared structure remains commandable by both side seats only");
        auto community = structure; community.owner = 99;
        expect(ui::can_control({1}, community, policy, true) && !ui::can_control({1}, community, policy),
            "authored allied community structure retains existing admission without granting arbitrary shared sources");
        community.control = tactical::UnitControl::none;
        expect(ui::can_control({1}, community, policy, true), "unmapped authored community pad keeps its shared exception");
        community.control = tactical::UnitControl::mobile; community.controller_seat = {2};
        expect(!ui::can_control({1}, community, policy, true), "shared exception never grants mobile authority");
        expect(ui::gift_chunks({1}, {}, instances, policy).empty(), "empty selection cannot gift an army");
        expect(ui::gift_chunks({1}, std::array<sim::EntityId, 1>{structure.entity_id}, instances, policy).empty(),
            "structure-only selection disables gifting");
        std::reverse(selected.begin(), selected.end()); selected.push_back(1); selected.push_back(999999);
        const auto chunks = ui::gift_chunks({1}, selected, instances, policy);
        expect(chunks.size() == 2 && chunks[0].size() == tactical::max_units_per_command && chunks[1].size() == 2,
            "mixed/offscreen selection filters structures/stale IDs, deduplicates and uses exact transport bound");
        expect(chunks.front().front() == 1 && chunks.back().back() == instances.size() - 1,
            "chunks are globally ascending despite selection order");
        instances[1].durability.emplace();
        expect(ui::gift_chunks({1}, std::array<sim::EntityId, 1>{2}, instances, policy).empty(),
            "dead mobile snapshots do not enable gifting");
        instances[1].durability.reset();
        ui::Selection donor, receiver;
        donor.replace(std::array<sim::EntityId, 2>{1, structure.entity_id}); donor.assign_group(3);
        instances[0].controller_seat = {2};
        donor.controller_changed(1, {1}, {2}, {1}); receiver.controller_changed(1, {1}, {2}, {2});
        expect(!donor.contains(1) && !donor.group_of(1) && donor.contains(structure.entity_id)
            && receiver.empty(), "gift prunes donor selection/groups without receiver auto-selection or structure loss");
        expect(!ui::can_control({1}, instances[0], policy) && ui::can_control({2}, instances[0], policy),
            "current immutable instance switches command rights immediately");
        auto controlled = unit(1, 1, true, {}, std::array<float, 2>{20, 20}); controlled.controlled = false;
        std::array<ui::BattleUnit, 1> visible{controlled};
        const ui::ScreenRect control_viewport{0, 0, 100, 100};
        expect(!donor.click(1, {}, visible, control_viewport) && !donor.double_click(1, visible, control_viewport)
            && !donor.type_on_screen(1, visible, control_viewport) && !donor.box(control_viewport, false, visible),
            "same-faction foreign mobile is soft-locked on click/double/type/box paths");
        ui::Selection locked;
        locked.all(visible);
        visible[0].part = 2; visible[0].part_type = 1;
        expect(locked.empty() && !locked.craft_type_on_screen(1, visible, control_viewport),
            "select-all and craft-type hotkeys use the same control gate");
        donor.replace(std::array<sim::EntityId, 1>{1}); donor.assign_group(4); donor.clear();
        donor.recall_group(4, false, 0, visible);
        expect(donor.empty(), "late group recall cannot recover a transferred root");
        policy->seats[1].active = false;
        const auto late = ui::gift_recipients({1}, policy);
        expect(std::find(late.begin(), late.end(), sim::SeatId{2}) == late.end(),
            "recipient departure-like publication invalidates a late click");
        expect(ui::gift_chunks({1}, std::array<sim::EntityId, 1>{1}, instances, policy).empty(),
            "late donor click filters a transferred mobile");
        policy.reset();
        expect(ui::can_control({}, instances[0], policy) && ui::gift_recipients({}, policy).empty()
            && ui::gift_chunks({}, selected, instances, policy).empty(), "policy OFF preserves legacy authority and offers no gift commands");
        visible[0].controlled = true;
        expect(donor.click(1, {}, visible, control_viewport), "policy OFF keeps same-faction selection unchanged");
    }
}

// #8822 row 6: ability speech follows the controlling seat; a joiner on the other faction's side hears its own units.
static void unit_feedback_audience() {
    using namespace eawr;
    namespace tactical = sim::tactical;
    namespace ui = presentation::ui;
    using test::ui::expect;
    std::optional<tactical::BattleControllerPolicy> policy{std::in_place};
    // Side 1: seats 1 and 2 (co-op mates). Side 2: seat 3, who joined it from another galactic faction.
    policy->seats = {{{1}, 1, sim::SeatKind::human, true}, {{2}, 1, sim::SeatKind::human, true},
        {{3}, 2, sim::SeatKind::human, true}};
    tactical::TacticalInstance mate_unit, joiner_unit, structure;
    mate_unit.entity_id = 1; mate_unit.owner = 1;
    mate_unit.control = tactical::UnitControl::mobile; mate_unit.controller_seat = {2};
    joiner_unit.entity_id = 2; joiner_unit.owner = 2;
    joiner_unit.control = tactical::UnitControl::mobile; joiner_unit.controller_seat = {3};
    structure.entity_id = 3; structure.owner = 2; structure.control = tactical::UnitControl::shared_structure;
    expect(ui::hears_unit_feedback({3}, 2, joiner_unit, policy), "the joiner hears the ability speech of the unit it controls");
    expect(!ui::hears_unit_feedback({1}, 1, joiner_unit, policy), "the other side hears nothing of it");
    expect(ui::hears_unit_feedback({2}, 1, mate_unit, policy), "the co-op mate controlling a unit hears it");
    expect(!ui::hears_unit_feedback({1}, 1, mate_unit, policy),
        "a co-op mate does not hear the units it does not control (the owner player alone is not enough)");
    expect(ui::hears_unit_feedback({3}, 2, structure, policy) && !ui::hears_unit_feedback({1}, 1, structure, policy),
        "a shared structure speaks to the seats of its side only");
    policy.reset();
    expect(ui::hears_unit_feedback({1}, 1, mate_unit, policy) && !ui::hears_unit_feedback({1}, 1, joiner_unit, policy),
        "no controller policy (skirmish/SP): the viewer's own battle player, unchanged");
}

void optional_bulk_selection() {
    std::vector<ui::BattleUnit> staged(12);
    for (std::size_t index = 0; index < staged.size(); ++index) {
        staged[index].entity = index + 1;
        staged[index].own = true;
        staged[index].selection_bounds = std::array<float, 4>{10, 10, 20, 20};
    }
    staged[1].selection_bounds = std::array<float, 4>{90, 10, 110, 20}; // partial overlap
    staged[2].selection_bounds = std::array<float, 4>{110, 10, 120, 20}; // off screen
    staged[3].selection_bounds.reset(); // no rendered geometry / behind camera
    staged[4].hero = true;
    staged[5].locomotion = false; // structure
    staged[6].own = false;
    staged[7].selectable = false;
    staged[8].controlled = false;
    staged[9].neutral = true;
    staged[10].decoration = true;
    staged[11].entity = 2; // two craft volumes share their squadron
    ui::Selection selection;
    selection.bulk(staged);
    expect(selection.units() == std::vector<sim::EntityId>({1, 2, 3, 4, 5}), "SH-01 global includes offscreen, undrawn and hero units, excludes structures/enemies/uncontrolled");
    selection.bulk(staged, std::nullopt, false);
    expect(selection.units() == std::vector<sim::EntityId>({1, 2, 3, 4}), "Include_Heroes off leaves heroes out");
    selection.bulk(staged, ui::ScreenRect{0, 0, 100, 100});
    expect(selection.units() == std::vector<sim::EntityId>({1, 2, 5}), "SH-01 screen includes partial overlap, the on-screen hero and deduplicates squadrons");
    selection.bulk(staged, ui::ScreenRect{0, 0, 100, 100}, false);
    expect(selection.units() == std::vector<sim::EntityId>({1, 2}), "Include_Heroes off applies to the screen action too");
    selection.assign_group(1);
    selection.clear();
    selection.recall_group(1, false, 1, staged);
    expect(selection.units() == std::vector<sim::EntityId>({1, 2}), "SH-01 result supports normal control groups");
    selection.bulk({});
    expect(selection.empty(), "SH-01 empty battle clears prior selection");
}

int main() {
    optional_bulk_selection();
    {
        ui::Selection previous, allied;
        for (auto* selection : {&previous, &allied}) {
            selection->replace(std::array<sim::EntityId, 2>{1, 2});
            selection->assign_group(1);
        }
        previous.owner_changed(1, 1, 1, 1);
        expect(previous.contains(1) && previous.group_of(1) == 1,
            "WNO-23 same-owner retains selection and group");
        previous.owner_changed(1, 1, 3, 1);
        allied.owner_changed(1, 1, 3, 2);
        expect(!previous.contains(1) && !previous.group_of(1) && previous.contains(2)
            && previous.group(1) == std::vector<sim::EntityId>({2}),
            "WNO-23 previous-owner selection and all group membership leave");
        expect(allied.contains(1) && allied.group_of(1) == 1,
            "WNO-23 allied observer selection and groups remain");
    }
    {
        ui::Selection selected;
        selected.replace(std::array<sim::EntityId, 2>{1, 2});
        selected.assign_group(1);
        selected.replace(std::array<sim::EntityId, 1>{3});
        selected.assign_group(2);
        selected.clear();
        selected.replace_entity(1, 7);
        expect(selected.group_of(7) == 1 && !selected.group_of(1),
            "WPR-52: the first upgrade transfers the station's displayed number");
        selected.replace_entity(7, 9); // two replacement events in one presentation frame
        selected.retain_sorted(std::array<sim::EntityId, 3>{2, 3, 9});
        expect(selected.empty() && selected.group(1) == std::vector<sim::EntityId>({9, 2}),
            "WPR-52: unselected station transfers its group through batched replacements");
        expect(selected.group_of(9) == 1 && !selected.group_of(7) && !selected.group_of(1),
            "WPR-52: only the final station shows the number after batched upgrades");
        expect(selected.group(2) == std::vector<sim::EntityId>({3}) && selected.group_of(3) == 2,
            "WPR-52: other group membership survives");
        const std::vector<ui::BattleUnit> alive{unit(9, 40, true, {}, std::nullopt), unit(2, 10, true, {}, std::nullopt)};
        selected.recall_group(1, false, 5.0, alive);
        expect(selected.units() == std::vector<sim::EntityId>({9, 2}), "WPR-52: recall selects the replacement");
        selected.replace_entity(9, 10);
        expect(selected.units() == std::vector<sim::EntityId>({10, 2}) && selected.group(1) == selected.units(),
            "WPR-52: selected station and group transfer together");
        expect(selected.group_of(10) == 1 && !selected.group_of(9),
            "WPR-52: a selected station keeps its number after upgrade");

        selected.replace_entity(3, 10);
        expect(selected.group(2).empty() && selected.group(1) == selected.units()
               && selected.group_of(10) == 1 && !selected.group_of(3),
            "a replacement already in a lower group keeps its first membership as on load");
    }
    cooperative_control();
    tether_camera();
    script_follow_camera();
    unit_feedback_audience();
    picking();
    neutral_props();
    pick_volumes();
    hardpoint_mesh_orders();
    squadrons();
    clicks_and_boxes();
    box_eligibility_and_icons();
    allied_inspect_is_not_selection();
    selection_denial();
    script_unselectable_deselects();
    select_all();
    control_groups();
    restored_control_groups();
    {
        const auto free = ui::ping_free_view({0, 0, 2560, 1080}, {{0, 900, 2560, 180}});
        expect(free == ui::PixelRect{0, 0, 2560, 900}, "the command bar is outside the free view");
        const ui::PixelRect wide = free;
        const auto east = ui::ping_arrow(wide, {3000, 450});
        expect(east && east->edge == ui::PingEdge::right && east->position[0] == 2520 && east->position[1] == 450,
            "ping arrow uses the 21:9 free-view border");
        expect(!ui::ping_arrow(wide, {1280, 450}), "an on-screen ping has no arrow");
        const auto west = ui::ping_arrow(wide, {-500, 450});
        const auto north = ui::ping_arrow(wide, {1280, -500});
        const auto south = ui::ping_arrow(wide, {1280, 1200});
        expect(west && west->edge == ui::PingEdge::left && west->position[0] == 40
            && north && north->edge == ui::PingEdge::top && north->position[1] == 40
            && south && south->edge == ui::PingEdge::bottom && south->position[1] == 860,
            "all four inset borders use the free view rather than the whole window");
        const auto behind = ui::ping_behind_projection(2560, 900, -4, 1);
        const auto behind_arrow = ui::ping_arrow(wide, {behind[0], behind[1]});
        expect(behind_arrow && behind_arrow->edge == ui::PingEdge::left,
            "a behind-camera point projects beyond the border in its screen direction");
        const auto directly_behind = ui::ping_behind_projection(2560, 900, 0, 0);
        expect(ui::ping_arrow(wide, {directly_behind[0], directly_behind[1]}).has_value(),
            "a point directly behind the camera still gets an arrow");
        if (east) {
            ui::PingArrowFades fades;
            const ui::PingBeaconKey old{1, 7, 100}, replacement{1, 8, 101};
            fades.retain(std::array{old});
            expect(fades.update(old, east, ui::ping_arrow_fade_seconds).has_value(), "an off-screen beacon fades in");
            fades.retain(std::array{replacement});
            expect(!fades.update(replacement, std::nullopt, 0.01).has_value(),
                "an on-screen replacement cannot inherit the old off-screen arrow");
            expect(fades.update(replacement, east, ui::ping_arrow_fade_seconds).has_value(), "a replacement can acquire its own arrow");
            fades.retain(std::span<const ui::PingBeaconKey>{});
            expect(!fades.update(replacement, std::nullopt, 0.01).has_value(), "expiry drops the arrow without a fade-out");
        }
        {
            ui::PingArrowClick click;
            const std::array hits{ui::PingArrowHit{{10, 20, 40, 40}, 123, 456}};
            std::array<float, 2> focused{};
            int focus_calls = 0, world_orders = 0;
            const auto focus = [&](float x, float y) { focused = {x, y}; ++focus_calls; };
            if (!click.handle(true, 25, 30, hits, focus)) ++world_orders;
            if (!click.handle(false, 500, 500, hits, focus)) ++world_orders;
            expect(focus_calls == 1 && focused == std::array<float, 2>{123, 456} && world_orders == 0,
                "arrow press focuses the camera and both press and release bypass world orders");
            expect(!click.handle(false, 500, 500, hits, focus), "an unrelated release is not consumed");
        }
        const auto blocked = ui::ping_free_view({0, 0, 2560, 1080}, {{0, 900, 2560, 180}, {0, 0, 200, 200}});
        expect(blocked.x >= 200 || blocked.y >= 200, "a second HUD panel is outside the chosen view");
        std::vector<ui::PingArrow> arrows;
        if (east) {
            for (std::size_t i = 0; i < 7; ++i) {
                auto arrow = *east;
                arrow.position[1] = static_cast<double>(i) * 100.0;
                arrows.push_back(arrow);
            }
            const auto stacked = ui::stack_ping_arrows(arrows);
            expect(stacked.size() == 6 && stacked.back().count == 2 && stacked.back().newest == 6,
                "the seventh arrow merges into the nearest group on a full edge");
            arrows.resize(2); arrows[1].position[1] = arrows[0].position[1] + 20;
            const auto close = ui::stack_ping_arrows(arrows);
            expect(close.size() == 1 && close[0].count == 2 && close[0].newest == 1,
                "nearby arrows merge and retain the newest ping");
        }
    }
    key_map_battle_keys();
    beacon_placement_gate();
    interface_visibility();
    overview();
    overview_yaw();
    overview_pan_follows_the_screen();
    land_minimap_orders();
    right_clicks();
    modifier_orders();
    replay_invariance();
    membership_order_matches_linear_reference();
    membership_work_is_linear();
    retention_has_no_frame_allocations();
    if (test::ui::failures() != 0) {
        std::cerr << test::ui::failures() << " battle input contract(s) failed\n";
        return 1;
    }
    std::cout << "battle input contracts passed\n";
    return 0;
}
