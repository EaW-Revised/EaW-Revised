// The replacing galactic build tray (docs/ui/galactic-build-tray.md, GBT-15 to GBT-18): the two collapsed rows, the width
// that follows them, the slot grid, the controls that ride on the tray and the cuts of the bar's art. The per-mod
// cases use the group sizes and header widths measured at 1920x1080 for the approved layout; no game data is read.

#include "eawr/presentation/ui/build_tray_body.hpp"
#include "eawr/presentation/ui/build_tray_queue.hpp"
#include "eawr/presentation/ui/shell_art_edit.hpp"
#include "ui_test_support.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace tray = eawr::presentation::ui::build_tray;
namespace ui = eawr::presentation::ui;
using eawr::test::ui::expect;

void check(const bool condition, const std::string& message) { expect(condition, message.c_str()); }

bool near(const float a, const float b, const float within = 0.001F) { return std::fabs(a - b) <= within; }

// (choices, header width) per group, the buildings group last.
using Sizes = std::vector<std::pair<std::size_t, float>>;

std::vector<tray::Group> groups_of(const Sizes& sizes) {
    std::vector<tray::Group> groups;
    std::size_t next{};
    for (std::size_t index = 0; index < sizes.size(); ++index) {
        tray::Group group;
        group.kind = index + 1 == sizes.size() ? tray::GroupKind::buildings : tray::GroupKind::category;
        group.name = std::to_string(index);
        group.min_width = sizes[index].second;
        for (std::size_t choice = 0; choice < sizes[index].first; ++choice) group.choices.push_back(next++);
        groups.push_back(std::move(group));
    }
    return groups;
}

// The spacing the approved pictures were drawn with, in pixels.
tray::Metrics measured(const float tile, const float header, const float width) {
    tray::Metrics metrics;
    metrics.entry_width = metrics.entry_height = tile;
    metrics.header_height = header;
    metrics.entry_gap = metrics.row_gap = 4.0F;
    metrics.group_gap = 14.0F;
    metrics.padding = 6.0F;
    metrics.panel_width = width;
    metrics.header_lift = 0.25F * header;
    metrics.category_gap = tray::replace_header_gap_share * header;
    return metrics;
}

std::size_t shown_of(const tray::Collapsed& collapsed) {
    std::size_t shown{};
    for (const auto& row : collapsed.packed.rows)
        for (const auto& run : row.runs) shown += run.count;
    return shown;
}

struct Mod final {
    std::string name;
    float tile, header, normal, full;
    Sizes groups;
    std::size_t shown, total;
    float width, height;
    std::size_t expanded_rows;
};

void test_the_measured_mods() {
    const std::vector<Mod> mods{
        {"stock empire", 59, 18, 990, 990,
            {{2, 121}, {1, 59}, {4, 245}, {1, 102}, {1, 59}, {3, 183}, {1, 71}, {1, 62}, {1, 90}, {10, 616}}, 23, 25, 990, 177, 3},
        {"stock rebel", 59, 18, 990, 990, {{2, 121}, {1, 66}, {3, 183}, {2, 121}, {1, 95}, {1, 99}, {1, 70}}, 11, 11, 990, 177, 2},
        {"stock underworld", 59, 18, 990, 990, {{2, 121}, {1, 59}, {1, 71}, {3, 183}, {1, 102}, {1, 90}, {4, 245}}, 13, 13, 990, 177, 2},
        {"remake", 50, 12, 990, 1470, {{27, 785}, {15, 785}, {12, 155}, {22, 785}, {10, 522}}, 37, 86, 1470, 144, 5},
        {"aotcw", 47, 16, 1115, 1115,
            {{18, 898}, {8, 149}, {5, 248}, {6, 298}, {3, 154}, {18, 898}, {17, 143}, {5, 248}, {3, 153}, {10, 498}}, 28, 93,
            1115, 148, 6},
        {"aotr", 47, 16, 1115, 1115,
            {{11, 548}, {4, 197}, {1, 82}, {5, 248}, {6, 298}, {10, 498}, {11, 548}, {7, 348}, {26, 898}}, 37, 81, 1115, 148, 5},
        {"thrawn's revenge", 43, 18, 960, 960, {{3, 134}, {3, 134}, {1, 133}, {1, 115}, {1, 84}, {9, 407}}, 18, 18, 960, 145, 2},
        {"alliance at war", 50, 18, 990, 1434,
            {{5, 262}, {1, 50}, {6, 315}, {4, 209}, {6, 315}, {4, 209}, {1, 81}, {2, 129}, {1, 143}}, 23, 30, 1434, 159, 3},
    };
    for (const auto& mod : mods) {
        const auto groups = groups_of(mod.groups);
        auto metrics = measured(mod.tile, mod.header, mod.full);
        const float width = tray::content_width(groups, metrics, mod.normal, mod.full);
        check(near(width, mod.width), mod.name + ": the tray's width");
        metrics.panel_width = width;
        const auto collapsed = tray::pack_collapsed(groups, metrics);
        check(shown_of(collapsed) == mod.shown && collapsed.hidden == mod.total - mod.shown,
            mod.name + ": the choices the two rows show and how many they leave out");
        check(collapsed.packed.rows.size() == 2, mod.name + ": collapsed is two rows");
        check(near(collapsed.packed.height, mod.height, 1.0F), mod.name + ": the collapsed height");
        check(std::all_of(collapsed.packed.rows.begin(), collapsed.packed.rows.end(), tray::has_header),
            mod.name + ": both rows carry headings");
        tray::PackOptions options;
        const auto expanded = tray::pack(groups, metrics, options);
        check(!expanded.misc_mode && expanded.omitted == 0 && expanded.rows.size() == mod.expanded_rows,
            mod.name + ": expanded at the same width shows every choice");
    }
}

