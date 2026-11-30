#include "eawr/presentation/ui/height_stalks.hpp"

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
    return failures == 0 ? 0 : 1;
}
