// #8608 P1, LSL-P1 / AU-80..82: every float tag read through Object::fixed() takes the retail parse (leading number,
// text reads 0, a huge value saturates, empty/TBD/whitespace keeps the earlier or default value), never an
// unresolved row. Eight inputs plus a clean control run through required and optional hardpoint tags.
#include "unit_tables_support.hpp"
#include "eawr/assets/assets.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/core/load_note.hpp"
#include "eawr/sim/tactical/abilities.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/world.hpp"
#include "eawr/skirmish/start.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <tuple>
#include <vector>

namespace unit_tables_test_support {
namespace { int failure_count = 0; }
int& failures = failure_count;
void expect(const bool condition, const std::string_view message) {
    if (!condition) { ++failures; std::cerr << "FAIL: " << message << '\n'; }
}
}

namespace {
using namespace unit_tables_test_support;

struct Case { std::string_view text; bool placeholder; };
// empty, whitespace, TBD, text, trailing text, huge, negative, typo/suffix, and one clean control.
constexpr Case cases[] = {
    {"", true}, {"   ", true}, {"TBD", true}, {"abc", false}, {"130.0.0", false}, {"999999999999999", false},
    {"-3.5", false}, {"37.5f", false}, {"175.0", false},
};

struct Field { std::string_view tag; std::string_view authored; bool required; };
constexpr Field fields[] = {
    {"Fire_Cone_Width", "175.0", true}, {"Fire_Cone_Height", "160.0", true},
    {"Fire_Min_Recharge_Seconds", "3.0", true}, {"Fire_Max_Recharge_Seconds", "4.0", true},
    {"Fire_Range_Distance", "1100.0", true}, {"Fire_Pulse_Delay_Seconds", "0.2", false},
};

std::string replace_value(std::string xml, const std::string_view tag, const std::string_view authored, const std::string_view text) {
    const std::string open = "<" + std::string(tag) + ">" + std::string(authored) + "</" + std::string(tag) + ">";
    const auto at = xml.find(open);
    expect(at != std::string::npos, "fixture hardpoint has the authored tag");
    if (at != std::string::npos)
        xml.replace(at, open.size(), "<" + std::string(tag) + ">" + std::string(text) + "</" + std::string(tag) + ">");
    return xml;
}

const std::optional<Fixed>& read(const eawr::units::Weapon& weapon, const std::string_view tag) {
    if (tag == "Fire_Cone_Width") return weapon.cone_width_degrees;
    if (tag == "Fire_Cone_Height") return weapon.cone_height_degrees;
    if (tag == "Fire_Min_Recharge_Seconds") return weapon.min_recharge_seconds;
    if (tag == "Fire_Max_Recharge_Seconds") return weapon.max_recharge_seconds;
    if (tag == "Fire_Range_Distance") return weapon.range;
    return weapon.pulse_delay_seconds;
}

// Whether the combat table must keep a parsed weapon value at an edge (and say so): a range or cone that is the saturated
// read of a number beyond Q24, or a timing that is negative or above the table limit (DEV-47).
bool clamp_expected(const std::string_view tag, const std::optional<eawr::data::retail::FloatValue>& parsed) {
    if (!parsed) return false;
    const auto raw = parsed->value.raw();
    if (tag == "Fire_Cone_Width" || tag == "Fire_Cone_Height" || tag == "Fire_Range_Distance")
        return raw == std::numeric_limits<std::int64_t>::max() || raw == -std::numeric_limits<std::int64_t>::max();
    if (raw < 0) return true;
    const std::int64_t factor = tag == "Fire_Pulse_Delay_Seconds" ? eawr::sim::tactical::logical_frames_per_second : 100;
    return raw / Fixed::scale >= static_cast<std::int64_t>(eawr::sim::tactical::max_recharge_hundredths) / factor + 1;
}

bool has_clamp_note(const std::vector<eawr::core::LoadNote>& notes, const std::string_view tag) {
    return std::any_of(notes.begin(), notes.end(), [&](const eawr::core::LoadNote& note) {
        return note.code == "EAWR-LOAD-0253" && note.tag == tag && note.object.find("Test_Frigate") != std::string::npos
            && note.action == eawr::core::LoadAction::clamped && !note.message.empty();
    });
}

void boundary(const Case& test) {
    std::cerr << "float input: [" << test.text << "]\n";
    const auto parsed = eawr::data::retail::float_value(test.text);
    expect(parsed.has_value() == !test.placeholder, "shared parser: only a placeholder has no value");
    TempTree tree;
    write_fixture(tree.root, units_xml("3600", "Unit_Select_Test"));
    std::string points{hardpoints_xml};
    for (const auto& field : fields) points = replace_value(std::move(points), field.tag, field.authored, test.text);
    write(tree.root / "XML" / "eawr_hardpoints.xml", points);
    const auto loaded = load(tree.root, models(-40.0F));
    expect(loaded.tables.has_value(), "a float input never refuses the table load");
    if (!loaded.tables) return;
    const auto& tables = *loaded.tables;
    const auto* ship = tables.find("Test_Frigate");
    expect(ship && !ship->hardpoints.empty() && ship->hardpoints.front().weapon, "the weapon hardpoint survives");
    if (!ship || ship->hardpoints.empty() || !ship->hardpoints.front().weapon) return;
    const auto& weapon = *ship->hardpoints.front().weapon;
    // A saturated recharge, range or cone keeps the unit: the combat table still binds and the weapon survives (#8608).
    eawr::core::LoadNoteBuffer load_notes;
    // SKP-03: the lenient policy the game loads with keeps a timing the table cannot hold at its edge.
    std::vector<eawr::core::Diagnostic> skipped;
    const auto combat = eawr::units::combat_table(tables, eawr::units::ContentErrors::skip_object, &skipped, &load_notes);
    expect(static_cast<bool>(combat), "a float input never refuses the combat table");
    if (combat) {
        const auto* profile = combat.value().find(eawr::assets::object_type_crc("Test_Frigate"));
        // SKP-16: a negative or over-wide cone (or a negative range) within Q24 drops that weapon, not the unit.
        const bool dropped = parsed && parsed->value.raw() != std::numeric_limits<std::int64_t>::max()
            && (parsed->value.raw() < 0 || parsed->value.raw() > 720 * Fixed::scale);
        expect(profile && (dropped || !profile->weapons.empty()), "the weapon unit stays in the combat table");
    }
    eawr::core::LoadNoteCollector collector;
    collector.merge(load_notes);
    const auto captured = collector.snapshot();
    for (const auto& field : fields) {
        const std::string tag(field.tag);
        expect(!has_row(tables.unresolved, "HP_Test_Laser", tag), tag + ": a float coercion is never an unresolved row");
        const auto& value = read(weapon, field.tag);
        if (test.placeholder) {
            expect(!value.has_value(), tag + ": an empty, whitespace or TBD value leaves the value unset (AU-80)");
            if (field.required)
                expect(has_row(tables.notes, "HP_Test_Laser", tag), tag + ": a required placeholder is a note, not a refusal row");
        } else {
            expect(value.has_value() && parsed && *value == parsed->value, tag + ": the value is the retail float parse");
            const bool noted = has_row(tables.notes, "HP_Test_Laser", tag);
            // `37.5f` carries the ordinary C suffix, so it needs no note; any other inexact read does.
            expect(noted == (parsed && !parsed->exact && test.text != "37.5f"), tag + ": exactly the coerced reads leave a note");
            // An edge the combat table keeps (a negative value, a saturated one) is its own note in the load summary (DEV-47).
            expect(has_clamp_note(captured, field.tag) == clamp_expected(field.tag, parsed),
                tag + ": exactly the values kept at a combat table edge leave a load note");
        }
    }
    if (!test.placeholder && test.text == "175.0") {
        // The clean control reads as before: Q24 175.0.
        expect(weapon.cone_width_degrees && weapon.cone_width_degrees->raw() == 175 * Fixed::scale, "control: clean decimal unchanged");
    }
}

// A valid mod range above the combat distance bound (2^18 units) passes as authored, with no note: only the saturated read of
// a number beyond Q24 is kept at the bound (DEV-47).
void large_valid_range_is_kept() {
    TempTree tree;
    write_fixture(tree.root, units_xml("3600", "Unit_Select_Test"));
    std::string points{hardpoints_xml};
    points = replace_value(std::move(points), "Fire_Range_Distance", "1100.0", "300000.0");
    write(tree.root / "XML" / "eawr_hardpoints.xml", points);
    const auto loaded = load(tree.root, models(-40.0F));
    expect(loaded.tables.has_value(), "a large valid range loads");
    if (!loaded.tables) return;
    eawr::core::LoadNoteBuffer load_notes;
    const auto combat = eawr::units::combat_table(*loaded.tables, eawr::units::ContentErrors::strict, nullptr, &load_notes);
    expect(static_cast<bool>(combat), "a large valid range keeps the combat table");
    if (!combat) return;
    const auto* profile = combat.value().find(eawr::assets::object_type_crc("Test_Frigate"));
    expect(profile && !profile->weapons.empty() && profile->weapons.front().range.raw() == 300000 * Fixed::scale,
        "a valid range above 2^18 units is not cut");
    eawr::core::LoadNoteCollector collector;
    collector.merge(load_notes);
    expect(!has_clamp_note(collector.snapshot(), "Fire_Range_Distance"), "a valid large range leaves no clamp note");
}

// A tag authored on no layer at all stays the required-tag row (data error), unlike an authored placeholder.
void absent_required_is_still_a_row() {
    TempTree tree;
    write_fixture(tree.root, units_xml("3600", "Unit_Select_Test"));
    std::string points{hardpoints_xml};
    const std::string cone = "  <Fire_Cone_Width>175.0</Fire_Cone_Width>\n";
    const auto at = points.find(cone);
    expect(at != std::string::npos, "fixture has the cone line");
    if (at == std::string::npos) return;
    points.erase(at, cone.size());
    write(tree.root / "XML" / "eawr_hardpoints.xml", points);
    const auto loaded = load(tree.root, models(-40.0F));
    expect(loaded.tables && has_row(loaded.tables->unresolved, "HP_Test_Laser", "Fire_Cone_Width"),
        "a required tag that no layer authors is still reported");
}

// #8773: a targeting weight inside the pair list is a float token too: text and `TBD` read 0, a suffix is ignored, and the
// category stays in the list (it used to be dropped with an unresolved row).
void priority_weights() {
    TempTree tree;
    write_fixture(tree.root, units_xml("3600", "Unit_Select_Test"));
    std::size_t replaced = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(tree.root)) {
        if (!entry.is_regular_file()) continue;
        std::string xml;
        {
            std::ifstream stream(entry.path());
            xml.assign(std::istreambuf_iterator<char>(stream), {});
        }
        const std::string_view old = "Transport, 1.0, Bomber, 2.0, Corvette, 3.0, test_fighter, 0.5,";
        const auto at = xml.find(old);
        if (at == std::string::npos) continue;
        xml.replace(at, old.size(), "Transport, 1.5.0, Bomber, TBD, Corvette, abc, test_fighter, 0.5f,");
        write(entry.path(), xml);
        ++replaced;
    }
    expect(replaced == 1, "fixture has one priority set with the four weights");
    const auto loaded = load(tree.root, models(-40.0F));
    expect(loaded.tables.has_value(), "a coerced weight never refuses the table load");
    if (!loaded.tables) return;
    const auto found = std::find_if(loaded.tables->priority_sets.begin(), loaded.tables->priority_sets.end(),
        [](const auto& set) { return set.attack_priorities.size() == 5; });
    expect(found != loaded.tables->priority_sets.end(), "every weight keeps its entry");
    if (found == loaded.tables->priority_sets.end()) return;
    const std::int64_t expected[] = {Fixed::scale + Fixed::scale / 2, 0, 0, Fixed::scale / 2, 4 * Fixed::scale};
    for (std::size_t index = 0; index < 5; ++index)
        expect(found->attack_priorities[index].weight.raw() == expected[index], "the weight is the retail float parse");
    expect(!has_row(loaded.tables->unresolved, found->id, "Attack_Priorities"), "a coerced weight is never an unresolved row");
    expect(has_row(loaded.tables->notes, found->id, "Attack_Priorities"), "a coerced weight leaves a note");
}