// A small planet of a mod whose bar runs to the screen edge: the normal width, not the bar's.
void test_the_width_follows_the_content() {
    const auto few = groups_of({{4, 245}, {3, 183}, {2, 121}, {5, 307}});
    auto metrics = measured(50, 12, 0);
    expect(near(tray::content_width(few, metrics, 990, 1470), 990), "two rows hold everything at the normal width");
    // One building more than the normal width holds on its row: just wide enough, not the full bar.
    const auto buildings = groups_of({{2, 121}, {19, 100}});
    const float width = tray::content_width(buildings, metrics, 990, 1470);
    expect(width > 990 && width < 1470, "the tray widens only as far as the rows need");
    metrics.panel_width = width;
    expect(tray::pack_collapsed(buildings, metrics).hidden == 0, "everything shows at that width");
    metrics.panel_width = width - 1;
    expect(tray::pack_collapsed(buildings, metrics).hidden != 0, "one pixel less would not do");
    expect(near(tray::content_width(few, metrics, 1115, 960), 960), "never wider than the mod's bar");
}

void test_the_two_rows() {
    auto metrics = measured(40, 10, 6 * 2 + 5 * 40 + 4 * 4); // five entries per line
    const auto groups = groups_of({{4, 20}, {3, 20}, {5, 20}});
    const auto collapsed = tray::pack_collapsed(groups, metrics);
    // Row one: the first unit group (4); the second does not fit beside it. Row two: the buildings, to the last place:
    // nothing takes a place to count the three left out (legacy #10293).
    expect(shown_of(collapsed) == 9 && collapsed.hidden == 3, "the two rows are filled to their ends");
    // Only one kind of choice: both rows are its own.
    auto only_units = groups_of({{5, 20}, {5, 20}, {1, 20}});
    only_units.back().kind = tray::GroupKind::category;
    const auto units = tray::pack_collapsed(only_units, metrics);
    expect(units.packed.rows.size() == 2 && units.packed.unit_rows == 2 && units.hidden == 1,
        "without buildings the units take both rows");
    const auto buildings_only = tray::pack_collapsed(groups_of({{8, 20}}), metrics);
    expect(buildings_only.packed.rows.size() == 2 && buildings_only.packed.building_rows == 2 && buildings_only.hidden == 0,
        "without units the buildings take both rows");
    expect(tray::pack_collapsed({}, metrics).packed.rows.empty(), "no choices, no rows");
}

// GBT-27 (legacy #10577): the empty tray keeps the normal width whatever the bar's, and the height of two headed rows.
void test_the_empty_tray() {
    const auto metrics = measured(50, 12, 990);
    expect(near(tray::content_width({}, metrics, 990, 1470), 990), "no choices: the normal width");
    const auto two = tray::pack_collapsed(groups_of({{3, 20}, {3, 20}}), metrics);
    expect(two.packed.rows.size() == 2 && near(tray::empty_collapsed_height(metrics), two.packed.height),
        "as tall as a unit row and a buildings row");
}

void test_the_width_beside_the_card() {
    // A bar drawn out past the card's middle ends before the card; the tray never gains width from the card.
    expect(near(tray::width_beside_card(440, 1470, 1276, 1607, 6), 830), "drawn out: beside the card");
    expect(near(tray::width_beside_card(440, 700, 1276, 1100, 6), 700), "never wider than the bar");
    // The stock bar ends inside the card, before its middle: its own width stays.
    expect(near(tray::width_beside_card(432, 984, 1290, 1475, 6), 984), "a bar ending under the card's first half stays");
    expect(near(tray::width_beside_card(1300, 600, 1276, 1500, 6), 600), "a card at or before the tray changes nothing");
}

// (choices, header width, class label) per group of one tray, in the mod's order; choices are numbered on from `next`.
tray::Group narrow_group(const std::string& category, const std::string& label, const std::size_t first,
    const std::size_t count) {
    tray::Group group;
    group.name = category;
    group.label = label;
    group.min_width = 10.0F * static_cast<float>(label.empty() ? category.size() : label.size());
    for (std::size_t index = 0; index < count; ++index) group.choices.push_back(first + index);
    return group;
}

std::vector<std::string> headers_of(const std::vector<tray::Group>& groups) {
    std::vector<std::string> headers;
    for (const auto& group : groups) headers.push_back(group.label.empty() ? group.name : group.label);
    return headers;
}

