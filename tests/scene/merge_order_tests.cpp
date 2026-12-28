// BML-05 and BML-06: which props of a map form one object, and the order their see-through parts are drawn in.

#include "eawr/scene/merge_order.hpp"
#include "sort_box.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace scene = eawr::scene;
namespace sort_box = eawr::presentation::godot_backend::sort_box;
using Places = std::vector<std::array<float, 2>>;
using Groups = std::vector<std::vector<std::uint32_t>>;

int failures{};

void check(const bool condition, const std::string& message) {
    if (condition) return;
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
}

void groups_form_by_distance() {
    check(scene::merge_groups({}).empty(), "no object, no group");
    check(scene::merge_groups(Places{{5.0F, 5.0F}}) == Groups{{0}}, "an object that stands alone is a group of one");
    check(scene::merge_groups(Places{{0.0F, 0.0F}, {100.0F, 0.0F}, {90.0F, 0.0F}}) == Groups{{0, 1, 2}},
        "the nearest pair is joined first, and the earlier group takes the later one in");
    check(scene::merge_groups(Places{{0.0F, 0.0F}, {200.0F, 0.0F}, {210.0F, 0.0F}, {20.0F, 0.0F}}) == Groups{{0, 3, 1, 2}},
        "a group keeps the order in which it was put together");
    check(scene::merge_groups(Places{{0.0F, 0.0F}, {324.0F, 0.0F}}) == Groups{{0, 1}}, "325 units is the limit");
    check(scene::merge_groups(Places{{0.0F, 0.0F}, {325.0F, 0.0F}}) == Groups{{0}, {1}}, "at the limit two objects stay apart");
    check(scene::merge_groups(Places{{0.0F, 0.0F}, {250.0F, 250.0F}}) == Groups{{0}, {1}},
        "each side may be short enough and the distance still too long");
    check(scene::merge_groups(Places{{0.0F, 0.0F}, {200.0F, 0.0F}, {400.0F, 0.0F}}) == Groups{{0, 1}, {2}},
        "no chain: a group never spans more than the limit, and the first of two equal pairs wins");
}

// From 300 objects on each group in turn takes the nearest one after it, instead of the nearest pair of all.
void many_objects_take_the_quick_way() {
    const auto row = [](const std::size_t count) {
        Places places{{0.0F, 0.0F}, {300.0F, 0.0F}, {310.0F, 0.0F}};
        for (std::size_t index = places.size(); index < count; ++index) places.push_back({1000.0F * static_cast<float>(index), 0.0F});
        return places;
    };
    const auto few = scene::merge_groups(row(299)), many = scene::merge_groups(row(300));
    check(few.size() == 297U && few[0] == std::vector<std::uint32_t>{0, 1, 2}, "299 objects: the nearest pair first, then the rest of the three");
    check(many.size() == 298U && many[0] == std::vector<std::uint32_t>{0, 1, 2}, "300 objects: here both ways end in the same group");
    Places apart = row(300);
    apart[2] = {330.0F, 0.0F}; // 30 from the second, too far from the first
    check(scene::merge_groups(apart)[0] == std::vector<std::uint32_t>{0, 1}, "the quick way joins the first group with the second");
    apart.pop_back();
    check(scene::merge_groups(apart)[0] == std::vector<std::uint32_t>{0} && scene::merge_groups(apart)[1] == std::vector<std::uint32_t>{1, 2},
        "the slower way joins the nearest pair, and the first object stays alone");
}