// xml_value_leniency_corpus: one synthetic value of each pattern the corpus pass found (docs/research/xml-value-
// leniency.md, section "Values a strict reader refuses"). No mod text: the tags and the shapes only. Later readers
// (nested ability tables, GameConstants, ...) append their rows here, so one test names every pattern that must load.
struct Pattern {
    std::string_view tag;
    std::string_view authored; // the fixture's clean value, replaced in place
    std::string_view corpus;   // the corpus shape
    std::optional<std::int64_t> expected_raw; // nullopt: the value stays unset
};
constexpr std::int64_t half = Fixed::scale / 2;
const Pattern patterns[] = {
    {"Fire_Cone_Height", "160.0", "130.0.0", 130 * Fixed::scale},           // number then text (CT, RemakeCW, Remake4.0)
    {"Fire_Cone_Width", "175.0", "", std::nullopt},                          // empty on a required tag
    {"Fire_Range_Distance", "1100.0", "3000.0.0", 3000 * Fixed::scale},     // typo with a second point
    {"Fire_Min_Recharge_Seconds", "3.0", "37.5.0", 37 * Fixed::scale + half},
    {"Fire_Max_Recharge_Seconds", "4.0", "", std::nullopt},                  // empty on a required tag
    {"Fire_Pulse_Delay_Seconds", "0.2", "O.5", 0},                          // letter O for the zero: text reads 0
};

void corpus() {
    TempTree tree;
    write_fixture(tree.root, units_xml("3600", "Unit_Select_Test"));
    std::string points{hardpoints_xml};
    for (const auto& pattern : patterns) points = replace_value(std::move(points), pattern.tag, pattern.authored, pattern.corpus);
    write(tree.root / "XML" / "eawr_hardpoints.xml", points);
    const auto loaded = load(tree.root, models(-40.0F));
    expect(loaded.tables.has_value(), "corpus: the table loads");
    if (!loaded.tables) return;
    const auto* ship = loaded.tables->find("Test_Frigate");
    expect(ship && !ship->hardpoints.empty() && ship->hardpoints.front().weapon, "corpus: the weapon hardpoint survives");
    if (!ship || ship->hardpoints.empty() || !ship->hardpoints.front().weapon) return;
    const auto& weapon = *ship->hardpoints.front().weapon;
    for (const auto& pattern : patterns) {
        const std::string tag(pattern.tag);
        expect(!has_row(loaded.tables->unresolved, "HP_Test_Laser", tag), "corpus " + tag + ": no pattern is an unresolved row");
        const auto& value = read(weapon, pattern.tag);
        expect(pattern.expected_raw ? value && value->raw() == *pattern.expected_raw : !value.has_value(),
            "corpus " + tag + ": the value reads the way the original reads it");
    }
}

// #8608 P3: the GameConstants scalar readers by registry type (float, integer, boolean, list) take the same inputs.
struct Constant { std::string_view tag; std::string_view authored; char kind; }; // f float, i integer, b boolean, l list
constexpr Constant constants[] = {
    {"Asteroid_Field_Damage", "20", 'f'}, {"MP_Default_Credits", "6000", 'i'},
    {"Auto_Rotate_For_Space_Targeting", "False", 'b'}, {"Diminishing_Firepower", "0, 0.6, 0.3, 0.7, 0.9, 0.9, 1, 1, 2, 1", 'l'},
};

