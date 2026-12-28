#include "eawr/presentation/ui/height_stalks.hpp"

#include <array>
#include <cstdio>

namespace ui = eawr::presentation::ui;

int main() {
    int failures = 0;
    const auto check = [&failures](const bool ok, const char* what) {
        if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); ++failures; }
    };
    check(ui::height_stalk_side(0.0F) == ui::HeightStalkSide::on_plane, "zero is on the plane");
    check(ui::height_stalk_side(9.9F) == ui::HeightStalkSide::on_plane, "inside tolerance above");
    check(ui::height_stalk_side(-9.9F) == ui::HeightStalkSide::on_plane, "inside tolerance below");
    check(ui::height_stalk_side(10.0F) == ui::HeightStalkSide::above, "tolerance edge is above");
    check(ui::height_stalk_side(-10.0F) == ui::HeightStalkSide::below, "negative edge is below");
    check(ui::height_stalk_side(119.3F) == ui::HeightStalkSide::above, "layer above");
    check(ui::height_stalk_side(-785.1F) == ui::HeightStalkSide::below, "layer below");
    check(ui::height_stalk_label(119.3066F) == "Z +119", "positive label");
    check(ui::height_stalk_label(-785.1F) == "Z -785", "negative label");
    check(ui::height_stalk_label(-80.18F) == "Z -80", "negative rounds to whole units");
    check(ui::height_stalk_label(0.2F) == "Z +0", "zero label is signed");

    const auto stalk = ui::height_stalk({120.5F, -340.0F, -785.1F});
    check(stalk.top == std::array<float, 3>{120.5F, -340.0F, -785.1F}, "the stalk starts at the unit");
    check(stalk.foot == std::array<float, 3>{120.5F, -340.0F, 0.0F}, "and ends at the same X and Y on the battle plane");
    check(stalk.side == ui::HeightStalkSide::below, "a unit under the plane");
    check(ui::height_stalk({1.0F, 2.0F, 9.9F}).side == ui::HeightStalkSide::on_plane
              && ui::height_stalk({1.0F, 2.0F, 9.9F}).top[2] == 9.9F, "inside the tolerance the stalk keeps the unit's height");
    check(ui::height_stalk({1.0F, 2.0F, 10.0F}).side == ui::HeightStalkSide::above, "the tolerance edge is off the plane");

    using Mark = ui::HeightStalkMark;
    check(ui::height_stalk_label(119.3F, 4012, "Test_Frigate", Mark::none) == "#4012 Test_Frigate Z +119", "id, type and height");
    check(ui::height_stalk_label(-80.2F, 7, "", Mark::none) == "#7 Z -80", "an unknown type leaves its part out");
    check(ui::height_stalk_label(0.0F, 7, "Test_Frigate", Mark::script_hidden) == "#7 Test_Frigate Z +0 [hidden]", "hidden mark");
    check(ui::height_stalk_label(0.0F, 7, "Test_Frigate", Mark::not_drawn) == "#7 Test_Frigate Z +0 [not drawn]", "undrawn mark");
    check(!ui::height_stalk_labelled(ui::HeightStalkSide::on_plane, Mark::none)
              && ui::height_stalk_labelled(ui::HeightStalkSide::above, Mark::none)
              && ui::height_stalk_labelled(ui::HeightStalkSide::on_plane, Mark::script_hidden),
          "units on the plane are labelled only when marked");
    return failures == 0 ? 0 : 1;
}