// legacy #10296, a Remake planet's frigates and capital ships: the narrow groups there is room for leave their broad one.
void test_narrow_headings_break_out_while_there_is_room() {
    const std::vector<tray::Group> broad{narrow_group("Frigates", "", 0, 14), narrow_group("Capital ships", "", 14, 14)};
    const std::vector<tray::Group> fine{narrow_group("Frigates", "Frigate", 0, 3),
        narrow_group("Frigates", "Support Carrier", 3, 6), narrow_group("Frigates", "Light Frigate", 9, 2),
        narrow_group("Frigates", "", 11, 3), narrow_group("Capital ships", "Capital Ship", 14, 9),
        narrow_group("Capital ships", "Battlecruiser", 23, 3), narrow_group("Capital ships", "Heavy Cruiser", 26, 2)};
    auto metrics = measured(40, 10, 6 * 2 + 16 * 44 - 4); // sixteen entries per line
    tray::PackOptions options;
    const auto expanded = [&](const std::size_t rows) {
        auto budget = options;
        budget.max_rows = rows;
        return tray::break_out_expanded(broad, fine, metrics, metrics, budget, 10000.0F);
    };
    expect(tray::headers_read_alike("Capital Ship", "Capital ships") && tray::headers_read_alike("Fighter", "Fighters")
            && !tray::headers_read_alike("Heavy Frigate", "Frigates") && !tray::headers_read_alike("Battlecruiser", "Capital ships"),
        "a class that only repeats its category's header is told apart");
    // No row to spare: only what still packs into the two broad rows breaks out.
    tray::PackOptions two = options;
    two.max_rows = 2;
    const auto tight = tray::pack(expanded(2), metrics, two);
    expect(!tight.misc_mode && tight.omitted == 0 && tight.rows.size() == 2, "no row to spare keeps two rows");
    // Half the width and no spare row: the broad headings stay whole.
    auto narrow = metrics;
    narrow.panel_width = 6 * 2 + 14 * 44 - 4; // fourteen per line: each broad group fills its row
    expect(headers_of(tray::break_out_expanded(broad, fine, narrow, narrow, two, 10000.0F))
            == std::vector<std::string>{"Frigates", "Capital ships"}, "no room, no break out");
    // A third row: the largest narrow groups first, the ties in the mod's order, the rest broad.
    const auto some = expanded(3);
    tray::PackOptions three = options;
    three.max_rows = 3;
    const auto packed = tray::pack(some, metrics, three);
    expect(!packed.misc_mode && packed.omitted == 0 && packed.rows.size() <= 3, "what broke out fits three rows");
    const auto headers = headers_of(some);
    expect(std::find(headers.begin(), headers.end(), "Capital Ship") != headers.end(), "the largest narrow group is out");
    expect(std::find(headers.begin(), headers.end(), "Support Carrier") != headers.end(), "and the next largest");
    // Room for everything: every narrow group, each before what is left of its broad one.
    const auto all = expanded(10);
    expect(headers_of(all) == std::vector<std::string>{"Frigate", "Support Carrier", "Light Frigate", "Frigates",
               "Capital Ship", "Battlecruiser", "Heavy Cruiser"}, "with room, the narrow headings and the rest");
    std::size_t shown{};
    for (const auto& group : some) shown += group.choices.size();
    expect(shown == 28, "no choice is lost or doubled");
    expect(headers_of(expanded(3)) == headers, "the same list gives the same headings");
    // Collapsed: nothing breaks out at the cost of a choice in the two rows.
    const auto collapsed = tray::break_out_collapsed(broad, fine, metrics);
    expect(tray::pack_collapsed(collapsed, metrics).hidden <= tray::pack_collapsed(broad, metrics).hidden,
        "the two rows show as many as with the broad headings");
    auto wide = metrics;
    wide.panel_width = 4000.0F;
    expect(headers_of(tray::break_out_collapsed(broad, fine, wide)).size() == 7, "a wide bar has every narrow heading");
}

std::size_t entries_of(const std::vector<tray::Group>& groups) {
    std::size_t total{};
    for (const auto& group : groups) total += group.choices.size();
    return total;
}