void constants_boundary(const Case& test) {
    std::cerr << "constant input: [" << test.text << "]\n";
    TempTree tree;
    write_fixture(tree.root, units_xml("3600", "Unit_Select_Test"));
    const auto path = tree.root / "XML" / "GameConstants.xml";
    std::string xml;
    {
        std::ifstream stream(path);
        xml.assign(std::istreambuf_iterator<char>(stream), {});
    }
    for (const auto& constant : constants) xml = replace_value(std::move(xml), constant.tag, constant.authored, test.text);
    write(path, xml);
    const auto loaded = load(tree.root, models(-40.0F));
    expect(loaded.tables.has_value(), "a constant input never refuses the table load");
    if (!loaded.tables) return;
    const auto& tables = *loaded.tables;
    for (const auto& constant : constants) {
        const std::string tag(constant.tag);
        expect(!has_row(tables.unresolved, "GameConstants", tag), tag + ": a constant is never an unresolved row");
        const auto found = std::find_if(tables.constants.scalars.begin(), tables.constants.scalars.end(),
            [&](const auto& row) { return row.tag == constant.tag; });
        expect(found != tables.constants.scalars.end(), tag + ": the constant stays in the table");
        if (found == tables.constants.scalars.end()) continue;
        std::optional<std::int64_t> expected;
        bool coerced = false;
        if (constant.kind == 'f') {
            if (const auto value = eawr::data::retail::float_value(test.text)) {
                expected = value->value.raw();
                coerced = !value->exact && test.text != "37.5f";
            }
        } else if (constant.kind == 'i') {
            if (const auto value = eawr::data::retail::integer_value(test.text)) {
                expected = static_cast<std::int64_t>(value->value) * Fixed::scale;
                coerced = !value->exact;
            }
        } else if (constant.kind == 'b') {
            if (const auto flag = eawr::data::retail::boolean(test.text)) expected = *flag ? Fixed::scale : 0;
        }
        expect(found->value.has_value() == expected.has_value() && (!expected || found->value->raw() == *expected),
            tag + ": the constant reads as FoC reads its registry type");
        if (constant.kind == 'l') continue; // a list's entries leave their own durability load note, checked below
        const bool noted = has_row(tables.notes, "GameConstants", tag);
        expect(noted == (test.placeholder || coerced), tag + ": a placeholder or coerced read leaves a note");
    }
    // Diminishing_Firepower list entries: an entry read as the retail float parse does (not the plain `f` form) and a dropped
    // `TBD` entry inside a list each leave an EAWR-LOAD-0126 note in the durability load summary; clean entries and a whole-tag
    // placeholder do not.
    eawr::core::LoadNoteBuffer load_notes;
    const auto durability = eawr::units::durability_table(tables, nullptr, &load_notes);
    expect(static_cast<bool>(durability), "a list input never refuses the durability table");
    eawr::core::LoadNoteCollector collector;
    collector.merge(load_notes);
    const auto captured = collector.snapshot();
    const auto parsed = eawr::data::retail::float_value(test.text);
    // A whole-tag placeholder (empty, whitespace, `TBD`) never reads the list: it keeps the default (AU-80), so no entry is read.
    const bool list_note = !test.placeholder && parsed && !parsed->exact && test.text != "37.5f";
    const bool has_list_note = std::any_of(captured.begin(), captured.end(), [](const eawr::core::LoadNote& note) {
        return note.code == "EAWR-LOAD-0126" && note.tag == "Diminishing_Firepower" && !note.message.empty();
    });
    expect(has_list_note == list_note, "Diminishing_Firepower: exactly a coerced or dropped list entry leaves a load note");
}

// The forms stock gameconstants.xml authors (plain decimals, an `f` suffix, `False`) read exactly as the old strict reader
// read them, with no note and no row: the stock constants rows (tag, text, value) are unchanged. A trailing empty or `TBD`
// occurrence after a real value leaves the real value (AU-80/81); `Tes` and `Nope` read through the boolean rule (AU-82).
void constants_stock_forms() {
    const auto element = [](const std::string_view name, const std::string_view value) {
        return "<" + std::string(name) + ">" + std::string(value) + "</" + std::string(name) + ">";
    };
    struct Row { std::string_view tag; std::string_view authored; std::string_view stock_text; };
    const Row rows[] = {
        {"Asteroid_Field_Damage", "20", "0.5f"}, {"Asteroid_Field_Damage_Rate", "0.20", ".085f"},
        {"Space_Elevated_Vulnerability_Factor", "-3.0", "-50.0f"}, {"Hull_Vs_Hard_Points_Health_Constraint", " 0.2 ", " 0.5 "},
        {"MP_Default_Credits", "6000", "6000"},
    };
    TempTree tree;
    write_fixture(tree.root, units_xml("3600", "Unit_Select_Test"));
    const auto path = tree.root / "XML" / "GameConstants.xml";
    std::string xml;
    {
        std::ifstream stream(path);
        xml.assign(std::istreambuf_iterator<char>(stream), {});
    }
    for (const auto& row : rows) xml = replace_value(std::move(xml), row.tag, row.authored, row.stock_text);
    xml = replace_value(std::move(xml), "Auto_Rotate_For_Space_Targeting", "False", "false");
    // A later empty or TBD occurrence never shadows the real value.
    xml.insert(xml.find("</GameConstants>"), element("Asteroid_Field_Damage", "") + element("Asteroid_Field_Damage", "TBD"));
    write(path, xml);
    const auto loaded = load(tree.root, models(-40.0F));
    expect(loaded.tables.has_value(), "stock forms: the table loads");
    if (!loaded.tables) return;
    const auto& scalars = loaded.tables->constants.scalars;
    const auto find = [&](const std::string_view tag) {
        return std::find_if(scalars.begin(), scalars.end(), [&](const auto& row) { return row.tag == tag; });
    };
    for (const auto& row : rows) {
        auto text = std::string(row.stock_text);
        while (!text.empty() && text.front() == ' ') text.erase(text.begin());
        while (!text.empty() && text.back() == ' ') text.pop_back();
        if (text.back() == 'f') text.pop_back();
        const auto expected = Fixed::from_decimal(text);
        const auto found = find(row.tag);
        expect(expected && found != scalars.end() && found->value && found->value->raw() == expected.value().raw(),
            std::string(row.tag) + ": a stock form reads the same value as the old reader");
        expect(!has_row(loaded.tables->notes, "GameConstants", std::string(row.tag)) || row.tag == "Asteroid_Field_Damage",
            std::string(row.tag) + ": a stock form leaves no note");
    }
    const auto rotate = find("Auto_Rotate_For_Space_Targeting");
    expect(rotate != scalars.end() && rotate->value && rotate->value->raw() == 0, "stock forms: `false` reads 0");
    for (const auto& row : loaded.tables->unresolved) expect(row.owner != "GameConstants", "stock forms: no GameConstants row");
    // The boolean rule for ShouldDisplayPredictionPaths: first letter Y or T, or `1`.
    for (const auto& [text, expected] : {std::pair<std::string_view, bool>{"Tes", true}, {"Nope", false}, {"Yes", true}, {"1", true}, {"0.5", false}}) {
        TempTree other;
        write_fixture(other.root, units_xml("3600", "Unit_Select_Test"));
        const auto other_path = other.root / "XML" / "GameConstants.xml";
        std::string constants;
        {
            std::ifstream stream(other_path);
            constants.assign(std::istreambuf_iterator<char>(stream), {});
        }
        constants.insert(constants.find("</GameConstants>"), element("ShouldDisplayPredictionPaths", text));
        write(other_path, constants);
        const auto result = load(other.root, models(-40.0F));
        expect(result.tables && result.tables->constants.prediction_paths == expected,
            "ShouldDisplayPredictionPaths reads through the boolean rule");
    }
}