void parts_share_the_middle_of_their_object() {
    const std::vector<scene::MergedPart> parts{{{0.0F, 0.0F, 0.0F}, {10.0F, 10.0F, 4.0F}}, {{90.0F, 20.0F, 2.0F}, {100.0F, 40.0F, 6.0F}},
        {{500.0F, 0.0F, 0.0F}, {510.0F, 10.0F, 10.0F}}};
    const Groups groups{{1, 0}, {2}};
    const auto places = scene::merged_sort_places(groups, parts, 4U, 2U);
    check(places.size() == 3U && places[0].middle == std::array{50.0F, 20.0F, 3.0F} && places[1].middle == places[0].middle,
        "the parts of a group are sorted with the middle of the box around all of them");
    check(places.size() == 3U && places[1].number == 0U && places[0].number == 1U && places[2].number == 0U, "and keep the order of the group");
    check(places.size() == 3U && places[2].middle == std::array{505.0F, 5.0F, 5.0F}, "a group of one is sorted by itself");
    // 65,534 corners and 21,844 triangles at most.
    for (const auto& [corners, triangles] : {std::pair<std::size_t, std::size_t>{32'768U, 2U}, {4U, 21'844U}}) {
        const auto split = scene::merged_sort_places(groups, parts, corners, triangles);
        check(split[1].number == 0U && split[0].number == 0U && split[0].middle == std::array{5.0F, 5.0F, 2.0F}
                && split[1].middle == std::array{95.0F, 30.0F, 4.0F}, "a part that does not fit starts an object of its own");
    }
    check(scene::merged_sort_places(groups, parts, 32'767U, 10'922U)[0].number == 1U, "two parts that just fit stay one object");
    check(scene::merged_sort_places(groups, parts, 70'000U, 2U)[0].number == 0U, "a mesh above the limit is an object of its own");
}

// What the engine does with it: farthest first, by the distance to the middle of the box less the fixed amount.
void a_group_is_drawn_as_one_from_everywhere() {
    const std::array<float, 3> group{6000.0F, 120.0F, -5900.0F}, other{6040.0F, 120.0F, -5900.0F};
    struct Drawn { float depth; std::uint32_t name; };
    bool one_block = true, in_order = true;
    for (int side = 0; side < 360; ++side) {
        const float turn = static_cast<float>(side) * 0.0174533F;
        const std::array<float, 3> eye{6000.0F + 700.0F * std::cos(turn), 500.0F, -5900.0F + 700.0F * std::sin(turn)};
        const auto depth = [&eye](const std::array<float, 3>& middle, const std::uint32_t number) {
            return std::hypot(eye[0] - middle[0], eye[1] - middle[1], eye[2] - middle[2]) - static_cast<float>(number) * sort_box::step;
        };
        std::vector<Drawn> drawn{{depth(other, 0U), 100U}};
        for (std::uint32_t number = 0; number < 16U; ++number) drawn.push_back({depth(group, number), number});
        std::stable_sort(drawn.begin(), drawn.end(), [](const Drawn& left, const Drawn& right) { return left.depth > right.depth; });
        std::vector<std::uint32_t> names;
        for (const Drawn& item : drawn) if (item.name != 100U) names.push_back(item.name);
        in_order = in_order && std::is_sorted(names.begin(), names.end());
        // Where both are almost equally far away the other one may come between.
        if (std::abs(depth(other, 0U) - depth(group, 0U)) > 0.5F) one_block = one_block && (drawn.front().name == 100U || drawn.back().name == 100U);
    }
    check(in_order, "the parts of a group are drawn in the order of the group, wherever the camera stands");
    check(one_block, "and nothing comes between them");
}

void the_box_holds_the_mesh() {
    const sort_box::Box mesh{{-2.0F, 0.0F, -1.0F}, {2.0F, 3.0F, 1.0F}};
    const auto wide = sort_box::around(mesh, {10.0F, 1.0F, 0.0F});
    check(wide.low == std::array{-2.0F, -1.0F, -1.0F} && wide.high == std::array{22.0F, 3.0F, 1.0F},
        "the box has the given middle and reaches to the far end of the mesh on every axis");
    const auto own = sort_box::around(mesh, {0.0F, 1.5F, 0.0F});
    check(own.low == mesh.low && own.high == mesh.high, "with its own middle the box does not grow");
}

} // namespace

int main() {
    groups_form_by_distance();
    many_objects_take_the_quick_way();
    parts_share_the_middle_of_their_object();
    a_group_is_drawn_as_one_from_everywhere();
    the_box_holds_the_mesh();
    if (failures == 0) std::cout << "merge order: all checks passed\n";
    return failures == 0 ? 0 : 1;
}
