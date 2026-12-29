// The sun's lens flare without an engine: the list, the strength and how it follows (docs/behaviour/sun-lens-flare.md).

#include "../../support/check.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/presentation/space/lens_flare.hpp"

#include <cmath>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace space = eawr::presentation::space;
using eawr::data::XmlNode;

eawr::testing::Checker checker;
void expect(const bool condition, const std::string& message) { checker.check(condition, message, std::cerr); }

XmlNode node(const std::string& name, const std::string& text = {}, std::vector<XmlNode> children = {}) {
    XmlNode result;
    result.name = name;
    result.raw_text = text;
    result.children = std::move(children);
    return result;
}
XmlNode flare(const std::string& name, std::vector<XmlNode> parts) {
    XmlNode result = node("LensFlare", {}, std::move(parts));
    eawr::data::XmlAttribute attribute;
    attribute.name = "Name";
    attribute.value = name;
    result.attributes.push_back(attribute);
    return result;
}

void test_list() {
    std::vector<XmlNode> first;
    first.push_back(node("Flare", {}, {node("Diffuse", " 0.5, 0.25,2 "), node("Radius", " 30.0 "), node("Fraction", " -0.1 "),
        node("Slot_X", " 1 "), node("Slot_Y", " 0 "), node("Num_Slots", " 2 ")}));
    first.push_back(node("Flare", {}, {node("Radius", "1"), node("Num_Slots", "0")}));
    std::vector<XmlNode> again;
    again.push_back(node("Flare", {}, {node("Radius", "+0.5"), node("Unknown", "1")}));
    std::vector<XmlNode> flares;
    flares.push_back(flare("Eawr_Flare", std::move(first)));
    flares.push_back(flare("Other", {}));
    flares.push_back(flare("EAWR_FLARE", std::move(again)));
    const auto list = space::read_lens_flares(node("LensFlares", {}, std::move(flares)));
    expect(list.flares.size() == 2U, "LFL-01: the two entries of one name are one flare");
    const auto* found = list.find("eawr_flare");
    expect(found != nullptr && found->parts.size() == 2U, "LFL-01: the later entry adds its part");
    expect(list.notes.size() == 1U, "the part without a texture cell is left out and told");
    expect(list.find("missing") == nullptr, "an unknown name gives no flare");
    if (found == nullptr || found->parts.size() != 2U) return;
    const auto& part = found->parts.front();
    expect(part.colour == std::array<float, 3>{0.5F, 0.25F, 2.0F}, "the colour keeps a value above 1");
    expect(part.radius == 30.0F && part.fraction == -0.1F, "radius and fraction");
    expect(part.slot_x == 1 && part.slot_y == 0 && part.slots == 2, "the cell of the texture");
    const auto& plain = found->parts.back();
    expect(plain.radius == 0.5F && plain.fraction == 0.0F && plain.slots == 1 && plain.colour == std::array<float, 3>{1.0F, 1.0F, 1.0F},
        "a part's unnamed fields keep their defaults");
}

void test_broken_list() {
    const auto part = [](const std::string& radius, const std::string& x, const std::string& y, const std::string& slots) {
        return node("Flare", {}, {node("Radius", radius), node("Slot_X", x), node("Slot_Y", y), node("Num_Slots", slots)});
    };
    std::vector<XmlNode> parts{part("1e100", "0", "0", "1"), part("-1e100", "1", "1", "2"), part("1e999", "0", "0", "1"),
        part("--1e100", "0", "0", "1"), part("+-1e100", "0", "0", "1"),
        part("1", "2", "0", "2"), part("1", "0", "2", "2"), part("1", "-1", "0", "2"), part("1", "0", "0", "0")};
    const auto list = space::read_lens_flares(node("LensFlares", {}, {flare("Odd", std::move(parts))}));
    const auto* odd = list.find("Odd");
    expect(odd != nullptr && odd->parts.size() == 5U && list.notes.size() == 1U, "LFL-02: a part outside the texture's cells is left out, in one note");
    if (odd != nullptr) for (const auto& kept : odd->parts) expect(std::isfinite(kept.radius) && std::abs(kept.radius) <= 1.0e6F, "a huge number is held");
    std::vector<XmlNode> many;
    for (int flares = 0; flares < 3; ++flares) many.push_back(flare("Many", std::vector<XmlNode>(2000U, part("1", "0", "0", "1"))));
    for (int names = 0; names < 1100; ++names) many.push_back(flare("Name" + std::to_string(names), {}));
    const auto bounded = space::read_lens_flares(node("LensFlares", {}, std::move(many)));
    expect(bounded.flares.size() == 1024U && bounded.flares.front().parts.size() == 4096U && bounded.notes.size() == 1U, "the list is bounded");
}

void test_strength() {
    const auto at = [](const double degrees) { return space::lens_flare_strength(std::cos(degrees * 3.14159265358979 / 180.0)); };
    expect(at(0.0) == 1.0F, "LFL-05: full strength with the sun in the middle");
    expect(at(60.5) == 0.0F && at(90.0) == 0.0F && at(180.0) == 0.0F, "LFL-05: nothing from 60 degrees on");
    expect(at(59.0) > 0.0F && at(59.0) < 0.01F, "LFL-05: and it begins without a step");
    expect(std::abs(at(std::acos(0.75) * 180.0 / 3.14159265358979) - 0.5F) < 1.0e-4F, "LFL-05: half way at three quarters");
    expect(at(20.0) > at(30.0) && at(30.0) > at(50.0), "it falls steadily");
}

void test_follow() {
    expect(space::lens_flare_follow(0.1F, 0.9F, 0.001) == 0.9F, "LFL-06: up at once");
    expect(std::abs(space::lens_flare_follow(1.0F, 0.2F, 0.1) - 0.8F) < 1.0e-6F, "LFL-06: down by 2 a second");
    expect(space::lens_flare_follow(1.0F, 0.9F, 0.4) == 0.9F, "LFL-06: not below the target");
    expect(space::lens_flare_follow(1.0F, 0.2F, 0.0) < 1.0F, "LFL-06: a frame without time still moves");
    expect(space::lens_flare_follow(1.0F, 0.0F, 0.001) == 0.0F, "LFL-06: out at once");
}
} // namespace

int main() {
    test_list();
    test_broken_list();
    test_strength();
    test_follow();
    return checker.finish();
}