// #8608 P2: the nested ability tables take the same float parse. A laser-defence block carries the five float tags the
// corpus found strict ("Defense_Duration_In_Secs" with a huge value), and a long duration caps at the frame limit.
std::string tag_xml(const std::string_view name, const std::string_view value) {
    return "<" + std::string(name) + ">" + std::string(value) + "</" + std::string(name) + ">";
}

void insert_before(std::string& xml, const std::string_view opening, const std::string_view closing, const std::string& fields) {
    const auto begin = xml.find(opening);
    const auto end = xml.find(closing, begin);
    expect(begin != std::string::npos && end != std::string::npos, "fixture insertion has its object");
    if (end != std::string::npos) xml.insert(end, fields);
}

// WLD-02a: the laser defence's two counts are the original's signed 32-bit conversion; nullopt where it cannot hold them.
std::optional<std::uint32_t> converted_frames(const std::optional<eawr::data::retail::FloatValue>& parsed) {
    if (!parsed) return 0;
    const long double frames = static_cast<long double>(parsed->value.raw()) / Fixed::scale * 30.0L;
    if (std::fabs(frames) >= 2147483648.0L) return std::nullopt;
    return frames <= 0 ? 0U : static_cast<std::uint32_t>(frames);
}

void nested_boundary(const Case& test) {
    std::cerr << "nested input: [" << test.text << "]\n";
    const auto parsed = eawr::data::retail::float_value(test.text);
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    std::string fields = "<Abilities SubObjectList=\"Yes\"><Laser_Defense_Ability Name=\"FloatDefense\">";
    for (const auto name : {"Defense_Duration_In_Secs", "Recharge_Time_In_Secs", "Protection_Radius",
            "Projectile_Dist_Travelled", "Laser_Beam_Width"}) fields += tag_xml(name, test.text);
    fields += "</Laser_Defense_Ability></Abilities>";
    insert_before(xml, "<SpaceUnit Name=\"Test_Frigate\">", "</SpaceUnit>", fields);
    write_fixture(tree.root, xml);
    const auto loaded = load(tree.root, models(-40.0F));
    expect(loaded.tables.has_value(), "a nested float input never refuses the table load");
    if (!loaded.tables) return;
    const auto* ship = loaded.tables->find("Test_Frigate");
    expect(ship && !ship->special_abilities.empty(), "the laser defence handler survives");
    if (!ship || ship->special_abilities.empty()) return;
    const auto& defence = ship->special_abilities.front();
    const std::int64_t raw = parsed ? parsed->value.raw() : 0;
    // The ability table bounds the radius (above 0) and the minimum travel (0 and up) to the combat distance bound, so the
    // loader keeps those two at the nearest edge it can with a note (DEV-48); the beam width reads as the retail parse.
    const std::int64_t edge = eawr::sim::tactical::max_combat_distance * Fixed::scale;
    expect(defence.defence_radius.raw() == std::clamp<std::int64_t>(raw, 1, edge)
            && defence.defence_min_travel.raw() == std::clamp<std::int64_t>(raw, 0, edge) && defence.defence_beam_width.raw() == raw,
        "laser defence floats read as the retail parse, the radius and travel kept inside the ability table bounds");
    expect(defence.defence_duration_frames == converted_frames(parsed).value_or(eawr::sim::tactical::max_defence_frames),
        "the laser defence run is the original's frame count: for good where its counter cannot hold it");
    expect(defence.defence_look_frames
            == std::min(converted_frames(parsed).value_or(0U), eawr::sim::tactical::max_ability_frames),
        "the look interval converts the same way: every frame where its counter cannot hold it");
    for (const auto name : {"Defense_Duration_In_Secs", "Recharge_Time_In_Secs", "Protection_Radius",
            "Projectile_Dist_Travelled", "Laser_Beam_Width"})
        expect(!has_row(loaded.tables->unresolved, "Test_Frigate", name), std::string(name) + ": never an unresolved row");
}

// A saturated sensor-jamming duration keeps the jammer: the frame count holds at its field limit, with a note, no row.
void jamming_boundary() {
    for (const auto text : {"999999999999999", "99999999999", "abc", "-3.5"}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        insert_before(xml, "<SpaceUnit Name=\"Test_Frigate\">", "</SpaceUnit>",
            "<Abilities SubObjectList=\"Yes\"><Sensor_Jamming_Ability Name=\"LongJam\"><Activation_Style>Space_Automatic</Activation_Style>"
            + tag_xml("Duration_In_Secs", text) + "</Sensor_Jamming_Ability></Abilities>");
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        expect(loaded.tables.has_value(), "a jamming duration never refuses the table load");
        if (!loaded.tables) continue;
        const auto* ship = loaded.tables->find("Test_Frigate");
        expect(ship && !ship->special_abilities.empty(), "the jammer handler survives");
        expect(!has_row(loaded.tables->unresolved, "Test_Frigate", "Duration_In_Secs"), "a jamming duration is never an unresolved row");
        if (ship && !ship->special_abilities.empty() && std::string_view{text}.starts_with("9999999999"))
            expect(ship->special_abilities.front().jamming_duration_frames > 0, "a huge jamming duration keeps a positive window");
    }
}

// The corpus patterns of the nested readers: a long duration, an angle with a stray minus, a size with a suffix.
void corpus_nested() {
    {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        insert_before(xml, "<SpaceUnit Name=\"Test_Frigate\">", "</SpaceUnit>",
            "<Abilities SubObjectList=\"Yes\"><Laser_Defense_Ability Name=\"LongDefense\">"
            + tag_xml("Defense_Duration_In_Secs", "999999999999999") + "</Laser_Defense_Ability></Abilities>");
        const std::string squadron = "<Squadron Name=\"Test_Squadron\">";
        const auto at = xml.find(squadron);
        expect(at != std::string::npos, "corpus: the fixture has its squadron");
        if (at != std::string::npos) xml.insert(at + squadron.size(), tag_xml("Max_Squad_Size", "1s"));
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        expect(loaded.tables.has_value(), "corpus: the nested table loads");
        if (loaded.tables) {
            const auto* ship = loaded.tables->find("Test_Frigate");
            expect(ship && !ship->special_abilities.empty()
                && ship->special_abilities.front().defence_duration_frames == eawr::sim::tactical::max_defence_frames,
                "corpus Defense_Duration_In_Secs: a 1e15 duration is a shield that stays up");
            const auto* squadron_type = loaded.tables->find("Test_Squadron");
            expect(squadron_type && squadron_type->max_squad_size == 1 && !has_row(loaded.tables->unresolved, "Test_Squadron", "Max_Squad_Size"),
                "corpus Max_Squad_Size: `1s` reads 1 and keeps the squadron");
        }
    }
    for (const auto& [angle, x, y, z] : {std::tuple<std::string_view, std::int64_t, std::int64_t, std::int64_t>{"- 0.0, 0.0, 0.0", 0, 0, 0},
             {"0, abc, 3", 0, 0, 3}, {"1, 2", 1, 2, 0}}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const std::string old = "HP_Test_Laser";
        for (auto at = xml.find(old); at != std::string::npos; at = xml.find(old, at + 1)) xml.replace(at, old.size(), "HP_Angle_Turret");
        write_fixture(tree.root, xml);
        std::string points{hardpoints_xml};
        points.insert(points.find("</HardPoints>"),
            "<HardPoint Name=\"HP_Angle_Turret\"><Variant_Of_Existing_Type>HP_Test_Laser</Variant_Of_Existing_Type>"
            "<Is_Turret>Yes</Is_Turret><Turret_Bone_Name>Yaw_Test</Turret_Bone_Name><Barrel_Bone_Name>Pitch_Test</Barrel_Bone_Name>"
            + tag_xml("Turret_Rest_Angle", angle) + "</HardPoint>");
        write(tree.root / "XML" / "eawr_hardpoints.xml", points);
        const auto loaded = load(tree.root, models(-40.0F));
        expect(loaded.tables.has_value(), "corpus: the turret fixture loads");
        if (!loaded.tables) continue;
        const auto* ship = loaded.tables->find("Test_Frigate");
        expect(ship && !ship->hardpoints.empty() && ship->hardpoints.front().manual_is_turret, "corpus: the turret hardpoint survives");
        if (!ship || ship->hardpoints.empty()) continue;
        const auto& rest = ship->hardpoints.front().manual_rest;
        expect(rest.x.raw() == x * Fixed::scale && rest.y.raw() == y * Fixed::scale && rest.z.raw() == z * Fixed::scale,
            "corpus Turret_Rest_Angle: entries read one by one, a stray minus or text reads 0");
        expect(!has_row(loaded.tables->unresolved, "HP_Angle_Turret", "Turret_Rest_Angle"), "corpus Turret_Rest_Angle: never an unresolved row");
    }
}

