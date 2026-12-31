// The queue strip of the galactic build tray (docs/ui/galactic-build-tray.md, GBT-19 to GBT-23): stacking, the entry a
// cancel click removes, the 7 + 7 slot places, the bar's queue lights and the shadow. Synthetic data only.

#include "eawr/presentation/ui/build_tray_queue.hpp"
#include "ui_test_support.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace {
namespace tray = eawr::presentation::ui::build_tray;
using eawr::data::ui::ShellTriangle;
using eawr::test::ui::expect;

constexpr std::uint64_t x_wing = 10, y_wing = 11;
constexpr std::uint64_t me = 1, ally = 2;

bool near(const float a, const float b) { return std::fabs(a - b) < 0.001F; }

// X, X, Y, X with build ids 100 to 103.
std::vector<tray::QueueKey> xxyx() {
    return {{x_wing, me, 100}, {x_wing, me, 101}, {y_wing, me, 102}, {x_wing, me, 103}};
}

void test_only_neighbours_stack() {
    expect(!tray::stack_queue(0) && !tray::stack_queue(5) && tray::stack_queue(6), "the loaded limit selects stacking");
    expect(tray::queue_runs(xxyx(), false).size() == 4, "ordinary repeats keep their places");
    const std::array<std::uint64_t, 1> first{100};
    expect(tray::queue_cancel_target(xxyx(), first, me, false) == 0U, "plain repeats cancel independently");
    const auto runs = tray::queue_runs(xxyx());
    expect(runs == std::vector<tray::QueueRun>({{0, 2}, {2, 1}, {3, 1}}), "X, X, Y, X is three stacks: 2, 1, 1");
    expect(tray::queue_runs(std::vector<tray::QueueKey>{}).empty(), "an empty queue has no stack");
    // The same type bought by two players does not stack.
    const std::vector<tray::QueueKey> shared{{x_wing, me, 1}, {x_wing, ally, 2}, {x_wing, ally, 3}, {x_wing, me, 4}};
    expect(tray::queue_runs(shared) == std::vector<tray::QueueRun>({{0, 1}, {1, 2}, {3, 1}}),
        "another builder's entries of the same type are their own stack");
}

void test_more_stacks_than_slots() {
    std::vector<tray::QueueRun> runs;
    for (std::size_t index = 0; index < 7; ++index) runs.push_back({index, 1});
    auto items = tray::queue_items(runs);
    expect(items.size() == 7 && items.back().hidden == 0 && items.back().run == runs.back(), "seven stacks fill the seven slots");
    runs = {{0, 3}, {3, 1}, {4, 1}, {5, 1}, {6, 1}, {7, 1}, {8, 1}, {9, 2}, {11, 1}};
    items = tray::queue_items(runs);
    expect(items.size() == 7, "never more than seven items");
    expect(items[5].run == runs[5] && items[5].hidden == 0, "the sixth slot is still a stack");
    expect(items[6].hidden == 4 && items[6].run.count == 0, "the seventh slot is +N: the units of the hidden stacks");
}

void test_a_right_click_removes_the_last_of_its_stack() {
    const auto queue = xxyx();
    const std::array<std::uint64_t, 2> front_stack{100, 101};
    const std::array<std::uint64_t, 1> y_stack{102};
    const std::array<std::uint64_t, 1> last_x{103};
    expect(tray::queue_cancel_target(queue, front_stack, me) == 1U,
        "the front stack of two loses its last entry, not the one being built and not the X behind the Y");
    expect(tray::queue_cancel_target(queue, y_stack, me) == 2U, "a stack of one is that entry");
    expect(tray::queue_cancel_target(queue, last_x, me) == 3U, "the later X stack is its own");
    const std::vector<tray::QueueKey> single{{x_wing, me, 100}, {y_wing, me, 102}};
    const std::array<std::uint64_t, 1> front{100};
    expect(tray::queue_cancel_target(single, front, me) == 0U, "the entry being built goes when its stack is one");
}

