#include "galactic_support.hpp"
#include "eawr/campaign/auto_resolve_exchange.hpp"
#include "eawr/platform/sim_workers.hpp"

#include "eawr/campaign/auto_resolve_settings.hpp"
#include "eawr/campaign/auto_resolve_solver.hpp"
#include "eawr/data/ui/auto_resolve_text.hpp"
#include "../ui/ui_test_support.hpp"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <utility>
#include <limits>

namespace eawr::campaign::testing {
using Measure = sim::math::Fixed;
ExchangeOutcome measured_exchange(const ExchangeBattle&, const AutoResolveProfiles&, const AutoResolveDifficulty&,
    const AutoResolveTuning&, bool, std::uint32_t&);
using Trace = void(*)(std::uint32_t, std::size_t, std::size_t, std::size_t, Measure, Measure, Measure, Measure);
ExchangeOutcome exchange_variant(const ExchangeBattle&, const AutoResolveProfiles&, const AutoResolveTuning&,
    std::size_t, Measure, bool, Trace, bool = false);
ExchangeOutcome exchange_ledger_fault(const ExchangeBattle&, const AutoResolveProfiles&, const AutoResolveTuning&, unsigned);
}

namespace {
using namespace eawr::campaign;
using galactic_test::expect;
using Q = eawr::sim::math::Fixed;
Q q(std::int64_t n) { return Q::from_integer(n).value(); }

AutoResolveProfile profile(std::int64_t hull, std::int64_t dps) {
    AutoResolveProfile p;
    p.hull = q(hull);
    p.build_cost = p.hull;
    p.weapons.emplace_back().dps = q(dps);
    return p;
}
AutoResolveProfiles synthetic() {
    AutoResolveProfiles data;
    data.types = {profile(100, 10), profile(200, 20), profile(400, 40), profile(150, 15)};
    data.types[3].hero = true;
    return data;
}
void append(ExchangeSide& s, std::uint32_t type) {
    ExchangeEntry e;
    e.profile = type;
    e.unit.id = s.owner * 1000U + s.roster.size() + 1;
    e.unit.type = std::to_string(type);
    s.roster.push_back(e);
}
ExchangeBattle fleets(std::uint32_t n) {
    ExchangeBattle b;
    b.sides[0].owner = 1;
    b.sides[1].owner = 2;
    for (auto& s : b.sides) {
        s.can_retreat = true;
        for (std::uint32_t i = 0; i < n; ++i) append(s, i % 3);
    }
    return b;
}

void profile_inputs() {
    auto b = fleets(0);
    append(b.sides[0], 0);
    append(b.sides[1], 1);
    auto p = synthetic();
    b.category_bits = {1, 2};
    p.types[1].role_mask = 3;
    p.types[0].weapons[0].targets = {1};
    auto unarmed = p;
    unarmed.types[0].weapons[0].dps = {};
    expect(auto_resolve_exchange(b, p) == auto_resolve_exchange(b, unarmed), "secondary role cannot admit excluded class");
    p.types[0].weapons[0].targets.clear();
    p.types[0].weapons[0].exclusions = 2;
    expect(auto_resolve_exchange(b, p) == auto_resolve_exchange(b, unarmed), "secondary exclusion vetoes primary");

    p = synthetic();
    p.types[0].shields = q(40);
    p.types[0].recharge = q(8);
    p.types[1].shields = q(20);
    p.types[1].recharge = q(6);
    for (auto& side : b.sides) side.computer = true;
    AutoResolveDifficulty levels;
    const auto half = Q::from_raw(Q::scale / 2);
    levels.sides = {{{half, half, half}, {q(2), q(2), q(2)}}};
    auto scaled = p;
    scaled.types[0].hull = q(50);
    scaled.types[0].shields = q(20);
    scaled.types[0].attack = half;
    scaled.types[1].hull = q(400);
    scaled.types[1].shields = q(40);
    scaled.types[1].attack = q(2);
    expect(auto_resolve_exchange(b, p, levels) == auto_resolve_exchange(b, scaled), "Easy and Hard AI seats keep refresh");

    append(b.sides[0], 2);
    b.sides[0].faction = 7;
    auto& hero = b.sides[0].roster.back().unit;
    hero.has_special_abilities = true;
    hero.bonus_type = "Source";
    p.types[3].type = hero.bonus_type;
    AutoResolveBonus bonus;
    p.types[2].shields = q(30);
    p.types.push_back(profile(160, 12));
    p.types.back().shields = q(25);
    append(b.sides[0], 4);
    bonus.recipients = {0, 2};
    bonus.faction = 7;
    bonus.percentages[3] = half;
    bonus.percentages[1] = Q::from_raw(-half.raw());
    p.types[3].bonuses = {bonus, bonus};
    bonus.stacking_category = 1;
    bonus.percentages[1] = q(1);
    p.types[3].bonuses.push_back(bonus);
    auto expected = p;
    expected.types[3].bonuses.clear();
    expected.types[0].shields = q(80);
    expected.types[0].attack = Q::from_raw(q(1).raw() + half.raw());
    expect(auto_resolve_exchange(b, p) == auto_resolve_exchange(b, expected), "shield and signed stacks exclude self");
    b.sides[0].faction = 8;
    expected.types[0].shields = q(40);
    expected.types[0].attack = q(1);
    expect(auto_resolve_exchange(b, p) == auto_resolve_exchange(b, expected), "faction mismatch");
}

void exposed_hull_conflict_4223() {
    const auto p = synthetic();
    auto b = fleets(0);
    b.conflict = 4223;
    b.campaign_seed = 13;
    for (auto type : {2U, 2U, 2U, 0U, 2U, 0U}) append(b.sides[0], type);
    for (auto type : {0U, 2U, 2U, 0U, 2U, 2U}) append(b.sides[1], type);
    for (auto& side : b.sides) {
        side.can_retreat = true;
        side.countdown = q(2);
    }
    const auto before = auto_resolve_exchange(b, p);
    append(b.sides[0], 0);
    const auto after = auto_resolve_exchange(b, p);
    expect(before.round.winner != b.sides[0].owner || after.round.winner == b.sides[0].owner,
        "conflict 4223: reinforcing 222020 against 022022 must not reverse the first side's win");
}

AutoResolveSettings settings(const std::string& base = {}, const std::string& mod = {}, const std::string& top = {}) {
    using namespace eawr;
    test::ui::TempTree tree("auto-resolve");
    const auto layer = [&](const char* name, const std::string& xml) {
        const auto root = tree.root / name;
        std::filesystem::create_directories(root / "XML");
        if (!xml.empty()) test::ui::write_text(root / "XML" / "RevisedAutoResolve.xml", xml);
        return root;
    };
    // Place Revised above the mods in the VFS to exercise its special base precedence.
    const std::array mounts{
        vfs::MountSpec{std::string(vfs::revised_layer_id), layer("base", base), "data", {}},
        vfs::MountSpec{"top", layer("top", top), "data", {}},
        vfs::MountSpec{"mod", layer("mod", mod), "data", {}}};
    const auto files = vfs::Vfs::mount(mounts);
    expect(files.has_value(), "auto-resolve layers mount");
    auto p = synthetic();
    p.types[0].type = "Kite";
    p.types[0].weapons[0].hit_share = {q(1), AutoResolveTuning::percent(50)};
    p.types[1].type = "Finch";
    p.types[1].category = 1;
    const std::array<std::string, 2> categories{"ModWings", "ModTowers"};
    const auto display = load_forecast_presentation(files.value(), "Test");
    auto loaded = load_auto_resolve_settings(files.value(), std::move(p), categories);
    expect(display.text_keys == loaded.text_keys && display.skin.open_ms == loaded.forecast_display("Test").open_ms,
        "the presentation reader supplies only mounted labels and appearance");
    const auto sizing = load_auto_resolve_profile_tuning(files.value());
    if (loaded.notes.empty())
        expect(auto_resolve_file_fingerprint(files.value()) == auto_resolve_file_fingerprint(loaded),
            "lobby and prepared profiles agree on valid settings");
    expect(sizing.half_width_share == loaded.profile_rules.half_width_share &&
           sizing.default_half_width == loaded.profile_rules.default_half_width, "profile preparation agrees with settings");
    return loaded;
}

// Deliberately decompose the entire aggregate. Adding a field breaks compilation until
// the independent XML test below accounts for the new member.
using RuleValues = std::map<std::string, std::int64_t>;
RuleValues values(const AutoResolveTuning& rules, const AutoResolveProfileTuning& sizing = {}) {
    const auto& [half_width_share, minimum_half_width, default_half_width] = sizing;
    const auto& [step_seconds, default_population, seconds, recharge_seconds, pyrrhic_units,
        focus, quit, retreat_fire, pursuit,
        minimum_fire, cripple, equal, dominance, trial_fire, one_sided_loss, luck, heroic_strength,
        heroic_loss, upset_strength, upset_loss, decisive_strength, decisive_loss, pyrrhic_loss,
        low, medium, even_low, even_high, catch_threshold, default_cell, empty_share, difficulty] = rules;
    return {
        {"half_width_share", half_width_share.raw()}, {"default_half_width", default_half_width.raw()},
        {"step_seconds", step_seconds}, {"default_population", default_population},
        {"catch_threshold", catch_threshold.raw()}, {"minimum_half_width", minimum_half_width.raw()},
        {"default_cell", default_cell.raw()}, {"empty_share", empty_share.raw()},
        {"seconds", seconds}, {"recharge_seconds", recharge_seconds}, {"pyrrhic_units", pyrrhic_units},
        {"focus", focus.raw()}, {"quit", quit.raw()}, {"retreat_fire", retreat_fire.raw()},
        {"pursuit", pursuit.raw()}, {"minimum_fire", minimum_fire.raw()}, {"cripple", cripple.raw()},
        {"equal", equal.raw()}, {"dominance", dominance.raw()}, {"trial_fire", trial_fire.raw()},
        {"luck", luck.raw()}, {"one_sided_loss", one_sided_loss.raw()}, {"heroic_strength", heroic_strength.raw()},
        {"heroic_loss", heroic_loss.raw()}, {"upset_strength", upset_strength.raw()}, {"upset_loss", upset_loss.raw()},
        {"decisive_strength", decisive_strength.raw()}, {"decisive_loss", decisive_loss.raw()},
        {"pyrrhic_loss", pyrrhic_loss.raw()}, {"low", low.raw()}, {"medium", medium.raw()},
        {"even_low", even_low.raw()}, {"even_high", even_high.raw()}, {"difficulty", difficulty}};
}

// Count aggregate initializers independently of the decomposition and the XML map.
struct FieldInitializer {
    template<class T> operator T() const;
};
template<class T, std::size_t... I>
constexpr std::size_t field_count(std::index_sequence<I...>) {
    if constexpr (requires { T{(static_cast<void>(I), FieldInitializer{})..., FieldInitializer{}}; })
        return field_count<T>(std::make_index_sequence<sizeof...(I) + 1>{});
    else return sizeof...(I);
}

void example_rules() {
    namespace fs = std::filesystem;
    const auto path = fs::path("tools") / "revised_auto_resolve" / "RevisedAutoResolve.xml";
    auto root = fs::current_path();
    while (!fs::is_regular_file(root / path) && root != root.parent_path()) root = root.parent_path();
    if (!fs::is_regular_file(root / path)) root = fs::path(__FILE__).parent_path().parent_path().parent_path();
    std::ifstream input(root / path);
    const std::string xml{std::istreambuf_iterator<char>(input), {}};
    expect(!xml.empty(), "auto-resolve example found");
    const auto defaults = settings();
    const auto example = settings(xml);
    const auto custom = settings(xml, R"(<RevisedAutoResolve><ForecastMenu open_ms="625"/></RevisedAutoResolve>)",
        R"(<RevisedAutoResolve><ForecastLayout faction="Test" body_opacity="80"/></RevisedAutoResolve>)");
    expect(custom.forecast_display("test").open_ms == 625 && custom.forecast_display("Test").body_opacity == 80
        && custom.forecast_display("other").body_opacity == 100 && custom.forecast_display("other").width == 500
        && custom.fingerprint == defaults.fingerprint && custom.notes.empty(), "one display override retains the rules and inherited skin");
    const auto mixed = settings(R"(<RevisedAutoResolve>
        <ForecastMenu open_ms="625"/>
        <ForecastLayout cells_across="5" bar_height="16" icon_size="60"/>
        <ForecastIntel partial_half_pp="30" zone_percent="40"/>
    </RevisedAutoResolve>)");
    const auto skin = mixed.forecast_display("Test");
    expect(skin.fits() && skin.open_ms == 625 && skin.bar_height == 16 && skin.zone_percent == 40
        && skin.cells_across == 4 && skin.icon_size == 49 && skin.partial_half_pp == 10
        && mixed.notes.size() == 3 && mixed.notes[0].tag == "ForecastLayout.cells_across"
        && mixed.notes[1].tag == "ForecastLayout.icon_size" && mixed.notes[2].tag == "ForecastIntel.partial_half_pp",
        "incompatible overrides name each rejected attribute and preserve every independent value");
    const auto paired = settings(R"(<RevisedAutoResolve>
        <ForecastLayout icon_size="60" row_step="64" />
    </RevisedAutoResolve>)");
    expect(paired.notes.empty() && paired.forecast_display("Test").icon_size == 60,
        "an icon can fit a taller row declared later in the same element");
    const auto expected = values(AutoResolveTuning{});
    expect(expected.size() == field_count<AutoResolveTuning>(std::index_sequence<>{})
        + field_count<AutoResolveProfileTuning>(std::index_sequence<>{}), "every field has its own XML test");
    expect(defaults.notes.empty() && values(defaults.rules, defaults.profile_rules) == expected && defaults.text_keys.size() == eawr::data::ui::auto_resolve_texts.size(),
        "no file gives built-in rules and all panel keys");
    expect(example.notes.empty() && values(example.rules, example.profile_rules) == expected && defaults.fingerprint == example.fingerprint,
        "example values agree with the built-in settings");
    for (const auto& [name, original] : expected) {
        const auto token = " " + name + "=\"";
        const auto pos = xml.find(token);
        expect(pos != std::string::npos, "example lists " + name);
        if (pos == std::string::npos) continue;
        const auto begin = pos + token.size();
        auto changed = xml;
        auto wanted = expected;
        const bool integer = name.ends_with("seconds") || name == "default_population" || name == "pyrrhic_units";
        const bool upper = name == "medium" || name == "even_high";
        const auto replacement = integer ? "17" : name == "difficulty" ? "false" :
            (name == "dominance" || name == "decisive_strength") ? "3" : upper ? "0.875" : "0.125";
        changed.replace(begin, xml.find('"', begin) - begin, replacement);
        wanted[name] = integer ? 17 : name == "difficulty" ? 0 : Q::from_decimal(replacement).value().raw();
        const auto loaded = settings(changed);
        expect(wanted[name] != original && loaded.notes.empty() && values(loaded.rules, loaded.profile_rules) == wanted &&
               loaded.fingerprint != defaults.fingerprint, "only the requested rule changes for " + name);
    }
}

std::string wrap(const std::string& entries) {
    return "<RevisedAutoResolve>" + entries + "</RevisedAutoResolve>";
}

void mod_chain() {
    const auto base = wrap(R"(<Rules focus="0.2"/>)");
    const auto mod = wrap(R"(<Rules focus="0.25"/><Unit Name="Kite" Attack="2"/>)");
    const auto single = settings({}, mod);
    auto expected = AutoResolveTuning{};
    expected.focus = AutoResolveTuning::percent(25);
    expect(single.notes.empty() && values(single.rules) == values(expected) &&
           single.profiles.types[0].attack == q(2) && single.profiles.types[0].durability == q(1) &&
           single.profiles.types[1].attack == q(1), "one unit and one rule only");
    const auto top = wrap(R"(<Rules luck="0"/><Unit Name="KITE" Durability="3"/>
        <Class Attacker="ModWings" Target="ModTowers" Factor="0.5"/><Texts inferior_win="TEXT_MOD_EDGE"/>)");
    const auto chain = settings(base, mod, top);
    expected.luck = {};
    const auto& kite = chain.profiles.types[0];
    expect(chain.notes.empty() && values(chain.rules) == values(expected) && kite.attack == q(2) &&
           kite.durability == q(3) && chain.text_keys.at("inferior_win") == "TEXT_MOD_EDGE",
           "higher layers preserve omitted rules, unit fields and text slots");
    expect(kite.weapons[0].hit_share[1] == AutoResolveTuning::percent(25) &&
           chain.profiles.types[1].weapons[0].hit_share.empty(), "directional data-defined class factor");
    const auto flat = settings(wrap(R"(<Texts inferior_win="TEXT_MOD_EDGE"/><Rules luck="0" focus=".250"/>
        <Class Attacker="modwings" Target="modtowers" Factor=".5"/><Unit Name="kite" Attack="2" Durability="3"/>)"));
    expect(chain.fingerprint == flat.fingerprint, "effective settings ignore layers, spelling and order");
    const auto invalid = settings({}, mod, wrap(R"(<Rules luck="-1" focus="1.1" typo="2" seconds="0" difficulty="maybe"/>
        <Unit Name="Missing" Attack="2"/><Unit Name="Kite" Attack="bad"/>
        <Class Attacker="Missing" Target="ModTowers" Factor="1"/><Texts bogus="TEXT_OTHER"/><Unknown/>)"));
    expect(invalid.notes.size() == 10 && invalid.fingerprint == single.fingerprint &&
           invalid.profiles.types[0].attack == q(2), "each rejected entry produces one note and preserves prior values");
    const auto unsafe = settings({}, mod, wrap(R"(<Rules low=".9" even_high=".1" seconds="-1"/>
        <Unit Name="Kite" Attack="0" Durability="101"/>
        <Class Attacker="ModWings" Target="ModTowers" Factor="0"/>
        <Class Attacker="ModTowers" Target="ModWings" Factor="1e12"/>)"));
    expect(unsafe.notes.size() == 7 && unsafe.fingerprint == single.fingerprint,
           "unsafe overrides preserve inherited settings");
    const auto sizing = wrap(R"(<Rules half_width_share=".5" default_half_width="120" catch_threshold="2"/>)");
    const auto invalid_rules = settings({}, sizing, wrap(R"(<Rules step_seconds="0" seconds="86401"
        recharge_seconds="86401" default_population="0" pyrrhic_units="0" one_sided_loss="1.1"
        catch_threshold="0" default_hit="1.1" default_cell="101" empty_share="-1"
        half_width_share="0" default_half_width="1000001" exposure=".2"/>)"));
    expect(invalid_rules.notes.size() == 13 && invalid_rules.fingerprint == settings(sizing).fingerprint &&
           invalid_rules.profile_rules.default_half_width == q(120) && invalid_rules.rules.catch_threshold == q(2),
           "invalid solver and sizing fields preserve the preceding layer");
    const auto shifted = settings(wrap(R"(<Rules low=".75" even_high=".6"/><Rules medium=".875" even_low=".375"/>)"));
    const auto reordered = settings(wrap(R"(<Rules medium=".875" even_low=".375" low=".75" even_high=".6"/>)"));
    expect(shifted.notes.empty() && reordered.notes.empty() && shifted.fingerprint == reordered.fingerprint &&
           shifted.rules.low == AutoResolveTuning::percent(75), "validate cutoffs after the whole layer");
    const auto inverted = settings({}, mod, wrap(R"(<Rules even_high=".3" even_low=".7" focus=".5"/>)"));
    expect(inverted.notes.size() == 2 && inverted.rules.even_low == expected.even_low &&
           inverted.rules.even_high == expected.even_high && inverted.rules.focus == AutoResolveTuning{}.focus,
           "a reversed pair rejects both overrides and keeps unrelated changes");
    const auto heroic = settings({}, wrap(R"(<Rules heroic_strength="1"/>)"),
        wrap(R"(<Rules decisive_strength="1"/>)"));
    expect(heroic.notes.size() == 1 && heroic.notes.front().message.find("heroic_strength") != std::string::npos &&
        heroic.notes.front().message.find("decisive_strength") != std::string::npos &&
        heroic.rules.decisive_strength == expected.decisive_strength, "later overlapping verdict rejected by name");
    const auto upset = settings({}, wrap(R"(<Rules decisive_strength=".9"/>)"), wrap(R"(<Rules upset_strength=".95"/>)"));
    expect(upset.notes.size() == 1 && upset.rules.upset_strength == expected.upset_strength, "second heroic limit");
    const auto steps = settings({}, wrap(R"(<Rules seconds="7200" step_seconds="2"/>)"), wrap(R"(<Rules step_seconds="1"/>)"));
    expect(steps.notes.size() == 1 && steps.rules.step_seconds == 2, "step budget across layers");
    const auto offset = settings(wrap(R"(<Rules even_low="0.6" even_high="0.7"/>)"));
    expect(offset.notes.size() == 2 && offset.fingerprint == settings().fingerprint, "even band must contain half");
    const auto text = settings(wrap(R"(<Texts low="TEXT_MOD_LOW"/>)"));
    expect(text.text_keys.at("low") == "TEXT_MOD_LOW" && auto_resolve_file_fingerprint(text) == 0,
        "display keys leave the rules unchanged");
    const auto full = settings(wrap(R"(<Rules even_low="0" even_high="1"/>)"));
    expect(auto_resolve_file_fingerprint(full) != 0 && full.notes.empty() && full.rules.even_share(q(1)), "full even interval");
    auto balanced = fleets(2);
    auto normal = AutoResolveTuning{};
    normal.even_low = AutoResolveTuning::percent(10);
    normal.even_high = AutoResolveTuning::percent(90);
    expect(auto_resolve_exchange(balanced, synthetic(), {}, normal) ==
        auto_resolve_exchange(balanced, synthetic(), {}, full.rules), "the full interval retains full luck");
    const auto broken = settings({}, mod, "<broken");
    expect(broken.notes.size() == 1 && broken.fingerprint == single.fingerprint, "malformed layer skipped");
    const auto reset = settings({}, mod, wrap(R"(<Unit Name="Kite" Attack="1"/><Rules focus="0.5"/>)"));
    expect(reset.fingerprint == settings().fingerprint, "explicit neutral factors restore the default fingerprint");
}

// #14111: the land group, and corrections that reach land profiles as they reach ships.
void land_group() {
    namespace fs = std::filesystem;
    using namespace eawr;
    const auto values_of = [](const AutoResolveLandTuning& land) {
        const auto& [half_width_share, select_box_share, minimum_half_width, default_half_width, blast_share] = land;
        return std::map<std::string, std::int64_t>{{"half_width_share", half_width_share.raw()},
            {"select_box_share", select_box_share.raw()}, {"minimum_half_width", minimum_half_width.raw()},
            {"default_half_width", default_half_width.raw()}, {"blast_share", blast_share.raw()}};
    };
    const auto built_in = values_of({});
    const auto path = fs::path("tools") / "revised_auto_resolve" / "RevisedAutoResolve.xml";
    auto root = fs::current_path();
    while (!fs::is_regular_file(root / path) && root != root.parent_path()) root = root.parent_path();
    if (!fs::is_regular_file(root / path)) root = fs::path(__FILE__).parent_path().parent_path().parent_path();
    std::ifstream input(root / path);
    const std::string xml{std::istreambuf_iterator<char>(input), {}};
    const auto defaults = settings();
    const auto group = xml.find("<Land ");
    expect(group != std::string::npos && values_of(settings(xml).land_rules) == built_in && values_of(defaults.land_rules) == built_in,
        "the example lists the built-in land values");
    for (const auto& [name, original] : built_in) {
        const auto token = " " + name + "=\"";
        const auto at = group == std::string::npos ? group : xml.find(token, group);
        expect(at != std::string::npos && at < xml.find("/>", group), "the example's land group has " + name);
        const auto changed = settings(wrap("<Land" + token + "0.875\"/>"));
        auto wanted = built_in;
        wanted[name] = q(7).raw() / 8;
        expect(wanted[name] != original && changed.notes.empty() && values_of(changed.land_rules) == wanted
                && changed.fingerprint != defaults.fingerprint
                && values(changed.rules, changed.profile_rules) == values(defaults.rules, defaults.profile_rules),
            "only the land value changes for " + name);
    }
    // #14131: the numbers of the battle itself, in an element of their own.
    const auto numbers = [](const AutoResolveSettings& s) {
        return std::array{s.land_battle.seconds, s.land_battle.advance_seconds, s.land_battle.bombing_seconds, s.land_battle.reserve_waves};
    };
    for (const auto* name : {"seconds", "advance_seconds", "bombing_seconds", "reserve_waves"})
        expect(xml.find(std::string(" ") + name + "=\"", xml.find("<Land seconds=")) < xml.find("/>", xml.find("<Land seconds=")),
            std::string("the example lists the land value ") + name);
    expect(settings(xml).land_battle == AutoResolveLandRules{} && defaults.land_battle == AutoResolveLandRules{}, "and lists the built-in values");
    const auto battle = settings(wrap(R"(<Land seconds="60" advance_seconds="0" bombing_seconds="0" reserve_waves="0"/>)"));
    expect(battle.notes.empty() && numbers(battle) == std::array<std::uint32_t, 4>{60, 0, 0, 0} && battle.fingerprint != defaults.fingerprint
        && battle.rules == defaults.rules, "land battles have their own length, and their numbers change the fingerprint");
    expect(settings(wrap(R"(<Land seconds="0"/>)")).notes.size() == 1, "a battle without time is refused");
    const auto refused = settings(wrap(R"(<Land half_width_share="0" blast_share="2" focus="0.2"/>)"));
    expect(refused.notes.size() == 3 && refused.fingerprint == defaults.fingerprint, "land values out of range and foreign names are refused");

    test::ui::TempTree tree("auto-resolve-land");
    fs::create_directories(tree.root / "XML");
    test::ui::write_text(tree.root / "XML" / "RevisedAutoResolve.xml", wrap(R"(<Unit Name="Squad" Attack="2" Durability="3"/>
        <Unit Name="Kite" Attack="2"/><Unit Name="Nobody" Attack="2"/><Class Attacker="ModWings" Target="ModTowers" Factor="0.5"/>)"));
    const std::array mounts{vfs::MountSpec{"mod", tree.root, "data", {}}};
    const auto files = vfs::Vfs::mount(mounts);
    expect(files.has_value(), "land correction layer mounts");
    if (!files) return;
    auto space = synthetic(), land = synthetic();
    space.types[0].type = "Kite";
    land.land = true;
    land.types[0].type = "Squad";
    const std::array<std::string, 2> categories{"ModWings", "ModTowers"};
    const auto applied = apply_auto_resolve_settings(read_auto_resolve_settings(files.value()), space, categories, land);
    const auto& squad = applied.land_profiles.types[0];
    expect(squad.attack == q(2) && squad.durability == q(3) && applied.profiles.types[0].attack == q(2)
            && applied.profiles.types[0].durability == q(1), "a Unit correction reaches the set that has the type");
    expect(squad.weapons[0].hit_share.size() > 1 && squad.weapons[0].hit_share[1] == AutoResolveTuning::percent(50)
            && applied.profiles.types[0].weapons[0].hit_share[1] == AutoResolveTuning::percent(50), "a Class correction reaches both");
    expect(applied.notes.size() == 1, "only a name neither set has is unknown");
    const auto alone = apply_auto_resolve_settings(read_auto_resolve_settings(files.value()), space, categories);
    expect(alone.profiles == applied.profiles, "land profiles beside them change no space profile");
}

// #14131. Every value is made up; no fought battle stands behind these.
ExchangeBattle invasion(std::initializer_list<std::uint32_t> attackers, std::initializer_list<std::uint32_t> defenders) {
    auto b = fleets(0);
    b.land = true;
    for (auto& side : b.sides) side.can_retreat = false;
    for (const auto type : attackers) append(b.sides[0], type);
    for (const auto type : defenders) append(b.sides[1], type);
    for (auto& side : b.sides) for (auto& entry : side.roster) {
        entry.waiting = true;
        entry.population = q(1);
        entry.can_leave = false;
    }
    return b;
}
void land_battles() {
    AutoResolveTuning t;
    t.luck = {};
    t.seconds = 900;
    auto p = synthetic();
    p.land = true;
    const auto run = [&](const ExchangeBattle& b) { return auto_resolve_exchange(b, p, {}, t); };
    const auto dead = [](const auto& units) { return std::count_if(units.begin(), units.end(), [](const auto& row) { return row.destroyed; }); };
    {
        auto b = invasion({1, 1, 1, 1}, {0, 0});
        const auto won = run(b);
        expect(won.error == ExchangeOutcome::Error::none && won.round.winner == 1 && !won.round.retreating_player
            && dead(won.units[1]) == 2 && !won.ledger_errors, "a stronger invader wins, and nobody leaves the ground he lost");
        std::swap(b.sides[0], b.sides[1]);
        b.defender = 0;
        const auto mirrored = run(b);
        expect(mirrored.round.winner == 1 && mirrored.units[1] == won.units[0] && mirrored.units[0] == won.units[1]
            && mirrored.verdict == won.verdict, "the order of the sides changes nothing");
    }
    {
        // Two companies alone fall. A turret of the planet holds with them, and the campaign's own units hold the result.
        p.types.push_back(profile(2000, 100));
        auto b = invasion({1, 1, 1, 1}, {0, 0, 4});
        b.sides[1].roster.back().waiting = false;
        b.sides[1].roster.back().local = true;
        const auto held = run(b);
        expect(held.round.winner == 2 && dead(held.units[0]) == 4, "a garrison with a strong turret holds");
        p.types.pop_back();
    }
    {
        // LC-47..49: eight companies win together. Two at a time they lose, and with a second landing point they win again.
        auto b = invasion({1, 1, 1, 1, 1, 1, 1, 1}, {2, 2, 2});
        expect(run(b).round.winner == 1, "without a limit everybody lands at once");
        b.sides[0].landing = {q(2)};
        const auto waves = run(b);
        expect(waves.round.winner == 2 && dead(waves.units[0]) == 8, "who comes down in small waves loses");
        b.sides[0].landing = {q(2), q(8)};
        b.land_rules.advance_seconds = 0;
        expect(run(b).round.winner == 1, "more room on the ground lands them together again");
        b.sides[0].capacity = q(2);
        expect(run(b).round.winner == 2, "the ground maximum of the planet limits the landing points");
        b.sides[0].capacity.reset();
        b.sides[0].landing = {q(2)};
        append(b.sides[1], 2);
        append(b.sides[1], 2);
        t.seconds = 4;
        const auto short_battle = run(b);
        expect(short_battle.round.winner == 2 && dead(short_battle.units[0]) < 8, "a company that never came down is not lost with the others");
        t.seconds = 900;
        b.sides[0].landing = {Q{}};
        expect(run(b).round.winner == 2 && dead(run(b).units[0]) == 8, "a landing zone too small for a company still takes one at a time");
    }
    {
        // A building without guns falls to two companies. The strong unit it sends out turns that around.
        p.types.push_back(profile(300, 0));
        p.types.push_back(profile(4000, 200));
        p.types.back().speed = q(1);
        auto b = invasion({1, 1}, {4});
        b.sides[1].roster.front().waiting = false;
        expect(run(b).round.winner == 1, "an unarmed building cannot hold");
        p.types[4].craft.push_back({5, 1, 0, q(1)});
        expect(run(b).round.winner == 2, "what a building spawns fights for it");
        // An endless reserve ends after the waves of the settings.
        p.types[4] = profile(100000, 0);
        p.types[4].craft.push_back({5, 1, 0xffffffffU, q(1)});
        p.types[5] = profile(10, 10);
        p.types[5].speed = q(1);
        b.land_rules.reserve_waves = 0;
        const auto none = run(b);
        b.land_rules.reserve_waves = 4;
        const auto four = run(b);
        expect(four.launches[1] > none.launches[1] && four.launches[1] <= none.launches[1] + 4, "replacements come, and not without end");
        p.types[4].craft.front().reserve = 6;
        const auto authored = run(b);
        b.land_rules.reserve_waves = 0;
        expect(run(b).launches == authored.launches && authored.launches[1] > four.launches[1], "a reserve the data limits ignores the setting");
        p.types.resize(4);
    }
    {
        const auto b = invasion({0, 0, 0, 0, 0, 3}, {2});
        const auto won = run(b);
        expect(won.round.winner == 1 && !won.units[0].back().destroyed && won.hull_lost[0] > Q{}, "heroes are lost last");
    }
    {
        // A company loses its members one by one, so it fires less the more of them are gone.
        p.types.push_back(profile(300, 30));
        p.types.push_back(profile(10000, 40));
        const auto b = invasion({4}, {5});
        t.seconds = 5;
        const auto single = run(b);
        p.types[4].members = 3;
        const auto company = run(b);
        expect(!company.units[0].front().destroyed == !single.units[0].front().destroyed
            && company.units[1].front().hull > single.units[1].front().hull, "a company's strength falls with its members");
        t.seconds = 900;
        p.types.resize(4);
    }
    {
        // Native units: one row stands for all of a type. Nothing else holds this planet.
        auto b = invasion({1, 1}, {0});
        auto& natives = b.sides[1].roster.front();
        natives.local = true;
        natives.waiting = false;
        expect(run(b).round.winner == 1, "one native falls");
        natives.count = 20;
        expect(run(b).round.winner == 2, "twenty of them do not");
    }
    {
        auto b = invasion({0}, {2});
        p.types.push_back(profile(1, 1000));
        expect(run(b).round.winner == 2, "too weak without the bombers");
        b.sides[0].bomber = 4;
        expect(run(b).round.winner == 1, "a bombing run counts before the first exchange");
        AutoResolveDifficulty difficulty;
        difficulty.sides[0].damage = {};
        expect(auto_resolve_exchange(b, p, difficulty, t).round.winner == 2, "the side's difficulty reaches the bombers");
        b.land_rules.bombing_seconds = 0;
        expect(run(b).round.winner == 2, "and can be turned off");
        // Three quarters of the garrison's hull, and all of it with a bonus that names the bomber alone.
        b.land_rules.bombing_seconds = 5;
        p.types[4] = profile(1, 60);
        expect(run(b).round.winner == 2, "a light bomber leaves enough of the garrison");
        auto& bonus = p.types[0].bonuses.emplace_back();
        bonus.recipients = {4};
        bonus.percentages[1] = q(1);
        expect(run(b).round.winner == 1, "a bonus of the invader reaches the bombers");
        p.types[0].bonuses.clear();
        p.types.pop_back();
    }
    {
        // Out of time: the troops still in orbit are many, but they hold nothing.
        t.seconds = 1;
        auto b = invasion({1, 1, 1, 1, 1, 1, 1, 1}, {2});
        b.sides[0].landing = {q(1)};
        const auto late = run(b);
        expect(late.round.winner == 2 && dead(late.units[0]) == 1, "the defender keeps the planet against troops in orbit");
        expect(run(invasion({1}, {1})).round.winner == 2, "a tie leaves the planet to the defender");
        expect(run(invasion({2}, {1})).round.winner == 1, "the stronger troops on the ground win");
        b = invasion({0, 2, 2, 2, 2, 2, 2, 2, 2}, {2, 2, 2});
        b.sides[0].landing = {q(1)};
        expect(run(b).round.winner == 2, "nobody of the invader left on the ground: the defender keeps it");
        t.seconds = 900;
    }
}

// The same seam a campaign uses: which battles the exchange takes, and what it tells about the planet's own units.
void land_solver() {
    auto p = synthetic();
    p.land = true;
    AutoResolveBattleContext battle;
    battle.land = true;
    battle.defender = 1;
    battle.tables.profiles = &p;
    const auto add = [](std::vector<AutoResolveBattleEntry>& rows, eawr::sim::EntityId id, std::string type, std::optional<std::uint32_t> profile) {
        auto& row = rows.emplace_back();
        row.unit.id = id;
        row.unit.type = std::move(type);
        row.profile = profile;
        row.population = q(1);
        row.can_leave = false;
        row.waiting = true;
    };
    for (std::size_t i = 0; i < 2; ++i) {
        battle.sides[i].owner = static_cast<std::uint32_t>(i + 1);
        battle.sides[i].capacity.reset();
    }
    for (eawr::sim::EntityId id = 10; id < 14; ++id) add(battle.sides[0].roster, id, "Company", 1);
    // WAR-22: the planet without a base is in the gathered list and has no type.
    add(battle.sides[1].roster, 1, "", {});
    battle.sides[1].roster.front().unit.planet = true;
    auto result = modern_exchange(battle);
    expect(!result.record && result.fallback_reason == "empty land roster", "an empty planet is left to the original rules");
    add(battle.sides[1].roster, 20, "Garrison", 0);
    result = modern_exchange(battle);
    expect(result.record && result.step.state.outcome && result.step.state.outcome->winner == 1 && result.record->units.size() == 5,
        "a planet without a base gives no entry without a type");
    const auto killed = [&](eawr::sim::EntityId id) {
        const auto& rows = result.step.state.outcome->allocations;
        return std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.id == id && row.killed; });
    };
    // Native units turn the battle, and the result names none of them.
    const auto native = (eawr::sim::EntityId{1} << 63U) + 1;
    add(battle.sides[1].local, native, "Native", 2);
    battle.sides[1].local.front().waiting = false;
    battle.sides[1].local.front().count = 20;
    result = modern_exchange(battle);
    expect(result.record && result.step.state.outcome->winner == 2 && result.record->units.size() == 5 && killed(10) && !killed(20),
        "native forces fight along");
    if (result.record) {
        const auto& outcome = *result.step.state.outcome;
        expect(std::none_of(outcome.allocations.begin(), outcome.allocations.end(), [&](const auto& row) { return row.id == native; })
            && std::none_of(result.record->units.begin(), result.record->units.end(), [&](const auto& row) { return row.id == native; })
            && std::none_of(outcome.retained_queues[1].begin(), outcome.retained_queues[1].end(), [&](const auto& row) { return row.id == native; }),
            "the campaign hears nothing of units it does not hold");
    }
    // A company of the invader that cannot be measured never leaves its orbit, so a lost battle does not cost it.
    add(battle.sides[0].roster, 15, "Riddle", {});
    result = modern_exchange(battle);
    expect(result.record && result.step.state.outcome->winner == 2 && killed(10) && !killed(15), "an unmeasured invader stays in orbit");
    battle.sides[0].roster.pop_back();
    battle.sides[1].local.clear();
    // One company nobody can measure goes down with its side. A side of nothing else is a case for the original rules.
    add(battle.sides[1].roster, 21, "Riddle", {});
    result = modern_exchange(battle);
    expect(result.record && result.step.state.outcome->winner == 1 && killed(20) && killed(21), "an unmeasured company shares its side's fate");
    battle.sides[1].roster.erase(battle.sides[1].roster.begin() + 1);
    result = modern_exchange(battle);
    expect(!result.record && result.fallback_reason == "no usable land profile for Riddle", "the reason names whom nothing is known about");
    p.land = false;
    expect(modern_exchange(battle).fallback_reason == "land profiles unavailable", "space profiles never settle a ground battle");
}

void reviewed_cases() {
    AutoResolveTuning t;
    t.luck = {};
    auto b = fleets(1);
    auto p = synthetic();
    auto run = [&] { return auto_resolve_exchange(b, p, {}, t); };
    b.sides[1].roster[0].profile = 1;
    p.types[0].weapons[0].targets = {9};
    p.types[1].weapons[0].targets = {9};
    b.sides[0].computer = true;
    b.sides[0].roster[0].learning_type = "member";
    b.category_bits = {1};
    auto r = run();
    expect(r.round.retreating_player == 1 && r.units[0][0].escaped && r.round.remaining[1].size() == 3,
        "untargetable tie retreats on timeout");
    expect(r.round.learning.size() == 1 && r.round.learning.front().type == "member" &&
        !r.round.allocations[0].killer && !r.round.allocations[0].final_blow_player, "AI learning and surviving attribution");
    b.sides[0].can_retreat = false;
    append(b.sides[0], 2);
    p.types[2].transport = true;
    r = run();
    expect(!r.round.retreating_player && r.units[0][0].destroyed && r.units[0][1].destroyed &&
        r.round.allocations.front().killer == b.sides[1].roster[0].unit.id, "interdicted survivors lost");
    b.sides[0].can_retreat = true;
    append(b.sides[0], 2);
    append(b.sides[0], 2);
    b.sides[0].roster.back().unit.named_hero = true;
    p.types[2].speed = q(1);
    p.types[1].speed = q(4);
    r = run();
    expect(r.units[0][3].escaped && r.units[0][2].destroyed && r.losses[0] == ExchangeLoss::medium,
        "pursuit catches one ordinary transport first");
    b.sides[0].roster[0].can_leave = false;
    r = run();
    expect(r.units[0][0].destroyed && !r.units[0][0].escaped && r.units[0][3].escaped &&
        r.round.retreating_player == 1, "immobile unit is lost while mobile survivors leave");
    for (auto& e : b.sides[0].roster) e.can_leave = false;
    r = run();
    expect(!r.round.retreating_player && r.round.retained_queues[0].empty(), "no mobile survivor, no retreat");
    p = synthetic();
    b = fleets(1);
    t.seconds = 1;
    b.sides[0].roster.front().waiting = true;
    b.sides[0].capacity = q(0);
    expect(run().units[1][0].hull == q(100), "zero population cap keeps reserves waiting");
    b.sides[0].roster.front().population = Q::from_ratio(3, 2).value();
    b.sides[0].capacity = Q::from_ratio(5, 4).value();
    expect(run().units[1][0].hull == q(100), "fractional excess keeps the reinforcement waiting");
    b.sides[0].capacity = Q::from_ratio(3, 2).value();
    expect(run().units[1][0].hull == q(90), "a fractional exact fit is admitted");
    b.sides[0].capacity.reset();
    expect(run().units[1][0].hull == q(90), "unlimited population admits reserves");
    t.seconds = AutoResolveTuning{}.seconds;
    b = fleets(0);
    for (int i = 0; i < 10; ++i) append(b.sides[0], 2);
    append(b.sides[0], 0);
    append(b.sides[1], 1);
    p.types[1] = profile(20000, 20);
    r = run();
    expect(r.one_sided && r.missing[0] > r.units[0][0].strength && std::abs(r.committed[0].raw() - r.missing[0].raw()) <= r.strength[0].raw() / Q::scale,
        "sustained fire is shared beyond the first large hull");
    b = fleets(1);
    b.sides[1].roster[0].profile = 1;
    p.types[0] = profile(10, 1000);
    p.types[0].weapons[0].range = q(10);
    p.types[1] = profile(1000, 100);
    p.types[1].speed = q(1);
    r = run();
    expect(r.verdict == ExchangeVerdict::heroic && r.losses[0] == ExchangeLoss::low &&
        r.losses[1] == ExchangeLoss::high, "heroic and crushing, low and high");
    p.types[0].hull = q(1000);
    expect(run().verdict == ExchangeVerdict::decisive, "decisive victory and defeat");
    p = synthetic();
    b = fleets(5);
    append(b.sides[1], 0);
    t.decisive_strength = q(10);
    t.heroic_strength = t.upset_strength = {};
    expect(run().verdict == ExchangeVerdict::pyrrhic, "pyrrhic victory and narrow defeat");
    t = {};
    t.luck = {};
    t.seconds = 5;
    b = fleets(1);
    b.sides[1].roster[0].profile = 1;
    p.types[0].craft.push_back({2, 1, 10, q(2)});
    p.types[2] = profile(5, 5);
    p.types[2].category = 2;
    p.types[1].weapons[0].targets = {2};
    // Keep the reserve test below the carrier's withdrawal threshold.
    p.types[1].weapons[0].dps = q(7);
    expect(run().launches[0] == 0, "stationary craft stay aboard");
    p.types[2].speed = q(3);
    r = run();
    expect(r.launches[0] == 3 && r.craft_kills[0] == 3 && r.units[0].size() == 1,
        "fighters kill bombers, reserve replaces each lost slot at interval");
    p.types[0].tier_craft[1] = p.types[0].craft;
    b.sides[0].tech = 0;
    expect(run().launches[0] == 0, "an empty authored carrier tier releases nothing");
    b.sides[0].tech = 1;
    expect(run().launches[0] == 3, "the owner tech selects the carrier complement");
    b.sides[0].tech.reset();
    p.types[1].weapons[0].targets = {0};
    b.sides[0].can_retreat = false;
    t.seconds = 2;
    p.types[0].hull = q(100);
    p.types[2].weapons[0].dps = q(10);
    p.types[1].weapons[0].dps = q(100);
    r = run();
    expect(r.units[1][0].hull < q(180), "orphan squadron keeps firing");
    p.types[0].attack = Q::from_raw(std::numeric_limits<std::int64_t>::max());
    AutoResolveDifficulty d;
    d.sides[0].damage = q(2);
    expect(auto_resolve_exchange(b, p, d, t).error == ExchangeOutcome::Error::overflow,
        "unscalable factor requests original solver");
    b.sides[0].roster[0].profile = 999;
    expect(run().error == ExchangeOutcome::Error::invalid_profile, "missing profile signalled");
}

void repeated_hits() {
    auto b = fleets(0);
    append(b.sides[0], 0);
    append(b.sides[1], 1);
    append(b.sides[1], 2);
    AutoResolveProfiles p;
    p.types = {profile(1000, 1), profile(1000, 1), profile(1000000, 1000)};
    p.types[0].range = q(100);
    p.types[0].weapons[0].targets = {0};
    p.types[0].weapons[0].dps = Q::from_raw(5592405333LL);
    p.types[1].hero = true;
    p.types[2].category = 1;
    p.types[1].range = p.types[2].range = q(1);
    AutoResolveTuning t;
    t.seconds = 3;
    const auto start = auto_resolve_exchange(b, p, {}, t);
    expect(start.units[1][0].hull.raw() == 1, "three shots leave one hull quantum");
    const auto end = auto_resolve_exchange(b, p);
    expect(end.error == ExchangeOutcome::Error::none && !end.scale_shift && !end.ledger_errors &&
        !end.invalid_overkill && end.max_aim_passes >= 2 && end.max_aim_passes <= 6 &&
        end.units[1][1].hull < start.units[1][1].hull, "one-quantum hero has bounded trial and battle passes");

    // A power-of-two gun keeps re-aim rounding below a thousandth of a
    // hull point across these short runs. Compare with individual hits.
    t.seconds = 1;
    t.luck = {};
    p.types[0].weapons[0].dps = q(1024);
    std::uint32_t random = 17;
    for (unsigned i = 0; i < 64; ++i) {
        random = random * 1664525U + 1013904223U;
        p.types[1].hull = q(600 + (random >> 8) % 201);
        const auto batch = auto_resolve_exchange(b, p, {}, t);
        const auto single = testing::exchange_ledger_fault(b, p, t, 9);
        expect(!batch.ledger_errors && !single.ledger_errors && batch.max_aim_passes < single.max_aim_passes &&
            batch.round.winner == single.round.winner, "funded hits settle together");
        for (std::size_t j = 0; j < 2; ++j)
            expect(std::abs(batch.units[1][j].hull.raw() - single.units[1][j].hull.raw()) <= Q::scale / 1000,
                "batched and individual hits agree within power rounding");
    }
}

void surplus_cases() {
    AutoResolveTuning t;
    t.seconds = 1;
    t.luck = {};
    auto b = fleets(0);
    append(b.sides[0], 0);
    for (unsigned i = 0; i < 5; ++i) append(b.sides[0], 1);
    append(b.sides[1], 2);
    AutoResolveProfiles p;
    p.types = {profile(10, 1000), profile(10000, 1), profile(1000000, 500)};
    auto run = [&] { return auto_resolve_exchange(b, p, {}, t); };
    auto r = run();
    expect(r.units[0][0].destroyed && !r.units[0][1].destroyed &&
        r.missing[0].nearest_even_to_integer() == 500 && !r.ledger_errors && !r.invalid_overkill,
        "glass picket leaves only 490 damage for five tanks");
    {
        auto adjusted = p;
        // Keep the shielded picket weaker than the tanks so protection
        // cannot divert its damage to a payer. Its shield takes double.
        adjusted.types[0] = profile(10, 1);
        adjusted.types[0].shields = q(10);
        adjusted.types[0].shield_type = 1;
        adjusted.shields = {{q(1), q(2)}};
        adjusted.types[1].category = 1;
        adjusted.types[2].weapons[0].repeat_factor = {Q::from_raw(Q::scale / 2), q(1)};
        auto& defence = adjusted.types[0].bonuses.emplace_back();
        defence.self = true;
        defence.recipients = {0};
        defence.percentages[4] = Q::from_raw(Q::scale / 4);
        auto focused = t;
        focused.focus = q(1);
        const auto paid = auto_resolve_exchange(b, adjusted, {}, focused);
        expect(paid.error == ExchangeOutcome::Error::none && !paid.ledger_errors && !paid.invalid_overkill
            && paid.units[0][0].destroyed && paid.units[0][1].hull.nearest_even_to_integer() == 9540
            && paid.max_aim_passes > 1 && paid.max_aim_passes <= 61,
            "shield conversion and surplus retarget respect distinct defence and repeat rates");
    }
    for (unsigned fault : {1U, 2U, 3U}) {
        const auto bad = testing::exchange_ledger_fault(b, p, t, fault);
        expect(bad.ledger_errors || bad.invalid_overkill, "ledger catches discard, false overkill and old conversion");
    }
    for (bool hero : {false, true}) {
        p.types[0] = profile(10, hero ? 1000 : 2000);
        p.types[0].hero = hero;
        r = run();
        expect(!r.ledger_errors && !r.invalid_overkill && r.units[0][0].hull.nearest_even_to_integer() == 1 &&
            r.units[0][1].hull > q(8000) && r.units[0][5].hull == q(10000),
            "glass ship hands down only its floor and returns surplus to tanks");
        for (unsigned fault : {4U, 5U, 6U, 7U})
            expect(testing::exchange_ledger_fault(b, p, t, fault).ledger_errors > 0,
                "snapshot rejects excess conversion, dropped power, unbounded rounding and unpaid own spare");
    }
    p.types.push_back(profile(10000, 4));
    b.sides[0].roster.back().profile = 3;
    expect(testing::exchange_ledger_fault(b, p, t, 8).ledger_errors > 0,
        "snapshot rejects a stronger payer ahead of a weaker one");
    b.sides[0].roster.back().profile = 1;
    p.types.pop_back();
    p.types[0] = profile(10, 0);
    r = run();
    expect(r.units[0][0].destroyed && r.missing[0].nearest_even_to_integer() == 500,
        "unarmed picket cannot absorb surplus");
    p.types[1].shields = q(700);
    r = run();
    expect(r.units[0][1].hull == q(10000) && r.missing[0].nearest_even_to_integer() == 500,
        "re-aimed fire encounters fresh shields");
    p.types[1].shield_type = 1;
    p.shields = {{q(1), AutoResolveTuning::percent(50)}};
    expect(run().missing[0].nearest_even_to_integer() == 255, "new target supplies its own modifiers");
    p.types[1].category = 1;
    p.types[2].weapons[0].targets = {0};
    r = run();
    expect(r.overkill[0] == q(490) && !r.invalid_overkill, "overkill only against unreachable survivors");

    b = fleets(0);
    append(b.sides[0], 0);
    append(b.sides[0], 1);
    append(b.sides[0], 1);
    append(b.sides[1], 2);
    p = {};
    p.types = {profile(10, 640), profile(10000, 1), profile(1000000, 20000)};
    p.types[0].category = 1;
    p.types[2].weapons[0].targets = {0};
    r = run();
    expect(!r.ledger_errors && !r.invalid_overkill && r.units[0][0].hull > q(7) &&
        r.units[0][1].hull <= q(1001) && r.units[0][2].hull <= q(1001),
        "untargetable picket pays only the two floors, second tank receives full surplus");

    p.types = {profile(10, 1), profile(1000, 1), profile(1000000, 500)};
    p.types[0].shields = q(10);
    p.types[1].armour_type = 1;
    p.armour = {{Q{}, q(1)}};
    t.focus = q(1);
    r = run();
    expect(!r.ledger_errors && !r.invalid_overkill && r.missing[0].nearest_even_to_integer() == 500 &&
        r.units[0][1].hull.nearest_even_to_integer() == 510, "zero armour returns shield surplus at shield rate");
    b.sides[0].roster[1].profile = 0;
    r = run();
    expect(!r.ledger_errors && r.units[0][2].hull.nearest_even_to_integer() == 520,
        "zero armour exposes the next member's shield");
    t.focus = AutoResolveTuning{}.focus;
    p = {};
    b = fleets(0);
    p.types = {profile(100, 10), profile(100, 10), profile(1, 395)};
    p.types[1].hero = true;
    for (unsigned i = 0; i < 3; ++i) append(b.sides[0], 0);
    append(b.sides[0], 1);
    append(b.sides[1], 2);
    expect(!run().one_sided, "a costly reduced-fire win cannot admit sharing");
    r = testing::exchange_variant(b, p, t, 0, q(1), true, nullptr);
    expect(r.units[0][0].destroyed && r.units[0][1].destroyed &&
        r.units[0][2].destroyed && !r.units[0][3].destroyed, "at the floor ordinary ships die before a hero");
    p.types[2].weapons[0].dps = q(150);
    expect(!run().one_sided, "hull losses alone disqualify an otherwise clear win");
    t.one_sided_loss = q(1);
    r = run();
    expect(r.one_sided, "changing the admission threshold enables the shared exchange");
    t.one_sided_loss = AutoResolveTuning{}.one_sided_loss;
    expect(r.units[0][1].hull < q(100) && r.units[0][2].hull < q(100) && r.units[0][3].hull < q(100)
        && r.strength_lost[0] == Q{} && r.hull_lost[0] > AutoResolveTuning::percent(30),
        "nonlethal shared damage is visible on peers and heroes");

    // At equal durability, distinct ranks make loss order observable.
    p.types.push_back(profile(100, 20));
    b.sides[0].roster[0].profile = 3;
    p.types[2].weapons[0].dps = q(370);
    r = testing::exchange_variant(b, p, t, 0, q(1), true, nullptr);
    expect(!r.ledger_errors && !r.units[0][0].destroyed && r.units[0][1].destroyed &&
        !r.units[0][3].destroyed, "at the floor weaker ordinary ships die before stronger peers and heroes");

    b = fleets(1);
    b.sides[1].roster.front().profile = 1;
    p.types = {profile(100, 1), profile(150, 20), profile(10, 100)};
    p.types[0].craft.push_back({2, 1, 0, {}});
    p.types[2].speed = q(1);
    p.types[2].category = 2;
    p.types[1].weapons[0].targets = {2};
    r = run();
    expect(r.craft_kills[0] == 1 && r.round.remaining[0][1] == q(10) &&
        r.strength_lost[0] > AutoResolveTuning::percent(70) && r.round.winner == 2,
        "last craft lost reduces carrier to its own strength and reverses timeout");
    p.types[0].craft.clear();
    p.types[0].station = true;
    p.types[1].weapons[0].targets.clear();
    expect(run().round.allocations.front().base_changed, "destroyed station with no level list changes base");

    b = fleets(0);
    p.types = {profile(10, 10), profile(20, 20)};
    for (auto& side : b.sides) { append(side, 0); append(side, 1); }
    r = run();
    expect(r.round.winner == 2 && r.units[1][0].destroyed && !r.units[1][1].destroyed,
        "defender keeps strongest after simultaneous annihilation");
    t.even_low = AutoResolveTuning::percent(40);
    t.luck = AutoResolveTuning{}.luck;
    append(b.sides[1], 0);
    const auto original = run();
    std::swap(b.sides[0], b.sides[1]);
    b.defender = 0;
    r = run();
    expect(r.even == original.even && r.units[1] == original.units[0] && r.units[0] == original.units[1],
        "asymmetric even settings give symmetric luck");
}

void cases() {
    repeated_hits();
    surplus_cases();
    reviewed_cases();
    exposed_hull_conflict_4223();
    example_rules();
    mod_chain();
    land_group();
    land_battles();
    land_solver();
    auto p = synthetic();
    auto b = fleets(1);
    AutoResolveTuning t;
    t.luck = {};
    auto run = [&] { return auto_resolve_exchange(b, p, {}, t); };
    const auto tie = run();
    expect(tie.verdict == ExchangeVerdict::close && tie.even && tie.round.winner == 2, "equal duel, defender tie");
    append(b.sides[0], 0);
    expect(run().round.winner == 1, "extra deployed gun helps");
    for (std::uint32_t n = 1; n <= 8; ++n) {
        b = fleets(n);
        expect(run().verdict == ExchangeVerdict::close, "equal fleets close without luck");
        append(b.sides[1], 0);
        expect(run().round.winner == 2, "adding a deployed escort preserves the defender win");
    }
    b = fleets(1);
    t.seconds = 1;
    p.types[0].shields = q(10);
    AutoResolveDifficulty d;
    d.sides[0] = {q(2), q(2), q(3)};
    const auto adjusted = auto_resolve_exchange(b, p, d, t);
    expect(adjusted.units[0][0].hull == q(200) && adjusted.units[1][0].hull.nearest_even_to_integer() == 80,
        "difficulty scales health, shields and damage");
    d.enabled = false;
    expect(auto_resolve_exchange(b, p, d, t) == run(), "difficulty off");
    p.types[0].weapons[0].ignores_shields = true;
    expect(run().units[1][0].hull == q(90), "shield bypass");
    p.types[0].weapons[0].ignores_shields = false;
    p.types[0].weapons[0].shield_only = true;
    expect(run().units[1][0].hull == q(100), "shield-only pressure");
    p = synthetic();
    p.types[0].hull = Q::from_raw(std::numeric_limits<std::int64_t>::max());
    p.types[0].weapons[0].dps = q(100000000000);
    b = fleets(2);
    const auto large = run();
    expect(large.scale_shift > 0 && large.units[0].size() == 2 && large.units[0][0].hull > q(0),
        "common rescale preserves heavy fleets");
    b = fleets(1);
    p = synthetic();
    b.sides[1].roster[0].profile = 1;
    p.types[1].station = true;
    p.types[1].weapons[0].dps = q(80);
    b.sides[1].roster[0].station_levels = {"A", "B", "C"};
    p.types[0].weapons[0].dps = q(90);
    expect(run().units[1][0].levels_lost == 1 && run().round.retained_queues[1].front().type == "B", "damage lowers station level");
    b.land = true;
    expect(run().units[1][0].levels_lost == 0, "winning land base unchanged");
    b.land = false;
    p.types[1].immune = true;
    expect(run().units[1][0].hull == q(200), "immune station takes no damage");
    p.types[0].superweapon = true;
    expect(run().round.winner == 1, "unanswered superweapon");
    p = synthetic();
    p.types[0].transport = true;
    expect(run().units[0][0].escaped, "lone transport can escape");
    p = synthetic();
    p.types[2].speed = q(2);
    p.types[0].craft.push_back({2, 1, 1, q(2)});
    expect(run().units[1][0].hull == q(150), "carrier and launch fire together");
    p = synthetic();
    p.types[0].weapons[0].targets = {1};
    p.types[1].category = 1;
    p.types[0].weapons[0].dps = q(200);
    append(b.sides[1], 2);
    p.types[2].weapons[0].dps = q(1);
    const auto hand = run();
    expect(hand.transferred > q(0) && !hand.units[1][0].destroyed, "lethal focus pays through weaker unit");
    p.types[2] = p.types[1];
    p.types[2].category = 2;
    const auto peers = run();
    expect(peers.transferred == q(0) && peers.units[1][0].destroyed, "peers never pay for each other");

    // Smallest capacity conflict: an added hull occupies the single slot until timeout.
    t = {};
    t.luck = {};
    p.types = {profile(1, 1000), profile(1000, 10), profile(10000, 0)};
    p.types[0].range = q(2);
    p.types[1].speed = q(1);
    b = fleets(1);
    b.sides[1].roster[0].profile = 1;
    b.sides[0].capacity = q(1);
    expect(run().round.winner == 1, "opening volley wins");
    b.sides[0].roster[0].waiting = true;
    append(b.sides[0], 2);
    expect(run().round.winner == 2, "deployment split can reverse a win");

    p = synthetic();
    b = fleets(10);
    const auto ref = run();
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        std::array<ExchangeOutcome, 8> out;
        const auto ok = pool.execute(out.size(), [&](std::size_t i) { out[i] = run(); });
        expect(ok && std::all_of(out.begin(), out.end(), [&](const auto& x) { return ref == x; }),
            "all worker counts agree");
    }
}

struct Measurements {
    std::uint32_t total{}, accepted{}, dead{}, hull{}, hero{}, top{}, lost{}, changed{}, order{}, ledger{};
    std::uint32_t off{}, on{}, outside{}, wasted{}, transfers{}, hero_units{}, top_units{};
    std::uint64_t overkill{};
    void print(const char* label) const {
        std::cout << "measure " << label << " n=" << total << " accepted=" << accepted << " dead=" << dead
                  << " hull=" << hull << " hero=" << hero << " top=" << top << " lost=" << lost << " changed=" << changed
                  << " order=" << order << " ledger=" << ledger << " off=" << off << " on=" << on
                  << " outside=" << outside << " wasted=" << wasted << " transfers=" << transfers
                  << " hero_units=" << hero_units << " top_units=" << top_units << " overkill=" << overkill << '\n';
    }
};

void trace_shot(std::uint32_t tick, std::size_t target, std::size_t gun, std::size_t type,
    Q power, Q unspent, Q transferred, Q hull) {
    std::cout << "shot " << tick << ' ' << 1-target << ' ' << gun << ' ' << type << ' ' << power.raw()
              << ' ' << unspent.raw() << ' ' << transferred.raw() << ' ' << hull.raw() << '\n';
}
bool previous{};
void describe(const ExchangeBattle& b, const AutoResolveProfiles& p, const AutoResolveTuning& t,
    std::size_t strong, Q factor, bool sharing, bool trace) {
    std::cout << "variant " << b.conflict << " n=" << b.sides[0].roster.size() + b.sides[1].roster.size()
              << " strong=" << strong << " fire=" << factor.raw() << " share=" << sharing << '\n';
    const auto r = testing::exchange_variant(b, p, t, strong, factor, sharing, trace ? trace_shot : nullptr, previous);
    std::cout << "end winner=" << r.round.winner << " retreat=" << r.round.retreating_player;
    for (unsigned side : {0U, 1U}) {
        std::cout << " side=" << side << " start=" << r.strength[side].raw() << " end=" << r.round.remaining[side][1].raw()
                  << " dead=" << r.strength_lost[side].raw() << " hull=" << r.hull_lost[side].raw() << " units=";
        for (std::size_t j = 0; j < r.units[side].size(); ++j)
            std::cout << b.sides[side].roster[j].profile << '/' << r.units[side][j].hull.raw() << ',';
    }
    std::cout << '\n';
}

std::uint32_t elapsed{};
ExchangeOutcome measure(const ExchangeBattle& b, const AutoResolveProfiles& p,
    const AutoResolveDifficulty& difficulty = {}, const AutoResolveTuning& t = {}) {
    return testing::measured_exchange(b, p, difficulty, t, previous, elapsed);
}

void screen() {
    AutoResolveProfiles p;
    p.types = {profile(10, 10000), profile(1000, 1), profile(1000000, 50)};
    p.types[0].hero = true;
    p.types[1].build_cost = q(1);
    AutoResolveTuning t;
    t.luck = {};
    auto b = fleets(0);
    append(b.sides[0], 0);
    append(b.sides[1], 2);
    for (auto& side : b.sides) side.can_retreat = false;
    for (unsigned n = 1; n <= 16; ++n) {
        append(b.sides[0], 1);
        for (auto seconds : {1U, 100U, 600U}) {
            t.seconds = seconds;
            const auto r = measure(b, p, {}, t);
            expect(!r.ledger_errors && !r.invalid_overkill, "screen ledger");
            if (!previous && seconds == 600 && (n == 9 || n == 10)) {
                expect(n == 9 ? r.round.winner == 2 :
                    r.round.winner == 1 && r.units[0][0].hull.nearest_even_to_integer() == 1,
                    "nine escorts are exhausted, ten protect the crippled gun to victory");
            }
            std::cout << "screen=" << n << " end=" << seconds << " elapsed=" << elapsed
                      << " winner=" << r.round.winner << " hero=" << r.units[0][0].hull.raw()
                      << " damage=" << r.missing[1].nearest_even_to_integer()
                      << " received=" << r.missing[0].nearest_even_to_integer() << '\n';
        }
    }
}

void sweep(bool batch, bool extreme) {
    std::cout << "suite " << (extreme ? "extreme" : "ordinary") << '\n';
    Measurements all, glass, unarmed, either, neither;
    auto p = synthetic();
    p.types.push_back(profile(160, 12));
    p.types.push_back(profile(25, 4));
    p.types.push_back(profile(300, 22));
    p.types.push_back(profile(90, 0));
    p.types.push_back(profile(10000, 1));
    p.types.push_back(profile(10, 1000));
    p.types.push_back(profile(40, 0));
    p.types[4].craft.push_back({5, 1, 2, q(3)});
    p.types[6].station = true;
    p.types[7].transport = true;
    p.armour = {{q(1), AutoResolveTuning::percent(75)}};
    for (std::size_t i = 0; i < p.types.size(); ++i) {
        p.types[i].speed = q(1 + i % 4);
        p.types[i].armour_type = static_cast<std::uint32_t>(i % 2);
        if (i % 2) p.types[i].shields = q(30);
    }
    AutoResolveTuning t;
    std::uint32_t random = 17;
    auto draw = [&]() {
        random = random * 1664525U + 1013904223U;
        return random >> 8;
    };
    AutoResolveTuning no_luck = t;
    no_luck.luck = {};
    std::uint64_t duration{}, win{}, lose{}, dead{}, hull{};
    std::uint32_t off_outside{};
    std::uint32_t clear{}, heavy{}, results{}, transfers{}, reversals{}, unseeded{}, outside{};
    std::uint32_t hull_heavy{}, overkill_results{};
    std::uint64_t overkill_raw{};
    std::size_t small_hull = 99;
    std::uint32_t heroes{}, strongest{}, unstable{}, order_errors{}, ledger_errors{};
    std::size_t small_hero = 99, small_top = 99, small_heavy = 99;
    std::size_t smallest = std::numeric_limits<std::size_t>::max();
    std::size_t small_order = 99, small_ledger = 99, small_unstable = 99;
    const auto pairs = batch ? 6000U : 1000U;
    for (std::uint32_t k = 0; k < pairs; ++k) {
        auto b = fleets(0);
        b.conflict = k;
        for (auto& side : b.sides) {
            const auto n = 1U + draw() % 8U;
            for (std::uint32_t i = 0; i < n; ++i) append(side, !i && k % 3 == 0 ? 3 : draw() % (extreme ? 11U : 8U));
            side.first_combatant = side.roster.front().unit.id;
            side.can_retreat = true;
            side.countdown = q(2);
        }
        bool has_glass{}, has_unarmed{};
        for (const auto& side : b.sides) for (const auto& entry : side.roster) {
            has_glass |= entry.profile == 9;
            has_unarmed |= entry.profile == 10;
        }
        const auto first = measure(b, p);
        const std::size_t strong = first.strength[0] > first.strength[1] ? 0 : 1;
        auto mirror = b;
        std::swap(mirror.sides[0], mirror.sides[1]);
        mirror.defender = 0;
        const auto other = measure(mirror, p);
        expect(other.round.winner == first.round.winner && other.verdict == first.verdict &&
            other.units[0] == first.units[1] && other.units[1] == first.units[0], "mirrored exchange");
        for (auto& side : mirror.sides) std::reverse(side.roster.begin(), side.roster.end());
        expect(measure(mirror, p) == other, "roster permutation");
        for (std::uint32_t seed = 0; seed < (batch ? 100U : 4U); ++seed) {
            b.campaign_seed = seed;
            const auto out = measure(b, p);
            const auto pre_order = order_errors, pre_ledger = ledger_errors;
            const auto pre_off = unseeded, pre_on = reversals, pre_outside = outside;
            const auto pre_heroes = heroes, pre_top = strongest;
            ++results;
            duration += elapsed;
            const auto won = out.round.winner == b.sides[0].owner ? 0U : 1U;
            win += static_cast<std::uint64_t>(out.value_lost[won].raw());
            lose += static_cast<std::uint64_t>(out.value_lost[1-won].raw());
            const auto waste = out.overkill[0].raw() + out.overkill[1].raw();
            if (waste) ++overkill_results;
            overkill_raw += static_cast<std::uint64_t>(waste);
            // Same owner, seed, conflict and deployment. The existing winner
            // receives an extra gun in an unlimited fleet, with no change of cap.
            const auto added = (k + seed) % 6;
            const auto check_addition = [&](const ExchangeOutcome& original, const AutoResolveTuning& rules) {
                const std::size_t winner = original.round.winner == b.sides[0].owner ? 0 : 1;
                auto extended = b;
                append(extended.sides[winner], added);
                const auto augmented = measure(extended, p, {}, rules);
                if (augmented.ledger_errors || augmented.invalid_overkill ||
                    (rules.luck == Q{} && (original.ledger_errors || original.invalid_overkill))) ++ledger_errors;
                if (augmented.round.winner == original.round.winner) return;
                const auto size = b.sides[0].roster.size() + b.sides[1].roster.size();
                if (rules.luck == Q{}) {
                    ++unseeded;
                    if (!original.even) ++off_outside;
                    if (size < smallest) {
                        smallest = size;
                        describe(b, p, no_luck, strong, q(1), original.one_sided, true);
                        const auto after = measure(extended, p, {}, no_luck);
                        const std::size_t next = after.strength[0] > after.strength[1] ? 0 : 1;
                        describe(extended, p, no_luck, next, q(1), after.one_sided, true);
                    }
                } else {
                    ++reversals;
                    if (!original.even) ++outside;
                }
                std::cout << "uncapped reversal luck=" << (rules.luck == Q{} ? "off" : "on")
                          << " conflict=" << k << " seed=" << seed << " winner=" << winner
                          << " added=" << added << " even=" << original.even;
                for (const auto& side : b.sides) {
                    std::cout << " roster=";
                    for (const auto& e : side.roster) std::cout << e.profile << ',';
                }
                std::cout << '\n';
            };
            check_addition(out, t);
            check_addition(measure(b, p, {}, no_luck), no_luck);
            if (out.transferred.raw()) ++transfers;
            auto example = [&](std::size_t& best, const char* kind) {
                const auto n = b.sides[0].roster.size() + b.sides[1].roster.size();
                if (n >= best) return;
                best = n;
                std::cout << kind << " pair=" << k << " seed=" << seed;
                for (auto& side : b.sides) {
                    std::cout << " roster=";
                    for (auto& e : side.roster) std::cout << e.profile << ',';
                }
                std::cout << '\n';
            };
            for (std::size_t s = 0; s < 2; ++s) {
                if (s == 0 && (out.invalid_overkill || out.ledger_errors || out.error != ExchangeOutcome::Error::none)) {
                    ++ledger_errors;
                    if (small_ledger > b.sides[0].roster.size() + b.sides[1].roster.size())
                        std::cout << "errors=" << out.ledger_errors << " invalid overkill=" << out.invalid_overkill
                                  << " delta0=" << out.committed[0].raw()-out.overkill[0].raw()-out.missing[0].raw()
                                  << " delta1=" << out.committed[1].raw()-out.overkill[1].raw()-out.missing[1].raw() << '\n';
                    example(small_ledger, "ledger");
                }
                const auto& units = out.units[s];
                const auto ranked = [&](std::size_t i) {
                    const auto& type = p.types[b.sides[s].roster[i].profile];
                    return !type.station && !type.transport && !type.immune;
                };
                const auto hero = [&](std::size_t i) { return p.types[b.sides[s].roster[i].profile].hero; };
                const bool dominant = out.one_sided && out.strength[s] > out.strength[1-s];
                if (dominant) {
                    ++clear;
                    dead += static_cast<std::uint64_t>(out.strength_lost[s].raw());
                    hull += static_cast<std::uint64_t>(out.hull_lost[s].raw());
                    if (first != out || out.round.winner != b.sides[s].owner) {
                        ++unstable;
                        example(small_unstable, "dominance");
                    }
                    if (out.hull_lost[s] > AutoResolveTuning::percent(20)) {
                        ++hull_heavy;
                        example(small_hull, "hull over 20%");
                    }
                    if (out.strength_lost[s] > AutoResolveTuning::percent(20)) {
                        ++heavy;
                        example(small_heavy, "over 20%");
                    }
                }
                for (std::size_t i = 0; i < units.size(); ++i) if (units[i].destroyed) {
                    if (!ranked(i)) continue;
                    if (dominant && hero(i)) { ++heroes; example(small_hero, "hero"); }
                    bool lower{}, higher{};
                    for (std::size_t j = 0; j < units.size(); ++j) {
                        if (!ranked(j)) continue;
                        if (!hero(j)) {
                            lower |= units[j].strength < units[i].strength;
                            higher |= units[j].strength > units[i].strength;
                        }
                        if (units[j].destroyed) continue;
                        const Q limit = eawr::sim::math::multiply(units[i].strength,
                            Q::from_raw(Q::scale - t.equal.raw())).value();
                        if (!(hero(j) != hero(i) ? hero(j) : units[j].strength >= limit)) {
                            ++order_errors;
                            if (small_order > b.sides[0].roster.size() + b.sides[1].roster.size())
                                std::cout << "order side=" << s << " dead=" << i << " survivor=" << j << '\n';
                            example(small_order, "order");
                        }
                    }
                    if (dominant && !hero(i) && lower && !higher) { ++strongest; example(small_top, "strongest"); }
                }
            }
            auto record = [&](Measurements& m) {
                ++m.total;
                m.order += order_errors - pre_order;
                m.ledger += ledger_errors - pre_ledger;
                m.off += unseeded - pre_off;
                m.on += reversals - pre_on;
                m.outside += outside - pre_outside;
                m.transfers += out.transferred > Q{};
                m.wasted += waste > 0;
                m.overkill += static_cast<std::uint64_t>(waste);
                if (!out.one_sided) return;
                ++m.accepted;
                m.dead += out.strength_lost[strong] > AutoResolveTuning::percent(20);
                m.hull += out.hull_lost[strong] > AutoResolveTuning::percent(20);
                m.hero += heroes != pre_heroes;
                m.top += strongest != pre_top;
                m.hero_units += heroes - pre_heroes;
                m.top_units += strongest - pre_top;
                m.lost += out.round.winner != b.sides[strong].owner;
                m.changed += first != out;
            };
            record(all);
            if (has_glass) record(glass);
            if (has_unarmed) record(unarmed);
            record(has_glass || has_unarmed ? either : neither);
        }
    }
    std::cout << "previous=" << previous << " extreme=" << extreme << " outside-off=" << off_outside
              << " elapsed=" << duration << " win=" << win << " lose=" << lose
              << " clear-dead=" << dead << " clear-hull=" << hull << '\n';
    all.print("all");
    glass.print("glass");
    unarmed.print("unarmed");
    either.print("either");
    neither.print("neither");
    std::cout << "results=" << results << " clearly one-sided=" << clear << " above threshold=" << heavy
              << " hull above threshold=" << hull_heavy << " overkill results=" << overkill_results
              << " total overkill Q24=" << overkill_raw
              << " heroes=" << heroes << " strongest=" << strongest << " unstable=" << unstable
              << " order=" << order_errors << " ledger=" << ledger_errors
              << " transfers=" << transfers << " luck-off reversals=" << unseeded
              << " luck-on reversals=" << reversals << " outside even=" << outside << '\n';
    expect(!order_errors && !ledger_errors && !unstable, "order, ledger and dominance");
    expect(!heroes && !strongest && !heavy, "one-sided losses respect the accepted limits");
    if (extreme) {
        // Round 5 observed 837/600000 off and 772/600000 on. The
        // rounded 0.15% describes this sample, not a pass criterion.
        if (batch) expect(hull_heavy * 100 <= clear, "extreme hull outliers at most one percent");
    } else {
        expect(unseeded == 0, "ordinary additions never reverse an unseeded win");
        expect(outside == 0 && reversals <= 12, "ordinary seeded reversals only inside the even band");
    }
    expect(clear && transfers, "dominance and hand-down coverage");
}

void timing() {
    using Clock = std::chrono::steady_clock;
    const auto p = synthetic();
    for (bool trial : {false, true}) for (auto n : {10U, 50U, 200U}) {
        auto b = fleets(n);
        if (trial) {
            for (auto& e : b.sides[0].roster) e.profile = 2;
            for (auto& e : b.sides[1].roster) e.profile = 0;
        }
        std::vector<std::int64_t> times;
        for (std::uint64_t sample = 0; sample < 210; ++sample) {
            b.campaign_seed = sample;
            const auto start = Clock::now();
            const auto out = measure(b, p);
            const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
            if (sample >= 10) times.push_back(ns);
            expect(out.round.winner != 0 && !out.ledger_errors && !out.invalid_overkill, "timed outcome");
        }
        std::sort(times.begin(), times.end());
        std::cout << "trial=" << trial << " ships=" << n << " p50_ns=" << times[99] << " p99_ns=" << times[197] << '\n';
    }
}
} // namespace

int main(int argc, char**) {
    if (argc > 1) {
        for (bool old : {true, false}) {
            previous = old;
            std::cout << "previous=" << old << '\n';
            timing();
            screen();
            sweep(true, false);
            sweep(true, true);
        }
    } else {
        profile_inputs();
        cases();
        sweep(false, true);
    }
    return galactic_test::failures ? 1 : 0;
}
