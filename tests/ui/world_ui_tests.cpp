// #424: FoC's battle UI in the world (docs/behaviour/foc-battle-world-ui.md): the selection circle,
// the bar sizes, scale, levels, colours and visibility rules, the squadron icon's health and the
// hardpoint reticle art and tint. The Godot half draws them (tests/presentation/renderer/
// test_battle_input.py).

#include "eawr/presentation/ui/world_ui.hpp"
#include "eawr/presentation/ui/settings.hpp"
#include "eawr/presentation/ui/selection.hpp"
#include "ui_test_support.hpp"
#include "../../apps/viewer/src/squadron_pick_index.hpp"
#include "../../apps/viewer/src/land_hardpoint_ui.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <vector>

namespace {
using namespace eawr;
namespace ui = presentation::ui;
using test::ui::expect;

bool close_to(const float a, const float b) { return std::abs(a - b) <= 1.0e-3F; }

void squadron_pick_order() {
    presentation::godot_backend::SquadronPickIndex index;
    constexpr auto sparse = std::numeric_limits<sim::EntityId>::max();
    std::vector<ui::BattleUnit> rows;
    const auto add = [&](sim::EntityId squadron, sim::EntityId part) {
        auto& row = rows.emplace_back();
        row.entity = squadron;
        row.part = part;
    };
    const auto compare = [&](sim::EntityId squadron) {
        std::vector<std::size_t> expected;
        for (std::size_t slot = 0; slot < rows.size(); ++slot) {
            if (rows[slot].entity == squadron && rows[slot].part != sim::invalid_entity_id) expected.push_back(slot);
        }
        const auto actual = index.slots(squadron);
        expect(std::equal(actual.begin(), actual.end(), expected.begin(), expected.end()),
            "WU-20: icon picks retain the first craft and all visible slots in original order");
    };
    add(20, sim::invalid_entity_id);
    add(20, 23);
    add(sparse, 1);
    add(20, 22);
    add(20, 23); // a second volume for the same craft
    for (sim::EntityId id = 100; id < 230; ++id) add(id, id + 500);
    add(sparse, 2);
    index.rebuild(rows);
    compare(20);
    compare(sparse);
    compare(42);
    for (sim::EntityId id = 100; id < 230; ++id) compare(id);

    // Keep the frame size while hiding, replacing and reordering picks.
    rows[1].part = sim::invalid_entity_id;
    rows[2].entity = 20;
    rows.back().entity = 42;
    std::reverse(rows.begin(), rows.end());
    index.rebuild(rows);
    compare(20);
    compare(sparse);
    compare(42);
    rows.clear();
    index.rebuild(rows);
    compare(20);
    compare(42);
}

void land_selection_bars() {
    // Two members, a vehicle with its own wrapper and a separate squad of
    // the same type. Each visible pick belongs to the command root it selects.
    std::array<ui::BattleUnit, 4> picks{};
    for (auto& pick : picks) {
        pick.own = true;
        pick.screen = std::array{110.0F, 80.0F};
        pick.type = 9;
    }
    picks[0].entity = picks[2].entity = 20;
    picks[1].entity = 30;
    picks[3].entity = 40;
    picks[0].part = 21;
    picks[1].part = 31;
    picks[2].part = 22;
    picks[3].part = 41;
    picks[2].screen = std::array{450.0F, 80.0F};
    picks[3].screen = std::array{470.0F, 80.0F};
    ui::Selection selected;
    expect(ui::land_bar_groups(picks, selected).empty(), "idle land units have no selection bar");
    expect(ui::bar_candidates(picks, selected, 2) == std::vector{ui::BarCandidate{2, 22}},
        "WU-16a: an unselected land hover offers just the pointed member");
    picks[2].hostile = true;
    picks[2].own = false;
    expect(ui::bar_candidates(picks, selected, 2) == std::vector{ui::BarCandidate{2, 22}},
        "a visible enemy member has the same hover rule");
    picks[2].hostile = false;
    picks[2].own = true;
    expect(selected.click(20, {}, picks, {0, 0, 640, 480}), "a member click selects its land squad");
    auto bars = ui::land_bar_groups(picks, selected);
    expect(bars.size() == 1 && bars[0].root == 20 && bars[0].slots == std::vector<std::size_t>{0, 2},
        "one bar keeps both visible members without requiring hover");
    expect(selected.box(ui::drag_rect({200, 180}, {50, 20}), false, picks), "reverse drag selects the squad and vehicle");
    bars = ui::land_bar_groups(picks, selected);
    expect(bars.size() == 2 && bars[0].slots == std::vector<std::size_t>{0, 2}
        && bars[1].root == 30 && bars[1].slots == std::vector<std::size_t>{1},
        "the whole squad contributes even when only one member was boxed");
    picks[0].hostile = true;
    picks[1].controlled = false;
    bars = ui::land_bar_groups(picks, selected);
    expect(bars.size() == 1 && bars[0].slots == std::vector<std::size_t>{2},
        "hostile or no-longer-controlled picks cannot contribute on a stale selection");
    picks[0].hostile = false;
    picks[0].own = false;
    picks[1].neutral = true;
    picks[1].controlled = true;
    expect(ui::land_bar_groups(std::span(picks).first(2), selected).empty(),
        "no selection bars remain after the last visible own bodies leave the pick list");
}

void owner_names() {
    sim::tactical::TacticalInstance instance;
    const ui::Rgb same_colour{12, 34, 56};
    const std::array<ui::ObserverOwner, 3> roster{{{1, "Alice", same_colour},
        {2, "Bob", same_colour}, {3, "Computer (Hard)", {90, 80, 70}}}};
    expect(ui::resolve_owner_name(1, roster, "Faction") == "Alice", "hover roster: unique human name");
    expect(ui::resolve_owner_name(99, roster, "Faction").empty(), "hover roster: no invented player name");
    const std::array<ui::ObserverOwner, 2> shared{{{1, "Alice", same_colour}, {1, "Bob", same_colour}}};
    expect(ui::resolve_owner_name(1, shared, "Faction") == "Faction", "hover roster: shared owner keeps faction fallback");
    expect(ui::resolve_owner_name(99, roster, "Faction", "Known scoreboard label") == "Known scoreboard label",
        "hover roster: existing display fallback is preserved");
    instance.owner = 1;
    expect(ui::display_owner(instance, roster, true) == &roster[0], "hover: own human lobby name is borrowed");
    instance.owner = 2;
    expect(ui::display_owner(instance, roster, true) == &roster[1], "hover: enemy/ally identity differs with identical colours");
    expect(ui::display_owner(instance, roster, true)->colour == same_colour, "hover: player colour is preserved");
    expect(!ui::display_owner(instance, roster, false), "hover: fog hides even a known owner");
    ui::GameplaySettings settings;
    expect(ui::display_owner(instance, roster, true, ui::hover_owner_names_enabled(settings, true)),
        "hover: multiplayer default reaches resolver");
    expect(ui::display_owner(instance, roster, true, ui::hover_owner_names_enabled(settings, false)),
        "hover: single-player default reaches resolver");
    settings.hover_owner_names = 0;
    expect(!ui::display_owner(instance, roster, true, ui::hover_owner_names_enabled(settings, true)),
        "hover: disabled real setting reaches resolver");
    instance.owner = 3;
    expect(ui::display_owner(instance, roster, true)->name == "Computer (Hard)", "hover: AI display name");
    instance.owner = 99;
    expect(!ui::display_owner(instance, roster, true), "hover: absent roster entry has no invented name");
}

// #8872: the owner rows follow the BATTLE side. Seat 1 is a Rebel (player 1), seat 2 an Empire human (player 3) who joined the
// Rebel side, seat 3 the lone Underworld human (player 2), seat 4 an AI seat of the Rebels that stood down.
void battle_side_rows() {
    using sim::tactical::ControllerBinding;
    sim::tactical::BattleControllerPolicy policy;
    policy.seats = {{{1}, 1, sim::SeatKind::human, true}, {{2}, 1, sim::SeatKind::human, true},
        {{3}, 2, sim::SeatKind::human, true}, {{4}, 1, sim::SeatKind::ai, false}};
    policy.factions = {{1, sim::tactical::FactionController::humans}, {2, sim::tactical::FactionController::humans}};
    expect(ui::battle_side_humans(policy, 1) == 2 && ui::battle_side_humans(policy, 2) == 1 && ui::battle_side_humans(policy, 3) == 0,
        "battle side: a joiner counts for the side it joined, an AI seat never counts");
    expect(ui::battle_side_of(policy, {2}) == 1 && ui::battle_side_of(policy, {3}) == 2 && ui::battle_side_of(policy, {4}) == 0
            && ui::battle_side_of(policy, {9}) == 0,
        "battle side: a seat fights for its binding's player; a stood-down or unknown seat has none");
    // The lobby names one Rebel (seat 1's player) only: the joiner's lobby faction is not in the battle. The side still has two
    // humans, so its player-level row is the shared faction label, not the first human's name.
    const std::array<ui::ObserverOwner, 2> lobby{{{1, "Alice", {}}, {2, "Cara", {}}}};
    expect(ui::resolve_owner_name(1, lobby, "Rebels", {}, &policy) == "Rebels", "joined side: shared faction label");
    expect(ui::resolve_owner_name(2, lobby, "Underworld", {}, &policy) == "Cara", "lone side keeps its human's name");
    expect(ui::resolve_owner_name(1, lobby, "Rebels") == "Alice", "no policy: the lobby name is unchanged");
    expect(ui::resolve_owner_name(1, lobby, {}, {}, &policy).empty() || ui::resolve_owner_name(1, lobby, {}, {}, &policy) == "Alice",
        "an empty shared label never invents a name");
    // The joiner's own row is bound to the side it fights for, so hovering one of its units names it.
    const std::array<ui::ObserverOwner, 3> rows{{{1, "Rebels", {}}, {1, "Alice", {}, {}, {1}}, {1, "Bob", {}, {}, {2}}}};
    sim::tactical::TacticalInstance unit;
    unit.owner = 1;
    unit.control = sim::tactical::UnitControl::mobile;
    unit.controller_seat = {2};
    expect(ui::display_owner(unit, rows, true, true, true) == &rows[2], "joiner's unit shows the joiner's name");
    unit.controller_seat = {1};
    expect(ui::display_owner(unit, rows, true, true, true) == &rows[1], "main's unit shows the main's name");
    // The rows are rebuilt when the policy changes, and only then.
    ui::OwnerRosterGate gate;
    expect(gate.stale(nullptr) && gate.stale(&policy), "gate: stale before the first build");
    gate.mark(nullptr);
    expect(!gate.stale(nullptr) && gate.stale(&policy), "gate: a policy that arrives later makes the rows stale");
    gate.mark(&policy);
    expect(!gate.stale(&policy) && gate.stale(nullptr), "gate: fresh at the built policy");
    auto left = policy;
    left.seats[1].active = false; // the joiner leaves
    expect(gate.stale(&left), "gate: a seat that leaves makes the rows stale");
    gate.mark(&left);
    expect(!gate.stale(&left) && gate.stale(&policy), "gate: tracks the latest policy");
    expect(ui::battle_side_humans(left, 1) == 1, "battle side: the joiner left, the side is single again");
}

void controller_owner_names() {
    sim::tactical::BattleControllerPolicy policy;
    policy.seats = {{{11}, 1, sim::SeatKind::human, true}, {{12}, 1, sim::SeatKind::human, true}};
    policy.factions = {{1, sim::tactical::FactionController::humans}};
    const auto fallback = ui::resolve_owner_name(1, {}, "Faction", {}, &policy);
    expect(fallback == "Faction", "shared human lobby owner has a faction caption without a player-level name");
    expect(ui::resolve_owner_name(1, {}, "Faction").empty(), "policy OFF preserves the previous unnamed lobby fallback");
    sim::tactical::TacticalInstance instance;
    instance.owner = 1; instance.control = sim::tactical::UnitControl::mobile; instance.controller_seat = {11};
    const ui::Rgb colour{12, 34, 56};
    const std::array<ui::ObserverOwner, 1> shared_roster{{{1, std::string(fallback), colour}}};
    instance.control = sim::tactical::UnitControl::shared_structure; instance.controller_seat = {};
    const auto* caption = ui::display_owner(instance, shared_roster, true, true, true);
    expect(caption && caption->name == "Faction", "shared human-side structure displays the real adapter fallback caption");
    instance.control = sim::tactical::UnitControl::mobile; instance.controller_seat = {11};
    const std::array<ui::ObserverOwner, 4> roster{{{1, "Faction", colour},
        {1, "Alice", colour, {}, {11}}, {1, "Bob", colour, {}, {12}}, {1, "Computer", colour, {}, {13}}}};
    expect(ui::display_owner(instance, roster, true, true, true) == &roster[1], "controller hover resolves first human seat");
    instance.controller_seat = {12};
    expect(ui::display_owner(instance, roster, true, true, true) == &roster[2], "gift updates hover name directly from instance controller");
    expect(ui::display_owner(instance, roster, true, true, true)->colour == colour, "gift retains faction/player colour");
    instance.controller_seat = {13};
    expect(ui::display_owner(instance, roster, true, true, true) == &roster[3], "AI controller uses its display name");
    instance.control = sim::tactical::UnitControl::shared_structure; instance.controller_seat = {};
    expect(ui::display_owner(instance, roster, true, true, true) == &roster[0], "shared structure keeps faction fallback");
    expect(!ui::display_owner(instance, roster, false, true, true)
        && !ui::display_owner(instance, roster, true, false, true), "controller names still obey fog and hover setting");
    instance.control = sim::tactical::UnitControl::mobile; instance.controller_seat = {12};
    expect(ui::display_owner(instance, roster, true, true, false) == &roster[0], "policy OFF preserves player-based hover resolver");
}

void waypoints() {
    using Fixed = sim::math::Fixed;
    const sim::math::Vec3 point{Fixed::from_raw(-4700 * Fixed::scale + 1),
        Fixed::from_raw(4800 * Fixed::scale + 3), Fixed::from_raw(25 * Fixed::scale + 7)};
    auto expected = sim::math::identity_matrix();
    expected.rows[0][3] = point.x;
    expected.rows[1][3] = point.z;
    expected.rows[2][3] = Fixed::from_raw(-point.y.raw());
    expect(ui::waypoint_flag_transform(point) == expected,
        "OF-05: flag translation changes basis exactly, preserving authored identity scale and height");

    ui::WaypointDashClock slow, fast;
    expect(slow.sample(true, 100.0, 2.0, 30.0) == 0.0
        && fast.sample(true, 100.0, 2.0, 30.0) == 0.0, "OF-05: display starts at zero phase");
    for (int frame = 1; frame <= 120; ++frame)
        static_cast<void>(fast.sample(true, 100.0 + frame / 4.0, 2.0, 30.0));
    expect(slow.sample(true, 130.0, 2.0, 30.0) == fast.sample(true, 130.0, 2.0, 30.0),
        "OF-05: sparse and frequent redraws have equal phase at the same presented time");
    const auto held = fast.sample(true, 133.25, 2.0, 30.0);
    expect(held == 6.5, "OF-05: fractional presented time drives dash distance and period wrapping");
    for (int frame = 0; frame < 100; ++frame)
        expect(fast.sample(true, 133.25, 2.0, 30.0) == held, "OF-05: paused redraws hold the phase");
    expect(fast.sample(true, 136.25, 2.0, 30.0) == 12.5,
        "OF-05: resume and speed changes follow presented progress");
    expect(fast.sample(false, 140.0, 2.0, 30.0) == 0.0
        && fast.sample(true, 150.0, 2.0, 30.0) == 0.0, "OF-05: hiding resets display phase");
    expect(fast.sample(true, 1.0, 2.0, 30.0) == 0.0, "OF-05: a new earlier timeline restarts display phase");
    expect(fast.sample(true, 2.0, 2.0, 0.0) == 0.0, "OF-05: zero dash period is safe");
}

void ability_overlays() {
    const auto foils = ui::ability_index("SPOILER_LOCK");
    const auto power = ui::ability_index("POWER_TO_WEAPONS");
    const auto defend = ui::ability_index("DEFEND");
    const auto turbo = ui::ability_index("TURBO");
    struct State final : ui::AbilityState {
        ui::UnitAbilityState value;
        bool present{true};
        mutable std::size_t queries{};
        std::optional<ui::UnitAbilityState> state(sim::EntityId, std::uint32_t) const override {
            ++queries;
            return present ? std::optional<ui::UnitAbilityState>(value) : std::nullopt;
        }
    } state;
    ui::WorldOverlayUnit unit{2, {foils, turbo}, true, true, true, true, false};
    // #2279: a visible enemy's model may advertise its mode, but its active
    // world art remains private. Test each retail probe ability in its own
    // presentation path, including hidden allies as a defensive admission case.
    for (const auto ability : {foils, power, defend}) {
        unit = {2, {ability, ui::ability_none}, true, true, true, ability == foils, ability != foils};
        for (const auto status : {ui::AbilityStatus::ready, ui::AbilityStatus::active,
                                ui::AbilityStatus::recharging, ui::AbilityStatus::disabled}) {
            for (const bool autofire : {false, true}) {
                state.value = {status, 0.5, autofire};
                for (const bool ally : {false, true}) {
                    for (const bool visible : {false, true}) {
                        unit.ally = ally;
                        unit.visible = visible;
                        state.queries = 0;
                        const auto shown = ui::world_ability_overlays(unit, state);
                        const auto expected = ally && visible && status == ui::AbilityStatus::active
                            ? ability : ui::ability_none;
                        expect(shown[0] == expected && shown[1] == ui::ability_none,
                               "#2279: S-foils, Power to Weapons and Defend show active art only to a visible ally");
                        expect(state.queries == (ally && visible ? 1U : 0U),
                               "#2279: enemy and fogged modes are not queried, including ready/recharge/autofire");
                    }
                }
            }
        }
    }
    unit = {2, {foils, turbo}, true, true, true, true, false};
    state.value.status = ui::AbilityStatus::active;
    unit.abilities[0] = ui::ability_none;
    expect(ui::world_ability_overlays(unit, state)[1] == turbo, "an active second slot substitutes on a squadron icon");
    unit = {6, {defend, turbo}, true, true, true, false, true};
    const auto both = ui::world_ability_overlays(unit, state);
    expect(both[0] == defend && both[1] == turbo, "WU-44: a bracket can show both active slots");
    for (int hidden = 0; hidden < 4; ++hidden) {
        auto copy = unit;
        if (hidden == 0) copy.ally = false;
        if (hidden == 1) copy.visible = false;
        if (hidden == 2) copy.on_screen = false;
        if (hidden == 3) copy.bracket = false;
        state.queries = 0;
        expect(ui::world_ability_overlays(copy, state) == std::array<std::uint32_t, 2>{},
               "enemy, fogged, off-screen or hidden bracket draws no ability");
        expect(state.queries == 0, "hidden overlays do no state work");
        copy.squadron = true;
        if (hidden != 3) {
            expect(ui::world_ability_overlays(copy, state) == std::array<std::uint32_t, 2>{},
                   "enemy, fogged and off-screen squadron also draws no ability");
        }
    }
    state.present = false;
    expect(ui::world_ability_overlays(unit, state) == std::array<std::uint32_t, 2>{}, "a missing ability state draws nothing");
    state.present = true;
    state.queries = 0;
    static_cast<void>(ui::world_ability_overlays(unit, state));
    expect(state.queries == 2, "world overlay state work is bounded to the two authored slots");
    expect(close_to(ui::bracket_ability_y(100.0F, 4.0F, 24.0F, 1.0F), 83.0F),
           "WU-44: icon bottom is three reference pixels above the bar top");
    // WU-43 / #983: retail st_grab_bar Lower_Effect_Offset 0 30, native 26px art,
    // independent of the frame's 0.6 scale; the 30px squadron identity remains uncovered.
    for (const float scale : {1.0F, 720.0F / 768.0F, 2.0F}) {
        const auto rect = ui::world_ability_rect({510.0F, 221.0F}, {26.0F, 26.0F}, {0.0F, 30.0F}, 1.0F, scale);
        expect(close_to(rect.x + rect.width * 0.5F, 510.0F)
                   && close_to(rect.y + rect.height * 0.5F, 221.0F - 30.0F * scale)
                   && close_to(rect.width, 26.0F * scale) && close_to(rect.height, 26.0F * scale),
               "WU-43: lower effect keeps native size and authored reference offset at every viewport scale");
        expect(rect.y + rect.height < 221.0F - 15.0F * scale,
               "#983: ability art lies entirely above the squadron identity");
    }
    const auto modded = ui::world_ability_rect({100.0F, 200.0F}, {20.0F, 12.0F}, {7.0F, -9.0F}, 1.0F, 2.0F);
    expect(close_to(modded.x, 94.0F) && close_to(modded.y, 206.0F)
               && close_to(modded.width, 40.0F) && close_to(modded.height, 24.0F),
           "WU-43: mod-authored lower effect offset is applied with +Y up, never a fixed 30px literal");
}

void group_numbers() {
    ui::Selection selection;
    const std::array<sim::EntityId, 2> units{2, 6};
    selection.replace(units);
    selection.assign_group(3); // The battle input's Ctrl+3 path.
    expect(selection.group_of(2) == 3 && selection.group_of(6) == 3,
           "#768: Ctrl+3 labels both a squadron icon and a frigate bracket with 3");
    expect(!selection.group_of(4), "WSU-33, WSU-55: an ungrouped unit has no number");
    const std::array<sim::EntityId, 1> frigate{6};
    selection.replace(frigate);
    selection.assign_group(0);
    expect(selection.group_of(6) == 0 && selection.group_of(2) == 3, "0 is a visible number; reassignment moves only its units");
    selection.assign_group(3);
    expect(!selection.group_of(2) && selection.group_of(6) == 3, "replacing a group clears its old members' numbers");
    const std::array<sim::EntityId, 1> squadron{2};
    selection.replace(squadron);
    selection.add_to_group(3, 1.0, {});
    expect(selection.group_of(2) == 3 && selection.group_of(6) == 3, "Alt+3 updates the same membership index");
    selection.retain_sorted(frigate);
    expect(!selection.group_of(2) && selection.group_of(6) == 3, "a lost squadron leaves no stale group number");
}

void circles() {
    // WU-02: Nebulon-B (Select_Box_Scale 300, Scale_Factor 0.7) and a fighter (70, 0.7).
    const auto nebulon = ui::selection_circle_side(300.0F, 0.7F);
    expect(nebulon && close_to(*nebulon, 210.0F), "the Nebulon-B circle is 210 units across");
    const auto fighter = ui::selection_circle_side(70.0F, 0.7F);
    expect(fighter && close_to(*fighter, 49.0F), "a fighter's circle is 49 units across");
    expect(!ui::selection_circle_side(0.0F, 1.0F), "no Select_Box_Scale, no circle (a squadron container)");
}

// WU-02a (#7191): the land circle lies on the ground's own triangles wherever its unit stands, so uneven ground cannot cut it.
void land_circles() {
    // Uneven ground, vertices 20 apart: a slope with a different twist in every cell.
    constexpr float spacing = 20.0F, lift = 0.4F, side = 65.0F; // a stock squad's ring
    const ui::GroundGrid grid{40, 40, spacing};
    const auto vertex = [](const std::uint32_t column, const std::uint32_t row) {
        return 6.0F * static_cast<float>(column) + static_cast<float>((column * 7 + row * 5) % 11);
    };
    // The drawn ground: two triangles per cell, cut from its (0,0) to its (1,1) corner.
    const auto ground = [&](const float x, const float y) {
        const auto column = static_cast<std::uint32_t>(x / spacing), row = static_cast<std::uint32_t>(y / spacing);
        const float fx = x / spacing - static_cast<float>(column), fy = y / spacing - static_cast<float>(row);
        const float a = vertex(column, row), b = vertex(column + 1, row), c = vertex(column + 1, row + 1), d = vertex(column, row + 1);
        return fx >= fy ? a + fx * (b - a) + fy * (c - b) : a + fy * (d - a) + fx * (c - d);
    };
    // A squad walks uphill in small steps. The sheet is rebuilt only when the ring reaches other cells, as the viewer does.
    std::optional<ui::GroundCells> cells;
    ui::GroundSheet sheet;
    std::size_t rebuilds = 0;
    bool on_ground = true, covered = true;
    for (int step = 0; step <= 400; ++step) {
        const std::array<float, 2> at{200.0F + 0.25F * static_cast<float>(step), 303.0F + 0.1F * static_cast<float>(step)};
        const auto next = ui::ground_overlay_cells(at, side, grid);
        expect(next.has_value(), "the ring is on the ground");
        if (!next) return;
        if (cells != next) {
            cells = next;
            sheet = ui::ground_overlay_sheet(at, side, grid, vertex, lift);
            ++rebuilds;
        }
        covered = covered && static_cast<float>(cells->columns[0]) * spacing <= at[0] - side * 0.5F
            && static_cast<float>(cells->columns[1]) * spacing >= at[0] + side * 0.5F
            && static_cast<float>(cells->rows[0]) * spacing <= at[1] - side * 0.5F
            && static_cast<float>(cells->rows[1]) * spacing >= at[1] + side * 0.5F;
        // The middle of every triangle of the sheet, where it is, is the lift above the drawn ground.
        for (std::size_t n = 0; n + 2 < sheet.indices.size(); n += 3) {
            const auto& a = sheet.positions[sheet.indices[n]];
            const auto& b = sheet.positions[sheet.indices[n + 1]];
            const auto& c = sheet.positions[sheet.indices[n + 2]];
            const auto middle = [&](const std::size_t axis) { return (a[axis] + b[axis] + c[axis]) / 3.0F; };
            on_ground = on_ground && std::abs(middle(1) - lift - ground(middle(0), -middle(2))) < 0.01F;
        }
    }
    expect(on_ground, "the ring's ground is the drawn ground at every step, never carried along with the unit");
    expect(covered, "the sheet covers the whole ring at every step");
    // 100 units along x and 40 along y pass 5 and 2 cell lines, once for each edge of the ring.
    expect(rebuilds >= 2 && rebuilds <= 1 + 2 * (6 + 3), "a walking squad reuses its sheet between ground cells");
    expect(!ui::ground_overlay_cells({-500.0F, 90.0F}, side, grid) && !ui::ground_overlay_cells({200.0F, 90.0F}, 0.0F, grid),
        "off the ground or without a size there is nothing to lie on");
}

// LDZ-02: the landing mark lies on the ground's own vertices, so ground that drops away bends it and never lifts it off.
void ground_overlay_sheets() {
    // A platform at height 234 whose edge drops to 70 between columns 6 and 7; vertices 20 apart, 12 x 10 of them.
    const auto cliff = [](const std::uint32_t column, const std::uint32_t) { return column <= 6 ? 234.0F : 70.0F; };
    const ui::GroundGrid grid{12, 10, 20.0F};
    const auto sheet = ui::ground_overlay_sheet({110.0F, 90.0F}, 100.0F, grid, cliff, 0.1F);
    // The square spans 60..160 by 40..140: columns 3..9 and rows 2..8 cover every ground cell it touches.
    expect(sheet.positions.size() == 7 * 7 && sheet.uvs.size() == 7 * 7 && sheet.indices.size() == 6 * 6 * 6,
        "the sheet covers every ground cell the square touches, two triangles each");
    bool on_ground = true, projected = true, facing_up = true, on_diagonal = true;
    for (std::size_t n = 0; n < sheet.positions.size(); ++n) {
        const auto& p = sheet.positions[n];
        const auto column = static_cast<std::uint32_t>(p[0] / 20.0F + 0.5F);
        on_ground = on_ground && close_to(p[0], 20.0F * static_cast<float>(column)) && close_to(p[1], cliff(column, 0) + 0.1F);
        projected = projected && close_to(sheet.uvs[n][0], (p[0] - 110.0F) / 100.0F + 0.5F)
            && close_to(sheet.uvs[n][1], (-p[2] - 90.0F) / 100.0F + 0.5F);
    }
    expect(on_ground, "every vertex is a ground vertex, on both sides of the cliff");
    expect(projected, "the art is projected straight down whatever the height");
    for (std::size_t n = 0; n + 2 < sheet.indices.size(); n += 3) {
        const auto& a = sheet.positions[sheet.indices[n]];
        const auto& b = sheet.positions[sheet.indices[n + 1]];
        const auto& c = sheet.positions[sheet.indices[n + 2]];
        facing_up = facing_up && (b[0] - a[0]) * (c[2] - a[2]) - (b[2] - a[2]) * (c[0] - a[0]) > 0.0F;
        // Each triangle holds its cell's (0,0) and (1,1) corners: the diagonal the ground is cut along.
        const auto has = [&](const float x, const float z) {
            return (close_to(a[0], x) && close_to(a[2], z)) || (close_to(b[0], x) && close_to(b[2], z))
                || (close_to(c[0], x) && close_to(c[2], z));
        };
        const float west = std::min({a[0], b[0], c[0]}), south = std::max({a[2], b[2], c[2]});
        on_diagonal = on_diagonal && has(west, south) && has(west + 20.0F, south - 20.0F);
    }
    expect(facing_up, "every triangle faces up for Godot's clockwise front face");
    expect(on_diagonal, "the cells are cut along the ground's own diagonal");
    expect(close_to(ui::ground_sheet_span(sheet), 164.0F), "the whole drop lies under the square");
    // This square ends at x 124, a fifth of the way down the drop and short of the vertices at its foot.
    const auto edge = ui::ground_overlay_sheet({94.0F, 90.0F}, 60.0F, grid, cliff, 0.1F);
    expect(close_to(ui::ground_sheet_span(edge), 164.0F / 5.0F), "ground that drops away under the square's edge counts as far as the edge");
    expect(ui::ground_sheet_span(ui::ground_overlay_sheet({70.0F, 90.0F}, 60.0F, grid, cliff, 0.1F)) == 0.0F
        && ui::ground_sheet_span({}) == 0.0F, "a level square has no span, whatever lies beside it");
    const auto corner = ui::ground_overlay_sheet({0.0F, 0.0F}, 100.0F, grid, cliff, 0.1F);
    expect(corner.positions.size() == 4 * 4, "a square over the map edge keeps the part on the map");
    expect(ui::ground_overlay_sheet({-500.0F, 90.0F}, 100.0F, grid, cliff, 0.1F).indices.empty()
        && ui::ground_overlay_sheet({110.0F, 90.0F}, 0.0F, grid, cliff, 0.1F).indices.empty()
        && ui::ground_overlay_sheet({110.0F, 90.0F}, 100.0F, {12, 10, 0.0F}, cliff, 0.1F).indices.empty(),
        "off the map, without a size or without a ground spacing there is nothing to draw");
}

void authored_world_ui() {
    test::ui::TempTree tree("world-ui-settings");
    const auto base = tree.root / "base";
    const auto mod = tree.root / "mod";
    test::ui::write_text(base / "XML/GameConstants.xml", "<GameConstants>"
        "<Health_Bar_Scale>1500</Health_Bar_Scale><Min_Health_Bar_Scale>1</Min_Health_Bar_Scale>"
        "<Land_Health_Bar_Scale>500</Land_Health_Bar_Scale>"
        "<Health_Bar_Spacing>2</Health_Bar_Spacing><Team_Healthbar_Offset>20</Team_Healthbar_Offset>"
        "<MinimumDragSelectDistance>100</MinimumDragSelectDistance><MinimumDragDistance>4</MinimumDragDistance>"
        "</GameConstants>");
    test::ui::write_text(mod / "XML/GameConstants.xml", "<GameConstants>"
        "<Health_Bar_Scale>3000</Health_Bar_Scale><Min_Health_Bar_Scale>3.0f</Min_Health_Bar_Scale>"
        "<Land_Health_Bar_Scale>920</Land_Health_Bar_Scale>"
        "<Health_Bar_Spacing>7</Health_Bar_Spacing><Team_Healthbar_Offset>91</Team_Healthbar_Offset>"
        "<MinimumDragSelectDistance>25</MinimumDragSelectDistance><MinimumDragDistance>12</MinimumDragDistance>"
        "</GameConstants>");
    const std::array base_mounts{vfs::MountSpec{"base", base, "data", {}}};
    const std::array mod_mounts{vfs::MountSpec{"mod", mod, "data", {}}, vfs::MountSpec{"base", base, "data", {}}};
    test::ui::write_text(base / "XML/ShadowBlobMaterials.xml", "<Materials>"
        "<Material name='Custom'><Texture_Name>mask.tga</Texture_Name><Texture_Name_2>old.tga</Texture_Name_2></Material>"
        "</Materials>");
    test::ui::write_text(mod / "XML/ShadowBlobMaterials.xml", "<Materials>"
        "<Material name='Custom'><Texture_Name>mask.tga</Texture_Name><Texture_Name_2>modded.tga</Texture_Name_2></Material>"
        "<Material name='Incomplete'><Texture_Name>mask.tga</Texture_Name></Material></Materials>");
    auto stock = vfs::Vfs::mount(base_mounts);
    auto override = vfs::Vfs::mount(mod_mounts);
    expect(stock && override, "world UI mounts");
    if (!stock || !override) return;
    expect(ui::selection_blob_texture(stock.value(), "custom") == "old.tga"
        && ui::selection_blob_texture(override.value(), "CUSTOM") == "modded.tga", "custom material and override choose authored second texture");
    expect(ui::selection_blob_texture(override.value(), "custom", "Texture_Name") == "mask.tga",
        "the land ring's cut-out is the first authored texture");
    expect(!ui::selection_blob_texture(override.value(), "Incomplete") && !ui::selection_blob_texture(override.value(), "missing"),
        "missing material or visible texture remains unresolved");
    expect(ui::stock_space_ring_texture("SELECTION_EMPIRE_SPACE") == "i_selection_empire"
        && ui::stock_space_ring_texture("Selection_Rebel_Space") == "i_selection_rebel"
        && ui::stock_space_ring_texture("Custom") == "i_selection_rebel", "WU-01: the stock rings are the fallback only");
    const auto a = ui::world_ui_settings(stock.value()), b = ui::world_ui_settings(override.value());
    expect(a.diagnostics.empty() && b.diagnostics.empty(), "valid world UI constants accepted");
    expect(a.health_bar_scale == 1500 && b.health_bar_scale == 3000 && b.min_health_bar_scale == 3,
        "world bar scale and minimum use winning XML");
    expect(a.health_bar_spacing == 2 && b.health_bar_spacing == 7, "spacing uses winning XML");
    expect(a.land_health_bar_scale == 500 && b.land_health_bar_scale == 920,
        "land bar distance scales independently of space");
    expect(ui::bar_scale(750, *b.health_bar_scale, *b.min_health_bar_scale) == 4
        && ui::bar_scale(10000, *b.health_bar_scale, *b.min_health_bar_scale) == 3,
        "authored scale and floor change bar geometry");
    expect(ui::bar_anchor_lift({3, 4, 0}, {0, 1, 0}, 0.5F, a.team_offset) == 20
        && ui::bar_anchor_lift({3, 4, 0}, {0, 1, 0}, 0.5F, b.team_offset) == 91,
        "team bracket uses XML offset instead of bounds lift");
    expect(ui::right_release(std::array<float, 2>{0, 0}, {30, 0}, *a.drag_select_distance,
        *a.drag_click_distance) == ui::RightRelease::compass
        && ui::right_release(std::array<float, 2>{0, 0}, {30, 0}, *b.drag_select_distance,
        *b.drag_click_distance) == ui::RightRelease::cancel, "authored selection threshold changes input");
    expect(ui::right_release(std::array<float, 2>{0, 0}, {10, 0}, *b.drag_select_distance,
        *b.drag_click_distance) == ui::RightRelease::click, "authored minimum drag changes click band");
    test::ui::write_text(mod / "XML/GameConstants.xml", "<GameConstants>"
        "<Team_Healthbar_Offset>-13</Team_Healthbar_Offset><Health_Bar_Spacing>+2</Health_Bar_Spacing>"
        "</GameConstants>");
    auto signed_mount = vfs::Vfs::mount(mod_mounts);
    expect(static_cast<bool>(signed_mount), "signed display constants mount");
    if (signed_mount) {
        const auto signed_settings = ui::world_ui_settings(signed_mount.value());
        expect(signed_settings.team_offset == -13 && signed_settings.health_bar_spacing == 2,
            "authored signed and explicit-positive display offsets are not stock-value bounded");
    }
    for (const auto invalid : {"", "nan", "2junk", "inf"}) {
        test::ui::write_text(mod / "XML/GameConstants.xml", std::string("<GameConstants><Health_Bar_Scale>")
            + invalid + "</Health_Bar_Scale></GameConstants>");
        auto bad_mount = vfs::Vfs::mount(mod_mounts);
        if (!bad_mount) { expect(false, "invalid settings fixture mounts"); continue; }
        const auto bad = ui::world_ui_settings(bad_mount.value());
        expect(!bad.health_bar_scale && !bad.land_health_bar_scale && bad.diagnostics.size() == 7,
            "missing and malformed display constants are diagnosed without literal fallbacks");
        // A missing drag distance never stops input: the stock values apply, with one diagnostic each.
        expect(bad.drag_select_distance == ui::default_drag_select_distance
            && bad.drag_click_distance == ui::default_drag_click_distance,
            "absent drag distances fall back to the stock values");
        expect(ui::right_release(std::array<float, 2>{0, 0}, {2, 0}, *bad.drag_select_distance,
            *bad.drag_click_distance) == ui::RightRelease::click
            && ui::right_release(std::array<float, 2>{0, 0}, {30, 0}, *bad.drag_select_distance,
            *bad.drag_click_distance) == ui::RightRelease::compass
            && ui::right_release(std::array<float, 2>{0, 0}, {150, 0}, *bad.drag_select_distance,
            *bad.drag_click_distance) == ui::RightRelease::cancel, "orders still classify with the stock drag distances");
        const auto drag_diagnostics = std::count_if(bad.diagnostics.begin(), bad.diagnostics.end(),
            [](const std::string& line) { return line.find("Drag") != std::string::npos; });
        expect(drag_diagnostics == 2, "each absent drag distance is diagnosed once");
    }
}

void bars() {
    expect(ui::bar_size("fighter", std::nullopt) == ui::BarSize::small, "a fighter has the small bars");
    expect(ui::bar_size("bomber", std::nullopt) == ui::BarSize::small, "a bomber has the small bars");
    expect(ui::bar_size("corvette", std::nullopt) == ui::BarSize::medium, "a corvette has the medium bars");
    expect(ui::bar_size("frigate", std::nullopt) == ui::BarSize::large, "a frigate has the large bars");
    expect(ui::bar_size("capital_ship", std::nullopt) == ui::BarSize::large, "a capital ship has the large bars");
    expect(ui::bar_size("", std::nullopt) == ui::BarSize::medium, "a station without a class has the medium bars");
    expect(ui::bar_size("frigate", 0) == ui::BarSize::small, "GUI_Bracket_Size wins");
    const std::array infantry{std::string{"INFANTRY"}, std::string{"Vehicle"}};
    const std::array vehicle{std::string{"vehicle"}};
    expect(ui::land_bar_size(infantry, false, std::nullopt) == ui::BarSize::small
        && ui::land_bar_size(vehicle, true, std::nullopt) == ui::BarSize::medium
        && ui::land_bar_size({}, true, std::nullopt) == ui::BarSize::small
        && ui::land_bar_size({}, false, std::nullopt) == ui::BarSize::large
        && ui::land_bar_size(infantry, false, 2) == ui::BarSize::large,
        "land bracket size follows the override, then infantry, vehicle and hero in order");
    expect(close_to(ui::bar_width(ui::BarSize::large), 102.0F) && close_to(ui::bar_width(ui::BarSize::small), 34.0F),
           "the bar widths are the atlas widths");

    expect(close_to(ui::bar_scale(3000.0F, 1500.0F, 1.0F), 1.0F), "far away the bar keeps its size");
    expect(close_to(ui::bar_scale(750.0F, 1500.0F, 1.0F), 2.0F), "at half Health_Bar_Scale it doubles");
    const float small_width = ui::bar_width(ui::BarSize::small);
    const float close_scale = ui::bar_scale(1.0F, 1500.0F, 1.0F);
    expect(close_to(small_width * ui::bounded_bar_scale(close_scale, small_width, 1280.0F), 256.0F),
           "a close camera bounds a small ship bar to a fifth of the viewport");
    expect(close_to(ui::bounded_bar_scale(2.0F, small_width, 1280.0F), 2.0F),
           "the bound preserves authored scaling when the bar fits");

    {
        // #8313: a corvette's medium bar at 1280x720 (UI scale 0.9375). Retail (debug-build capture, closest zoom, camera
        // about 214 away) draws ~445 px unbounded; ours is capped at 20 percent of the viewport (owner decision, #8313).
        const float medium = ui::bar_width(ui::BarSize::medium);
        const float ui_scale = 720.0F / 768.0F;
        const float close = medium * ui::bar_scale(214.0F, 1500.0F, 1.0F) * ui_scale;
        expect(close > 430.0F && close < 460.0F, "retail's unbounded close medium bar is about 445 px");
        const float close_bounded = medium * ui::bounded_bar_scale(
            ui::bar_scale(214.0F, 1500.0F, 1.0F) * ui_scale, medium, 1280.0F);
        expect(close_to(close_bounded, 256.0F), "the close medium bar is bounded to a fifth of the viewport");
        const float medium_zoom = medium * ui::bounded_bar_scale(ui::bar_scale(1000.0F, 1500.0F, 1.0F) * ui_scale, medium, 1280.0F);
        expect(close_to(medium_zoom, medium * 1.5F * ui_scale), "at the default distance the bar is the retail width: below the cap");
        const float far_width = medium * ui::bounded_bar_scale(ui::bar_scale(3000.0F, 1500.0F, 1.0F) * ui_scale, medium, 1280.0F);
        expect(close_to(far_width, medium * ui_scale), "a far medium bar keeps its authored width, below the bound");
    }
    expect(ui::bar_level(1.0F) == 10 && ui::bar_level(0.0F) == 0, "full and empty levels");
    expect(ui::bar_level(0.91F) == 10 && ui::bar_level(0.9F) == 9, "the level is the ceiling of ten times the fraction");
    expect(ui::bar_level(0.01F) == 1, "any health shows level 1");
    expect(ui::health_bar_colour(10) == ui::Rgb{0, 255, 0}, "full health is green");
    expect(ui::health_bar_colour(5) == ui::Rgb{255, 147, 0}, "half health is orange");
    expect(ui::health_bar_colour(3) == ui::Rgb{255, 0, 0}, "a third is red");

    ui::BarUnit ship;
    ship.has_health = true;
    ship.health = 1.0F;
    ship.shielded = true;
    expect(!ui::bar_visibility(ship).health, "an unselected, unhovered, healthy ship shows no bars");
    ship.selected = true;
    auto shown = ui::bar_visibility(ship);
    expect(shown.health && shown.shield, "a selected ship shows its shield and health bars");
    ship.selected = false;
    ship.hovered = true;
    shown = ui::bar_visibility(ship);
    expect(shown.health && shown.shield, "a hovered ship shows them");
    ship.hovered = false;
    ship.health = 0.05F;
    expect(ui::bar_visibility(ship).health, "a ship below 10 % health shows them");
    // #9082 WU-16: FoC's code constant, strict on both ends (debug build): exactly 10 % and a dead 0 % show none.
    ship.health = 0.1F;
    expect(!ui::bar_visibility(ship).health, "a ship at exactly 10 % health shows no bars");
    ship.health = 0.0F;
    expect(!ui::bar_visibility(ship).health, "a ship at 0 % health shows no bars");
    ship.health = 0.05F;
    ship.fogged = true;
    expect(!ui::bar_visibility(ship).health, "a fogged ship shows none");

    ui::BarUnit factory;
    factory.land = true;
    factory.has_health = true;
    factory.health = 1.0F;
    factory.hide_health_bar = true;
    factory.hovered = true;
    expect(ui::bar_visibility(factory).health, "WU-16a: hover reveals an unselected factory's hidden health");
    factory.selected = true;
    expect(!ui::bar_visibility(factory).health, "WU-16a: a selected factory keeps health hidden under the pointer");
    factory.shielded = true;
    shown = ui::bar_visibility(factory);
    expect(!shown.health && shown.shield, "WU-16a: land shields stay visible with health hidden");
    factory.hovered = false;
    shown = ui::bar_visibility(factory);
    expect(!shown.health && shown.shield, "WU-16a: moving off the selected factory leaves just the shield");
    factory.selected = false;
    factory.hovered = true;
    shown = ui::bar_visibility(factory);
    expect(shown.health && shown.shield, "WU-16a: hover reveals both bars on an unselected land shield pool");
    factory.land = false;
    shown = ui::bar_visibility(factory);
    expect(shown.health && !shown.shield, "in space hover reveals hidden health alone");

    ui::BarUnit craft;
    craft.has_health = true;
    craft.health = 1.0F;
    craft.shielded = true;
    craft.squadron_member = true;
    craft.selected = true;
    expect(!ui::bar_visibility(craft).health, "a craft of a selected squadron shows no bar of its own");
    craft.selected = false;
    craft.hovered = true;
    shown = ui::bar_visibility(craft);
    expect(shown.health && !shown.shield, "a hovered craft shows its own health bar, never a shield bar");
    craft.hovered = false;
    expect(!ui::bar_visibility(craft).health, "#502: the pointer over the squadron icon shows no craft bars");

    // WU-18: a 10 x 20 x 30 half box seen from straight above (camera up +Y) lifts by 20.
    expect(close_to(ui::bar_anchor_lift({10.0F, 20.0F, 30.0F}, {0.0F, 1.0F, 0.0F}, 1.0F), 20.0F),
           "the bars sit at the bounds' top along the camera's up");
    expect(close_to(ui::bar_anchor_lift({3.0F, 4.0F, 0.0F}, {0.0F, 1.0F, 0.0F}, 0.5F), 2.5F),
           "another GUI_Bounds_Scale scales the bounds' half diagonal");
    // WSU-32 (#766): the mean display health of the craft still standing.
    const std::array<float, 2> two_full{1.0F, 1.0F};
    expect(close_to(ui::squadron_health(two_full), 1.0F) && ui::bar_level(ui::squadron_health(two_full)) == 10,
           "a squadron that lost one of three craft at full hull shows a full icon bar");
    const std::array<float, 3> mixed{1.0F, 0.5F, 0.0F};
    expect(close_to(ui::squadron_health(mixed), 0.5F), "the icon's health is the mean of its live craft");
    expect(ui::squadron_health(std::span<const float>{}) == 0.0F, "no craft shows an empty bar");

    // WSU-52 (#766, HD-21): the display health.
    using sim::tactical::DurabilityProfile;
    using sim::tactical::HardpointProfile;
    using sim::tactical::HardpointStatus;
    using sim::tactical::InstanceDurability;
    const auto fixed = [](const int value) { return sim::math::Fixed::from_raw(static_cast<std::int64_t>(value) * sim::math::Fixed::scale); };
    InstanceDurability durable;
    durable.max_hull = fixed(1000);
    durable.hull = fixed(800);
    DurabilityProfile capital;
    capital.destroyed_with_hardpoints = true;
    for (int index = 0; index < 4; ++index) {
        capital.hardpoints.push_back(HardpointProfile{.destroyable = true, .max_health = fixed(100)});
        durable.hardpoints.push_back(HardpointStatus{.health = index < 2 ? fixed(0) : fixed(100), .max_health = fixed(100)});
    }
    capital.hardpoints.push_back(HardpointProfile{.destroyable = false});
    durable.hardpoints.push_back(HardpointStatus{});
    expect(close_to(ui::display_health(durable, &capital), 0.5F) && ui::bar_level(ui::display_health(durable, &capital)) == 5,
           "a capital ship with half its destroyable hardpoints gone at 80 % hull shows level 5");
    expect(close_to(ui::display_health(durable, nullptr), 0.8F), "without a profile the display health is the hull");
    DurabilityProfile survivor = capital;
    survivor.destroyed_with_hardpoints = false;
    expect(close_to(ui::display_health(durable, &survivor), 0.8F), "a type that survives its hardpoints shows its hull (HD-22)");
    durable.hull = fixed(300);
    expect(close_to(ui::display_health(durable, &capital), 0.3F), "the lesser of hull and hardpoints: a low hull wins");
    DurabilityProfile undefended;
    undefended.destroyed_with_hardpoints = true;
    undefended.hardpoints.push_back(HardpointProfile{.destroyable = false});
    expect(close_to(ui::display_health(durable, &undefended), 0.3F), "no destroyable hardpoints: the hull alone");
    // #13622 (WTA-46): an Easy AI's station has 0.4 of the type's health; untouched, it is at full health.
    InstanceDurability easy;
    easy.max_hull = easy.hull = fixed(400);
    for (int index = 0; index < 4; ++index)
        easy.hardpoints.push_back(HardpointStatus{.health = fixed(40), .max_health = fixed(40)});
    easy.hardpoints.push_back(HardpointStatus{});
    expect(close_to(ui::display_health(easy, &capital), 1.0F), "an untouched station of an Easy AI shows full health");
    easy.hardpoints[0].health = fixed(0);
    expect(close_to(ui::display_health(easy, &capital), 0.75F), "its damage is measured against its own maximum");
    // WPR-51: a health bonus raises the maximum, so damage shows at once instead of being hidden above 100 %.
    InstanceDurability raised;
    raised.max_hull = raised.hull = fixed(1250);
    for (int index = 0; index < 4; ++index)
        raised.hardpoints.push_back(HardpointStatus{.health = fixed(100), .max_health = fixed(125)});
    raised.hardpoints.push_back(HardpointStatus{});
    expect(close_to(ui::display_health(raised, &capital), 0.8F), "a raised maximum counts in the display health");

    // WU-24 (#500): the icon's Y offset is 4.8 % of the screen height, so it hovers below the
    // squadron's projected centre instead of covering it (never over 5 % even at a tall viewport).
    expect(close_to(ui::squadron_icon_screen_offset(720.0F), 34.56F), "the offset is 0.048 of the screen height");
    expect(close_to(ui::squadron_icon_screen_offset(1080.0F), 51.84F), "it scales with the viewport, not a fixed pixel count");
    expect(ui::squadron_icon_screen_offset(720.0F) > 0.0F, "it moves the icon down the screen (+Y), never up or in place");
}

// WU-16 (#435 review, #502): FoC's candidates are the hovered unit and the selection only, so
// critical health alone never gives an unhovered, unselected unit its bars, and hovering a
// squadron's icon (never a candidate itself: bar_candidate has no such input any more) shows none
// of its craft.
void candidates() {
    expect(!ui::bar_candidate(false, false), "an unhovered, unselected unit is no bar candidate");
    expect(ui::bar_candidate(true, false), "the hovered unit is a candidate");
    expect(ui::bar_candidate(false, true), "a selected unit is a candidate");
    ui::BarUnit dying;
    dying.has_health = true;
    dying.health = 0.05F;
    expect(ui::bar_visibility(dying).health, "a candidate below 10 % shows its health bar");

    // WSU-50 (#830): a ship that is hovered and selected is offered once; a craft only under the pointer.
    std::array<ui::BattleUnit, 4> picks{};
    for (auto& pick : picks) {
        pick.own = pick.controlled = pick.selectable = true;
        pick.screen = std::array{100.0F, 100.0F};
    }
    picks[0].entity = 10;
    picks[1].entity = 20;
    picks[2].entity = 30;
    picks[2].part = 31;
    picks[3].entity = 40;
    ui::Selection selected;
    expect(selected.box(ui::drag_rect({50, 50}, {150, 150}), false, picks), "the box selects every pick");
    const ui::BarCandidate first{0, 10};
    const ui::BarCandidate second{1, 20};
    const ui::BarCandidate craft_pick{2, 31};
    const ui::BarCandidate last{3, 40};
    expect(ui::bar_candidates(picks, selected, std::nullopt) == std::vector{first, second, last},
           "the selection's ships are candidates in pick order; its craft are not");
    expect(ui::bar_candidates(picks, selected, 1) == std::vector{second, first, last},
           "a hovered, selected ship is one candidate, not two");
    expect(ui::bar_candidates(picks, selected, 2) == std::vector{craft_pick, first, second, last},
           "the craft under the pointer is offered by its own ID");
    selected.clear();
    expect(ui::bar_candidates(picks, selected, 3) == std::vector{last}, "a hovered ship needs no selection");
    expect(ui::bar_candidates(picks, selected, picks.size()).empty(), "a stale hover offers nothing");

    // #502 (owner): hovering the squadron icon must not draw a bar over every member craft.
    ui::BarUnit craft;
    craft.has_health = true;
    craft.health = 1.0F;
    craft.squadron_member = true;
    expect(!ui::bar_visibility(craft).health, "an unhovered, unselected squadron craft shows no bar");
}

// WSU-65 (#769): a hover brightens the unit, or every selectable member of its team.
void hover_highlight() {
    std::array<ui::BattleUnit, 5> bodies{};
    for (std::size_t slot = 0; slot < bodies.size(); ++slot) bodies[slot].entity = 50;
    bodies[0].entity = 40;
    bodies[1].part = 51;
    bodies[2].part = 52;
    bodies[3].part = 53;
    bodies[3].selectable = false;
    bodies[4].entity = 60;
    bodies[4].part = 61;
    using Ids = std::vector<sim::EntityId>;
    expect(ui::hover_highlight_targets(bodies, 0) == Ids{40}, "a ship is highlighted alone");
    expect(ui::hover_highlight_targets(bodies, 2) == Ids{51, 52}, "a craft highlights its squadron's selectable craft only");
    expect(ui::hover_highlight_targets(bodies, std::nullopt).empty()
               && ui::hover_highlight_targets(bodies, bodies.size()).empty(), "no hover highlights nothing");
    bodies[0].selectable = false;
    expect(ui::hover_highlight_targets(bodies, 0).empty(), "scenery that cannot be selected is not highlighted");
}

// WU-25 to WU-27: the combat grid and the dogfight icon layout.
void dogfight_grid() {
    // WSU-34: old-speed stepping, velocity cap, and braking in either held grid.
    ui::SquadronIconAnchor moving{{0.0F, 0.0F, 0.0F}, 0.0F, false};
    ui::slide_squadron_icon(moving, {100.0F, 0.0F, 0.0F}, 2.0F, 3.0F, false, false);
    expect(moving.position[0] == 0.0F && moving.speed == 2.0F, "the first render frame accelerates without moving");
    ui::slide_squadron_icon(moving, {100.0F, 0.0F, 0.0F}, 2.0F, 3.0F, false, false);
    expect(moving.position[0] == 2.0F && moving.speed == 3.0F, "move with the old speed then cap to member velocity");
    moving = {{0.0F, 0.0F, 0.0F}, 10.0F, false};
    ui::slide_squadron_icon(moving, {20.0F, 0.0F, 0.0F}, 2.0F, 20.0F, true, false);
    expect(moving.position[0] == 10.0F && moving.speed == 8.0F, "idle and combat grid anchors brake within stopping distance");
    ui::slide_squadron_icon(moving, {11.0F, 0.0F, 0.0F}, 2.0F, 20.0F, true, false);
    expect(moving.position[0] == 11.0F, "within one old-speed step the anchor lands");
    ui::slide_squadron_icon(moving, {100.0F, 0.0F, 0.0F}, 2.0F, 20.0F, false, true);
    expect(moving.position[0] == 100.0F, "fast forward places the anchor at the desired point");

    // WSU-36: world-distance admission, then fixed placement even after a camera move.
    ui::SquadronIconAnchor joining{{0.0F, 0.0F, 0.0F}, 5.0F, false};
    expect(!ui::settle_squadron_icon(joining, {35.01F, 0.0F, 0.0F}, 35.0F, false)
               && joining.position[0] == 0.0F, "a distant newly occupied cell keeps its sliding icon");
    expect(ui::settle_squadron_icon(joining, {35.0F, 0.0F, 0.0F}, 35.0F, false), "the snap threshold is inclusive");
    expect(ui::settle_squadron_icon(joining, {500.0F, 0.0F, 0.0F}, 35.0F, true)
               && joining.position[0] == 500.0F, "an admitted icon follows its slot immediately when the camera changes");
    expect(!ui::settle_squadron_icon(joining, {600.0F, 0.0F, 0.0F}, 35.0F, false), "a new cell requires admission again");

    // WSU-60: independent snapping keeps atlas sampling fixed within a pixel.
    const auto frame_a = ui::squadron_icon_rect({100.1F, 200.1F}, 33.75F);
    const auto frame_b = ui::squadron_icon_rect({100.8F, 200.8F}, 33.75F);
    expect(frame_a.x == frame_b.x && frame_a.y == frame_b.y && frame_a.width == 33.75F,
           "fractional movement within a raster pixel keeps the identity quad stable");
    const auto inner = ui::squadron_icon_rect({100.1F, 200.1F}, 28.125F);
    expect(inner.x == 86.0F && inner.y == 187.0F && inner.width == 28.125F, "the inner icon snaps separately and keeps its scaled extent");
    const auto unsnapped = ui::squadron_icon_rect({100.1F, 200.1F}, 33.75F, false);
    expect(close_to(unsnapped.x, 83.225F) && unsnapped.width == 33.75F, "Pixel_Align false retains fractional placement");
    expect(ui::combat_cell_of({100.0F, 100.0F}, {0.0F, 0.0F}) == ui::CombatCell{0, 0}, "a point in the first cell");
    expect(ui::combat_cell_of({300.0F, 500.0F}, {0.0F, 0.0F}) == ui::CombatCell{0, 1}, "an odd row is shifted half a cell");
    expect(ui::combat_cell_of({100.0F, 500.0F}, {0.0F, 0.0F}) == ui::CombatCell{0, 1}, "WDF-05: an odd row's x clamps to the box's low x");
    expect(ui::combat_cell_of({500.0F, -1500.0F}, {-6500.0F, -6500.0F}) == ui::CombatCell{17, 12}, "WDF-05: the box's low corner anchors the grid");
    const auto recorded = ui::combat_cell_point({17, 12}, {-6500.0F, -6500.0F});
    expect(close_to(recorded[0], 500.0F) && close_to(recorded[1], -1500.0F), "WDF-05: the recorded cell point lies on the box grid");
    const auto centre = ui::combat_cell_point({0, 0}, {0.0F, 0.0F});
    expect(close_to(centre[0], 200.0F) && close_to(centre[1], 200.0F), "a cell's point is its centre");
    const auto odd = ui::combat_cell_point({0, 1}, {0.0F, 0.0F});
    expect(close_to(odd[0], 400.0F) && close_to(odd[1], 600.0F), "an odd row's point is half a cell further along x");

    const auto lone = ui::combat_grid_slot(0, 1);
    expect(close_to(lone[0], -15.0F) && close_to(lone[1], 0.0F), "one icon: half a step left of the cell point");
    const auto second = ui::combat_grid_slot(1, 2);
    expect(close_to(second[0], 0.0F) && close_to(second[1], 0.0F), "two icons share one row");
    const auto fourth = ui::combat_grid_slot(3, 5);
    const auto fifth = ui::combat_grid_slot(4, 5);
    expect(close_to(fourth[0], -45.0F) && close_to(fourth[1], 30.0F) && close_to(fifth[0], -15.0F),
           "five icons: three columns, the second row below the first");

    // #457: the sim's records: joined squadrons hold their cell in order; a record alone draws nothing.
    {
        ui::CombatGrid sim_cells;
        const std::array<ui::CombatGrid::Record, 3> records{{{10, {1, 2}, true}, {20, {1, 2}, true}, {30, {4, 4}, false}}};
        sim_cells.adopt(records);
        expect(sim_cells.cells().size() == 1 && sim_cells.cells().front().squadrons == std::vector<sim::EntityId>{10, 20},
               "adopted: two joined squadrons share one cell in ID order");
        expect(!sim_cells.cell_of(30) && sim_cells.record_of(30) == ui::CombatCell{4, 4},
               "adopted: a squadron that only records a cell is not drawn in it");
        sim_cells.adopt({});
        expect(sim_cells.cells().empty() && !sim_cells.record_of(10), "adopted: an empty frame clears the grid");
    }
    using Fight = ui::CombatGrid::Fight;
    constexpr std::array<float, 2> origin{0.0F, 0.0F};
    constexpr auto none = sim::invalid_entity_id;
    ui::CombatGrid grid;
    // Squadron 10 closes on squadron 20 from beyond its strafe reach: no cell (FA-01).
    grid.update(std::vector<Fight>{{10, 20, {100.0F, 100.0F}, true}}, origin);
    expect(!grid.record_of(10) && !grid.cell_of(10), "a squadron closing from beyond its strafe reach holds no cell");
    // Inside the reach, while its target records no cell, it records the searched cell nearest the
    // target (100, 100) without joining it, so its icon stays over itself.
    grid.update(std::vector<Fight>{{10, 20, {100.0F, 100.0F}, false}}, origin);
    expect(grid.record_of(10) == ui::CombatCell{0, 0}, "the attacker records the cell nearest its target");
    expect(!grid.cell_of(10) && grid.cells().empty(), "a recorded cell is not joined");
    // Squadron 20 fights back: it joins the cell 10 records; the next frame 10 joins 20's. Both
    // rejoin every frame, so the cell lists them in service order. A squadron shooting a ship does
    // not dogfight.
    const std::vector<Fight> both{{10, 20, {100.0F, 100.0F}, false}, {20, 10, {150.0F, 150.0F}, false},
        {30, none, {0.0F, 0.0F}, false}};
    grid.update(both, origin);
    expect(grid.cells().size() == 1 && grid.cells()[0].squadrons == std::vector<sim::EntityId>{20},
           "the target joins the cell its attacker records");
    grid.update(both, origin);
    expect(grid.cells().size() == 1 && grid.cells()[0].squadrons == std::vector<sim::EntityId>{10, 20},
           "the two dogfighting squadrons share one cell, in service order");
    expect(!grid.cell_of(30) && !grid.record_of(30), "a squadron attacking a ship holds no cell");
    // A pair next door searches its nine cells: the joined cell (0, 0) scores 0 and beats the
    // nearer free cell (1, 0), whose point (600, 200) is almost on the target.
    const std::vector<Fight> neighbours{{10, 20, {100.0F, 100.0F}, false}, {20, 10, {150.0F, 150.0F}, false},
        {40, 50, {590.0F, 210.0F}, false}};
    grid.update(neighbours, origin);
    expect(grid.record_of(40) == ui::CombatCell{0, 0}, "a joined cell wins the search over a nearer free one");
    // A shared cell keeps a squadron in the dogfight even while its leader is beyond the reach.
    grid.update(std::vector<Fight>{{10, 20, {100.0F, 100.0F}, true}, {20, 10, {150.0F, 150.0F}, false}}, origin);
    expect(grid.cell_of(10) == ui::CombatCell{0, 0}, "a squadron sharing its target's cell stays beyond the reach");
    // Squadron 20 stops: it leaves and forgets its cell; 10, closing with nothing shared, leaves too.
    grid.update(std::vector<Fight>{{10, 20, {100.0F, 100.0F}, true}}, origin);
    expect(!grid.record_of(20) && !grid.cell_of(10) && grid.cells().empty(), "a squadron that stops leaves its cell");
    // A one-sided attack: 10 records nothing, so 20 records its search's cell and no grid is drawn.
    grid.update(std::vector<Fight>{{20, 10, {150.0F, 150.0F}, false}}, origin);
    expect(!grid.cell_of(20) && grid.record_of(20) == ui::CombatCell{0, 0}, "a one-sided attack draws no grid");
    // Equal scores: the first cell in row order from the low corner wins.
    const ui::CombatGrid tie;
    expect(tie.search({400.0F, 200.0F}, origin) == ui::CombatCell{0, 0}, "a tie goes to the first cell in row order");
}

void stable_icon_grid() {
    const ui::CombatCell cell{1, 2};
    ui::CombatIconGrid grid;
    std::vector<ui::CombatIconGrid::Cell> cells{{cell, {10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110}, 10.0F}};
    grid.update(cells);
    std::vector<std::array<float, 2>> initial;
    for (const auto squadron : cells.front().squadrons) initial.push_back(grid.position(cell, squadron).value().offset);
    expect(initial.front() == std::array<float, 2>{-60.0F, 0.0F}
        && initial.back() == std::array<float, 2>{0.0F, 60.0F},
        "stable grid: eleven icons occupy four columns at the retail pitch");

    // Crossing the retail sqrt boundary (11 -> 9) must not shift a surviving
    // slot, including when the first squadron's different-height craft leave.
    cells.front().squadrons = {20, 30, 40, 60, 70, 80, 90, 100, 110};
    cells.front().height = 99.0F;
    grid.update(cells);
    expect(!grid.position(cell, 10) && !grid.position(cell, 50), "stable grid: departing icons are not drawn");
    for (const auto squadron : cells.front().squadrons) {
        const auto position = grid.position(cell, squadron).value();
        expect(position.offset == initial[static_cast<std::size_t>(squadron / 10 - 1)] && position.height == 10.0F,
               "stable grid: leave retains every other offset and the initial anchor height");
    }
    cells.front().squadrons.insert(cells.front().squadrons.begin(), 50);
    cells.front().squadrons.push_back(10);
    grid.update(cells);
    expect(grid.position(cell, 10).value().offset == initial[0]
        && grid.position(cell, 50).value().offset == initial[4],
        "stable grid: a returning owner recovers its vacancy despite changed service order");

    // Lower-ID newcomers may fill vacancies but never steal an existing slot.
    std::erase(cells.front().squadrons, sim::EntityId{10});
    cells.front().squadrons.insert(cells.front().squadrons.begin(), 5);
    grid.update(cells);
    expect(grid.position(cell, 5).value().offset == initial[0] && !grid.position(cell, 10)
        && grid.position(cell, 110).value().offset == initial[10],
        "stable grid: a newcomer fills a vacancy without moving later-ID owners");
    for (sim::EntityId newcomer = 1000; newcomer < 1100; ++newcomer) {
        cells.front().squadrons.front() = newcomer;
        grid.update(cells);
        expect(grid.position(cell, newcomer).value().offset == initial[0],
               "stable grid: repeated churn reuses slots rather than extending the layout");
    }
    cells.push_back({{3, 4}, {200, 210}, 30.0F});
    grid.update(cells);
    expect(grid.position({3, 4}, 200).value().offset == initial[0]
        && grid.position({3, 4}, 200).value().height == 30.0F
        && grid.position(cell, 110).value().height == 10.0F,
        "stable grid: independent cells keep independent anchor lifetimes");
    cells.front().squadrons.clear();
    grid.update(cells);
    expect(!grid.position(cell, 20), "stable grid: an empty cell ends the slot lifetime");
    cells.front().squadrons = {110, 20};
    cells.front().height = 20.0F;
    grid.update(cells);
    expect(grid.position(cell, 110).value().offset == initial[0] && grid.position(cell, 110).value().height == 20.0F,
        "stable grid: a new dogfight starts compactly with its own initial height");
    grid.update({});
    expect(!grid.position(cell, 110) && !grid.position({3, 4}, 200), "stable grid: no held cells releases all slots");
}

void land_reticles() {
    namespace view = presentation::godot_backend;
    namespace tactical = sim::tactical;
    tactical::CombatProfile combat;
    tactical::DurabilityProfile health;
    health.hardpoints.resize(8);
    for (auto& part : health.hardpoints) part.destroyable = true;
    // Two passive generators, two main guns and four small guns. Aim rows are
    // keyed by the original slot, independent of gun count or vector position.
    for (const auto slot : {7U, 1U, 4U, 3U, 6U, 2U, 5U, 0U}) combat.hardpoints.push_back({slot, {}, true, 0});
    for (std::uint32_t slot = 0; slot < 8; ++slot)
        expect(view::land_reticle_bone(&combat, &health, slot, slot) == slot,
            "a resolved targetable land slot includes passive equipment and bone zero");
    combat.hardpoints.pop_back();
    health.hardpoints[2].destroyable = false;
    combat.hardpoints.front().targetable = false;
    expect(!view::land_reticle_bone(&combat, &health, 0, 0)
        && !view::land_reticle_bone(&combat, &health, 1, std::nullopt)
        && !view::land_reticle_bone(&combat, &health, 2, 2)
        && !view::land_reticle_bone(&combat, &health, 7, 7)
        && !view::land_reticle_bone(nullptr, &health, 3, 3)
        && !view::land_reticle_bone(&combat, nullptr, 3, 3)
        && view::land_reticle_bone(&combat, &health, 6, 9U) == 9U,
        "no marker for absent aim, socket, destroyability, targetability or host profile, without shifting later slots");

    ui::BattleUnit member;
    member.entity = 40;
    member.type = 400;
    member.part = 42;
    member.part_type = 420;
    member.hostile = true;
    auto other = member;
    other.part = 41;
    expect(view::matches_reticle(member, 40, 42) && !view::matches_reticle(other, 40, 42)
        && !view::matches_reticle(member, 40, 40), "hover tracks the exact visible body of the squad");
    tactical::TacticalInstance body;
    body.entity_id = 42;
    body.type_id = 420;
    const auto full = sim::math::Fixed::from_raw(sim::math::Fixed::scale);
    auto& pool = body.durability.emplace();
    pool.hull = full;
    pool.hardpoints.resize(8);
    for (auto& part : pool.hardpoints) part.health = part.max_health = full;
    expect(view::land_reticle_standing(member, &body, 7)
        && !view::land_reticle_standing(member, nullptr, 7)
        && !view::land_reticle_standing(other, &body, 7)
        && !view::land_reticle_standing(member, &body, 8), "missing host or slot cannot inherit another body's marker");
    body.script_hidden = true;
    expect(!view::land_reticle_standing(member, &body, 7), "a script-hidden body publishes no part target");
    body.script_hidden = false;
    body.arrival = 0;
    expect(!view::land_reticle_standing(member, &body, 7), "a hidden arrival has no clickable equipment");
    body.arrival.reset();
    body.stealth_on = true;
    expect(!view::land_reticle_standing(member, &body, 7), "a cloak hides its attachments");
    body.stealth_on = false;
    pool.hardpoints[0].state = tactical::HardpointState::destroyed;
    pool.hardpoints[2].enabled = false;
    pool.hardpoints[3].health = {};
    expect(!view::land_reticle_standing(member, &body, 0) && !view::land_reticle_standing(member, &body, 2)
        && !view::land_reticle_standing(member, &body, 3) && view::land_reticle_standing(member, &body, 1),
        "destroyed, disabled hostile and zero-health parts lose hit targets independently");
    pool.max_shields = full;
    pool.shields_online = true;
    expect(view::show_shield_pool(true, pool), "losing one generator leaves the published shield");
    pool.hardpoints[1].state = tactical::HardpointState::destroyed;
    pool.shields_online = false;
    expect(!view::show_shield_pool(true, pool) && view::show_shield_pool(false, pool)
        && view::land_reticle_standing(member, &body, 7), "last generator loss removes only the land shield bar");
    pool.hull = {};
    expect(!view::land_reticle_standing(member, &body, 7), "no wreck reticles");
    pool.hull = full;
    pool.hardpoints.clear();
    expect(!view::land_reticle_standing(member, &body, 0), "gun-only vehicle has no equipment pool");

    ui::CommandScheduler sink(1);
    ui::OrderInput orders(sink);
    orders.set_selection({9});
    const auto attack = [&](const ui::BattleUnit& unit, const std::optional<std::uint32_t> slot) {
        ui::WorldPick pick{{}, unit.entity, unit.hostile, unit.own, false};
        if (slot) view::aim_reticle(pick, unit, *slot);
        const auto issued = orders.world_command(pick);
        expect(issued && issued.value(), "a hostile reticle or hull issues a world command");
    };
    attack(member, 7);
    attack(member, std::nullopt);
    ui::BattleUnit structure;
    structure.entity = 60;
    structure.hostile = true;
    orders.arm(ui::OrderMode::attack);
    attack(structure, 0);
    attack(structure, 1);
    const auto commands = sink.take(0);
    expect(commands.size() == 4 && commands[0].units == std::vector<sim::EntityId>{9}
        && commands[0].payload == tactical::CommandPayload{tactical::AttackPayload{42, 7}}
        && commands[1].payload == tactical::CommandPayload{tactical::AttackPayload{40, tactical::attack_hull}}
        && commands[2].payload == tactical::CommandPayload{tactical::AttackPayload{60, 0}}
        && commands[3].payload == tactical::CommandPayload{tactical::AttackPayload{60, 1}},
        "squad orders distinguish a member's slot, the wrapper hull and both independent Palace ability slots");
    member.own = true;
    member.hostile = false;
    ui::WorldPick friendly{{}, member.entity, false, true, false};
    view::aim_reticle(friendly, member, 1);
    expect(friendly.entity == 40 && friendly.hardpoint == tactical::attack_hull,
        "friendly equipment leaves the selection root and ordinary order intact");
}

void reticles() {
    expect(ui::hardpoint_reticle_tint(1.0F, false) == ui::Rgb{32, 255, 32}, "a healthy hardpoint is green");
    expect(ui::hardpoint_reticle_tint(0.5F, false) == ui::Rgb{255, 255, 32}, "a damaged one is yellow");
    expect(ui::hardpoint_reticle_tint(0.2F, false) == ui::Rgb{255, 32, 32}, "a badly damaged one is red");
    expect(ui::hardpoint_reticle_tint(1.0F, true) == ui::Rgb{128, 128, 128}, "a disabled one is grey");

}

// A pinhole camera on the -X side of the origin looking along +X (screen right is +Y, screen down
// is -Z), `distance` units away, with a vertical field of view of 50 degrees.
std::array<float, 2> project(const std::array<float, 3>& point, const float distance,
                             const std::array<float, 2>& viewport) {
    const float depth = point[0] + distance;
    const float focal = 0.5F * viewport[1] / std::tan(25.0F * 3.14159265F / 180.0F);
    return {0.5F * viewport[0] + focal * point[1] / depth, 0.5F * viewport[1] - focal * point[2] / depth};
}

void reticle_size() {
    // WU-31 (#515): the reticle is 0.03 of the screen wide and 0.04 of it high at every camera
    // distance, so a corvette seen from far away shrinks under reticles that do not.
    for (const std::array<float, 2> viewport : {std::array<float, 2>{1920.0F, 1080.0F}, std::array<float, 2>{1280.0F, 720.0F},
                                                std::array<float, 2>{1434.0F, 946.0F}}) {
        float previous_hull = 0.0F;
        for (const float distance : {300.0F, 1000.0F, 3000.0F, 9000.0F}) {
            // A corvette-sized hull, 150 units long, and a hardpoint 40 units off its centre.
            const auto bow = project({0.0F, 75.0F, 0.0F}, distance, viewport);
            const auto stern = project({0.0F, -75.0F, 0.0F}, distance, viewport);
            const float hull = bow[0] - stern[0];
            if (previous_hull > 0.0F) expect(hull < previous_hull, "the hull shrinks as the camera backs off");
            previous_hull = hull;
            const auto centre = project({0.0F, 40.0F, 10.0F}, distance, viewport);
            const ui::ReticleRect rect = ui::hardpoint_reticle_rect(centre, viewport, 0.03F);
            expect(close_to(rect.width, 0.03F * viewport[1] * 16.0F / 9.0F), "the width is 0.03 of the 16:9 width at the screen height");
            expect(close_to(rect.height, 0.04F * viewport[1]), "the height is 0.04 of the screen height");
            expect(close_to(rect.x + rect.width * 0.5F, centre[0]) && close_to(rect.y + rect.height * 0.5F, centre[1]),
                   "the reticle is centred on the hardpoint's screen point");
        }
    }
    const ui::ReticleRect hd = ui::hardpoint_reticle_rect({960.0F, 540.0F}, {1920.0F, 1080.0F}, 0.03F);
    expect(close_to(hd.x, 931.2F) && close_to(hd.y, 518.4F) && close_to(hd.width, 57.6F) && close_to(hd.height, 43.2F),
           "stock reticle remains at 931.2/518.4 with 57.6 x 43.2 pixels at 1920 x 1080");
    // #5599: the reticle shape does not follow the window aspect (4:3, 16:10, 16:9, 21:9, 32:9).
    for (const std::array<float, 2> viewport : {std::array<float, 2>{1440.0F, 1080.0F}, std::array<float, 2>{1728.0F, 1080.0F},
                                                std::array<float, 2>{1920.0F, 1080.0F}, std::array<float, 2>{2560.0F, 1080.0F},
                                                std::array<float, 2>{5120.0F, 1440.0F}}) {
        const ui::ReticleRect rect = ui::hardpoint_reticle_rect({100.0F, 100.0F}, viewport, 0.03F);
        expect(close_to(rect.width / rect.height, 4.0F / 3.0F), "the reticle is 4:3 wide:high at every window aspect");
        expect(close_to(rect.height, 0.04F * viewport[1]), "the reticle height is 0.04 of the screen height");
    }
}

void reticle_anchor() {
    const std::array<float, 3> ship{100.0F, 200.0F, 50.0F};
    // WU-34: yaw only turns the attachment point about +Z.
    const auto turned = ui::hardpoint_reticle_anchor(ship, 90.0F, 0.0F, 0.0F, {10.0F, 0.0F, 5.0F});
    expect(close_to(turned[0], 100.0F) && close_to(turned[1], 210.0F) && close_to(turned[2], 55.0F),
           "a quarter yaw takes forward to +Y");
    // A 90 degree bank lifts a point on the ship's left (+Y) to straight above it.
    const auto banked = ui::hardpoint_reticle_anchor(ship, 0.0F, 0.0F, 90.0F, {0.0F, 20.0F, 0.0F});
    expect(close_to(banked[0], 100.0F) && close_to(banked[1], 200.0F) && close_to(banked[2], 70.0F),
           "a bank rolls the attachment point with the hull");
    // A 30 degree pitch (R-ROT-01 sends +X to (cp, 0, -sp)) moves the bow down.
    const auto pitched = ui::hardpoint_reticle_anchor(ship, 0.0F, 30.0F, 0.0F, {40.0F, 0.0F, 0.0F});
    expect(close_to(pitched[0], 100.0F + 40.0F * std::cos(0.5235988F)) && close_to(pitched[2], 50.0F - 20.0F),
           "a pitch tilts the attachment point with the hull");
    // All three, against the rotation matrix's columns.
    const float yaw = 30.0F * 3.14159265F / 180.0F;
    const float pitch = 20.0F * 3.14159265F / 180.0F;
    const float roll = 15.0F * 3.14159265F / 180.0F;
    const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
    const float cr = std::cos(roll), sr = std::sin(roll);
    const auto left = ui::hardpoint_reticle_anchor({0.0F, 0.0F, 0.0F}, 30.0F, 20.0F, 15.0F, {0.0F, 1.0F, 0.0F});
    expect(close_to(left[0], cy * sp * sr - sy * cr) && close_to(left[1], sy * sp * sr + cy * cr)
               && close_to(left[2], cp * sr),
           "the ship's +Y goes where the model's rotation sends it");
}

void reticle_art_xml() {
    test::ui::TempTree tree("reticle-art");
    const auto base = tree.root / "base";
    const auto mod = tree.root / "mod";
    test::ui::write_text(base / "XML/GameConstants.xml", "<GameConstants>"
        "<HardPoint_Target_Reticle_Enemy_Screen_Size>0.03</HardPoint_Target_Reticle_Enemy_Screen_Size>"
        "<HardPoint_Target_Reticle_Friendly_Screen_Size>0.03</HardPoint_Target_Reticle_Friendly_Screen_Size>"
        "<HardPoint_Target_Reticle_Enemy_Texture>HARD_POINT_WEAPON_LASER, i_hard_point_reticle_weapons</HardPoint_Target_Reticle_Enemy_Texture>"
        "</GameConstants>");
    const std::array base_mounts{vfs::MountSpec{"base", base, "data", {}}};
    test::ui::write_text(base / "XML/ShadowBlobMaterials.xml", "<Materials>"
        "<Material name='Custom'><Texture_Name>mask.tga</Texture_Name><Texture_Name_2>old.tga</Texture_Name_2></Material>"
        "</Materials>");
    test::ui::write_text(mod / "XML/ShadowBlobMaterials.xml", "<Materials>"
        "<Material name='Custom'><Texture_Name>mask.tga</Texture_Name><Texture_Name_2>modded.tga</Texture_Name_2></Material>"
        "<Material name='Incomplete'><Texture_Name>mask.tga</Texture_Name></Material></Materials>");
    auto stock = vfs::Vfs::mount(base_mounts);
    expect(stock && ui::hardpoint_reticle_art(stock.value()).at("HARD_POINT_WEAPON_LASER").enemy
        == std::vector<std::string>{"i_hard_point_reticle_weapons"}, "stock requests the same art as before");
    test::ui::write_text(mod / "XML/GameConstants.xml", "<GameConstants>"
        "<HardPoint_Target_Reticle_Enemy_Screen_Size>0.022</HardPoint_Target_Reticle_Enemy_Screen_Size>"
        "<HardPoint_Target_Reticle_Friendly_Screen_Size>0.04</HardPoint_Target_Reticle_Friendly_Screen_Size>"
        "<HardPoint_Target_Reticle_Enemy_Texture>hard_point_weapon_laser, low_icon, middle_icon, new_icon</HardPoint_Target_Reticle_Enemy_Texture>"
        "<HardPoint_Target_Reticle_Enemy_Tracked_Texture>HARD_POINT_WEAPON_LASER, unrelated_hover</HardPoint_Target_Reticle_Enemy_Tracked_Texture>"
        "<HardPoint_Target_Reticle_Friendly_Texture>HARD_POINT_WEAPON_LASER, friendly</HardPoint_Target_Reticle_Friendly_Texture>"
        "<HardPoint_Target_Reticle_Friendly_Tracked_Texture>HARD_POINT_WEAPON_LASER, friendly_hover</HardPoint_Target_Reticle_Friendly_Tracked_Texture>"
        "<HardPoint_Target_Reticle_Friendly_Repairing_Texture>HARD_POINT_WEAPON_LASER, repair</HardPoint_Target_Reticle_Friendly_Repairing_Texture>"
        "<HardPoint_Target_Reticle_Friendly_Disabled_Texture>HARD_POINT_WEAPON_LASER, disabled</HardPoint_Target_Reticle_Friendly_Disabled_Texture>"
        "<HardPoint_Target_Reticle_Friendly_Disabled_Tracked_Texture>HARD_POINT_WEAPON_LASER, disabled_hover</HardPoint_Target_Reticle_Friendly_Disabled_Tracked_Texture>"
        "<HardPoint_Target_Reticle_Enemy_Texture>FUTURE_TYPE, another_icon</HardPoint_Target_Reticle_Enemy_Texture>"
        "<HardPoint_Target_Reticle_Enemy_Texture>broken row</HardPoint_Target_Reticle_Enemy_Texture>"
        "<HardPoint_Target_Reticle_Enemy_Texture>, bad</HardPoint_Target_Reticle_Enemy_Texture>"
        "</GameConstants>");
    const std::array mounts{vfs::MountSpec{"mod", mod, "data", {}}, vfs::MountSpec{"base", base, "data", {}}};
    auto mounted = vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "reticle overlay mounts");
    if (!mounted) return;
    const auto table = ui::hardpoint_reticle_art(mounted.value());
    const auto& art = table.at("HARD_POINT_WEAPON_LASER");
    expect(art.enemy == std::vector<std::string>{"low_icon", "middle_icon", "new_icon"} && art.enemy_tracked == std::vector<std::string>{"unrelated_hover"}
        && art.friendly == std::vector<std::string>{"friendly"} && art.friendly_tracked == std::vector<std::string>{"friendly_hover"}
        && art.repairing == std::vector<std::string>{"repair"} && art.disabled == std::vector<std::string>{"disabled"} && art.disabled_tracked == std::vector<std::string>{"disabled_hover"},
        "all seven XML states retain independent names through a synthetic mod overlay");
    expect(table.size() == 2 && table.at("FUTURE_TYPE").enemy == std::vector<std::string>{"another_icon"}
        && table.at("FUTURE_TYPE").enemy_tracked.empty(), "no stock type list or tracked suffix fallback");
    expect(ui::hardpoint_reticle_texture(art, 0.0F, true, false, false, false) == "low_icon"
        && ui::hardpoint_reticle_texture(art, 0.5F, true, false, false, false) == "middle_icon"
        && ui::hardpoint_reticle_texture(art, 1.0F, true, false, false, false) == "new_icon",
        "authored health sequences cover low, middle and capped full health");
    expect(ui::hardpoint_reticle_texture(art, 1.0F, true, true, false, false) == "unrelated_hover"
        && ui::hardpoint_reticle_texture(art, 1.0F, false, true, false, false) == "friendly_hover"
        && ui::hardpoint_reticle_texture(art, 0.5F, false, true, false, false) == "disabled_hover"
        && ui::hardpoint_reticle_texture(art, 0.5F, false, true, true, true) == "friendly_hover"
        && ui::hardpoint_reticle_texture(art, 0.5F, false, false, true, false) == "disabled"
        && ui::hardpoint_reticle_texture(art, 0.5F, false, false, true, true) == "repair"
        && ui::hardpoint_reticle_texture(art, 0.5F, false, false, false, true, false) == "friendly",
        "authored enemy, hover, damaged friendly, disabled and repairing states select independent art");
    expect(ui::hardpoint_reticle_texture({}, 1.0F, true, false, false, false).empty(),
        "missing art has no stock fallback");
    const auto sizes = ui::hardpoint_reticle_sizes(mounted.value());
    expect(sizes && close_to(sizes->enemy, 0.022F) && close_to(sizes->friendly, 0.04F),
        "the same mod override changes both icon and size");
}