void test_stale_clicks() {
    const std::array<std::uint64_t, 3> shown{100, 101, 102};
    // The front completed after the strip was drawn: the click still takes the stack's last entry, the one the hover showed.
    const std::vector<tray::QueueKey> advanced{{x_wing, me, 101}, {x_wing, me, 102}};
    expect(tray::queue_cancel_target(advanced, shown, me) == 1U && advanced[1].build_id == 102,
        "after the front finished the stack's last entry is still the target");
    expect(!tray::QueuePress{7, 100}.resolve(advanced, 7, me), "a replacement in place zero survives release");
    expect(!tray::QueuePress{7, 101}.resolve(advanced, 8, me), "release on a different planet is ignored");
    expect(tray::QueuePress{7, 101}.resolve(advanced, 7, me) == 0U, "a new tail cannot steal a held click");
    const std::array<std::uint64_t, 1> gone{100};
    expect(!tray::queue_cancel_target(advanced, gone, me), "a stack that is no longer queued gives no target");
    expect(!tray::queue_cancel_target(std::vector<tray::QueueKey>{}, shown, me), "an emptied queue gives no target");
    expect(!tray::queue_stack_entry(advanced, std::vector<std::uint64_t>{}), "no shown ids, no entry");
    // A completed Y joins two X stacks: the click on the shown front X takes the last of the joined run, never the front.
    const std::vector<tray::QueueKey> joined{{x_wing, me, 100}, {x_wing, me, 103}};
    const std::array<std::uint64_t, 1> front{100};
    expect(tray::queue_cancel_target(joined, front, me) == 1U, "the current queue decides: the front is not lost");
}

void test_another_players_entries_are_never_removed() {
    const std::vector<tray::QueueKey> queue{{x_wing, ally, 100}, {x_wing, ally, 101}, {x_wing, me, 102}};
    const std::array<std::uint64_t, 2> theirs{100, 101};
    const std::array<std::uint64_t, 1> mine{102};
    expect(!tray::queue_cancel_target(queue, theirs, me), "an ally's stack is read only");
    expect(tray::queue_stack_entry(queue, theirs) == 1U, "but its last entry is still what the hover shows");
    expect(tray::queue_cancel_target(queue, mine, me) == 2U, "my own entry behind theirs is mine to cancel");
}

// Twelve queued entries alternating X, Y: twelve runs, so with seven slots six stacks show and "+N" holds the last six.
std::vector<tray::QueueKey> alternating(const std::size_t count, const std::uint64_t last_builder = me) {
    std::vector<tray::QueueKey> queue;
    for (std::size_t index = 0; index < count; ++index)
        queue.push_back({index % 2 == 0 ? x_wing : y_wing, index + 1 == count ? last_builder : me, 100 + index});
    return queue;
}

void test_the_plus_n_card() {
    const auto queue = alternating(12);
    const tray::QueuePress held{7, queue.back().build_id};
    auto refilled = queue;
    refilled.resize(7);
    expect(!held.resolve(refilled, 7, me), "when +N becomes a normal place its replacement survives");
    refilled.back() = queue.back();
    expect(held.resolve(refilled, 7, me) == 6U, "a surviving overflow target keeps its identity");
    expect(tray::queue_overflow_first(queue) == 6U, "six stacks show, +N starts at the seventh run");
    expect(!tray::queue_overflow_first(alternating(7)), "seven runs fit the seven slots: no +N");
    expect(!tray::queue_overflow_first(std::vector<tray::QueueKey>{}), "an empty queue has no +N");
    expect(tray::queue_overflow_counts(queue) == std::vector<tray::QueueOverflowCount>({{x_wing, 3}, {y_wing, 3}}),
        "the tooltip lists the hidden entries per type, first seen first");
    expect(tray::queue_overflow_counts(alternating(7)).empty(), "no +N, nothing to list");
    // Stacking: eight runs over eleven entries; +N hides the last two runs and a stack of two counts as two.
    const std::vector<tray::QueueKey> stacked{{x_wing, me, 1}, {x_wing, me, 2}, {x_wing, me, 3}, {y_wing, me, 4},
        {x_wing, me, 5}, {y_wing, me, 6}, {x_wing, me, 7}, {y_wing, me, 8}, {x_wing, me, 9}, {x_wing, me, 10}, {y_wing, me, 11}};
    expect(tray::queue_overflow_first(stacked) == 8U, "+N starts at the seventh run, the X, X behind the sixth stack");
    expect(tray::queue_overflow_counts(stacked) == std::vector<tray::QueueOverflowCount>({{x_wing, 2}, {y_wing, 1}}),
        "the hidden X, X, Y read as 2 X and 1 Y");
    expect(tray::queue_overflow_cancel_target(queue, me) == 11U, "the right-click takes the last entry of the queue");
    expect(!tray::queue_overflow_cancel_target(alternating(12, ally), me), "never another player's entry");
    expect(!tray::queue_overflow_cancel_target(alternating(7), me), "no +N, no target");
    // A stale click: the hover saw twelve entries, three finished and the queue is now nine runs; the click takes the
    // last entry of the queue as it is now, and once the overflow is gone it does nothing.
    const std::vector<tray::QueueKey> later(queue.begin() + 3, queue.end());
    expect(tray::queue_overflow_cancel_target(later, me) == 8U && later[8].build_id == 111,
        "after entries finished the last entry is still the target");
    const std::vector<tray::QueueKey> shorter(queue.begin() + 6, queue.end());
    expect(!tray::queue_overflow_cancel_target(shorter, me), "the overflow is gone: a stale click does nothing");
    // The same queue after a cancel: the next click takes the new last entry.
    const std::vector<tray::QueueKey> after(queue.begin(), queue.end() - 1);
    expect(tray::queue_overflow_cancel_target(after, me) == 10U, "a second click takes the next last entry");
}