// legacy #10296, the owner's rule for Other (expanded tray): the fine headings first, then each broad heading with what is
// left of it, and only what fits as neither goes to Other. Sixteen entries per line, no buildings group.
void test_other_keeps_the_fine_headings_first() {
    auto metrics = measured(40, 10, 6 * 2 + 16 * 44 - 4);
    const auto arranged = [&](const std::vector<tray::Group>& broad, const std::vector<tray::Group>& fine,
                              const std::size_t rows) {
        tray::PackOptions options;
        options.max_rows = rows;
        const auto groups = tray::break_out_expanded(broad, fine, metrics, metrics, options, 10000.0F);
        return std::pair{groups, tray::fit_to_height(groups, metrics, metrics, options, 10000.0F)};
    };
    const auto other_of = [&](const std::vector<tray::Group>& broad, const std::size_t rows) {
        tray::PackOptions options;
        options.max_rows = rows;
        return tray::other_entries(tray::fit_to_height(broad, metrics, metrics, options, 10000.0F).packed);
    };

    // Two broad groups of twenty need four rows; there are three. Nothing fits under a broad heading: all forty were in Other.
    const std::vector<tray::Group> broad{narrow_group("Frigates", "", 0, 20), narrow_group("Capital ships", "", 20, 20)};
    const std::vector<tray::Group> fine{narrow_group("Frigates", "Frigate", 0, 12),
        narrow_group("Frigates", "Support Carrier", 12, 6), narrow_group("Frigates", "", 18, 2),
        narrow_group("Capital ships", "Capital Ship", 20, 10), narrow_group("Capital ships", "Battlecruiser", 30, 6),
        narrow_group("Capital ships", "", 36, 4)};
    expect(other_of(broad, 3) == 40, "with the broad headings the three rows put every choice in Other");
    const auto [groups, fit] = arranged(broad, fine, 3);
    expect(!fit.packed.misc_mode && tray::other_entries(fit.packed) == 0 && fit.packed.omitted == 0 && fit.packed.rows.size() == 3,
        "a fine group that lets the rest share its rows takes all forty out of Other");
    expect(headers_of(fit.packed.groups) == std::vector<std::string>{"Frigate", "Frigates", "Battlecruiser", "Capital ships"},
        "the fine headings, each before what is left of its broad one");
    expect(entries_of(fit.packed.groups) == 40, "no choice is lost or doubled");
    expect(headers_of(arranged(broad, fine, 3).first) == headers_of(groups), "the same list gives the same headings");

    // A broad group too wide for any row left (seventeen entries) was all in Other, with every other group but two rows' worth.
    // Its fine groups take the room beside the big group's last line, so they keep their headings, then the big group is
    // kept as well; the rest of the seventeen and the small group stay in Other.
    const std::vector<tray::Group> mid_broad{narrow_group("Kept", "", 0, 8), narrow_group("Big", "", 8, 20),
        narrow_group("Mid", "", 28, 17)};
    const std::vector<tray::Group> mid_fine{narrow_group("Kept", "", 0, 8), narrow_group("Big", "", 8, 20),
        narrow_group("Mid", "Alpha", 28, 6), narrow_group("Mid", "Beta", 34, 5), narrow_group("Mid", "Gamma", 39, 4),
        narrow_group("Mid", "", 43, 2)};
    const auto [mid_groups, mid_fit] = arranged(mid_broad, mid_fine, 3);
    expect(other_of(mid_broad, 3) == 45, "with the broad headings all 45 are in Other");
    expect(tray::other_entries(mid_fit.packed) == 14 && mid_fit.packed.omitted == 0 && mid_fit.packed.rows.size() == 3,
        "the two fine groups and the big group leave Other: 14 left");
    const auto mid_headers = headers_of(mid_fit.packed.groups);
    expect(mid_headers.size() == 4 && mid_headers[0] == "Big" && mid_headers[1] == "Alpha" && mid_headers[2] == "Beta"
            && mid_fit.packed.groups.back().kind == tray::GroupKind::misc,
        "the big group, the two fine headings and Other; a third fine group would put more in Other, so it stays out");
    expect(entries_of(mid_fit.packed.groups) == 45, "no choice is lost or doubled in the second case");

    // The fine group of a larger broad group wins over a broad group of the same size (ties by the mod's order).
    const std::vector<tray::Group> tie_broad{narrow_group("Frigates", "", 0, 20), narrow_group("Ties", "", 20, 12),
        narrow_group("More ties", "", 32, 12)};
    const std::vector<tray::Group> tie_fine{narrow_group("Frigates", "Frigate", 0, 12), narrow_group("Frigates", "", 12, 8),
        narrow_group("Ties", "", 20, 12), narrow_group("More ties", "", 32, 12)};
    const auto [tie_groups, tie_fit] = arranged(tie_broad, tie_fine, 3);
    expect(other_of(tie_broad, 3) == 32 && tray::other_entries(tie_fit.packed) == 32 && !tie_fit.packed.groups.empty()
            && tie_fit.packed.groups.front().label == "Frigate",
        "fine first: the fine group takes the row of a broad group of the same size");
    expect(entries_of(tie_fit.packed.groups) == 44, "no choice is lost or doubled with ties");
}

// One group of a captured tray: the category, its class label, the choices from `first`, the header's measured width.
tray::Group captured(const tray::GroupKind kind, const std::string& name, const std::string& label, const std::size_t first,
    const std::size_t count, const float header_width) {
    auto group = narrow_group(name, label, first, count);
    group.kind = kind;
    group.min_width = header_width;
    return group;
}