void reticle_xml() {
    test::ui::TempTree tree("reticle-constants");
    const std::array mounts{vfs::MountSpec{"base", tree.root, "data", {}}};
    for (const auto& [enemy, friendly] : std::array{std::pair{0.03F, 0.03F}, std::pair{0.06F, 0.09F}}) {
        test::ui::write_text(tree.root / "XML/GameConstants.xml", "<GameConstants>"
            "<HardPoint_Target_Reticle_Enemy_Screen_Size>" + std::to_string(enemy) + "</HardPoint_Target_Reticle_Enemy_Screen_Size>"
            "<HardPoint_Target_Reticle_Friendly_Screen_Size>" + std::to_string(friendly) + "</HardPoint_Target_Reticle_Friendly_Screen_Size>"
            "</GameConstants>");
        auto mounted = vfs::Vfs::mount(mounts);
        expect(static_cast<bool>(mounted), "reticle fixture mounts");
        if (!mounted) continue;
        const auto sizes = ui::hardpoint_reticle_sizes(mounted.value());
        expect(sizes && close_to(sizes->enemy, enemy) && close_to(sizes->friendly, friendly), "WU-31: independent authored shares load");
        if (!sizes) continue;
        const auto ongoing = ui::hardpoint_reticle_rect({512.5F, 384.5F}, {1024, 768}, sizes->enemy);
        const auto first = ui::hardpoint_reticle_rect({512.5F, 384.5F}, {1024, 768}, sizes->friendly);
        expect(close_to(ongoing.width, enemy * 768.0F * 16.0F / 9.0F) && close_to(first.width, friendly * 768.0F * 16.0F / 9.0F),
            "WU-31: XML perturbation changes enemy service and friendly appearance sizes");
    }
    for (const auto raw : {"", "NaN", "-1", "0.03 trailing"}) {
        test::ui::write_text(tree.root / "XML/GameConstants.xml", "<GameConstants>"
            "<HardPoint_Target_Reticle_Enemy_Screen_Size>" + std::string(raw) + "</HardPoint_Target_Reticle_Enemy_Screen_Size>"
            "<HardPoint_Target_Reticle_Friendly_Screen_Size>0.03</HardPoint_Target_Reticle_Friendly_Screen_Size></GameConstants>");
        auto mounted = vfs::Vfs::mount(mounts);
        expect(mounted && !ui::hardpoint_reticle_sizes(mounted.value()), "invalid reticle constants have no unsourced fallback");
    }
}

} // namespace