void test_the_slot_places() {
    const auto plain = tray::queue_strip_row(100.0F, 1100.0F, 60.0F, 6.0F, 5.0F, 70.0F, false);
    expect(plain && near(plain->pitch, 92.8F) && near(plain->centre_x[1][0] - plain->centre_x[0][4], 152.8F),
        "ten places share the width beside the handle gap");
    const auto row = tray::queue_strip_row(100.0F, 1100.0F, 60.0F, 6.0F, 5.0F, 70.0F);
    expect(row.has_value(), "a normal tray has room for the strip");
    if (!row) return;
    const float pitch = (1000.0F - 12.0F - 60.0F) / 14.0F;
    expect(near(row->pitch, pitch) && near(row->size, pitch - 5.0F) && near(row->scale, (pitch - 5.0F) / 70.0F),
        "fourteen places share the width beside the handle gap, and the icons shrink to fit them");
    expect(near(row->centre_x[0][0], 106.0F + 0.5F * pitch), "the first space slot");
    expect(near(row->centre_x[1][0] - row->centre_x[0][6], pitch + 60.0F), "the handle gap lies between the two lanes");
    expect(near(row->centre_x[1][6] + 0.5F * pitch, 1094.0F), "the last ground slot ends at the side padding");
    expect(near(row->lane[0].first, 100.0F) && near(row->lane[1].second, 1100.0F)
            && near(row->lane[1].first - row->lane[0].second, 60.0F), "each lane reaches from its side to the gap");
    const auto wide = tray::queue_strip_row(0.0F, 4000.0F, 60.0F, 6.0F, 5.0F, 70.0F);
    expect(wide && near(wide->size, 70.0F) && near(wide->scale, 1.0F), "never larger than the bar draws it");
    expect(!tray::queue_strip_row(0.0F, 100.0F, 60.0F, 6.0F, 5.0F, 70.0F), "no strip in a tray with no room");
}

// A picture of `width` x `height` made of `column(x)` (the same grey in every row and channel).
std::vector<float> grey_picture(const int width, const int height, const auto& column) {
    std::vector<float> rgb;
    for (int row = 0; row < height; ++row)
        for (int x = 0; x < width; ++x) rgb.insert(rgb.end(), 3, column(x));
    return rgb;
}