// #8608 P8 (LSA-P1): Tactical_Build_Time_Seconds is an unsigned integer tag, so a fraction truncates (`12.5` reads 12).
void whole_boundary(const std::string_view text) {
    std::cerr << "integer-tag input: [" << text << "]\n";
    const auto parsed = eawr::data::retail::integer_value(text);
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    insert_before(xml, "<SpaceUnit Name=\"Test_Frigate\">", "</SpaceUnit>", tag_xml("Tactical_Build_Time_Seconds", text));
    write_fixture(tree.root, xml);
    const auto loaded = load(tree.root, models(-40.0F));
    expect(loaded.tables.has_value(), "an integer-tag input never refuses the table load");
    if (!loaded.tables) return;
    const auto* ship = loaded.tables->find("Test_Frigate");
    expect(ship != nullptr, "the unit survives");
    if (!ship) return;
    const auto& seconds = ship->production.build_time_seconds;
    expect(seconds.has_value() == parsed.has_value()
        && (!parsed || seconds->raw() == static_cast<std::int64_t>(parsed->value) * Fixed::scale),
        "the build time keeps its whole part: a fraction truncates toward zero");
    expect(!has_row(loaded.tables->unresolved, "Test_Frigate", "Tactical_Build_Time_Seconds"), "never an unresolved row");
    // Every coerced read (a fraction, trailing text, a saturated value) leaves a note; an exact integer and a placeholder do not.
    expect(has_row(loaded.tables->notes, "Test_Frigate", "Tactical_Build_Time_Seconds") == (parsed && !parsed->exact),
        "exactly a coerced integer read leaves a note (12.5 included)");
    if (text == "12.5") expect(seconds && seconds->raw() == 12 * Fixed::scale, "12.5 seconds builds in 12");
}

// The ability table must still load the type: a handler value the table cannot hold (a huge or zero laser-defence radius, a
// negative or inverted corrupt-systems range) is kept at the nearest edge with a note, never a dropped type (#8608 P2).
// The unit tables, the ability table and its profile are all checked, so "permanent shield" is proven past the loader.
const eawr::sim::tactical::UnitAbilityProfile* ability_profile(const eawr::sim::tactical::AbilityTable& table) {
    return table.find(eawr::assets::object_type_crc("Test_Frigate"));
}

void add_frigate_ability(std::string& xml, const std::string_view unit_ability, const std::string_view handler) {
    const auto close = xml.find("</Unit_Abilities_Data>");
    expect(close != std::string::npos, "the fixture frigate has its ability block");
    if (close == std::string::npos) return;
    xml.insert(close, std::string(unit_ability));
    const auto end = xml.find("</SpaceUnit>", close);
    expect(end != std::string::npos, "the fixture frigate ends");
    if (end != std::string::npos) xml.insert(end, "<Abilities SubObjectList=\"Yes\">" + std::string(handler) + "</Abilities>");
}

void laser_defence_ability_table() {
    struct Row { std::string_view duration, radius; std::int64_t radius_raw; bool noted; };
    const std::int64_t edge = eawr::sim::tactical::max_combat_distance * Fixed::scale;
    const Row rows[] = {
        {"999999999999999", "100", 100 * Fixed::scale, false}, // a 1e15 s shield: up for good (WLD-02a)
        {"2.1", "100", 100 * Fixed::scale, false},
        {"100000", "100", 100 * Fixed::scale, false},          // past an hour and in range: counted as authored
        {"30", "0", 1, true}, {"30", "-3.5", 1, true}, {"30", "999999999999999", edge, true},
    };
    for (const auto& row : rows) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        add_frigate_ability(xml,
            "<Unit_Ability><Type>LASER_DEFENSE</Type><Recharge_Seconds>20</Recharge_Seconds>"
            "<GUI_Activated_Ability_Name>Test_Defence</GUI_Activated_Ability_Name></Unit_Ability>",
            "<Laser_Defense_Ability Name=\"Test_Defence\"><Activation_Style>User_Input</Activation_Style>"
            + tag_xml("Defense_Duration_In_Secs", row.duration) + tag_xml("Recharge_Time_In_Secs", "0.7")
            + tag_xml("Protection_Radius", row.radius) + tag_xml("Projectile_Dist_Travelled", "100")
            + tag_xml("Laser_Beam_Width", "1") + tag_xml("Laser_Beam_Frames", "5")
            + tag_xml("Projectile_Types_Targeted", "MISSILE") + "</Laser_Defense_Ability>");
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        const std::string label = "laser defence radius [" + std::string(row.radius) + "] duration [" + std::string(row.duration) + "]: ";
        expect(loaded.tables.has_value(), label + "the unit tables load");
        if (!loaded.tables) continue;
        const auto abilities = eawr::units::ability_table(*loaded.tables);
        expect(static_cast<bool>(abilities), label + "the ability table binds (the type is not dropped)");
        if (!abilities) continue;
        const auto* profile = ability_profile(abilities.value());
        const auto slot = profile ? eawr::sim::tactical::ability_slot(*profile, eawr::sim::tactical::AbilityKind::laser_defense)
                                  : std::nullopt;
        expect(slot.has_value(), label + "the laser defence ability stays in the ability table");
        if (!slot) continue;
        const auto& ability = profile->abilities[*slot];
        const auto handler = std::find_if(profile->special.begin(), profile->special.end(), [](const auto& entry) {
            return entry.kind == eawr::sim::tactical::SpecialAbilityKind::laser_defense;
        });
        expect(handler != profile->special.end() && handler->defence_radius.raw() == row.radius_raw,
            label + "the radius is kept at the edge the table holds");
        if (row.duration == "999999999999999")
            expect(ability.expiration_frames == eawr::sim::tactical::max_defence_frames,
                label + "a 1e15 s defence is a shield that stays up");
        if (row.duration == "2.1")
            expect(handler != profile->special.end() && handler->defence_duration_frames == 62 && handler->defence_look_frames == 21,
                label + "TC-05: both defence clocks truncate binary32 products");
        if (row.duration == "100000") expect(ability.expiration_frames == 3000000U, label + "a long run is not cut to an hour");
        expect(has_row(loaded.tables->notes, "Test_Frigate", "Protection_Radius") == row.noted,
            label + "exactly an edge value leaves a note");
        expect(!has_row(loaded.tables->unresolved, "Test_Frigate", "Protection_Radius"), label + "never an unresolved row");
    }
}