// legacy #10296 with the groups the viewer built on the rig (2026-12-11, 1920x1080) for Remake's Kuat planet, expanded tray 830
// wide with seven rows: the choices of the narrow groups run on in the mod's order, so the three that the narrow frigate groups
// take beyond the broad frigate group's 27 come from the capital group, as in the game.
void test_other_with_the_measured_mods() {
    constexpr auto category = tray::GroupKind::category;
    const std::vector<tray::Group> broad{captured(category, "Fighter", "", 0, 7, 63), captured(category, "Bomber", "", 7, 3, 63),
        captured(category, "Gunship", "", 10, 3, 56), captured(category, "Corvette", "", 13, 3, 76),
        captured(category, "Frigate", "", 16, 27, 63), captured(category, "Capital", "", 43, 24, 95),
        captured(category, "Super", "", 67, 1, 143), captured(category, "NonCombatHero", "", 68, 1, 144),
        captured(category, "Hero", "", 69, 3, 52), captured(tray::GroupKind::misc, "Misc", "", 72, 4, 44),
        captured(tray::GroupKind::buildings, "Buildings", "", 76, 10, 68)};
    struct Narrow final { const char* name; const char* label; std::size_t count; float width; };
    const std::vector<Narrow> classes{{"Fighter", "Elite Multi-Role Fighter", 1, 186}, {"Fighter", "Multi-Role Fighter", 2, 143},
        {"Fighter", "", 2, 56}, {"Fighter", "Stealth Fighter", 1, 120}, {"Fighter", "Heavy Fighter", 1, 105},
        {"Bomber", "Heavy Bomber", 1, 105}, {"Bomber", "", 2, 56}, {"Gunship", "ISB Supervisor", 1, 109}, {"Gunship", "", 2, 56},
        {"Corvette", "Heavy Corvette", 2, 119}, {"Corvette", "Escort Corvette", 1, 125}, {"Frigate", "", 3, 56},
        {"Frigate", "Fleet Commander", 7, 132}, {"Frigate", "Heavy Anti-Starfighter Frigate", 1, 236},
        {"Frigate", "Interdiction Frigate", 1, 152}, {"Frigate", "Heavy Frigate", 2, 105}, {"Frigate", "Light Frigate", 2, 99},
        {"Frigate", "Strike Frigate", 1, 108}, {"Frigate", "Support Frigate", 3, 121}, {"Frigate", "Strike Carrier", 2, 109},
        {"Frigate", "Support Carrier", 6, 122}, {"Frigate", "Siege Platform", 1, 115}, {"Frigate", "Missile Platform", 1, 126},
        {"Capital", "", 9, 89}, {"Capital", "Battlecruiser", 3, 105}, {"Capital", "Heavy Cruiser", 2, 104},
        {"Capital", "Battle-Carrier", 1, 112}, {"Capital", "Carrier/Destroyer", 2, 140}, {"Capital", "Heavy Battleship", 1, 128},
        {"Capital", "Star Dreadnought", 2, 138}, {"Capital", "", 1, 95}, {"Super", "", 1, 143}, {"NonCombatHero", "", 1, 144},
        {"Hero", "", 3, 52}};
    std::vector<tray::Group> fine;
    std::size_t next{};
    for (const auto& item : classes) {
        fine.push_back(captured(category, item.name, item.label, next, item.count, item.width));
        next += item.count;
    }
    fine.push_back(captured(tray::GroupKind::misc, "Misc", "", 72, 4, 44));
    fine.push_back(captured(tray::GroupKind::buildings, "Buildings", "", 76, 10, 68));
    check(next == 72 && entries_of(broad) == 86, "the captured groups hold 86 choices");

    tray::Metrics metrics;
    metrics.entry_width = 49.735039F;
    metrics.entry_height = 49.735062F;
    metrics.header_height = 12.0F;
    metrics.entry_gap = 2.786277F;
    metrics.group_gap = 16.717661F;
    metrics.row_gap = 5.572554F;
    metrics.padding = 8.35883F;
    metrics.panel_width = 830.057F;
    metrics.header_lift = 3.0F;
    metrics.category_gap = 9.0F;
    tray::PackOptions options;
    options.max_rows = 7;
    options.misc_min_width = 44.0F;
    const auto before = tray::other_entries(tray::fit_to_height(broad, metrics, metrics, options, 10000.0F).packed);
    const auto groups = tray::break_out_expanded(broad, fine, metrics, metrics, options, 10000.0F);
    const auto fit = tray::fit_to_height(groups, metrics, metrics, options, 10000.0F);
    check(before == 22, "remake: with the broad headings 22 are in Other (" + std::to_string(before) + ")");
    check(tray::other_entries(fit.packed) == 9 && fit.packed.omitted == 0 && fit.packed.rows.size() <= 7,
        "remake: nine in Other once the craft and the capital ships keep their headings (" + std::to_string(tray::other_entries(fit.packed))
            + ")");
    check(entries_of(fit.packed.groups) == 86, "remake: no choice is lost or doubled");
    check(headers_of(tray::fit_to_height(tray::break_out_expanded(broad, fine, metrics, metrics, options, 10000.0F), metrics,
                         metrics, options, 10000.0F).packed.groups) == headers_of(fit.packed.groups),
        "remake: the same list gives the same headings");

    // AOTCW's Coruscant (10 groups, 93 choices, nothing in Other with seven rows): the rule changes nothing there.
    const std::vector<std::pair<std::size_t, float>> sizes{{23, 92}, {3, 148}, {5, 88}, {6, 118}, {3, 153}, {33, 133}, {2, 143},
        {5, 208}, {3, 152}, {10, 100}};
    const auto aotcw = groups_of(sizes);
    auto aotcw_fine = aotcw;
    aotcw_fine[0].label = "Infantry Commander";
    aotcw_fine[5].label = "Jedi Master";
    tray::Metrics aotcw_metrics;
    aotcw_metrics.entry_width = aotcw_metrics.entry_height = 47.25F;
    aotcw_metrics.header_height = 16.0F;
    aotcw_metrics.entry_gap = 2.8125F;
    aotcw_metrics.group_gap = 16.875F;
    aotcw_metrics.row_gap = 5.625F;
    aotcw_metrics.padding = 8.4375F;
    aotcw_metrics.panel_width = 1114.92F;
    aotcw_metrics.header_lift = 4.0F;
    aotcw_metrics.category_gap = 12.0F;
    const auto aotcw_before = tray::other_entries(tray::fit_to_height(aotcw, aotcw_metrics, aotcw_metrics, options, 10000.0F).packed);
    const auto aotcw_groups = tray::break_out_expanded(aotcw, aotcw_fine, aotcw_metrics, aotcw_metrics, options, 10000.0F);
    const auto aotcw_fit = tray::fit_to_height(aotcw_groups, aotcw_metrics, aotcw_metrics, options, 10000.0F);
    check(aotcw_before == 0 && tray::other_entries(aotcw_fit.packed) == 0 && aotcw_fit.packed.rows.size() <= 7,
        "aotcw: nothing in Other before or after");
    check(entries_of(aotcw_fit.packed.groups) == 93, "aotcw: no choice is lost or doubled");
}

void test_the_slot_grid() {
    const std::vector<tray::Box> slots{{400, 900, 70, 70}, {472, 972, 70, 70}, {250, 920, 36, 36}, {1300, 900, 72, 70}};
    const auto grid = tray::slot_grid(slots, 70, 70);
    expect(grid && near(grid->x, 400) && near(grid->right(), 1372) && near(grid->bottom(), 1042),
        "small slots beside the grid do not move the tray");
    expect(!tray::slot_grid({}, 70, 70), "no slots, no grid");
}

