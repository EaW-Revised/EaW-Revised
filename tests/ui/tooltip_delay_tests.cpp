// #9082/#9080 (sweep G11): the shared GameConstants `Tooltip_Delay` reader (GHUD-S72, GHUD-S89, WGUI-40). Synthetic
// GameConstants roots only; the installed stock value (330) is checked by the viewer runtime test.

#include "eawr/presentation/ui/tooltip_delay.hpp"
#include "ui_test_support.hpp"

#include <cmath>
#include <iostream>
#include <string>
#include <string_view>

namespace {
using namespace eawr;
namespace ui = presentation::ui;

void expect(const bool condition, const std::string& message) { test::ui::expect(condition, message.c_str()); }

data::XmlNode constants_with(const std::string_view name, const std::string_view text) {
    data::XmlNode root;
    root.name = "GameConstants";
    data::XmlNode other;
    other.name = "Advisor_Hint_Duration";
    other.raw_text = "8.0";
    root.children.push_back(other);
    data::XmlNode delay;
    delay.name = std::string(name);
    delay.raw_text = std::string(text);
    root.children.push_back(delay);
    return root;
}

void test_stock_modded_and_absent() {
    expect(ui::tooltip_delay_ms(constants_with("Tooltip_Delay", "330")) == 330, "stock FoC 330 ms");
    expect(ui::tooltip_delay_ms(constants_with("Tooltip_Delay", "  1250\r\n")) == 1250, "a modded value with whitespace");
    expect(ui::tooltip_delay_ms(constants_with("tooltip_delay", "75")) == 75, "the tag name is case-insensitive");
    expect(ui::tooltip_delay_ms(constants_with("Other_Tag", "75")) == ui::tooltip_delay_reset_ms,
           "absent tag keeps the GHUD-S89 reset value");
    expect(ui::tooltip_delay_reset_ms == 500, "GHUD-S89 / WGC-05 reset is 500 ms");
    expect(ui::is_tooltip_delay_tag("Tooltip_Delay") && ui::is_tooltip_delay_tag("TOOLTIP_DELAY")
           && !ui::is_tooltip_delay_tag("Tooltip_Delay_Sec"), "one case-insensitive tag match");
}

void test_malformed_keeps_reset() {
    for (const std::string_view text : {"", "invalid", "1.5", "2147483648", "12 ms", "-", "+", "+-5"})
        expect(ui::tooltip_delay_ms(text) == ui::tooltip_delay_reset_ms, "malformed '" + std::string(text) + "' keeps 500");
    expect(ui::tooltip_delay_ms(" 125 ") == 125, "trimmed integer");
    expect(ui::tooltip_delay_ms("+40") == 40, "explicit plus sign");
    expect(ui::tooltip_delay_ms("-2") == -2, "negative values are kept as authored");
}

void test_gate_and_seconds() {
    expect(ui::selected_tooltip_delay_ms(330, true) == 330, "enabled uses authored delay");
    expect(ui::selected_tooltip_delay_ms(1250, true) == 1250, "enabled uses mod delay");
    expect(ui::selected_tooltip_delay_ms(330, false) == 0, "disabled is immediate");
    expect(ui::tooltip_delay_gate_ms(330) == 330U, "positive gate");
    expect(ui::tooltip_delay_gate_ms(0) == 0U && ui::tooltip_delay_gate_ms(-2) == 0U, "nonpositive admits at once");
    expect(std::abs(ui::tooltip_delay_seconds(330) - 0.33) < 1e-12, "330 ms is 0.33 s");
    expect(std::abs(ui::tooltip_delay_seconds(-2)) < 1e-12, "nonpositive is 0 s");
}
} // namespace

int main() {
    test_stock_modded_and_absent();
    test_malformed_keeps_reset();
    test_gate_and_seconds();
    if (test::ui::failures() != 0) {
        std::cerr << test::ui::failures() << " tooltip delay check(s) failed\n";
        return 1;
    }
    std::cout << "ui tooltip delay passed\n";
    return 0;
}