void corrupt_systems_ability_table() {
    struct Row { std::string_view min_range, max_range, drain; std::int64_t min_raw, max_raw; };
    const std::int64_t edge = eawr::sim::tactical::max_combat_distance * Fixed::scale;
    const Row rows[] = {
        {"-5", "100", "30", 0, 100 * Fixed::scale},                                  // a negative range reads 0
        {"10", "999999999999999", "30", 10 * Fixed::scale, edge},                    // a saturated range takes the bound
        {"50", "10", "30", 10 * Fixed::scale, 10 * Fixed::scale},                    // an inverted pair: min lowered to max
        {"10", "100", "-30", 10 * Fixed::scale, 100 * Fixed::scale},                 // a negative drain reads 0
    };
    for (const auto& row : rows) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        add_frigate_ability(xml,
            "<Unit_Ability><Type>CORRUPT_SYSTEMS</Type><Recharge_Seconds>20</Recharge_Seconds>"
            "<GUI_Activated_Ability_Name>Test_Corrupt</GUI_Activated_Ability_Name>"
            "<Area_Effect_Decal_Distance>100</Area_Effect_Decal_Distance></Unit_Ability>",
            "<Corrupt_Systems_Ability Name=\"Test_Corrupt\"><Activation_Style>User_Input</Activation_Style>"
            + tag_xml("Activation_Min_Range", row.min_range) + tag_xml("Activation_Max_Range", row.max_range)
            + tag_xml("Duration_In_Seconds", "2.1") + tag_xml("Shield_Drain_Per_Second", row.drain)
            + tag_xml("Inaccuracy_Radius", "10") + "</Corrupt_Systems_Ability>");
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        const std::string label = "corrupt range [" + std::string(row.min_range) + ", " + std::string(row.max_range)
            + "] drain [" + std::string(row.drain) + "]: ";
        expect(loaded.tables.has_value(), label + "the unit tables load");
        if (!loaded.tables) continue;
        const auto abilities = eawr::units::ability_table(*loaded.tables);
        expect(static_cast<bool>(abilities), label + "the ability table binds (the type is not dropped)");
        if (!abilities) continue;
        const auto* profile = ability_profile(abilities.value());
        expect(profile && eawr::sim::tactical::ability_slot(*profile, eawr::sim::tactical::AbilityKind::corrupt_systems).has_value(),
            label + "the corrupt-systems ability stays in the ability table");
        if (!profile) continue;
        const auto handler = std::find_if(profile->special.begin(), profile->special.end(), [](const auto& entry) {
            return entry.kind == eawr::sim::tactical::SpecialAbilityKind::corrupt_systems;
        });
        expect(handler != profile->special.end() && handler->corrupt_duration_frames == 62
                && handler->corrupt_min_range.raw() == row.min_raw
                && handler->corrupt_max_range.raw() == row.max_raw && handler->corrupt_drain_per_frame.raw() >= 0,
            label + "the ranges are kept at the edges the table holds");
        expect(has_row(loaded.tables->notes, "Test_Frigate", "Activation_Min_Range")
                || has_row(loaded.tables->notes, "Test_Frigate", "Activation_Max_Range")
                || has_row(loaded.tables->notes, "Test_Frigate", "Shield_Drain_Per_Second"),
            label + "the edge leaves a note");
    }
}

// WAB-70: FoC's load check resets negative buzz-droid values to 0 and swaps the radii when the damage radius is the larger.
void buzz_droids_ability_table() {
    struct Row { std::string_view min_range, max_range, chase, damage, seconds; std::int64_t min, max, chase_units, damage_units;
        std::uint32_t frames; std::string_view noted; };
    const Row rows[] = {
        {"5", "400", "300", "175", "1", 5, 400, 300, 175, 30, ""}, // the stock values stay
        {"-5", "400", "300", "175", "1", 0, 400, 300, 175, 30, "Activation_Min_Range"},
        {"5", "-400", "300", "175", "1", 5, 0, 300, 175, 30, "Activation_Max_Range"},
        {"5", "400", "300", "175", "-1", 5, 400, 300, 175, 0, "Activation_Time_In_Seconds"},
        {"5", "400", "300", "-175", "1", 5, 400, 300, 0, 30, "Damage_Radius"},
        {"5", "400", "-300", "175", "1", 5, 400, 175, 0, 30, "Chase_Radius"}, // reset to 0, then the smaller of the two
        {"5", "400", "100", "250", "1", 5, 400, 250, 100, 30, "Damage_Radius"},
        {"5", "400", "175", "175", "1", 5, 400, 175, 175, 30, ""},
    };
    for (const auto& row : rows) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        add_frigate_ability(xml,
            "<Unit_Ability><Type>BUZZ_DROIDS</Type><Recharge_Seconds>60</Recharge_Seconds>"
            "<GUI_Activated_Ability_Name>Test_Buzz</GUI_Activated_Ability_Name></Unit_Ability>",
            "<Buzz_Droids_Ability Name=\"Test_Buzz\"><Activation_Style>User_Input</Activation_Style><Object_Type>Test_Frigate</Object_Type>"
            + tag_xml("Activation_Min_Range", row.min_range) + tag_xml("Activation_Max_Range", row.max_range)
            + tag_xml("Chase_Radius", row.chase) + tag_xml("Damage_Radius", row.damage)
            + tag_xml("Activation_Time_In_Seconds", row.seconds) + tag_xml("Enemy_Damage_Per_Second", "23")
            + tag_xml("Own_Damage_Per_Second", "3") + "</Buzz_Droids_Ability>");
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        const std::string label = "buzz droids range [" + std::string(row.min_range) + ", " + std::string(row.max_range) + "] radii ["
            + std::string(row.chase) + ", " + std::string(row.damage) + "] time [" + std::string(row.seconds) + "]: ";
        expect(loaded.tables.has_value(), label + "the unit tables load");
        if (!loaded.tables) continue;
        const auto abilities = eawr::units::ability_table(*loaded.tables);
        expect(static_cast<bool>(abilities), label + "the ability table binds");
        if (!abilities) continue;
        const auto* profile = ability_profile(abilities.value());
        const auto slot = profile ? eawr::sim::tactical::ability_slot(*profile, eawr::sim::tactical::AbilityKind::buzz_droids) : std::nullopt;
        expect(slot.has_value() && profile->abilities[*slot].buzz, label + "the buzz droids stay in the ability table");
        if (!slot || !profile->abilities[*slot].buzz) continue;
        const auto& buzz = *profile->abilities[*slot].buzz;
        expect(buzz.min_range.raw() == row.min * Fixed::scale && buzz.max_range.raw() == row.max * Fixed::scale
                && buzz.chase_radius.raw() == row.chase_units * Fixed::scale && buzz.damage_radius.raw() == row.damage_units * Fixed::scale
                && buzz.activation_frames == row.frames, label + "the values are FoC's");
        for (const std::string_view tag : {"Activation_Min_Range", "Activation_Max_Range", "Activation_Time_In_Seconds", "Chase_Radius", "Damage_Radius"}) {
            if (row.chase == "-300" && tag == "Damage_Radius") continue; // the swap after the reset is noted too
            expect(has_row(loaded.tables->notes, "Test_Frigate", std::string(tag)) == (tag == row.noted), label + "only the changed value leaves a note");
        }
    }
}