void test_riding_controls() {
    const tray::Box grid{360, 920, 1100, 140};
    // A status row just above the bar, a filter block above it, a control left of the tray and one in the bar.
    const std::vector<tray::Box> candidates{
        {380, 880, 140, 28}, {900, 880, 400, 28}, {790, 800, 220, 76}, {200, 800, 60, 60}, {600, 960, 40, 40}};
    const tray::Box covered{360, 830, 1100, 230}; // the tray and its queue
    const auto plan = tray::plan_riding(candidates, grid, covered, 4);
    expect(plan.members == std::vector<std::size_t>({0, 1, 2}), "the controls above the bar inside the tray's width ride");
    expect(near(plan.dy, 830 - 908), "the lowest of them ends on the tray's top edge");
    expect(plan.art.size() == 2, "one band of art per row of controls");
    if (plan.art.size() == 2) {
        expect(near(plan.art[0].x, 786) && near(plan.art[0].width, 228) && near(plan.art[0].y, 796),
            "a narrow band keeps its own width");
        expect(near(plan.art[1].x, 360) && near(plan.art[1].width, 1100), "a status row takes the tray's width");
    }
    // A closed tray low enough to reach nothing moves nothing.
    const auto none = tray::plan_riding(candidates, grid, {360, 915, 1100, 145}, 4);
    expect(none.members.empty() && near(none.dy, 0), "nothing covered, nothing moves");
    // Only the status row is covered, and only just: the block above stays where it is.
    const auto chained = tray::plan_riding(candidates, grid, {360, 906, 1100, 154}, 4);
    expect(chained.members == std::vector<std::size_t>({0, 1}), "a block the move does not reach stays");
    const std::vector<tray::Box> stacked{{800, 880, 200, 28}, {800, 840, 200, 28}};
    const auto both = tray::plan_riding(stacked, grid, {360, 885, 1100, 175}, 0);
    expect(both.members == std::vector<std::size_t>({0, 1}), "a control the moved group would reach joins it");
    const auto capped = tray::plan_riding(candidates, grid, {360, 40, 1100, 1020}, 4, 0);
    expect(near(capped.dy, -800), "the group never leaves the view");
}

void test_riding_takes_the_arts_ends() {
    // A row of buttons on a plate with rounded ends, over the bar body's rim that runs on in the lower rows.
    const tray::Box grid{360, 900, 800, 160};
    const std::vector<tray::Box> row{{500, 840, 100, 50}, {620, 840, 100, 50}};
    const tray::Box covered{360, 880, 800, 180};
    struct Plate final : tray::BarPicture {
        float left, right;
        Plate(const float from, const float to) : left(from), right(to) {}
        bool solid(const float x, const float y) const override { return y >= 868.0F || (y >= 836.0F && x >= left && x < right); }
    };
    const Plate rounded(482, 741), inside(520, 700), endless(0, 2000);
    const auto ends = tray::plan_riding(row, grid, covered, 4, 0, &rounded);
    expect(ends.art.size() == 1 && near(ends.art[0].x, 482) && near(ends.art[0].width, 259),
        "the plate's ends ride with the row, the rim below them does not widen it");
    const auto bare = tray::plan_riding(row, grid, covered, 4, 0, &inside);
    expect(bare.art.size() == 1 && near(bare.art[0].x, 496) && near(bare.art[0].width, 228),
        "art inside the margin changes nothing");
    const auto long_plate = tray::plan_riding(row, grid, covered, 4, 0, &endless);
    expect(long_plate.art.size() == 1 && near(long_plate.art[0].x, 496) && near(long_plate.art[0].width, 228),
        "a plate that goes on past a band's height is not an end");
}

