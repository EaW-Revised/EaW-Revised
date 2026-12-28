// The planet income breakdown tooltip's Revised layer file and formatter (docs/ui/income-breakdown.md, GIB-02,
// GIB-05..07): parsing and rejection, the layer rule, the shipped file, and the rows built from published lines.
// Synthetic XML in temporary folders; no game data.

#include "eawr/data/xml.hpp"
#include "eawr/presentation/ui/income_breakdown.hpp"
#include "eawr/vfs/vfs.hpp"
#include "ui_test_support.hpp"
#include "../support/runtime_path.hpp"

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace {
using namespace eawr;
namespace fs = std::filesystem;
namespace gib = presentation::ui::income_breakdown;
using test::ui::expect;
using sim::math::Fixed;
using Line = sim::galactic::PlanetIncomeForecast::Line;

Fixed f(const std::int64_t value) { return Fixed::from_raw(value * Fixed::scale); }
Fixed half(const std::int64_t value) { return Fixed::from_raw(value * Fixed::scale / 2); }

fs::path scratch_root() {
    static const auto root = fs::temp_directory_path()
        / ("eawr-income-breakdown-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    return root;
}

fs::path write_layer(const std::string& layer, const std::string& text) {
    const auto root = scratch_root() / layer;
    const auto path = root / "XML" / "RevisedIncomeBreakdown.xml";
    fs::create_directories(path.parent_path());
    std::ofstream(path) << text;
    return root;
}

template <typename Use>
void with_layers(const std::vector<fs::path>& roots, Use&& use) {
    std::vector<vfs::MountSpec> mounts;
    for (std::size_t index = 0; index < roots.size(); ++index)
        mounts.push_back({"layer" + std::to_string(index), roots[index], "data", {}});
    auto files = vfs::Vfs::mount(mounts);
    expect(bool(files), "the synthetic layers mount");
    if (files) use(files.value());
}

int counter{};

gib::Parsed parse_text(const std::string& text) {
    gib::Parsed result;
    with_layers({write_layer("single" + std::to_string(++counter), text)}, [&](const vfs::Vfs& files) {
        const auto document = data::load_document(files, std::string(gib::path));
        expect(bool(document), "the synthetic file is well formed XML");
        if (document) result = gib::parse(document.value());
    });
    return result;
}

std::string with(const std::string& inner) { return "<Revised_Income_Breakdown>" + inner + "</Revised_Income_Breakdown>"; }

void test_parse() {
    const auto empty = parse_text(with(""));
    expect(empty.value && empty.value->enabled && empty.value->lines == gib::default_lines() && empty.value->decimals == 0
            && empty.value->hide_zero_rows && empty.value->merge_same_type,
        "an empty file takes the built-in defaults and the shipped row order");
    const auto full = parse_text(with(
        "<Enabled>No</Enabled><Header>H</Header><Line Source=\"trade\">T</Line><Line Source=\"Base\">B</Line>"
        "<Total>TOT</Total><Multiplier>M</Multiplier><Siphon>S</Siphon><Object_Label Name=\"Mine_X\">MX</Object_Label>"
        "<Hide_Zero_Rows>False</Hide_Zero_Rows><Merge_Same_Type>0</Merge_Same_Type><Decimals>2</Decimals>"));
    expect(full.value && !full.value->enabled && full.value->header == "H" && full.value->total == "TOT"
            && full.value->multiplier == "M" && full.value->siphon == "S" && !full.value->hide_zero_rows
            && !full.value->merge_same_type && full.value->decimals == 2,
        "every element is read");
    expect(full.value && full.value->lines == std::vector<gib::LineLabel>{{gib::Kind::trade, "T"}, {gib::Kind::base, "B"}},
        "listed lines replace the default list and keep document order; Source is case-insensitive");
    expect(full.value && full.value->object_labels == std::vector<gib::ObjectLabel>{{"Mine_X", "MX"}}, "object labels are read");
    for (const auto* bad : {"<Unknown>1</Unknown>", "<Enabled>maybe</Enabled>", "<Decimals>4</Decimals>", "<Decimals>-1</Decimals>",
             "<Line Source=\"Upkeep\">X</Line>", "<Line Source=\"Base\"></Line>", "<Line Source=\"Base\">A</Line><Line Source=\"base\">B</Line>",
             "<Object_Label>X</Object_Label>", "<Object_Label Name=\"A\">X</Object_Label><Object_Label Name=\"a\">Y</Object_Label>",
             "<Total>two keys</Total>"}) {
        const auto parsed = parse_text(with(bad));
        expect(!parsed.value && !parsed.error.empty(), (std::string("rejected: ") + bad).c_str());
    }
    expect(!parse_text("<Planet_Search/>").value, "the wrong root is rejected");
}

void test_layers() {
    const auto lower = write_layer("lower", with("<Decimals>1</Decimals>"));
    const auto higher = write_layer("higher", with("<Hide_Zero_Rows>False</Hide_Zero_Rows>"));
    const auto broken = write_layer("broken", with("<Decimals>9</Decimals>"));
    with_layers({higher, lower}, [](const vfs::Vfs& files) {
        const auto loaded = gib::load(files);
        expect(loaded.value && loaded.value->decimals == 0 && !loaded.value->hide_zero_rows && !loaded.invalid,
            "a higher valid file replaces the lower one whole");
    });
    with_layers({broken, lower}, [](const vfs::Vfs& files) {
        const auto loaded = gib::load(files);
        expect(loaded.value && loaded.value->decimals == 1 && loaded.invalid && !loaded.first_error.empty(),
            "an invalid higher file keeps the last valid one and is reported");
    });
    with_layers({broken}, [](const vfs::Vfs& files) {
        const auto loaded = gib::load(files);
        expect(!loaded.value && loaded.invalid, "an invalid only file leaves no definition");
    });
}

void test_the_shipped_file() {
    const auto directory = testing::runtime_path("EAWR_TEST_SOURCE_ROOT", "tools/revised_income_breakdown",
        EAWR_SOURCE_DIR "/tools/revised_income_breakdown");
    const std::array mounts{vfs::MountSpec{"project", directory, "data/xml", {}}};
    auto files = vfs::Vfs::mount(mounts);
    expect(bool(files), "the shipped file mounts without game data");
    if (!files) return;
    const auto loaded = gib::load(files.value());
    // #9399: the shipped rows are the retail economy keys, headed by the readout's own authored title, one row per source.
    auto retail_rows = gib::default_lines();
    for (auto& row : retail_rows) {
        if (row.kind == gib::Kind::base) row.text_key = "TEXT_ECONOMY_BASE_INCOME";
        if (row.kind == gib::Kind::trade) row.text_key = "TEXT_ECONOMY_TRADE_ROUTES";
    }
    expect(loaded.value && !loaded.invalid && loaded.value->enabled && loaded.value->lines == retail_rows
            && loaded.value->header.empty() && loaded.value->total == "TEXT_ECONOMY_TOTAL_INCOME"
            && !loaded.value->merge_same_type && loaded.value->decimals == 0,
        "the shipped file is valid, enabled and lists the retail economy keys");
}

void test_format() {
    expect(gib::format_amount(f(12), 0, true) == "+12" && gib::format_amount(f(-3), 0, true) == "-3"
            && gib::format_amount(f(0), 0, true) == "0" && gib::format_amount(f(40), 0, false) == "40",
        "signed whole amounts");
    expect(gib::format_amount(half(5), 0, true) == "+3" && gib::format_amount(half(-5), 0, true) == "-3"
            && gib::format_amount(half(5), 2, true) == "+2.50" && gib::format_amount(half(1), 1, false) == "0.5",
        "halves round away from zero; decimals pad");
}

struct TestLabels final : gib::Labels {
    std::string text(std::string_view key) const override {
        if (key == "TEXT_EAWR_INCOME_OBJECT") return "%s";
        if (key == "TEXT_EAWR_INCOME_GAMBLING") return "%s";
        if (key == "TEXT_EAWR_INCOME_OTHER") return "Other";
        if (key == "TEXT_MINE") return "Mine";
        return {};
    }
    std::optional<std::pair<std::string, std::string>> object(sim::galactic::TypeId type) const override {
        if (type == 7) return std::pair<std::string, std::string>{"Mining_Facility", "Mining Facility"};
        if (type == 8) return std::pair<std::string, std::string>{"Casino", ""};
        if (type == 9) return std::pair<std::string, std::string>{"Mining_Facility_Upgraded", "Mining Facility"};
        return std::nullopt;
    }
    std::string object_key(sim::galactic::TypeId type) const override {
        if (type == 7) return "TEXT_MINE_A";
        if (type == 9) return "TEXT_MINE_B";
        return {};
    }
};
const TestLabels test_labels{};

gib::Inputs inputs_for(const sim::galactic::PlanetIncomeForecast& planet) {
    gib::Inputs inputs;
    inputs.planet = &planet;
    inputs.labels = &test_labels;
    inputs.fallback_header = "Current Planetary Income";
    return inputs;
}

void test_rows() {
    sim::galactic::PlanetIncomeForecast planet;
    planet.planet = 3; planet.basic = f(40); planet.actual = f(85);
    planet.breakdown = std::vector<Line>{{Line::Kind::base, 0, f(40)}, {Line::Kind::source, 7, f(10)},
        {Line::Kind::source, 9, f(10)}, {Line::Kind::gambling, 8, f(5)}, {Line::Kind::alignment, 0, f(0)},
        {Line::Kind::political, 0, f(0)}, {Line::Kind::trade, 0, f(15)}, {Line::Kind::other, 0, f(5)}};
    planet.siphoned = f(4);
    auto definition = *parse_text(with("")).value;
    auto inputs = inputs_for(planet);
    inputs.credit_multiplier = half(3);
    const auto tooltip = gib::build_tooltip(definition, inputs);
    expect(bool(tooltip), "a published breakdown builds a tooltip");
    if (!tooltip) return;
    // Unknown keys show as the key itself, so the test reads the rows by their fallback labels.
    const std::vector<gib::Row> expected{{"TEXT_EAWR_INCOME_BASE", "+40"}, {"Mining Facility x2", "+20"},
        {"Casino", "+5"}, {"TEXT_EAWR_INCOME_TRADE", "+15"}, {"Other", "+5"}};
    expect(tooltip->rows == expected, "rows in definition order; objects shown under one name merged; zero rows hidden; Other shown");
    expect(tooltip->header == "Current Planetary Income" && tooltip->total == gib::Row{"TEXT_EAWR_INCOME_TOTAL", "+85"},
        "no Header: the authored tooltip heads the rows; the total is the planet's actual income");
    expect(tooltip->footer == std::vector<gib::Row>{{"TEXT_EAWR_INCOME_MULTIPLIER", "x1.50"}, {"TEXT_EAWR_INCOME_SIPHON", "4"}},
        "the multiplier and the siphon are footer lines outside the sum");
    expect(gib::tooltip_text(*tooltip).find("Mining Facility x2: +20\nCasino: +5") != std::string::npos,
        "plain text keeps one row per line");

    // GIB-06: the kinds a mod does not list (here gambling 5 and trade 15) count in Other; Object_Label renames; no merge keeps two rows; zeros shown.
    definition = *parse_text(with("<Line Source=\"Base\">B</Line><Line Source=\"Object\">TEXT_EAWR_INCOME_OBJECT</Line>"
        "<Object_Label Name=\"mining_facility\">TEXT_MINE</Object_Label><Merge_Same_Type>False</Merge_Same_Type>"
        "<Hide_Zero_Rows>False</Hide_Zero_Rows>")).value;
    inputs.credit_multiplier = f(1);
    const auto modded = gib::build_tooltip(definition, inputs);
    expect(modded && modded->rows == std::vector<gib::Row>{{"B", "+40"}, {"Mine", "+10"}, {"Mining Facility", "+10"}, {"Other", "+25"}},
        "unlisted kinds count in Other; an object label overrides one type; no merge keeps rows apart");
    expect(modded && modded->footer == std::vector<gib::Row>{{"TEXT_EAWR_INCOME_SIPHON", "4"}},
        "a 1x multiplier is not shown");

    // WGUI-191: a siphon is a row of its own and comes off the total; no siphon footer beside it.
    auto drained = inputs;
    drained.siphon_loss = f(4);
    const auto smuggled = gib::build_tooltip(*parse_text(with("<Line Source=\"Base\">B</Line>")).value, drained);
    expect(smuggled && smuggled->rows == std::vector<gib::Row>{{"B", "+40"}, {"Other", "+45"}, {"TEXT_INCOME_SMUGGLER", "-4"}}
        && smuggled->total.amount == "+81" && smuggled->footer.empty(), "the smuggler row precedes the reduced total");

    // WGUI-192: without the breakdown only the viewer's own corruption share and piracy income are listed.
    expect(gib::unpermitted_rows(test_labels, f(12), f(3)) == std::vector<gib::Row>{
        {"TEXT_ENCYCLOPEDIA_PLANET_CORRUPTION_INCOME", "+12", true}, {"TEXT_INCOME_PIRACY:", "+3", true}},
        "corruption share, then piracy income");
    expect(gib::unpermitted_rows(test_labels, {}, Fixed{}).empty(), "nothing to add leaves the header alone");

    sim::galactic::PlanetIncomeForecast blocked;
    blocked.actual = Fixed{};
    blocked.breakdown = std::vector<Line>{{Line::Kind::blocked, 0, Fixed{}}};
    const auto none = gib::build_tooltip(*parse_text(with("<Line Source=\"Base\">B</Line>")).value, inputs_for(blocked));
    expect(none && none->rows == std::vector<gib::Row>{{"TEXT_EAWR_INCOME_BLOCKED", "0"}}, "a blocked planet always shows");

    sim::galactic::PlanetIncomeForecast hidden;
    hidden.actual = f(3);
    expect(!gib::build_tooltip(*parse_text(with("")).value, inputs_for(hidden)), "no published breakdown, no tooltip");
    expect(!gib::build_tooltip(*parse_text(with("<Enabled>False</Enabled>")).value, inputs_for(planet)), "a disabled file shows none");
}

// #9399: the faction-wide panel adds the planets' rows of one label together and keeps every other row in order.
void test_aggregate() {
    sim::galactic::PlanetIncomeForecast one, two, none;
    one.planet = 1; one.actual = f(50);
    one.breakdown = std::vector<Line>{{Line::Kind::base, 0, f(40)}, {Line::Kind::source, 7, f(10)}};
    two.planet = 2; two.actual = f(35);
    two.breakdown = std::vector<Line>{{Line::Kind::base, 0, f(30)}, {Line::Kind::source, 7, f(-5)}, {Line::Kind::trade, 0, f(10)}};
    none.planet = 3; none.actual = f(99); // no published breakdown: not part of the sum
    const std::array planets{one, two, none};
    const auto sum = gib::aggregate_planets(planets);
    expect(sum && sum->actual && sum->actual->raw() == f(85).raw() && sum->breakdown && sum->breakdown->size() == 5,
        "the rows of planets with a breakdown are concatenated and their totals added");
    expect(!gib::aggregate_planets(std::span<const sim::galactic::PlanetIncomeForecast>(&none, 1)), "no breakdown at all: nothing");
    if (!sum) return;
    auto inputs = inputs_for(*sum);
    inputs.sum_same_label = true;
    const auto tooltip = gib::build_tooltip(*parse_text(with("")).value, inputs);
    const std::vector<gib::Row> expected{{"TEXT_EAWR_INCOME_BASE", "+70"}, {"Mining Facility", "+5"}, {"TEXT_EAWR_INCOME_TRADE", "+10"}};
    expect(tooltip && tooltip->rows == expected && tooltip->total == gib::Row{"TEXT_EAWR_INCOME_TOTAL", "+85"},
        "same-label rows are added, with no count suffix; the total is signed");
}

void test_hover_order() {
    sim::galactic::PlanetIncomeForecast planet;
    planet.actual = f(42);
    planet.breakdown = std::vector<Line>{{Line::Kind::source, 7, f(10)}, {Line::Kind::base, 0, f(40)},
        {Line::Kind::source, 8, f(-8)}, {Line::Kind::trade, 0, f(0)}};
    auto inputs = inputs_for(planet);
    inputs.preserve_row_order = true;
    auto definition = *parse_text(with("<Merge_Same_Type>False</Merge_Same_Type><Hide_Zero_Rows>False</Hide_Zero_Rows>")).value;
    const auto planet_tooltip = gib::build_tooltip(definition, inputs);
    expect(planet_tooltip && planet_tooltip->rows == std::vector<gib::Row>{{"Mining Facility", "+10"},
        {"TEXT_EAWR_INCOME_BASE", "+40"}, {"Casino", "-8"}}
        && planet_tooltip->total.amount == "42", "hover preserves published row order, hides zero and omits the positive total sign");
    planet.breakdown->push_back({Line::Kind::source, 7, f(5)});
    definition.merge_same_type = true;
    const auto unmerged = gib::build_tooltip(definition, inputs);
    expect(unmerged && unmerged->rows.size() == 4 && unmerged->rows.back() == gib::Row{"Mining Facility", "+5"},
        "planet hover keeps separate source entries even when the general tooltip merges them");
    inputs.sum_same_label = true;
    const auto total = gib::build_tooltip(definition, inputs);
    expect(total && total->rows == std::vector<gib::Row>{{"Mining Facility", "+15"},
        {"TEXT_EAWR_INCOME_BASE", "+40"}, {"Casino", "-8"}} && total->total.amount == "+42",
        "total rows group equal labels at first occurrence and retain a signed total");
    planet.breakdown->push_back({Line::Kind::source, 9, f(3)});
    const auto distinct = gib::build_tooltip(definition, inputs);
    expect(distinct && distinct->rows.size() == 4 && distinct->rows.back() == gib::Row{"Mining Facility", "+3"},
        "different source keys stay separate even when their translated labels match");
    planet.breakdown->push_back({Line::Kind::source, 7, f(-15)});
    const auto cancelled = gib::build_tooltip(definition, inputs);
    expect(cancelled && cancelled->rows.front() == gib::Row{"Mining Facility", "+0"},
        "a total group remains visible when nonzero sources cancel");
}

// GIB-02/GIB-06: whatever a mod's file leaves out, the rows of both hover panels add up to the total.
void test_unlisted_kinds() {
    sim::galactic::PlanetIncomeForecast planet;
    planet.actual = f(62);
    planet.breakdown = std::vector<Line>{{Line::Kind::base, 0, f(40)}, {Line::Kind::source, 7, f(10)},
        {Line::Kind::political, 0, f(-3)}, {Line::Kind::alignment, 0, f(0)}, {Line::Kind::trade, 0, f(15)}};
    const auto only_base = *parse_text(with("<Line Source=\"Base\">B</Line><Hide_Zero_Rows>False</Hide_Zero_Rows>")).value;
    const std::vector<gib::Row> expected{{"B", "+40"}, {"Other", "+22"}};
    for (const bool hover : {true, false}) {
        auto inputs = inputs_for(planet);
        inputs.preserve_row_order = hover;
        const auto tooltip = gib::build_tooltip(only_base, inputs);
        expect(tooltip && tooltip->rows == expected, "unlisted kinds become one Other row");
        inputs.sum_same_label = true;
        const auto total = gib::build_tooltip(only_base, inputs);
        expect(total && total->rows == expected, "the total panel folds them the same way");
    }
    // Unlisted kinds that earn nothing, or cancel out, add no row to the hover panel.
    planet.actual = f(40);
    planet.breakdown = std::vector<Line>{{Line::Kind::base, 0, f(40)}, {Line::Kind::source, 7, f(3)}, {Line::Kind::political, 0, f(-3)}};
    auto inputs = inputs_for(planet);
    inputs.preserve_row_order = true;
    const auto nothing = gib::build_tooltip(only_base, inputs);
    expect(nothing && nothing->rows == std::vector<gib::Row>{{"B", "+40"}}, "no income left over, no Other row");
}

// #9399 (GC review): the total is the APPLIED income. An observer who holds income-breakdown intelligence on an enemy planet
// still sees only the owned planets' rows, a corruption row, an adjustment row (positive multiplier / credit cap), and a
// total that equals the credits the economy pays per month (EconomyForecast::adjusted_payment).
// #11290: a planet that carries the gambling ability itself. Its type is not in the roster of buildable types, so the row is
// named by the planet; a gambling row never takes an income block's source text (WGEP-178).
void test_planet_carried_gambling() {
    sim::galactic::PlanetIncomeForecast planet;
    planet.planet = 3; planet.actual = f(56);
    planet.breakdown = std::vector<Line>{{Line::Kind::base, 0, f(40)}, {Line::Kind::gambling, 8773, f(12)}, {Line::Kind::gambling, 7, f(4)}};
    (*planet.breakdown)[1].source = 3;  // the planet is its own income object
    (*planet.breakdown)[2].source = 41; // an object in orbit
    const std::vector<sim::galactic::PlanetIncomeForecast> forecast{planet};
    const auto carried = gib::planet_source_types(forecast);
    expect(carried == std::map<sim::galactic::TypeId, sim::galactic::PlanetId>{{8773, 3}}, "only a row whose source is the planet names a planet type");
    struct Names final : gib::Labels {
        const std::map<sim::galactic::TypeId, sim::galactic::PlanetId>& carried;
        explicit Names(const std::map<sim::galactic::TypeId, sim::galactic::PlanetId>& types) : carried(types) {}
        std::string text(const std::string_view key) const override { return test_labels.text(key); }
        std::optional<std::pair<std::string, std::string>> object(const sim::galactic::TypeId type) const override { return object(type, 0); }
        std::optional<std::pair<std::string, std::string>> object(const sim::galactic::TypeId type, const std::uint32_t block) const override {
            if (block != gib::own_text) return std::pair<std::string, std::string>{"Any", "a block's source text"};
            if (carried.contains(type)) return std::pair<std::string, std::string>{"Some_Planet", "Some Planet"};
            return test_labels.object(type);
        }
    } const names{carried};
    for (const bool hover : {true, false}) {
        auto inputs = inputs_for(planet);
        inputs.labels = &names;
        inputs.preserve_row_order = hover;
        const auto tooltip = gib::build_tooltip(*parse_text(with("")).value, inputs);
        expect(tooltip && tooltip->rows == std::vector<gib::Row>{{"TEXT_EAWR_INCOME_BASE", "+40"}, {"Some Planet", "+12"}, {"Mining Facility", "+4"}},
            "a gambling row shows the carrying planet's or object's own name alone");
    }
}

void test_applied_total() {
    sim::galactic::PlanetIncomeForecast owned, enemy;
    owned.planet = 1; owned.actual = f(50);
    owned.breakdown = std::vector<Line>{{Line::Kind::base, 0, f(40)}, {Line::Kind::source, 7, f(10)}};
    enemy.planet = 2; enemy.actual = f(900); // known through intelligence: not income of the view player
    enemy.breakdown = std::vector<Line>{{Line::Kind::base, 0, f(900)}};
    const std::array planets{owned, enemy};
    const std::vector<sim::galactic::PlanetId> owned_ids{1};
    const auto owned_only = gib::aggregate_planets(planets, &owned_ids);
    expect(owned_only && owned_only->actual && owned_only->actual->raw() == f(50).raw() && owned_only->breakdown
        && owned_only->breakdown->size() == 2, "an enemy planet with intelligence is not added to the total");
    const auto everything = gib::aggregate_planets(planets);
    expect(everything && everything->actual && everything->actual->raw() == f(950).raw(), "no filter keeps every row (planet-wide use)");
    if (!owned_only) return;
    const auto definition = *parse_text("<Revised_Income_Breakdown></Revised_Income_Breakdown>").value;
    auto inputs = inputs_for(*owned_only);
    inputs.sum_same_label = true;
    inputs.corruption = f(8);
    inputs.applied = f(87);  // 50 + 8 corruption, x1.5 multiplier = 87
    const auto tooltip = gib::build_tooltip(definition, inputs);
    expect(tooltip && tooltip->total == gib::Row{"TEXT_EAWR_INCOME_TOTAL", "+87"}, "the total row is the applied payment");
    const std::vector<gib::Row> expected{{"TEXT_EAWR_INCOME_BASE", "+40"}, {"TEXT_EAWR_INCOME_OBJECT", "+10"},
        {"TEXT_EAWR_INCOME_CORRUPTION", "+8"}, {"TEXT_EAWR_INCOME_ADJUSTMENT", "+29"}};
    if (tooltip) {
        const auto& rows = tooltip->rows;
        expect(rows.size() == 4 && rows[2] == expected[2] && rows[3] == expected[3],
            "corruption and adjustment rows close the gap between the planet rows and the paid total");
    }
    // Nothing to adjust: no corruption, no adjustment row, the total equals the owned planets' sum.
    auto plain = inputs_for(*owned_only);
    plain.applied = f(50);
    const auto flat = gib::build_tooltip(definition, plain);
    expect(flat && flat->rows.size() == 2 && flat->total == gib::Row{"TEXT_EAWR_INCOME_TOTAL", "+50"},
        "a zero corruption or adjustment is not a row");

    auto retail = inputs_for(*owned_only);
    retail.preserve_row_order = true;
    retail.sum_same_label = true;
    retail.corruption = f(12); // 7 corruption + 5 piracy + 3 incoming - 3 outgoing
    retail.applied = f(62);
    retail.retail_extras = gib::Inputs::RetailExtras{true, f(5), f(3), f(3)};
    const auto split = gib::build_tooltip(definition, retail);
    expect(split && split->rows.size() == 6
        && split->rows[2] == gib::Row{"TEXT_INCOME_SMUGGLER", "-3"}
        && split->rows[3] == gib::Row{"TEXT_ECONOMY_SMUGGLING", "+3"}
        && split->rows[4] == gib::Row{"TEXT_ENCYCLOPEDIA_PLANET_CORRUPTION_INCOME", "+7", true}
        && split->rows[5] == gib::Row{"TEXT_INCOME_PIRACY:", "+5", true},
        "the total panel splits siphon, corruption and positive piracy without changing payment");
    retail.corruption = f(0); retail.applied = f(50);
    retail.retail_extras = gib::Inputs::RetailExtras{true, {}, {}, {}};
    const auto zero = gib::build_tooltip(definition, retail);
    expect(zero && zero->rows.size() == 3 && zero->rows.back().label == "TEXT_ENCYCLOPEDIA_PLANET_CORRUPTION_INCOME"
        && zero->rows.back().amount == "+0", "corruption beneficiaries see a signed zero corruption row but no zero piracy row");
}

} // namespace

int main() {
    test_parse();
    test_layers();
    test_the_shipped_file();
    test_format();
    test_rows();
    test_aggregate();
    test_hover_order();
    test_unlisted_kinds();
    test_planet_carried_gambling();
    test_applied_total();
    eawr::testing::remove_temp_directory(scratch_root());
    if (eawr::test::ui::failures() != 0) {
        std::cerr << eawr::test::ui::failures() << " income breakdown check(s) failed\n";
        return 1;
    }
    std::cout << "income breakdown: all checks passed\n";
    return 0;
}