// The integer tags (Number_Of_Bombs, Stacking_Category, Weapon_Index) take the C integer parse: `2.5` reads 2, text reads 0.
void integer_ability_tags() {
    for (const auto& [text, expected] : {std::pair<std::string_view, std::uint32_t>{"12", 12}, {"2.5", 2}, {"7abc", 7}}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const auto begin = xml.find("<Unit_Abilities_Data");
        const auto end = xml.find("</Unit_Abilities_Data>", begin) + std::string_view{"</Unit_Abilities_Data>"}.size();
        xml.replace(begin, end - begin, std::string(R"xml(<Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability>
        <Type>CLUSTER_BOMB</Type><Recharge_Seconds>50</Recharge_Seconds><Supports_Autofire>True</Supports_Autofire>
        <GUI_Activated_Ability_Name>Test_Cluster</GUI_Activated_Ability_Name><Effective_Radius>999</Effective_Radius>
        </Unit_Ability></Unit_Abilities_Data><Abilities SubObjectList="Yes"><Cluster_Bomb_Ability Name="Test_Cluster">
        <Activation_Style>User_Input</Activation_Style><Bomb_Type>Proj_Test_Small</Bomb_Type>)xml")
            + tag_xml("Number_Of_Bombs", text) + "<Detonation_Time_In_Secs>1.5</Detonation_Time_In_Secs></Cluster_Bomb_Ability></Abilities>");
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        const std::string label = "Number_Of_Bombs [" + std::string(text) + "]: ";
        expect(loaded.tables.has_value(), label + "loads");
        if (!loaded.tables) continue;
        expect(!has_row(loaded.tables->unresolved, "Test_Frigate", "Number_Of_Bombs"), label + "never an unresolved row");
        const auto abilities = eawr::units::ability_table(*loaded.tables, {});
        expect(static_cast<bool>(abilities), label + "the ability table binds");
        if (!abilities) continue;
        const auto* profile = ability_profile(abilities.value());
        const auto slot = profile ? eawr::sim::tactical::ability_slot(*profile, eawr::sim::tactical::AbilityKind::cluster_bomb)
                                  : std::nullopt;
        expect(slot.has_value(), label + "the cluster bomb ability stays in the ability table");
        if (!slot) continue;
        const auto& ability = profile->abilities[*slot];
        expect(ability.spawned && ability.spawned->ring_count == expected, label + "the bomb count is the C integer parse");
    }
}

// ---- #8608: a reach or craft value beyond Q24 must load and fight ----
namespace tactical = eawr::sim::tactical;
constexpr std::string_view beyond = "999999999999999";

void replace_once(std::string& text, const std::string_view old, const std::string_view fresh) {
    const auto at = text.find(old);
    expect(at != std::string::npos, "reach fixture has the replaced text: " + std::string(old));
    if (at != std::string::npos) text.replace(at, old.size(), fresh);
}

// Loads the battle content the game binds, then orders one frigate to attack a hostile with a soft footprint radius at
// `ahead` and steps the real session until it has fired: the launch adds that radius to the shot's travel. Returns
// whether it fired; `required` makes a silent gun, or one that cannot be launched, a failure.
bool fight(const eawr::units::UnitTables& tables, const std::string& label, const bool defend, const Vec3 ahead,
           const bool required = true) {
    const std::array<tactical::PlayerId, 1> humans{1};
    std::vector<eawr::core::Diagnostic> skipped;
    const auto content = eawr::skirmish::session_content(tables, humans, {}, eawr::units::ContentErrors::strict, &skipped);
    expect(static_cast<bool>(content), label + "the battle content loads");
    if (!content) { std::cerr << content.error().message << '\n'; return false; }
    const auto frigate = eawr::assets::object_type_crc("Test_Frigate");
    tactical::TacticalSetup setup;
    setup.seed = 10652;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    const eawr::sim::math::Quat west{Fixed{}, Fixed{}, Fixed::from_raw(Fixed::scale), Fixed{}};
    setup.units = {{1, frigate, 1, Vec3{}, eawr::sim::math::identity_quat(), {}}, {2, frigate, 2, ahead, west, {}}};
    auto created = tactical::TacticalSession::create(setup, content.value().sensors, content.value().durability,
        content.value().motion, std::nullopt, content.value().combat, {}, content.value().abilities);
    expect(static_cast<bool>(created), label + "the session starts");
    if (!created) { std::cerr << created.error().message << '\n'; return false; }
    auto session = std::move(created).value();
    if (defend) {
        expect(static_cast<bool>(session.submit({{0, 1, 0}, {1},
            tactical::AbilityPayload{tactical::AbilityKind::defend, tactical::AbilityAction::activate}})),
            label + "the ability activates");
    }
    expect(static_cast<bool>(session.submit({{0, 1, 1}, {1}, tactical::AttackPayload{2}})), label + "the attack is ordered");
    const eawr::sim::InlineExecutor executor;
    unsigned fired = 0, dropped = 0;
    // Until the frigate has fired, then on while the shots fly: a launch or a flight that fails only later shows here.
    for (unsigned tick = 0, after = 0; tick < 300 && after < 60; ++tick) {
        const auto stepped = session.step(executor);
        expect(static_cast<bool>(stepped), label + "the step succeeds");
        if (!stepped) { std::cerr << stepped.error().message << '\n'; return false; }
        for (const auto& event : stepped.value().snapshot->combat_events()) {
            if (event.kind == tactical::CombatEventKind::weapon_fired && event.shooter == 1) ++fired;
            if (event.kind == tactical::CombatEventKind::projectile_expired
                && event.outcome == static_cast<std::uint32_t>(tactical::ProjectileExpiryReason::rocket_path_exhausted))
                ++dropped;
        }
        if (fired != 0) ++after;
    }
    if (required) {
        expect(fired != 0, label + "the frigate fires");
        // A rocket whose path cannot be built is dropped without failing the step: the expiry reason shows it.
        expect(dropped == 0, label + "every rocket keeps a path to fly");
    }
    return fired != 0;
}

// A target position the unmodified fixture's gun fires at, so every case below really launches.
std::optional<Vec3> firing_position() {
    TempTree tree;
    write_fixture(tree.root, units_xml("3600", "Unit_Select_Test"));
    const auto loaded = load(tree.root, models(-40.0F));
    expect(loaded.tables.has_value(), "control: the unit tables load");
    if (!loaded.tables) return std::nullopt;
    const auto far = Fixed::from_raw(300 * Fixed::scale);
    const auto near = Fixed::from_raw(-300 * Fixed::scale);
    for (const auto& position : {Vec3{far, Fixed{}, Fixed{}}, Vec3{near, Fixed{}, Fixed{}}, Vec3{Fixed{}, far, Fixed{}},
             Vec3{Fixed{}, near, Fixed{}}}) {
        if (fight(*loaded.tables, "control: ", false, position, false)) return position;
    }
    expect(false, "control: the stock fixture's frigate fires at one of the four sides");
    return std::nullopt;
}

