#include <array>
#include <cstdint>
#include <exception>
#include <map>
#include <vector>
#include <cstddef>
#include <string_view>
#include <string>
#include "../support/env.hpp"
#include "../support/check.hpp"
#include "../support/result.hpp"
// WGA-25/38/42: stock definition/pacing data, independent of live world actions.
#if defined(_MSC_VER) && __has_include(<hash_map>)
#define _SILENCE_STDEXT_HASH_DEPRECATION_WARNINGS
#include <hash_map>
#define EAWR_CATEGORY_MAP_ORACLE 1
#endif

#include "galactic_ai_plans.hpp"
#include "ai_equations.hpp"
#include "../../src/platform/galactic/ai_plan_load_notes.hpp"
#include "eawr/script/script_text.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "galactic_ai.hpp"
#include "ai_goal_state_stock.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <set>
#include <stdexcept>
#include <utility>
using eawr::testing::must;

int galactic_learning_contracts();

namespace {
namespace ai = eawr::script::foc::ai;
namespace g = ai::galactic_goals;
eawr::testing::Checker local_checker;
int& failures = local_checker.failures;
void expect(bool ok, const char* message) {
    if (!ok) local_checker.check_before_print(ok, message, std::cerr, "FAIL: ");
}

const g::PlanDefinitionData& plan(const g::PlanCatalog& catalog, std::string_view name) {
    const auto found = std::find_if(catalog.plans.begin(), catalog.plans.end(),
        [&](const auto& row) { return row.name == name; });
    if (found == catalog.plans.end()) throw std::runtime_error("Missing plan " + std::string(name));
    return *found;
}
void category_order_contracts() {
    const std::array<std::uint64_t, 7> collisions{16, 1, 8, 32, 2, 64, 16};
    expect(g::galactic_contrast_category_order(collisions) == std::vector<std::uint64_t>{8, 16, 32, 64, 1, 2},
        "native category collisions sort within first-encounter buckets and duplicates retain the first key");
    constexpr auto wide = UINT64_C(0x8000000000000001);
    const std::array<std::uint64_t, 9> growth{9, wide, 8, 16, 2, 3, 4, 32, 1};
    expect(g::galactic_contrast_category_order(growth) == std::vector<std::uint64_t>{9, 1, wide, 8, 16, 32, 2, 3, 4},
        "ninth unique category regroups the retained map and compares full unsigned 64-bit keys");
    expect(g::galactic_contrast_category_order({}).empty(), "empty authored category map remains empty");
#ifdef EAWR_CATEGORY_MAP_ORACLE
    // A separate library implementation checks the portable ordering at
    // collisions and multiple growth boundaries. The original policy itself
    // is qualified by WGA-448, not inferred from this compiler's library.
    std::vector<std::uint64_t> extended(growth.begin(), growth.end());
    for (std::uint64_t index = 0; index < 617; ++index) extended.push_back((index * 37) % 617);
    for (const auto& keys : {std::vector<std::uint64_t>(collisions.begin(), collisions.end()), extended}) {
        stdext::hash_map<std::uint64_t, bool> reference;
        for (const auto key : keys) reference.emplace(key, true);
        std::vector<std::uint64_t> expected;
        for (const auto& [key, value] : reference) { (void)value; expected.push_back(key); }
        expect(g::galactic_contrast_category_order(keys) == expected,
            "portable category iteration agrees with an independent native container oracle across growth boundaries");
    }
#endif
    eawr::script::foc::detail::Host host;
    eawr::script::foc::AiType unit; unit.type_id = 10; unit.name = "UNIT";
    host.setup.content.types = {unit}; host.types_by_name.emplace("UNIT", &host.setup.content.types.front());
    g::PlanDefinitionData authored; authored.name = "ORDERED"; authored.module = "ordered.lua";
    authored.goals = {"ONE"}; authored.teams = {{"Main", {"Unit = 1"}}};
    for (const auto key : collisions) {
        const auto name = "K" + std::to_string(key); host.setup.content.categories.emplace(name, key);
        authored.contrast.push_back({name, {{"UNIT", ai::real(authored.contrast.empty() ? 1 : 9)}}});
    }
    g::PlanCatalog catalog; catalog.plans = {authored};
    const auto materialized = must(g::materialize_plan_catalog(host, catalog));
    expect(materialized.plans.front().galactic_contrast_order == g::galactic_contrast_category_order(collisions)
        && materialized.plans.front().galactic_contrast.at(16).front().weight == ai::real(1),
        "materialization resolves authored keys to retained map order and preserves the first duplicate's weighted list");
    // RGC-61/62/64: an undefined exclusion is ignored, an undefined inclusion name is skipped, and a row left with no possible
    // type is removed; the plan is kept and each omission is listed.
    g::PlanDefinitionData tolerant; tolerant.name = "TOLERANT"; tolerant.module = "tolerant.lua";
    tolerant.goals = {"ONE"};
    tolerant.teams = {{"Main", {"Unit = 1", "-Missing", "Ghost = 2", "Ghost | Phantom = 1,3", "Unit | Ghost = 1", "K16 = 1"}}};
    g::PlanCatalog tolerant_catalog; tolerant_catalog.plans = {tolerant};
    const auto kept = g::materialize_plan_catalog(host, tolerant_catalog);
    expect(kept && kept.value().plans.size() == 1 && kept.value().plans.front().taskforces.size() == 1
        && kept.value().plans.front().taskforces.front().teams.size() == 2,
        "unknown-only and candidate-less category rows are removed at parse time, the plan and its other rows are kept");
    const auto listed = [&](std::string_view needle) {
        return kept && std::any_of(kept.value().diagnostics.begin(), kept.value().diagnostics.end(),
            [&](const auto& line) { return line.find(needle) != std::string::npos; });
    };
    expect(listed("excludes unknown type Missing") && listed("unknown type Ghost") && listed("unknown type Phantom"),
        "the ignored exclusion and the skipped inclusion names are listed");
    // WGA-60/510: a type written again keeps its second entry; an exclusion takes every entry of its type.
    eawr::script::foc::AiType other; other.type_id = 11; other.name = "OTHER";
    host.setup.content.types.push_back(other); host.types_by_name.clear();
    for (const auto& type : host.setup.content.types) host.types_by_name.emplace(type.name, &type);
    g::PlanDefinitionData repeated; repeated.name = "REPEATED"; repeated.module = "repeated.lua"; repeated.goals = {"ONE"};
    repeated.teams = {{"Main", {"Unit | Other | unit = 1"}}, {"Excluding", {"Unit | Other | Unit = 1", "-Unit"}}};
    g::PlanCatalog repeated_catalog; repeated_catalog.plans = {repeated};
    const auto twice = must(g::materialize_plan_catalog(host, repeated_catalog));
    using Types = std::vector<eawr::sim::tactical::TypeId>;
    expect(twice.plans.front().taskforces.at(0).teams.at(0).types == Types{10, 11, 10},
        "WGA-510 a galactic team keeps a type that its file names twice, in the written order");
    expect(twice.plans.front().taskforces.at(1).teams.at(0).types == Types{11}, "RGC-61 an exclusion removes every entry of its type");
}
bool mentions(const std::vector<std::string>& lines, std::string_view needle) {
    return std::any_of(lines.begin(), lines.end(), [&](const auto& line) { return line.find(needle) != std::string::npos; });
}
std::string with_override(const std::string& script, const std::string& lua) {
    return script + "\nlocal original = Base_Definitions\nfunction Base_Definitions() original(); " + lua + " end";
}
// RGC-162..165: plan admission is item-level; an empty catalog is a reported state, not a refused startup.
void admission_contracts(const std::string& script) {
    const std::string path = "data/scripts/ai/example.lua";
    // Gate 3: a wrong-typed override is not applied and does not refuse the plan; the override is noted once.
    {
        const auto kept = must(g::load_plan_catalog({}, {{path, with_override(script, "MagicPlan = 'wrong'; MinimumCost = false; AllowEngagedUnits = 4")}}));
        const auto& definition = plan(kept, "EXAMPLE");
        expect(kept.plans.size() == 1 && !definition.magic && !definition.allow_engaged
            && definition.additional_cost == ai::real(3) && !definition.minimum_cost,
            "wrong-typed overrides are not applied; the plan and its other overrides are kept");
        expect(kept.item_diagnostics.size() == 3 && mentions(kept.item_diagnostics, "wrong-typed MagicPlan override")
            && mentions(kept.item_diagnostics, "wrong-typed MinimumCost override") && mentions(kept.item_diagnostics, "wrong-typed AllowEngagedUnits override"),
            "each wrong-typed override gets one diagnostic");
        expect(must(g::load_plan_catalog({}, {{path, script}})).item_diagnostics.empty(), "a clean plan reports no item diagnostics");
        {   // a clean catalog reports the count and no skipped line
            const auto clean = must(g::load_plan_catalog({}, {{path, script}}));
            const auto clean_notes = eawr::platform::ai_plan_load_notes(clean.plans.size(), clean.skipped_plans);
            expect(clean_notes.size() == 1 && clean_notes[0].code == "EAWR-GC-AI-PLANS"
                && clean_notes[0].message == "Galactic AI plans: loaded 1, skipped 0", "a clean plan catalog reports its count and no skipped plan");
            expect(eawr::core::degradation::record_load_notes(clean_notes) == 0, "a clean plan catalog records no degradation");
        }
    }
    // Gates 5-7: a non-table task force entry is skipped beside a valid one; a non-text required category is skipped.
    {
        const auto kept = must(g::load_plan_catalog({}, {{path, with_override(script,
            "TaskForce = {'notatable', {'Main', 'Infantry = 1', 7}, {}, {7}}; RequiredCategories = {'Infantry', 5}")}}));
        const auto& definition = plan(kept, "EXAMPLE");
        expect(kept.plans.size() == 1 && definition.teams.size() == 1 && definition.teams.front().name == "Main"
            && definition.teams.front().declarations == std::vector<std::string>{"Infantry = 1"},
            "bad task force entries and declarations are skipped, the valid one stays");
        expect(definition.required_categories == std::vector<std::string>{"Infantry"}, "a non-text required category is skipped");
        expect(kept.item_diagnostics.size() == 5 && mentions(kept.item_diagnostics, "entry 1 is not a table")
            && mentions(kept.item_diagnostics, "entry 3 is not a table") && mentions(kept.item_diagnostics, "entry 4 has no name")
            && mentions(kept.item_diagnostics, "declaration 2 is not text") && mentions(kept.item_diagnostics, "RequiredCategories entry"),
            "each skipped item gets one diagnostic");
        expect(std::all_of(kept.item_diagnostics.begin(), kept.item_diagnostics.end(),
            [&](const auto& line) { return line.starts_with(path + ": "); }),
            "every skipped item diagnostic retains its source plan path");
    }
    // GOL-18: the names drive a weighted list. Surplus weights are ignored without a note; a name without a weight ends the list
    // with the pairs before it; an entry without a text name and a number is skipped. The plan loads each time.
    {
        using List = std::vector<std::pair<std::string, ai::Real>>;
        const auto parsed = [&](const std::string& arguments) {
            return must(g::load_plan_catalog({}, {{path, with_override(script, "FriendlyContrastTypes[1].Parse(" + arguments + ")")}}));
        };
        const auto holds = [&](const g::PlanCatalog& kept, const List& list) {
            return kept.plans.size() == 1 && kept.skipped_plans.empty() && kept.plans.front().contrast.size() == 1
                && kept.plans.front().contrast.front().second == list;
        };
        const auto surplus = parsed("{'A', 'B', 'C', 'D'}, {1, 2, 3, 4, 5, 6, 7}");
        expect(holds(surplus, {{"A", ai::real(1)}, {"B", ai::real(2)}, {"C", ai::real(3)}, {"D", ai::real(4)}})
            && surplus.item_diagnostics.empty(), "weights beyond the last name are ignored without a note (GOL-18)");
        const auto missing = parsed("{'A', 'B', 'C', 'D'}, {1, 2}");
        expect(holds(missing, {{"A", ai::real(1)}, {"B", ai::real(2)}}) && missing.item_diagnostics.size() == 1
            && missing.item_diagnostics.front().starts_with(path + ": ") && mentions(missing.item_diagnostics, "types and weights are mismatched"),
            "names without a weight get one note for the list and keep the pairs before them (GOL-18)");
        const auto invalid = parsed("{'A', 'B', 7, 'D'}, {1, 'heavy', 3, 4}");
        expect(holds(invalid, {{"A", ai::real(1)}, {"D", ai::real(4)}}) && invalid.item_diagnostics.size() == 2
            && mentions(invalid.item_diagnostics, "invalid entry 2") && mentions(invalid.item_diagnostics, "invalid entry 3"),
            "an entry without a text name and a number is noted and skipped, the entries after it stay (GOL-18)");
        const auto no_table = parsed("'A', {1}");
        expect(no_table.plans.empty() && no_table.skipped_plans.size() == 1, "a list call without two tables still refuses the file alone");
    }
    // Gate 6: no usable task force refuses the file only.
    {
        std::map<std::string, std::string> two{{path, script}, {"data/scripts/ai/hollow.lua", with_override(script, "TaskForce = {'notatable', {}}")}};
        const auto kept = must(g::load_plan_catalog({}, two));
        expect(kept.plans.size() == 1 && kept.plans.front().name == "EXAMPLE" && kept.skipped_plans.size() == 1
            && kept.skipped_plans.front().find("hollow.lua") != std::string::npos, "a plan left with no task force is refused alone");
        const auto notes = eawr::platform::ai_plan_load_notes(kept.plans.size(), kept.skipped_plans);
        expect(notes.size() == 2 && notes[0].code == "EAWR-GC-AI-PLANS"
            && notes[0].message == "Galactic AI plans: loaded 1, skipped 1"
            && notes[1].code == "EAWR-GC-AI-PLAN-SKIPPED" && notes[1].message == kept.skipped_plans.front(),
            "plan load notes report the count and retain the skipped file and reason once");
    }
    // Gate 4: no goal type refuses the file only.
    {
        std::map<std::string, std::string> two{{path, script}, {"data/scripts/ai/nogoal.lua", with_override(script, "Category = ' | '")}};
        const auto kept = must(g::load_plan_catalog({}, two));
        expect(kept.plans.size() == 1 && kept.skipped_plans.size() == 1, "a plan with no goal type is refused alone");
    }
    // Owner rule 12-08: one plan whose DifficultyBasedMinPause answers a non-number (or nothing) is skipped with a note alone; the
    // other plans load and the catalog is not refused.
    for (const auto* bad : {"function DifficultyBasedMinPause(difficulty) return 'soon' end", "function DifficultyBasedMinPause(difficulty) end"}) {
        std::map<std::string, std::string> two{{path, script}, {"data/scripts/ai/badpause.lua", script + "\n" + bad}};
        const auto kept = g::load_plan_catalog({}, two);
        expect(kept && kept.value().plans.size() == 1 && kept.value().plans.front().name == "EXAMPLE"
            && kept.value().skipped_plans.size() == 1 && kept.value().skipped_plans.front().find("badpause.lua") != std::string::npos,
            "a plan with a non-numeric or absent difficulty pause is skipped alone, never a refused catalog");
        expect(kept && kept.value().minimum_pause_seconds.at("Easy") == ai::real(11), "the pause table still comes from the plans that loaded");
    }
    // RGC-164: an empty catalog starts the AI with no plans and says so; no catalog entry exists to divide by or index.
    for (const auto& empty : {std::map<std::string, std::string>{{path, "require('MissingLibrary')"}}, std::map<std::string, std::string>{},
             std::map<std::string, std::string>{{"data/scripts/ai/helper/nested.lua", script}}}) {
        const auto none = g::load_plan_catalog({}, empty);
        expect(none && none.value().plans.empty() && mentions(none.value().item_diagnostics, "starts with no plans")
            && g::goal_plan_registrations(none.value()).empty(), "a catalog with no loadable plan is empty, reported, and not a refusal");
    }
    // L-03a / RGC-163: a helper is not a plan, but a later-directory plan can require it only when run.
    {
        namespace auth = eawr::script::authoritative;
        const std::string folder = "data/scripts/ai/landmode/";
        const std::map<std::string, std::string> inventory{
            {folder + "late.lua", R"LUA(
function Base_Definitions() Category = "One"; TaskForce = {{"Main", "Infantry = 1"}} end
function DifficultyBasedMinPause(difficulty) return 1 end
function ReadLateHelper()
 local path = "data/scripts/ai/landmode/" .. "helper"
 return require(path).Value
end
)LUA"},
            {folder + "helper.lua", "return require('data/scripts/ai/landmode/dependency')"},
            {folder + "dependency.lua", "return {Value = 17}"}};
        const auto catalog = must(g::load_plan_catalog({}, inventory, [](const auto&) { return true; }));
        expect(catalog.plans.size() == 1 && catalog.plans.front().name == "LATE" && catalog.skipped_plans.size() == 2,
            "later-directory helpers do not register as plans");
        auth::ModuleManifest manifest;
        for (const auto& [module, bytes] : inventory) must(manifest.add(module, bytes));
        must(manifest.add("probe.lua", "require('data/scripts/ai/landmode/late'); LoadedValue = ReadLateHelper()"));
        auto runtime = must(auth::ScriptScheduler::create({}, std::move(manifest)));
        must(runtime.create_instance(1, "probe.lua"));
        const auto value = must(runtime.read_global(1, "LoadedValue"));
        expect(value && std::get<ai::Real>(value->data) == ai::real(17),
            "frozen inventory supports a computed runtime require and its transitive non-plan dependency");
    }
    {
        ai::AiData data;
        data.goals.try_emplace("ONE").first->second.mode = "GALACTIC";
        data.goals.try_emplace("OTHER").first->second.mode = "LAND";
        const auto unknown = with_override(script, "Category = 'Missing | Absent'");
        const auto other = with_override(script, "Category = 'Other'");
        const std::string root = "data/scripts/ai/";
        std::map<std::string, std::string> modules{
            {root + "spacemode/moda.lua", script}, {root + "spacemode/modb.lua", script},
            {root + "landmode/l.lua", other}};
        const auto baseline = must(g::load_campaign_plan_catalog({}, modules, data));
        // D would open MODB's bucket first. L is known and registers even though only battles use it.
        modules.emplace(root + "d.lua", unknown);
        const auto filtered = must(g::load_campaign_plan_catalog({}, modules, data));
        const std::vector<std::string> candidates{"MODA", "MODB"};
        expect(filtered.registered_names == std::vector<std::string>{"MODA", "MODB", "L"}
            && filtered.plans.size() == 2 && filtered.unused_plans == 1
            && mentions(filtered.skipped_plans, "no known goal in its Category"),
            "unknown-only goals take no slot, mixed goals register and known battle plans keep their slot");
        const auto walk = ai::loaded_plan_walk(baseline.registered_names, candidates);
        expect(walk == std::vector<std::size_t>{0, 1} && ai::loaded_plan_walk(filtered.registered_names, candidates) == walk,
            "an unknown-only root plan leaves the campaign walk unchanged");
        modules.emplace(root + "moda.lua", unknown);
        const auto later = must(g::load_campaign_plan_catalog({}, modules, data));
        expect(later.registered_names == filtered.registered_names && later.skipped_plans.size() == 2
            && plan(later, "MODA").module == root + "spacemode/moda.lua",
            "an unknown-only definition leaves its name free for the later mixed plan");
    }
    // RGC-163: the five directories feed one registry in the debug build's order; the directory does not pick the mode.
    {
        const std::map<std::string, std::string> five{{"data/scripts/interventions/event.lua", script}, {"data/scripts/ai/storyarc/arc.lua", script},
            {"data/scripts/ai/landmode/land.lua", script}, {"data/scripts/ai/spacemode/space.lua", script}, {path, script},
            {"data/scripts/ai/spacemode/deeper/skipped.lua", script}, {"data/scripts/ai/readme.txt", script}, {"data/scripts/library/lib.lua", script}};
        const auto all = must(g::load_plan_catalog({}, five));
        std::vector<std::string> order;
        for (const auto& definition : all.plans) order.push_back(definition.name);
        expect(order == std::vector<std::string>{"EXAMPLE", "SPACE", "LAND", "ARC", "EVENT"},
            "five plan directories load in directory order; nested folders, other extensions and the library do not");
        // The runtime admits a plan from the four later directories only when a galactic goal names it; the first directory keeps all.
        const auto galactic_only = must(g::load_plan_catalog({}, five, [](const auto& definition) { return definition.name == "LAND" || definition.name == "EVENT"; }));
        expect(galactic_only.registered_names == order, "PL-01: galactic admission retains the full registration order");
        order.clear();
        for (const auto& definition : galactic_only.plans) order.push_back(definition.name);
        expect(order == std::vector<std::string>{"EXAMPLE", "LAND", "EVENT"} && galactic_only.unused_plans == 2,
            "plans of the later directories join only when admitted; the first directory is never filtered");
        // Gate 2: the earlier definition of a name wins; the later file is refused and listed.
        std::map<std::string, std::string> twice{{path, script}, {"data/scripts/ai/spacemode/example.lua", with_override(script, "MinimumCost = 99")}};
        const auto first = must(g::load_plan_catalog({}, twice));
        expect(first.plans.size() == 1 && first.plans.front().minimum_cost == ai::real(17) && first.plans.front().module == path
            && mentions(first.item_diagnostics, "already defined"), "a repeated plan name keeps the earlier directory's definition and lists the other");
        // The earlier file failing leaves the name free for the later one.
        twice[path] = "function Base_Definitions( return end";
        const auto later = must(g::load_plan_catalog({}, twice));
        expect(later.plans.size() == 1 && later.plans.front().minimum_cost == ai::real(99) && later.skipped_plans.size() == 1,
            "a failed earlier file registers nothing, so the later file of that name is taken");
    }
}
void fixture() {
    category_order_contracts();
    goal_state_contracts();
    const std::string script = R"LUA(
function Base_Definitions()
 Category = "One | Two"
 TaskForce = {{"Main", "Infantry = 0,2", "Vehicle = 50%", "-Excluded", "DenyHeroAttach"}}
 MagicPlan = false
 MinimumCost = 17
 AdditionalCost = 3
 MinPlanCost = 99
 MaxPlanCost = 99
 EnemyContrastTypes = {"Ground"}
 FriendlyContrastTypes = {WeightedTypeList.Create()}
 FriendlyContrastTypes[1].Parse({"Infantry", "Unit"}, {1, 3})
end
function DifficultyBasedMinPause(difficulty)
 if difficulty == "Easy" then return 11 end
 if difficulty == "Normal" then return 9 end
 return 7
end
function main() error("definition loading must not run a plan thread") end
)LUA";
    // The host needs pacing even when an intervention imports no task-force helper itself.
    const std::map<std::string, std::string> independent_modules{
        {"data/scripts/library/pgtaskforce.lua", R"LUA(
require("PauseDependency")
function DifficultyBasedMinPause(difficulty) return PauseValues[difficulty] end
)LUA"},
        {"data/scripts/library/pausedependency.lua", "PauseValues = {Easy = 23, Normal = 19, Hard = 13}"},
        {"data/scripts/interventions/independent.lua", R"LUA(
_CustomScriptMessage("definition", "debug output")
function Base_Definitions() Category = "One"; TaskForce = {{"Main", "Infantry = 1"}} end
)LUA"}};
    const auto independent_plan = must(g::load_plan_catalog({}, independent_modules));
    expect(independent_plan.skipped_plans.empty() && independent_plan.plans.size() == 1
        && independent_plan.minimum_pause_seconds.at("Easy") == ai::real(23)
        && independent_plan.minimum_pause_seconds.at("Normal") == ai::real(19)
        && independent_plan.minimum_pause_seconds.at("Hard") == ai::real(13),
        "unrelated plans get mounted-library pacing and a harmless custom debug sink");
    auto missing_library = independent_modules;
    missing_library.erase("data/scripts/library/pgtaskforce.lua");
    const auto refused = must(g::load_plan_catalog({}, missing_library));
    expect(refused.plans.empty() && refused.skipped_plans.size() == 1,
        "missing pacing content remains a per-plan load note; no invented pause table");
    std::map<std::string, std::string> modules{{"data/scripts/ai/example.lua", script}};
    const auto catalog = must(g::load_plan_catalog({}, modules));
    const auto& definition = plan(catalog, "EXAMPLE");
    expect(definition.goals == std::vector<std::string>{"ONE", "TWO"}, "goal names normalized without merging categories");
    expect(definition.teams.front().declarations == std::vector<std::string>{"Infantry = 0,2", "Vehicle = 50%", "-Excluded", "DenyHeroAttach"}, "team ranges, percentages, exclusions, flags retained");
    expect(definition.minimum_cost == ai::real(17) && definition.additional_cost == ai::real(3),
        "source plan globals MinimumCost and AdditionalCost are retained; invented MinPlanCost/MaxPlanCost globals are ignored");
    expect(definition.magic == false && !definition.allow_freestore && !definition.minimum_contrast, "absent differs from false/default data");
    expect(definition.contrast.size() == 1 && definition.contrast.front().first == "GROUND"
        && definition.contrast.front().second == std::vector<std::pair<std::string, ai::Real>>{{"INFANTRY", ai::real(1)}, {"UNIT", ai::real(3)}},
        "definition retains its own ordered weighted list including exact-type overrides");
    auto varied = modules;
    varied.emplace("data/scripts/ai/other.lua", script + "\nlocal base = Base_Definitions\nfunction Base_Definitions() base(); FriendlyContrastTypes[1].Parse({'Vehicle'}, {7}) end");
    const auto independent = must(g::load_plan_catalog({}, varied));
    expect(plan(independent, "EXAMPLE").contrast == definition.contrast
        && plan(independent, "OTHER").contrast.front().second == std::vector<std::pair<std::string, ai::Real>>{{"VEHICLE", ai::real(7)}},
        "separate definition VMs preserve each plan's custom matrix without global fallback");
    expect(catalog.minimum_pause_seconds.at("Easy") == ai::real(11)
        && catalog.minimum_pause_seconds.at("Normal") == ai::real(9)
        && catalog.minimum_pause_seconds.at("Hard") == ai::real(7), "pause table comes from executed Lua, not production literals");
    ai::GoalType goal; goal.name = "One"; goal.mode = "GALACTIC";
    g::ProposalCounts counts; counts.ordinary["ONE"] = 1;
    eawr::script::foc::galactic_ai::TemplatePolicy policy;
    expect(!g::activation_allowed(definition, goal, policy, counts), "missing materialized policy does not activate");
    policy.plan_names["EXAMPLE"] = {true, 1};
    policy.goal_types["ONE"] = {true, 1};
    expect(g::activation_allowed(definition, goal, policy, counts), "matching goal and materialized policy admit activation");
    policy.plan_names["EXAMPLE"] = {false, 4};
    expect(!g::activation_allowed(definition, goal, policy, counts), "explicit plan-name disable");
    policy.plan_names["EXAMPLE"] = {true, 1}; counts.exclusions["ONE"] = 1;
    expect(!g::activation_allowed(definition, goal, policy, counts), "global exclusion blocks activation");
    counts.exclusions["ONE"] = 0; goal.mode = "SPACE";
    expect(!g::activation_allowed(definition, goal, policy, counts), "wrong manager mode rejected");
    modules["data/scripts/ai/bad.lua"] = "function Base_Definitions() end\nfunction DifficultyBasedMinPause(d) return 1 end";
    const auto without_bad = g::load_plan_catalog({}, modules);
    expect(without_bad && without_bad.value().plans.size() == 1 && without_bad.value().skipped_plans.size() == 1
        && without_bad.value().skipped_plans.front().find("bad.lua") != std::string::npos,
        "a plan with no task force is skipped and listed, the other plan loads");
    modules["data/scripts/ai/broken.lua"] = "function Base_Definitions( return end";
    const auto without_broken = g::load_plan_catalog({}, modules);
    expect(without_broken && without_broken.value().plans.size() == 1 && without_broken.value().skipped_plans.size() == 2,
        "a plan script that does not compile is skipped and listed, the other plan loads");
    modules.erase("data/scripts/ai/broken.lua");
    modules.erase("data/scripts/ai/bad.lua");
    admission_contracts(script);
}
std::string game_root() {
    auto root = eawr::testing::game_root(eawr::testing::EmptyEnvironment::present);
    if (!root) throw std::runtime_error("Stock loading requires EAWR_EAW_GAME_ROOT");
    if (root->empty()) throw std::runtime_error("Stock loading requires a nonempty game root");
    return std::move(*root);
}
// `base_only`: the library and the first plan directory, which is what the stock closure holds; otherwise all five directories.
eawr::script::ScriptModules modules(const eawr::vfs::Vfs& fs, bool base_only = true) {
    eawr::script::ScriptModules out;
    for (const auto& asset : must(fs.enumerate("data/scripts", ".lua"))) {
        if (!asset.canonical_path.starts_with("data/scripts/library/")
            && !(base_only ? g::plan_directory_index(asset.canonical_path) == std::optional<std::size_t>{0}
                           : g::plan_directory_index(asset.canonical_path).has_value())) continue;
        out.emplace(asset.canonical_path, must(eawr::script::read_script(fs, asset.canonical_path)));
    }
    return out;
}
void installed() {
    const auto root = std::filesystem::path(game_root());
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(must(eawr::vfs::resolve_manifest_mount(id, root / folder / "Data")).mount);
    auto fs = must(eawr::vfs::Vfs::mount(mounts));
    const auto stock_modules = modules(fs);
    const auto catalog = must(g::load_plan_catalog({}, stock_modules));
    namespace lifecycle = eawr::script::foc::galactic_ai;
    lifecycle::LifecycleSetup selected;
    for (const auto& path : lifecycle::required_xml()) {
        const auto bytes = must(fs.open(path));
        std::string text(bytes.size(), '\0');
        if (!text.empty()) std::memcpy(text.data(), bytes.data(), text.size());
        selected.xml.emplace(path, std::move(text));
    }
    const auto data = must(lifecycle::load_data(selected));
    // Exact mounted closure identity, with unambiguous length framing.
    std::vector<std::uint8_t> closure;
    const auto append = [&](std::string_view value) {
        for (unsigned i = 0; i < 8; ++i) closure.push_back(static_cast<std::uint8_t>(static_cast<std::uint64_t>(value.size()) >> (i * 8U)));
        closure.insert(closure.end(), value.begin(), value.end());
    };
    for (const auto& [path, text] : selected.xml) { append(path); append(text); }
    for (const auto& [path, script] : stock_modules) { append(path); append(script.bytes()); }
    installed_goal_state(fs, data, g::goal_plan_registrations(catalog), eawr::core::sha256_hex(closure));
    const auto galactic_goals = std::count_if(data.goals.begin(), data.goals.end(),
        [](const auto& entry) { return entry.second.mode == "GALACTIC"; });
    expect(galactic_goals == 61, "selected stock galactic closure loads 61 goals through production data loader");
    expect(catalog.plans.size() == 55, "all 55 top-level stock definitions load, including disabled plans");
    // RGC-163 and AI-12: the shared stock registry also has one inert SpaceMode definition bound to AlwaysOff.
    {
        const auto everything = modules(fs, false);
        const auto widened = must(g::load_plan_catalog({}, everything, [&](const auto& definition) {
            return std::any_of(definition.goals.begin(), definition.goals.end(), [&](const auto& name) {
                const auto goal = data.goals.find(name);
                return goal != data.goals.end() && goal->second.mode == "GALACTIC";
            });
        }));
        expect(everything.size() > stock_modules.size(), "stock ships plan files in the later plan directories");
        const auto inert = std::find_if(widened.plans.begin(), widened.plans.end(),
            [](const auto& definition) { return definition.name == "SYSTEMATICDISABLE"; });
        expect(widened.plans.size() == 56 && inert != widened.plans.end()
            && inert->module == "data/scripts/ai/spacemode/systematicdisable.lua"
            && inert->goals == std::vector<std::string>{"ALWAYSOFF"},
            "five-directory stock catalog adds exactly the inert SystematicDisable definition");
        auto first_directory_plans = widened.plans;
        std::erase_if(first_directory_plans, [](const auto& definition) { return definition.name == "SYSTEMATICDISABLE"; });
        expect(first_directory_plans == catalog.plans && widened.minimum_pause_seconds == catalog.minimum_pause_seconds,
            "the original 55 stock definitions and pause values remain identical");
        std::cout << "Stock later-directory plans: " << widened.unused_plans << " not galactic, " << widened.skipped_plans.size() << " skipped, "
            << widened.item_diagnostics.size() << " item notes\n";
    }
    // WGA-25 plan catalog, plus its two previously omitted AlwaysOff entries.
    const auto names = ai::split_names(R"NAMES(
AI_PLAN_EXPANSIONGENERIC_GENERATEMAGICCASHDROP AI_PLAN_EXPANSIONGENERIC_REMOVECORRUPTION
AI_PLAN_UNDERWORLD_BLACKMARKET AI_PLAN_UNDERWORLD_BUILDUNDERWORLDBARRACKS
AI_PLAN_UNDERWORLD_BUILDUNDERWORLDDROIDWORKS AI_PLAN_UNDERWORLD_BUILDUNDERWORLDPALACE
AI_PLAN_UNDERWORLD_BUILDUNDERWORLDVEHICLEFACTORY AI_PLAN_UNDERWORLD_DEPLOYSABOTEUR AI_PLAN_UNDERWORLD_HACKSUPERWEAPON
BUILDBASECOMPONENTADVANCEDVEHICLEFACTORY BUILDBASECOMPONENTBARRACKS BUILDBASECOMPONENTCOMMARRAY
BUILDBASECOMPONENTHEAVYVEHICLEFACTORY BUILDBASECOMPONENTLIGHTVEHICLEFACTORY BUILDBASECOMPONENTOFFICERACADEMY
BUILDBASECOMPONENTRESEARCHFACILITY BUILDBASESHIELDPLAN BUILDCANTINAPLAN BUILDECONOMICSTRUCTUREPLAN
BUILDGROUNDDEFENSIVESTRUCTUREPLAN BUILDGROUNDFORCESPLAN BUILDHUTTPALACEPLAN BUILDINFILTRATORFACILITY
BUILDJAMMINGSTATIONPLAN BUILDSCANNERPLAN BUILDSPACEDEFENSIVESTRUCTUREPLAN BUILDSPACEFORCESPLAN BUILDTURBOLASERS
BUILDWEAPONSTRUCTUREPLAN CONQUEROPPONENTPLAN CONQUERPIRATEPLAN CONTRASTTORECONNECT CRUSHPLAN DEATHSTARUSEPLAN
DEPLOYUNITONTARGET EMPIREADVANCETECHPLAN FLUSHMAJORITEMBUDGET GENERATEMAGICGROUNDDEFENSE
GENERATEMAGICGROUNDDEFENSEEASY GENERATEMAGICGROUNDDEFENSEHARD GENERATEMAGICGROUNDSTRUCTURE
GENERATEMAGICSPACEDEFENSE GENERATEMAGICSPACEDEFENSEEASY GENERATEMAGICSPACEDEFENSEHARD LIFTBLOCKADEPLAN
PATHBONUSFORDISTANTTARGETS PLANTSPYPLAN RAIDPLAN REBELADVANCETECHPLAN SABOTAGEPOLITICALCONTROLPLAN
SIPHONCREDITSPLAN UNRESTRICTEDGRABLAND UNRESTRICTEDGRABSPACE UPGRADEGROUNDBASEPLAN UPGRADESTARBASEPLAN
)NAMES", " \t\r\n");
    std::set<std::string> actual;
    for (const auto& definition : catalog.plans) actual.insert(definition.name);
    expect(actual == std::set<std::string>(names.begin(), names.end()), "stock loaded set matches the complete catalog");
    const auto& conquest = plan(catalog, "CONQUEROPPONENTPLAN");
    expect(conquest.goals == std::vector<std::string>{"CONQUER_OPPONENT"}
        && conquest.teams.size() == 2 && conquest.teams[0].name == "SpaceForce"
        && conquest.teams[1].name == "GroundForce", "stock conquest retains separate domain teams");
    expect(conquest.minimum_contrast == ai::parse_real("1.25")
        && conquest.maximum_contrast == ai::parse_real("1.75")
        && conquest.failure_adjust == ai::parse_real("0.5"), "stock conquest authored contrast overrides");
    const auto& reserve = plan(catalog, "BUILDSPACEFORCESPLAN");
    expect(reserve.allow_freestore == false && reserve.ignore_target == true, "stock reserve production declines free store");
    expect(std::find(reserve.teams[0].declarations.begin(), reserve.teams[0].declarations.end(), "DenyHeroAttach")
        != reserve.teams[0].declarations.end(), "stock reserve hero exclusion retained");
    const auto& cash = plan(catalog, "AI_PLAN_EXPANSIONGENERIC_GENERATEMAGICCASHDROP");
    expect(cash.magic == true && cash.magic_stealing == false && cash.allow_freestore == false, "stock magic flags retained independently");
    for (const auto name : {"BUILDGROUNDDEFENSIVESTRUCTUREPLAN", "BUILDSPACEDEFENSIVESTRUCTUREPLAN"})
        expect(plan(catalog, name).goals == std::vector<std::string>{"ALWAYSOFF"}, "two omitted defensive plans stay disabled");
    expect(catalog.minimum_pause_seconds.at("Easy") == ai::real(300)
        && catalog.minimum_pause_seconds.at("Normal") == ai::real(200)
        && catalog.minimum_pause_seconds.at("Hard") == ai::real(45), "WGA-42 stock difficulty pause branches execute");
    std::vector<lifecycle::PlanInput> registrations;
    for (const auto& definition : catalog.plans) registrations.push_back({definition.name, definition.goals});
    const auto& empire = data.players.at("BASICEMPIRE");
    expect(!empire.galactic_templates.empty(), "stock selected type retains galactic template list");
    const std::array<std::string, 3> levels{"EASY", "NORMAL", "HARD"};
    const std::array<std::string, 3> contrast{"0.67", "1.1", "1.15"};
    const std::array<std::string, 3> build{"1.5", "0.8", "0.6"};
    for (std::size_t index = 0; index < levels.size(); ++index) {
        const auto& difficulty = data.difficulties.at(empire.difficulty.at(levels[index]));
        expect(difficulty.galactic_contrast_multiplier == *ai::parse_real(contrast[index])
            && difficulty.galactic_build_time_multiplier == *ai::parse_real(build[index]),
            "WGA-26/48 XML difficulty adjustments are independent of Lua pauses");
    }
    const auto policy = lifecycle::apply_template(data, registrations, {}, data.templates.at(empire.galactic_templates.front()));
    g::ProposalCounts counts;
    for (const auto& [name, setting] : policy.goal_types) counts.ordinary[name] = setting.value ? 1 : 0;
    const auto& rebel_tech = plan(catalog, "REBELADVANCETECHPLAN");
    expect(!g::activation_allowed(rebel_tech, data.goals.at("ADVANCE_TECH_REBEL"), policy, counts),
        "stock Empire default keeps Rebel tech plan disabled");
    for (const auto& definition : catalog.plans) {
        for (const auto& name : definition.goals) {
            const auto goal = data.goals.find(name);
            if (goal == data.goals.end() || goal->second.mode != "GALACTIC") continue;
            if (name == "ALWAYSOFF") expect(!g::activation_allowed(definition, goal->second, policy, counts),
                "stock AlwaysOff registration cannot activate through default policy");
        }
    }
    std::cout << "Stock plan catalog: " << catalog.plans.size() << " definitions; Easy/Normal/Hard pauses 300/200/45\n";
}
}
int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--installed") installed();
        else fixture();
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return failures == 0 && galactic_goal_state_failures() == 0 && galactic_learning_contracts() == 0 ? 0 : 1;
}