void bracket_garrison_flag() {
    expect(ui::bracket_garrison_flag_shown(true, true), "WU-39a: a marked ally shows the flag");
    expect(!ui::bracket_garrison_flag_shown(true, false), "WU-39a: an enemy never shows it");
    expect(!ui::bracket_garrison_flag_shown(false, true), "WU-39a: an unmarked ally shows none");
}

int main() {
    const auto small_area = ui::area_preview_side(120.0F, 1.2F);
    const auto large_area = ui::area_preview_side(345.0F, 1.2F);
    expect(small_area && close_to(*small_area, 288.0F) && large_area && close_to(*large_area, 828.0F),
        "target preview follows the authored radius and faction scale");
    expect(!ui::area_preview_side(0.0F, 1.2F) && !ui::area_preview_side(120.0F, 0.0F),
        "nonpositive target preview inputs do not draw");
    ui::SquadronIconAnchor arrival_anchor{{-3300.0F, 20.0F, -90.0F}, 12.0F, false};
    const std::array<float, 3> landing{300.0F, 20.0F, -90.0F};
    for (const float flight_x : {-3300.0F, -2000.5F, -100.25F, 300.0F}) {
        expect(ui::place_squadron_arrival_icon(arrival_anchor, landing, {flight_x, 20.0F, -90.0F}),
               "WU-49: arrival owns the icon despite zero ordinary craft velocity");
        expect(arrival_anchor.position == landing && arrival_anchor.speed == 0.0F,
               "WU-49: the icon waits at the destination while the craft approach");
    }
    const std::array<float, 3> formation{301.25F, 24.5F, -90.0F};
    expect(ui::place_squadron_arrival_icon(arrival_anchor, std::nullopt, formation)
               && arrival_anchor.position == formation && arrival_anchor.speed == 0.0F,
           "WU-49: landing hands off at the presented formation without residual slide");
    expect(!ui::place_squadron_arrival_icon(arrival_anchor, std::nullopt, {400.0F, 24.5F, -90.0F})
               && arrival_anchor.position == formation,
           "WU-49: subsequent movement belongs to ordinary smoothing");
    expect(ui::hero_world_identity(true, false), "WU-47: a named space hero needs no explicit head tag");
    {
        // WU-21a (#9033): which surfaces multiply the unit icon image by the owner colour.
        const ui::Rgb owner{40, 90, 220};
        const ui::Rgb white{255, 255, 255};
        const int retail = ui::GameplaySettings{}.unit_icon_colours;
        expect(retail == 0, "WU-21a: the default is the retail look (icon tinted)");
        expect(ui::unit_icon_modulate(ui::UnitIconSurface::battle_world, retail, owner) == owner,
               "WU-21a: the battle world icon (ships, squadrons, space heroes) is multiplied by the owner colour");
        expect(ui::unit_icon_modulate(ui::UnitIconSurface::hero_tray, retail, owner) == white,
               "WU-21a: the hero tray icon keeps its own colours");
        expect(ui::unit_icon_modulate(ui::UnitIconSurface::land_tray, retail, owner) == white,
               "WU-21a: the land tray icon keeps its own colours");
        for (const auto surface : {ui::UnitIconSurface::battle_world, ui::UnitIconSurface::hero_tray,
                                   ui::UnitIconSurface::land_tray}) {
            expect(ui::unit_icon_modulate(surface, 1, owner) == white,
                   "WU-21a: frame colour only leaves every icon image unmodulated");
        }
        expect(ui::unit_icon_frame_modulate(false, owner) == owner && ui::unit_icon_frame_modulate(true, owner) == white,
               "WU-21: the frame keeps the owner colour (either option); the select frame is untinted");
    }
    expect(ui::hero_world_identity(false, true), "WU-47: an explicit head admits an unnamed hero");
    expect(!ui::hero_world_identity(false, false), "WU-47: ordinary ships and generic identity alone get no head");
    squadron_pick_order();
    land_selection_bars();
    owner_names();
    battle_side_rows();
    controller_owner_names();
    waypoints();
    ability_overlays();
    bracket_garrison_flag();
    group_numbers();
    circles();
    land_circles();
    ground_overlay_sheets();
    bars();
    authored_world_ui();
    candidates();
    hover_highlight();
    dogfight_grid();
    stable_icon_grid();
    reticles();
    land_reticles();
    reticle_size();
    reticle_xml();
    reticle_art_xml();
    reticle_anchor();
    if (test::ui::failures() != 0) {
        std::cerr << test::ui::failures() << " world UI contract(s) failed\n";
        return 1;
    }
    std::cout << "world UI contracts passed\n";
    return 0;
}