void test_the_row_between_the_queues() {
    // 1920x1080, scale 1.40625. A mod's five filter buttons between its space queue and its ground queue.
    const float ui = 1.40625F, margin = 4 * ui, least = tray::least_queue_pitch * ui;
    const tray::Box grid{490.1F, 918.2F, 959.6F, 114.9F};
    const std::vector<tray::Box> filters{{802.7F, 833.8F, 50.5F, 54.1F}, {875.6F, 833.3F, 50.2F, 53.5F},
        {945.3F, 835.2F, 51.4F, 53.8F}, {1016.9F, 833.8F, 53.2F, 56.9F}, {1088.2F, 831.6F, 51.2F, 56.9F}};
    const std::vector<tray::Box> space{{488, 804, 76, 76}, {660, 826, 75, 75}}, ground{{1197, 802, 76, 76}, {1378, 828, 76, 76}};
    const auto found = tray::row_between_queues(filters, grid, space, ground, margin, least);
    expect(found.has_value(), "the row stands between the bar's own queues");
    if (!found) return;
    const float middle = grid.x + grid.width * 0.5F;
    expect(middle - found->gap * 0.5F <= 802.7F - margin + 0.01F && middle + found->gap * 0.5F >= 1139.4F + margin - 0.01F,
        "the strip's halves leave the row and its margin free");
    const auto strip = tray::queue_strip_row(grid.x, grid.right(), found->gap, 4 * ui, 3.5F * ui, 59);
    expect(strip && strip->lane[0].second <= 802.7F && strip->lane[1].first >= 1139.4F, "seven places fit at each side");
    struct Plate final : tray::BarPicture {
        bool solid(const float x, const float) const override { return x >= 785.0F && x < 1162.0F; }
    };
    const Plate plate;
    const auto plated = tray::row_between_queues(filters, grid, space, ground, margin, least, &plate);
    expect(plated && middle - plated->gap * 0.5F <= 785.5F && middle + plated->gap * 0.5F >= 1161.5F,
        "and the ends of the plate the row stands on");
    // Nothing pushes it: the slot box with its handle (which may reach into the margin) ends below the row.
    const float handle_top = grid.y - (20 * ui - margin);
    expect(tray::plan_riding(filters, grid, {grid.x, handle_top, grid.width, grid.bottom() - handle_top}, margin).members.empty(),
        "the row stays in the bar's frame");

    // A mod with a filter block between the queues, but a status row under them across the bar: nothing is between.
    auto status = filters;
    status.push_back({460, 883, 139, 31});
    expect(!tray::row_between_queues(status, grid, space, ground, margin, least), "a row under a queue is not between them");
    const std::vector<tray::Box> tabs{{495, 825, 54, 56}, {549, 825, 54, 56}};
    expect(!tray::row_between_queues(tabs, grid, {space.begin() + 1, 1}, ground, margin, least), "tabs outside the queues are not");
    expect(!tray::row_between_queues({}, grid, space, ground, margin, least), "a bar with no such controls");
    expect(!tray::row_between_queues(filters, grid, {}, ground, margin, least), "a bar with one queue");
    expect(!tray::row_between_queues(filters, grid, space, ground, margin, 60 * ui), "no room beside the row for the strip");
    // What stands higher than the queues is not in their row.
    auto above = filters;
    above.push_back({500, 700, 60, 60});
    expect(tray::row_between_queues(above, grid, space, ground, margin, least).has_value(), "a control above the queues does not count");
}

void test_the_row_under_the_queues() {
    // One pixel per reference unit, 500 high. A mod's bar: clock buttons, camera and eight filters on a plate between the
    // slots and the queue places; the first clock button stands left of the slots.
    const float margin = 4, reach = 12;
    const tray::Box grid{329, 383, 699, 105};
    const std::vector<tray::Box> row{{288, 336, 34, 35}, {328, 336, 23, 35}, {358, 336, 36, 36}, {522, 335, 36, 36},
        {566, 335, 36, 36}, {836, 335, 36, 36}, {212, 255, 70, 17}, {292, 386, 36, 24}};
    const std::vector<tray::Box> queues{{346, 274, 54, 54}, {611, 274, 54, 54}, {702, 274, 54, 54}, {963, 274, 54, 54}};
    const auto under = tray::row_under_queues(row, grid, queues);
    expect(under && near(under->x, 328) && near(under->right(), 872) && near(under->y, 335) && near(under->bottom(), 372),
        "the row inside the tray's width lies under every queue place");
    if (!under) return;
    expect(!tray::row_under_queues(row, grid, {}), "a bar with no queue places");
    expect(!tray::row_under_queues({}, grid, queues), "a bar with no such row");
    auto status = row;
    status.push_back({600, 300, 24, 25});
    expect(!tray::row_under_queues(status, grid, queues), "a control as high as the queues: the row is not under them");

    // A tray as tall as the slots leaves it alone; a taller one, or its handle, pushes it only as far as needed.
    expect(near(tray::row_rise(*under, 383, 383, margin), 0), "nothing reaches the row");
    expect(near(tray::row_rise(*under, 380, 369, margin), 0), "the handle may reach into the margin under the row");
    expect(near(tray::row_rise(*under, 383, 363, margin), -9), "a row that has to move clears the whole handle");
    expect(near(tray::row_rise(*under, 365, 365, margin), -7), "and the panel");

    // The plate with bevelled ends beside the tray; other art starts further left.
    struct Plate final : tray::BarPicture {
        bool solid(const float x, const float y) const override {
            const float bevel = std::max(0.0F, 345.0F - y);
            return x < 227.0F || (y >= 331.0F && x >= 243.0F + bevel && x < 1073.0F - bevel);
        }
    };
    const Plate plate;
    const tray::Box covered{329, 363, 699, 125};
    const auto whole = tray::plan_riding(row, grid, covered, margin, 0, &plate, reach);
    expect(whole.members == std::vector<std::size_t>({0, 1, 2, 3, 4, 5}), "the button beside the tray rides with its row");
    expect(near(whole.dy, -9), "by the row's own rise");
    expect(whole.art.size() == 1 && near(whole.art[0].x, 243) && near(whole.art[0].right(), 1073), "with the plate's own ends");
    // A filter that ends above the handle is in nothing's way, but it stands on the plate that moves.
    auto mixed = row;
    mixed[3].height = 27;
    const auto shorter = tray::plan_riding(mixed, grid, covered, margin, 0, &plate, reach);
    expect(shorter.members == whole.members && near(shorter.dy, whole.dy), "the shorter filter rides with its plate");
    mixed[5].height = 20;
    expect(tray::plan_riding(mixed, grid, covered, margin, 0, &plate, reach).members == whole.members, "so does one far from the others");
    expect(tray::plan_riding(mixed, grid, {329, 373, 699, 115}, margin, 0, &plate, reach).members.empty(),
        "a tray that reaches none of the row moves none of it");
    expect(tray::plan_riding(mixed, grid, covered, margin, 0, &plate).members == std::vector<std::size_t>({1, 2, 4}),
        "a tray that lifts only what is over it is as before (GBT-18)");
    const auto split = tray::plan_riding(row, grid, covered, margin, 0, &plate);
    expect(split.members == std::vector<std::size_t>({1, 2, 3, 4, 5}) && split.art.size() == 1
            && near(split.art[0].x, 328) && near(split.art[0].right(), 1028),
        "without that rule only what is over the tray moves");
    auto apart = row;
    apart[0].x = 270;
    expect(tray::plan_riding(apart, grid, covered, margin, 0, &plate, reach).members
            == std::vector<std::size_t>({1, 2, 3, 4, 5}), "a control further off is not of the row");
}

