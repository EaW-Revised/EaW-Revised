// BHR-04..06 script radar blips (apps/viewer/src/script_radar_blips.hpp): engine-free contracts.
#include "script_radar_blips.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using eawr::sim::math::Fixed;
using eawr::sim::tactical::TacticalInstance;

int failures = 0;

void check(const bool ok, const char* what) {
    if (ok) return;
    ++failures;
    std::cerr << "FAIL: " << what << '\n';
}

std::string raw(const std::int64_t units) { return std::to_string(units * Fixed::scale); }

TacticalInstance at(const std::uint64_t id, const std::int64_t x, const std::int64_t y) {
    TacticalInstance row;
    row.entity_id = id;
    row.fixed_transform.rows[0][3] = Fixed::from_raw(x * Fixed::scale);
    row.fixed_transform.rows[1][3] = Fixed::from_raw(y * Fixed::scale);
    return row;
}

} // namespace

int main() {
    eawr::viewer::ScriptRadarBlips blips;
    check(!blips.take({1, "Highlight", {"7", "1", "0"}}), "another call is not a blip call");
    check(blips.marks({}).empty(), "no blip at first");

    blips.advance(2.0);
    check(blips.take({1, "Add_Radar_Blip", {"a_point", raw(10), raw(-20), raw(5), "-"}}), "a blip on a point");
    check(blips.take({1, "Add_Radar_Blip", {"b_object", raw(30), raw(40), raw(0), "7"}}), "a blip on an object");
    blips.advance(0.5);
    const std::vector<TacticalInstance> alive{at(3, 1, 1), at(7, 100, 200), at(9, 2, 2)};
    auto marks = blips.marks(alive);
    check(marks.size() == 2, "both blips stand");
    check(marks[0].x == 10.0 && marks[0].y == -20.0, "a blip on a point stays there");
    check(marks[0].age == 0.5 && marks[1].age == 0.5, "the pulse counts from when the blip was added");
    check(marks[1].x == 100.0 && marks[1].y == 200.0, "a blip on an object follows it");
    const std::vector<TacticalInstance> gone{at(3, 1, 1), at(9, 2, 2)};
    marks = blips.marks(gone);
    check(marks.size() == 2 && marks[1].x == 30.0 && marks[1].y == 40.0, "a blip outlives its object, at the point it was given");

    check(blips.take({2, "Add_Radar_Blip", {"a_point", raw(1), raw(2), raw(0), "-"}}), "the same name again");
    marks = blips.marks(alive);
    check(marks.size() == 2 && marks[0].x == 1.0 && marks[0].age == 0.0, "the same name moves its blip and starts its pulse again");
    check(blips.take({3, "Remove_Radar_Blip", {"b_object"}}) && blips.take({3, "Remove_Radar_Blip", {"unknown"}}), "remove by name");
    check(blips.marks(alive).size() == 1, "only the named blip goes");
    check(blips.take({4, "Add_Radar_Blip", {"short"}}) && blips.marks(alive).size() == 1, "missing words add nothing");
    return failures == 0 ? 0 : 1;
}