void reach_launch() {
    const auto ahead = firing_position();
    if (!ahead) return;
    const std::int64_t edge = tactical::max_combat_distance * Fixed::scale;
    enum class Source { fire_range, attack_distance, flight_distance, ability_distance };
    for (const auto source : {Source::fire_range, Source::attack_distance, Source::flight_distance, Source::ability_distance}) {
        const std::string label = source == Source::fire_range ? "Fire_Range_Distance: "
            : source == Source::attack_distance ? "Targeting_Max_Attack_Distance: "
            : source == Source::flight_distance ? "Projectile_Max_Flight_Distance: " : "ability Targeting_Max_Attack_Distance: ";
        std::cerr << "reach: " << label << '\n';
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        std::string points{hardpoints_xml};
        if (source == Source::fire_range) {
            replace_once(points, "<Fire_Range_Distance>1100.0</Fire_Range_Distance>",
                tag_xml("Fire_Range_Distance", beyond));
        } else if (source == Source::attack_distance) {
            replace_once(xml, "<Targeting_Max_Attack_Distance>1000.0</Targeting_Max_Attack_Distance>",
                tag_xml("Targeting_Max_Attack_Distance", beyond));
        } else if (source == Source::flight_distance) {
            // A rocket's path is built to its authored flight distance at launch.
            replace_once(xml, "<Projectile_Category>Laser</Projectile_Category>\n  <Projectile_Max_Flight_Distance>2200.0</Projectile_Max_Flight_Distance>",
                "<Projectile_Category>ROCKET</Projectile_Category>\n  " + tag_xml("Projectile_Max_Flight_Distance", beyond));
        } else {
            replace_once(xml, "<Type>defend</Type>", "<Type>defend</Type>" + tag_xml("Targeting_Max_Attack_Distance", beyond));
        }
        write_fixture(tree.root, xml);
        write(tree.root / "XML" / "eawr_hardpoints.xml", points);
        const auto loaded = load(tree.root, models(-40.0F));
        expect(loaded.tables.has_value(), label + "the unit tables load");
        if (!loaded.tables) continue;
        eawr::core::LoadNoteBuffer load_notes;
        const auto combat = eawr::units::combat_table(*loaded.tables, eawr::units::ContentErrors::strict, nullptr, &load_notes);
        const auto abilities = eawr::units::ability_table(*loaded.tables, std::array<tactical::PlayerId, 1>{1}, nullptr, true,
            eawr::units::ContentErrors::strict, nullptr, &load_notes);
        expect(combat && abilities, label + "the tables bind");
        if (!combat || !abilities) continue;
        const auto* profile = combat.value().find(eawr::assets::object_type_crc("Test_Frigate"));
        expect(profile && !profile->weapons.empty() && profile->weapons.front().shot, label + "the weapon keeps its shot");
        if (!profile || profile->weapons.empty() || !profile->weapons.front().shot) continue;
        const auto& weapon = profile->weapons.front();
        if (source == Source::fire_range) {
            expect(weapon.range.raw() == edge && weapon.shot->max_travel.raw() == edge, label + "range and travel are held");
        } else if (source == Source::attack_distance) {
            expect(profile->max_attack_distance && profile->max_attack_distance->raw() == edge,
                label + "the attack distance is held");
        } else if (source == Source::flight_distance) {
            expect(weapon.shot->flight && weapon.shot->flight->authored_distance.raw() == edge,
                label + "the rocket's flight distance is held");
        } else {
            const auto* ability = ability_profile(abilities.value());
            const auto slot = ability ? tactical::ability_slot(*ability, tactical::AbilityKind::defend) : std::nullopt;
            expect(slot && ability->abilities[*slot].targeting_max_attack_distance
                    && ability->abilities[*slot].targeting_max_attack_distance->raw() == edge,
                label + "the ability's reach is held");
        }
        eawr::core::LoadNoteCollector collector;
        collector.merge(load_notes);
        const auto captured = collector.snapshot();
        expect(std::any_of(captured.begin(), captured.end(), [](const eawr::core::LoadNote& note) {
            return note.code == "EAWR-LOAD-0253" && note.action == eawr::core::LoadAction::clamped;
        }), label + "the edge is named in the load summary");
        fight(*loaded.tables, label, source == Source::ability_distance, *ahead);
    }
}

// The craft, squadron and hangar rows: each huge value keeps the battle content loading, held at the row's edge.
void reach_craft() {
    const std::int64_t distance = tactical::max_motion_coordinate * Fixed::scale;
    const std::int64_t rate = tactical::max_motion_rate * Fixed::scale;
    struct Row { std::string_view tag, authored, value; std::int64_t expected; };
    const Row rows[] = {
        {"Targeting_Max_Attack_Distance", "450.0", beyond, distance},
        {"Targeting_Max_Attack_Distance", "450.0", "300000.0.0", distance},
        {"Max_Speed", "4.0", beyond, rate},
        {"Max_Rate_Of_Turn", "3.0", beyond, rate},
        {"Max_Lift", "", beyond, rate},
        {"Strafe_Distance", "", beyond, distance},
        {"Spawned_Squadron_Delay_Seconds", "10", beyond, 30 * 3600},
    };
    for (const auto& row : rows) {
        const std::string tag(row.tag);
        const std::string label = "craft " + tag + " [" + std::string(row.value) + "]: ";
        std::cerr << label << '\n';
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const bool hangar = row.tag == "Spawned_Squadron_Delay_Seconds";
        const auto begin = hangar ? std::size_t{0} : xml.find("<SpaceUnit Name=\"Test_Fighter\">");
        expect(begin != std::string::npos, label + "the fixture has its craft");
        if (begin == std::string::npos) continue;
        auto object = xml.substr(begin);
        if (row.authored.empty()) replace_once(object, "</SpaceUnit>", tag_xml(row.tag, row.value) + "</SpaceUnit>");
        else replace_once(object, tag_xml(row.tag, row.authored), tag_xml(row.tag, row.value));
        xml.replace(begin, std::string::npos, object);
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        expect(loaded.tables.has_value(), label + "the unit tables load");
        if (!loaded.tables) continue;
        eawr::core::LoadNoteBuffer load_notes;
        const auto motion = eawr::units::motion_table(*loaded.tables, {}, nullptr, &load_notes);
        expect(static_cast<bool>(motion), label + "the motion table binds");
        if (!motion) { std::cerr << motion.error().message << '\n'; continue; }
        if (hangar) {
            const auto* spawner = motion.value().squadrons.find_spawner(eawr::assets::object_type_crc("Skirmish_Test_Base"), 1);
            expect(spawner && spawner->delay_frames == static_cast<std::uint32_t>(row.expected), label + "the delay is held");
        } else {
            const auto* craft = motion.value().squadrons.find_craft(eawr::assets::object_type_crc("Test_Fighter"));
            expect(craft != nullptr, label + "the craft stays flyable");
            if (!craft) continue;
            const auto value = row.tag == "Max_Speed" ? craft->max_speed : row.tag == "Max_Rate_Of_Turn" ? craft->rate_of_turn
                : row.tag == "Max_Lift" ? craft->lift : row.tag == "Strafe_Distance" ? craft->strafe_distance : craft->attack_distance;
            expect(value.raw() == row.expected, label + "the row is held at its edge");
        }
        eawr::core::LoadNoteCollector collector;
        collector.merge(load_notes);
        const auto captured = collector.snapshot();
        expect(std::any_of(captured.begin(), captured.end(), [&](const eawr::core::LoadNote& note) {
            return note.code == "EAWR-LOAD-0161" && note.tag == tag && note.action == eawr::core::LoadAction::clamped;
        }), label + "a load note names the edge");
        const std::array<tactical::PlayerId, 1> humans{1};
        const auto content = eawr::skirmish::session_content(*loaded.tables, humans);
        expect(static_cast<bool>(content), label + "the battle content loads");
        if (!content) std::cerr << content.error().message << '\n';
    }
}

}

int main(const int argc, const char* const* argv) {
    if (argc > 1 && std::string_view{argv[1]} == "--reach") {
        reach_launch();
        reach_craft();
        return unit_tables_test_support::failures == 0 ? 0 : 1;
    }
    if (argc > 1 && std::string_view{argv[1]} == "--whole") {
        for (const auto& test : cases) whole_boundary(test.text);
        whole_boundary("12.5");
        return unit_tables_test_support::failures == 0 ? 0 : 1;
    }
    if (argc > 1 && std::string_view{argv[1]} == "--nested") {
        for (const auto& test : cases) nested_boundary(test);
        jamming_boundary();
        laser_defence_ability_table();
        corrupt_systems_ability_table();
        buzz_droids_ability_table();
        integer_ability_tags();
        return unit_tables_test_support::failures == 0 ? 0 : 1;
    }
    if (argc > 1 && std::string_view{argv[1]} == "--corpus") {
        corpus();
        corpus_nested();
        return unit_tables_test_support::failures == 0 ? 0 : 1;
    }
    if (argc > 1 && std::string_view{argv[1]} == "--constants") {
        for (const auto& test : cases) constants_boundary(test);
        constants_stock_forms();
        return unit_tables_test_support::failures == 0 ? 0 : 1;
    }
    for (const auto& test : cases) boundary(test);
    absent_required_is_still_a_row();
    large_valid_range_is_kept();
    priority_weights();
    return unit_tables_test_support::failures == 0 ? 0 : 1;
}