void test_lift_clear() {
    const tray::Box control{1380, 750, 190, 30};
    const std::vector<tray::Box> obstacles{{360, 760, 1060, 300}, {1300, 700, 200, 40}};
    expect(near(tray::lift_clear(control, obstacles, 4), 750 - (700 - 4 - 30)), "lifted above everything it then meets");
    expect(near(tray::lift_clear({1500, 750, 40, 30}, std::vector<tray::Box>{obstacles[0]}, 4), 0), "left alone when clear");
}

ui::ShellRect bounds(const std::vector<eawr::data::ui::ShellTriangle>& triangles) {
    ui::ShellRect box{1e9F, 1e9F, -1e9F, -1e9F};
    for (const auto& triangle : triangles) {
        for (const auto& vertex : triangle.vertices) {
            box = {std::min(box.x0, vertex.position.x), std::min(box.y0, vertex.position.y),
                std::max(box.x1, vertex.position.x), std::max(box.y1, vertex.position.y)};
        }
    }
    return box;
}

float area(const std::vector<eawr::data::ui::ShellTriangle>& triangles) {
    float total{};
    for (const auto& triangle : triangles) {
        const auto& [a, b, c] = triangle.vertices;
        total += std::fabs((b.position.x - a.position.x) * (c.position.y - a.position.y)
            - (b.position.y - a.position.y) * (c.position.x - a.position.x)) * 0.5F;
    }
    return total;
}

void test_art_cuts() {
    // A 100 x 50 quad whose texture runs 0..1 over it.
    const auto vertex = [](const float x, const float y) {
        eawr::data::ui::ShellVertex value;
        value.position = {x, y, 0};
        value.uv = {x / 100.0F, y / 50.0F};
        return value;
    };
    std::vector<eawr::data::ui::ShellTriangle> quad(2);
    quad[0].vertices = {vertex(0, 0), vertex(100, 0), vertex(100, 50)};
    quad[1].vertices = {vertex(0, 0), vertex(100, 50), vertex(0, 50)};
    const std::vector<ui::ShellRect> right{{60, -1000, 1000, 1000}};
    const auto narrowed = ui::outside_rects(quad, right);
    expect(near(area(narrowed), 60 * 50, 0.01F) && near(bounds(narrowed).x1, 60), "the plate ends at the cut");
    const std::vector<ui::ShellRect> hole{{20, 10, 40, 30}};
    expect(near(area(ui::outside_rects(quad, hole)), 100 * 50 - 20 * 20, 0.01F), "a hole inside is cut out");
    const auto moved = ui::inside_rect(quad, hole[0], 5, 100);
    expect(near(area(moved), 400, 0.01F) && near(bounds(moved).x0, 25) && near(bounds(moved).y0, 110), "the piece moves");
    for (const auto& triangle : moved)
        for (const auto& corner : triangle.vertices)
            expect(near(corner.uv.x, (corner.position.x - 5) / 100.0F) && near(corner.uv.y, (corner.position.y - 100) / 50.0F),
                "the moved piece keeps its own part of the texture");
    expect(near(area(ui::outside_rects(quad, {})), 5000, 0.01F), "no holes, nothing lost");
}

} // namespace

void test_handle_count() {
    expect(tray::handle_count(false, 63) == "+63", "a collapsed tray shows the number it leaves out");
    expect(tray::handle_count(false, 128) == "+128", "three digits are written in full");
    expect(tray::handle_count(false, 0).empty(), "nothing left out: the arrow");
    expect(tray::handle_count(true, 63).empty(), "an open tray shows the arrow");

    // The number is what the two rows leave out, and follows the list shown: a narrowed list counts anew.
    const auto metrics = measured(40, 10, 6 * 2 + 5 * 40 + 4 * 4); // five entries per line
    expect(tray::handle_count(false, tray::pack_collapsed(groups_of({{4, 20}, {3, 20}, {5, 20}}), metrics).hidden) == "+3",
        "three choices stand behind the handle");
    expect(tray::handle_count(false, tray::pack_collapsed(groups_of({{4, 20}, {5, 20}}), metrics).hidden).empty(),
        "the narrowed list fits: the arrow again");
}

int main() {
    test_the_measured_mods();
    test_the_width_follows_the_content();
    test_the_two_rows();
    test_handle_count();
    test_the_empty_tray();
    test_the_width_beside_the_card();
    test_narrow_headings_break_out_while_there_is_room();
    test_other_keeps_the_fine_headings_first();
    test_other_with_the_measured_mods();
    test_the_slot_grid();
    test_riding_controls();
    test_riding_takes_the_arts_ends();
    test_the_row_between_the_queues();
    test_the_row_under_the_queues();
    test_lift_clear();
    test_art_cuts();
    if (eawr::test::ui::failures() != 0) {
        std::cerr << eawr::test::ui::failures() << " build tray body check(s) failed\n";
        return 1;
    }
    std::cout << "build tray body: all checks passed\n";
    return 0;
}