void test_the_queue_lights() {
    const std::vector<tray::QueuePlace> level{{100, 170}, {166, 170}, {232, 170}, {298, 170}, {364, 170}};
    const auto authored = tray::queue_authored_light_cells(level, 110.0F);
    expect(authored.size() == 5, "one authored cell per queue place");
    if (authored.size() != 5) return;
    expect(near(authored[0].x0, 67.0F) && near(authored[0].x1, 133.0F) && near(authored[0].y1, 143.0F) && near(authored[0].y0, 111.0F),
        "a cell is one pitch wide, under its slot, at most 32 deep");
    const auto shallow = tray::queue_authored_light_cells(level, 135.0F);
    expect(shallow.size() == 5 && near(shallow[0].y0, 135.0F), "never past the top of the build cards");
    expect(tray::queue_authored_light_cells(level, 141.0F).empty(), "no room under the slots: no lights");
    auto sloped = level;
    sloped[4].y = 172.0F;
    expect(tray::queue_authored_light_cells(sloped, 110.0F).empty(), "a sloped queue frame is not copied");
    expect(tray::queue_authored_light_cells({}, 110.0F).empty(), "no queue places: no lights");

    // A bar's button standing in a cell: what is painted there is the plate of the bar's buttons (GBT-23).
    using Rects = std::vector<eawr::presentation::ui::ShellRect>;
    std::vector<eawr::presentation::ui::ShellRect> areas(authored.begin(), authored.end());
    expect(tray::light_cells_hold_controls(areas, Rects{{10, 0, 30, 20}, {200, 115, 236, 141}}), "a button among the cells");
    expect(!tray::light_cells_hold_controls(areas, Rects{{200, 143, 236, 170}, {20, 115, 67, 141}, {200, 75, 236, 111}}),
        "buttons above, beside and under the cells are not in them");
    expect(!tray::light_cells_hold_controls(areas, {}) && !tray::light_cells_hold_controls({}, Rects{{200, 115, 236, 141}}),
        "no buttons or no cells");

    // The sequence: 0 .. k, k mirrored, k, k+1 .. 4 (#10332). Cell k is the most symmetric of the middle three.
    const auto centre_of = [&](const tray::QueueLightCell& cell) { return 0.5F * (cell.rect.x0 + cell.rect.x1); };
    const auto check = [&](const std::array<tray::QueueLightFit, 5>& fits, const std::size_t k, const bool mirrored,
                           const char* why) {
        const auto plain = tray::queue_light_sequence(authored, fits, false);
        expect(plain.size() == 5 && !plain[2].mirrored && plain[2].rect.x0 == authored[2].x0,
            "five places keep the authored lights");
        const auto cells = tray::queue_light_sequence(authored, fits);
        expect(cells.size() == 7, why);
        if (cells.size() != 7) return;
        std::vector<std::size_t> source;
        for (std::size_t index = 0; index <= k; ++index) source.push_back(index);
        source.push_back(k);
        source.push_back(k);
        for (std::size_t index = k + 1; index < 5; ++index) source.push_back(index);
        for (std::size_t slot = 0; slot < 7; ++slot) {
            expect(near(centre_of(cells[slot]), level[source[slot]].x), why);
            expect(cells[slot].mirrored == (slot == k + 1 && mirrored), why);
        }
    };
    const tray::QueueLightFit good{0.1F, 0.02F}, better{0.05F, 0.0F}, poor{0.5F, 0.0F}, far{0.1F, 0.2F};
    check({good, good, better, good, good}, 2, true, "the most symmetric middle cell is mirrored");
    check({good, better, good, good, good}, 1, true, "the second cell when it is the most symmetric");
    check({good, poor, far, better, good}, 3, true, "failing cells are passed over");
    check({good, poor, far, poor, good}, 2, false, "no cell passes: the closest repeats plain (equal scores keep the first)");
    const auto plain = tray::queue_light_sequence(authored, std::array<tray::QueueLightFit, 5>{poor, poor, poor, poor, poor});
    expect(plain.size() == 7 && near(centre_of(plain[3]), level[1].x) && !plain[3].mirrored, "a plain repeat is not flipped");
    // Joins: neighbouring slots meet at an authored edge or at two mirrored copies of one edge.
    const auto cells = tray::queue_light_sequence(authored, std::array<tray::QueueLightFit, 5>{good, good, better, good, good});
    for (std::size_t slot = 0; slot + 1 < cells.size(); ++slot) {
        const auto& left = cells[slot];
        const auto& right = cells[slot + 1];
        const bool authored_join = !left.mirrored && !right.mirrored && near(centre_of(right) - centre_of(left), 66.0F);
        const bool mirror_join = left.mirrored != right.mirrored && near(centre_of(left), centre_of(right));
        expect(authored_join || mirror_join, "no join between slots shows a seam: authored neighbours or a mirror pair");
    }
    expect(tray::queue_light_sequence({}, {}).empty(), "no authored cells: no sequence");
    const std::vector<tray::QueuePlace> three{{100, 170}, {166, 170}, {232, 170}};
    const auto three_cells = tray::queue_light_sequence(tray::queue_authored_light_cells(three, 110.0F), {});
    expect(three_cells.size() == 7 && !three_cells[3].mirrored && near(centre_of(three_cells[6]), 232.0F),
        "another count of places repeats its middle cell plain");

    // The fit: a symmetric lamp matches its mirror, a lamp lit from one side does not, a shifted one is found with its shift.
    const auto lamp = [](const int centre) { return [centre](const int x) { return std::max(0.0F, 1.0F - 0.1F * static_cast<float>(std::abs(x - centre))); }; };
    const auto symmetric = tray::queue_light_fit(grey_picture(66, 8, lamp(32)), 66, 8);
    expect(symmetric.shape < tray::queue_light_shape_limit && symmetric.shift < 0.05F, "a centred lamp is its own mirror image");
    const auto lopsided = tray::queue_light_fit(grey_picture(66, 8, [](const int x) { return x < 33 ? 0.1F : 1.0F; }), 66, 8);
    expect(lopsided.shape > tray::queue_light_shape_limit, "a cell lit from one side is not mirrored");
    const auto off = tray::queue_light_fit(grey_picture(66, 8, lamp(36)), 66, 8);
    expect(off.shape < tray::queue_light_shape_limit && off.shift > 0.03F && off.shift <= tray::queue_light_shift_limit,
        "a lamp off the centre matches its mirror at a shift");
    expect(tray::queue_light_fit({}, 0, 0).shape > 1.0F, "no picture: no fit");
}

ShellTriangle triangle(const std::array<std::array<float, 4>, 3>& rows) {
    ShellTriangle result;
    for (std::size_t index = 0; index < 3; ++index) {
        result.vertices[index].position = {rows[index][0], rows[index][1], 0.0F};
        result.vertices[index].uv = {rows[index][2], rows[index][3]};
    }
    return result;
}

// A 100 x 50 quad whose texture runs 0..1 across and 1..0 up.
std::vector<ShellTriangle> quad() {
    return {triangle({{{0, 0, 0, 1}, {100, 0, 1, 1}, {100, 50, 1, 0}}}), triangle({{{0, 0, 0, 1}, {100, 50, 1, 0}, {0, 50, 0, 0}}})};
}

void test_a_texels_place_on_the_bar() {
    const auto mesh = quad();
    const auto point = tray::shell_point_at_uv(mesh, 0.25F, 0.8F);
    expect(point && near(point->first, 25.0F) && std::fabs(point->second - 10.0F) < 0.01F, "a texel's place on the bar");
    expect(!tray::shell_point_at_uv(mesh, 1.5F, 0.5F), "a coordinate no triangle shows has no place");
}

void test_the_shadow_only_where_something_is_behind() {
    constexpr int size = 20, pad = tray::queue_shadow_pad, out = size + 2 * pad;
    std::vector<std::uint8_t> art(size * size, 0);
    for (int y = 6; y < 14; ++y)
        for (int x = 6; x < 14; ++x) art[static_cast<std::size_t>(y * size + x)] = 255;
    const auto bare = tray::queue_shadow(art, size, size, {});
    expect(bare.size() == static_cast<std::size_t>(out * out) && std::all_of(bare.begin(), bare.end(), [](const auto v) { return v == 0; }),
        "over the bare galaxy there is no shadow");
    const std::array<tray::Box, 1> everywhere{tray::Box{0, 0, static_cast<float>(out), static_cast<float>(out)}};
    const auto full = tray::queue_shadow(art, size, size, everywhere);
    const auto at = [&](const std::vector<std::uint8_t>& image, const int x, const int y) {
        return image[static_cast<std::size_t>(y * out + x)];
    };
    expect(at(full, pad + 10, pad + 10) > 150, "dark under the art");
    expect(at(full, pad + 4, pad + 10) > 40, "and a little past it: the art is grown");
    expect(at(full, 0, 0) == 0, "never a rectangle: far from the art there is nothing");
    // Only the left half has something behind it.
    const std::array<tray::Box, 1> left{tray::Box{0, 0, static_cast<float>(out) / 4.0F, static_cast<float>(out)}};
    const auto part = tray::queue_shadow(art, size, size, left);
    expect(at(part, pad + 7, pad + 10) > at(part, pad + 13, pad + 10), "stronger on the side with an element behind");
    expect(tray::queue_shadow(art, size, size + 1, everywhere).empty(), "an art of the wrong size gives no shadow");
}

} // namespace

int main() {
    test_only_neighbours_stack();
    test_more_stacks_than_slots();
    test_a_right_click_removes_the_last_of_its_stack();
    test_stale_clicks();
    test_another_players_entries_are_never_removed();
    test_the_plus_n_card();
    test_the_slot_places();
    test_the_queue_lights();
    test_a_texels_place_on_the_bar();
    test_the_shadow_only_where_something_is_behind();
    if (eawr::test::ui::failures() != 0) {
        std::cerr << eawr::test::ui::failures() << " build tray queue check(s) failed\n";
        return 1;
    }
    std::cout << "build tray queue: all checks passed\n";
    return 0;
}
