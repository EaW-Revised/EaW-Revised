#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>
#include "../support/check.hpp"
#include "../support/env.hpp"
#include "../support/result.hpp"
#include "galactic_ai.hpp"
#include "galactic_ai_funding.hpp"
#include "galactic_ai_goal_state.hpp"
#include "galactic_ai_world.hpp"
#include "eawr/script/script_text.hpp"
#include "eawr/script/foc/galactic_ai_state.hpp"
#include "tactical_ai_internal.hpp"
#include "eawr/script/numeric/q24_boundary.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <set>
#include <stdexcept>
#include <utility>

namespace eawr::script::foc::ai {
struct EngineContractAccess {
    static void observe(Engine& engine, std::uint64_t tick) {
        engine.frame_ = static_cast<std::int64_t>(tick);
        engine.record(nullptr, 2, "observation", std::string(96, 'x'));
    }
    static void clear_diagnostics(Engine& engine) { engine.records_.clear(); engine.costs_.clear(); }
    static auto choice(Engine& engine) { return engine.sync_.range(0, 1000); }
};
}

namespace {
using namespace eawr;
namespace a = script::foc::galactic_ai;
namespace ai = script::foc::ai;
namespace auth = script::authoritative;
eawr::testing::Checker local_checker;
int& failures = local_checker.failures;
void expect(bool ok, std::string_view message) {
    if (!ok) local_checker.check_before_print(ok, message, std::cerr, "FAIL: ");
}
using eawr::testing::result_code_space::must;

a::LifecycleSetup fixture() {
    a::LifecycleSetup setup;
    setup.players = {{2, "ORDINARY", "NORMAL", 1, 1}};
    setup.categories = {{"OFFENSIVE", 0}, {"DEFENSIVE", 1}};
    setup.plans = {{"ATTACK", {"CONQUER"}}, {"DEFEND", {"DEFENCE"}}};
    setup.xml = {
        {"data/xml/ai/players/fixture.xml", R"(<AIPlayerType><Name>Ordinary</Name><GalacticFreeStoreScript>GalacticFreeStore</GalacticFreeStoreScript><GoalProposalFunctionSets>fixture</GoalProposalFunctionSets><Templates><Galactic>Default A B C</Galactic><Space>SpaceOnly</Space></Templates><Difficulty_Adjustments><Normal>Normal</Normal></Difficulty_Adjustments></AIPlayerType>)"},
        {"data/xml/ai/templates/fixture.xml", R"(<AITemplates>
<Default><Priority>1</Priority><Trigger>Zero</Trigger><Budget><Offensive>One</Offensive><Defensive>Zero</Defensive></Budget><Tactical_Budget_Allowance><Offensive>0.1</Offensive></Tactical_Budget_Allowance><Turn_On><Goals><Category>Offensive</Category><Category>Defensive</Category></Goals><Plans><Goal_Category>Offensive</Goal_Category><Goal_Category>Defensive</Goal_Category></Plans></Turn_On></Default>
<A><Priority>4</Priority><Trigger>TriggerA</Trigger><Un_Trigger>LeaveA</Un_Trigger><Budget><Offensive>WeightA</Offensive></Budget><Tactical_Budget_Allowance><Offensive>0.5</Offensive></Tactical_Budget_Allowance><Turn_Off><Goals><Category>Offensive</Category><Goal_Type>Auxiliary</Goal_Type></Goals><Plans><Name>Attack</Name></Plans></Turn_Off><Turn_On><Goals><Category>Defensive</Category><Goal_Type>Conquer</Goal_Type></Goals><Plans><Goal_Category>Offensive</Goal_Category></Plans></Turn_On></A>
<B><Priority>4</Priority><Trigger>TriggerB</Trigger><Un_Trigger>LeaveB</Un_Trigger><Budget><Offensive>WeightB</Offensive></Budget><Turn_Off><Goals><Goal_Type>Conquer</Goal_Type></Goals></Turn_Off></B>
<C><Priority>3</Priority><Trigger>TriggerC</Trigger><Un_Trigger>LeaveC</Un_Trigger><Turn_Off><Goals><Goal_Type>Defence</Goal_Type></Goals></Turn_Off></C>
</AITemplates>)"},
        {"data/xml/ai/goals/fixture.xml", R"(<Goals><Conquer><GameMode>Galactic</GameMode><Category>Offensive</Category><Global_Exclusions>Raid, Conquer</Global_Exclusions></Conquer><Defence><GameMode>Galactic</GameMode><Category>Defensive</Category></Defence><Auxiliary><GameMode>Galactic</GameMode><Category>Defensive</Category></Auxiliary><TacticalOnly><GameMode>Space</GameMode><Category>Offensive</Category></TacticalOnly></Goals>)"},
        {"data/xml/ai/goalfunctions/fixture.xml", R"(<FunctionSet><ConquerEntry><Goal>Conquer</Goal><Function>Zero</Function><Function>One</Function></ConquerEntry><TacticalEntry><Goal>TacticalOnly</Goal><Function>One</Function></TacticalEntry></FunctionSet>)"},
        {"data/xml/ai/perceptualequations/fixture.xml", R"(<PerceptualEquations><One>1</One><Zero>0</Zero><TriggerA>0</TriggerA><TriggerB>0</TriggerB><TriggerC>0</TriggerC><LeaveA>0</LeaveA><LeaveB>0</LeaveB><LeaveC>0</LeaveC><WeightA>2</WeightA><WeightB>3</WeightB></PerceptualEquations>)"},
        {"data/xml/difficultyadjustments.xml", R"(<Difficulty_Adjustments><Difficulty_Adjustment Name="Normal"><Galactic_AI_Contrast_Multiplier>1.1</Galactic_AI_Contrast_Multiplier><Galactic_Build_Time_Multiplier>0.8</Galactic_Build_Time_Multiplier><Galactic_AI_Goal_Cycle_Sleep_Duration>0</Galactic_AI_Goal_Cycle_Sleep_Duration></Difficulty_Adjustment></Difficulty_Adjustments>)"}
    };
    for (const auto& [path, bytes] : setup.xml) { static_cast<void>(bytes); setup.xml_paths.push_back(path); }
    return setup;
}
struct Queries final : a::Queries {
    a::WorldInput world;
    std::map<std::string, a::Number, std::less<>> values;
    std::set<std::string, std::less<>> failed_equations;
    std::shared_ptr<const a::WorldInput> copy_world() const override { return std::make_shared<const a::WorldInput>(world); }
    core::Result<a::Number> equation(std::string_view name, const a::QueryContext&) const override {
        if (failed_equations.contains(name)) {
            core::Diagnostic error; error.code = auth::codes::missing_api; error.message = "unbound equation context";
            return core::Result<a::Number>::failure(std::move(error));
        }
        const auto found = values.find(std::string(name));
        return core::Result<a::Number>::success(found == values.end() ? a::Number(0) : found->second);
    }
    std::optional<a::gc::PlanetId> containing_planet(sim::EntityId) const override { return {}; }
};
struct Services : a::Services {
    std::vector<a::ServiceInput> calls;
    std::vector<std::string> initialization;
    std::size_t native_landing_services{};
    core::Result<void> initialize(a::gc::PlayerId) override { initialization.push_back("ledger"); return core::Result<void>::success(); }
    core::Result<void> clear_equations(a::gc::PlayerId) override { return core::Result<void>::success(); }
    core::Result<void> apply_funding_writes(a::gc::PlayerId, const a::TemplatePolicy&) override { return core::Result<void>::success(); }
    core::Result<void> apply_policy(a::gc::PlayerId, const a::TemplatePolicy&, a::PolicyWrite write) override { if (write == a::PolicyWrite::initial) initialization.push_back("policy"); return core::Result<void>::success(); }
    core::Result<void> run(const a::ServiceInput& input, auth::ScriptScheduler&) override {
        calls.push_back(input);
        if (input.service == a::Service::execution) ++native_landing_services;
        return core::Result<void>::success();
    }
};
struct FundingServices final : Services {
    ai::GalacticFunding funding;
    std::vector<ai::EvaluatedFundingTemplate> initial;
    std::vector<sim::galactic::funding::Ledger> clears;
    std::vector<a::PolicyWrite> policy_writes;
    std::size_t funding_writes{};
    static std::vector<ai::EvaluatedFundingTemplate> evaluated(const a::TemplatePolicy& policy) {
        // Explicit synthetic equation values; the actual retained funding
        // consumer below owns the clear, priorities, funds and changed marker.
        const std::map<std::string, int> values{{"One", 1}, {"Zero", 0}, {"WeightA", 2}, {"WeightB", 3}};
        std::map<int, ai::EvaluatedFundingTemplate> grouped;
        const auto category = [](std::string_view name) { return name == "OFFENSIVE" ? 0U : 1U; };
        for (const auto& [name, entry] : policy.equations) {
            auto& input = grouped[entry.priority]; input.priority = entry.priority;
            const auto weight = entry.value.empty() ? std::optional<ai::funding::Amount>{} : must(ai::funding::Amount::from_integer(values.at(entry.value)));
            input.equations.push_back({category(name), weight});
        }
        for (const auto& [name, entry] : policy.allowances) {
            auto& input = grouped[entry.priority]; input.priority = entry.priority;
            input.allowances.push_back({category(name), must(script::numeric::to_fixed(entry.value))});
        }
        std::vector<ai::EvaluatedFundingTemplate> result;
        for (auto& [priority, input] : grouped) { static_cast<void>(priority); result.push_back(std::move(input)); }
        return result;
    }
    core::Result<void> initialize(a::gc::PlayerId player) override { return funding.initialize(player, initial, must(ai::funding::Amount::from_integer(1000))); }
    core::Result<void> clear_equations(a::gc::PlayerId player) override {
        auto result = funding.clear_equations(player);
        if (result) clears.push_back(*funding.ledger(player));
        return result;
    }
    core::Result<void> apply_funding_writes(a::gc::PlayerId player, const a::TemplatePolicy& writes) override {
        ++funding_writes;
        for (const auto& input : evaluated(writes)) if (auto result = funding.apply_template(player, input); !result) return result;
        return core::Result<void>::success();
    }
    core::Result<void> apply_policy(a::gc::PlayerId player, const a::TemplatePolicy& policy, a::PolicyWrite write) override {
        policy_writes.push_back(write);
        if (write == a::PolicyWrite::initial) initial = evaluated(policy);
        else if (write == a::PolicyWrite::reversal) {
            const auto inputs = evaluated(policy);
            for (const auto& input : inputs) if (auto result = funding.apply_template(player, input); !result) return result;
        }
        return core::Result<void>::success();
    }
};
auth::ScriptScheduler scheduler() { auth::SessionConfig config; config.galactic_clock = true; config.tick_duration = {1, 30}; return must(auth::ScriptScheduler::create(config, {})); }
struct Rig {
    std::shared_ptr<Queries> queries = std::make_shared<Queries>();
    std::shared_ptr<Services> services = std::make_shared<Services>();
    std::shared_ptr<a::Manager> manager;
    auth::ScriptScheduler scripts = scheduler();
    explicit Rig(a::LifecycleSetup setup = fixture()) {
        manager = must(a::Manager::create(std::move(setup), {queries, {}, {}, services, {}, {}, {}}));
    }
    void step(std::uint64_t sync, std::uint64_t mode, a::Admission admission = {}) {
        queries->world.clocks = {sync, mode};
        must(manager->service({sync, mode}, admission, scripts));
    }
};
void mounted_equation_files() {
    auto setup = fixture();
    setup.xml["data/xml/ai/goalfunctions/fixture.xml"] =
        "<FunctionSet><Entry><Goal>Conquer</Goal><Function>MountedDesire</Function></Entry></FunctionSet>";
    const std::string extra = "data/xml/ai/perceptualequations/additional-desires.xml";
    expect(std::find(setup.xml_paths.begin(), setup.xml_paths.end(), extra) == setup.xml_paths.end(),
        "fixture keeps the additional filename outside the initial closure");
    setup.xml[extra] = "<Equations><One>9</One><MountedDesire>1</MountedDesire></Equations>";
    const std::string malformed = "data/xml/ai/perceptualequations/broken-desires.xml";
    setup.xml[malformed] = "<Equations><Broken>1</Equations>";
    const auto skipped = a::include_mounted_ai_files(setup);
    expect(skipped.size() == 1 && skipped.front().find(malformed) != std::string::npos
        && !setup.xml.contains(malformed), "a malformed additional equation file is skipped with its diagnostic");
    const auto loaded = must(a::load_data(setup));
    expect(loaded.equations.find("mounteddesire") != nullptr,
        "AI-16 loads mounted equation files even when templates in the initial closure already resolve");
    const auto* original = loaded.equations.find("One");
    expect(original && original->program.size() == 1 && original->program.front().value == a::Number(1),
        "the initial closure keeps first-wins precedence over an additional equation with the same name");
    Rig rig(setup);
    expect(rig.manager->goal_functions(2) == std::vector<std::pair<std::string, std::string>>{{"CONQUER", "MountedDesire"}},
        "a selected galactic goal retains its equation from an additional mounted filename");
}
// #4937: a space equation file carrying HardPointType[...] loads in the galactic closure, so an inert AlwaysOff
// entry (RaW binds Hide_Surprise_Units that way) resolves its equation; an equation that never loads is named (its function set is not registered), not fatal.
void mounted_space_equation_and_unresolved_entries() {
    auto setup = fixture();
    auto& goals = setup.xml.at("data/xml/ai/goals/fixture.xml");
    goals.replace(goals.find("</Goals>"), 8,
        "<AlwaysOff><GameMode>Galactic</GameMode><Category>Defensive</Category></AlwaysOff></Goals>");
    setup.xml["data/xml/ai/goalfunctions/fixture.xml"] =
        "<FunctionSet><Hide><Goal>AlwaysOff</Goal><Function>Desire_To_Hide_At_Location</Function></Hide>"
        "<Gone><Goal>Conquer</Goal><Function>Never_Authored</Function></Gone>"
        "<Kept><Goal>Defence</Goal><Function>One</Function></Kept></FunctionSet>";
    const std::string space = "data/xml/ai/perceptualequations/offensivespaceequations.xml";
    setup.xml[space] = "<Equations><Desire_To_Hide_At_Location>(Variable_Target.HardPointHealth "
        "{Parameter_Hard_Point_Type = HardPointType[Shield_Generator]} > 0.2)</Desire_To_Hide_At_Location></Equations>";
    expect(a::include_mounted_ai_files(setup).empty() && setup.xml.contains(space),
        "a mounted space equation file with a HardPointType converter is kept, not skipped");
    const auto loaded = must(a::load_data(setup));
    expect(loaded.equations.find("desire_to_hide_at_location") != nullptr,
        "the AlwaysOff entry's equation comes from the mounted space equation file");
    const auto lines = a::unresolved_goal_equations(loaded, setup.players);
    expect(lines == std::vector<std::string>{"galactic AI selected goal equation is missing, function set skipped: player=2 "
        "player_type=ORDINARY function_set=FIXTURE goal=CONQUER equation=Never_Authored"},
        "only the entry whose equation never loaded is named (the set is skipped as in retail), with player, type, function set, goal and equation");
}
// #4939: an equation file carrying GameObjectPropertiesType[...] (Remake space and land equations) loads in the galactic
// closure; without the enum in the vocabulary the whole file was skipped with only a load_diagnostics line.
void mounted_properties_equation() {
    auto setup = fixture();
    setup.xml["data/xml/enum/gameobjectpropertiestype.xml"] = "<GameObjectPropertiesType><Hero>0x1</Hero><Bomber>2</Bomber></GameObjectPropertiesType>";
    const std::string path = "data/xml/ai/perceptualequations/remake_spacecombatequations.xml";
    setup.xml[path] = "<Equations><Desire_Props>(Variable_Target.HardPointHealth {Parameter_Property_Flags = GameObjectPropertiesType[Hero|Bomber]} > 0)</Desire_Props></Equations>";
    expect(a::include_mounted_ai_files(setup).empty() && setup.xml.contains(path),
        "a mounted equation file with a GameObjectPropertiesType converter is kept, not skipped");
    const auto loaded = must(a::load_data(setup));
    expect(loaded.equations.find("desire_props") != nullptr, "the GameObjectPropertiesType equation is loaded");
    auto unknown = fixture();
    unknown.xml["data/xml/enum/gameobjectpropertiestype.xml"] = setup.xml.at("data/xml/enum/gameobjectpropertiestype.xml");
    unknown.xml[path] = "<Equations><Desire_Props>(Variable_Target.HardPointHealth {Parameter_Property_Flags = GameObjectPropertiesType[Unknown_Name]} > 0)</Desire_Props></Equations>";
    expect(a::include_mounted_ai_files(unknown).empty() && unknown.xml.contains(path), "an unknown properties name does not skip the file");
    const auto partial = must(a::load_data(unknown));
    expect(!partial.equations.find("desire_props") && partial.rejected_records.size() == 1
        && partial.rejected_records.front().starts_with(path + ": equation Desire_Props: "),
        "the equation with the unknown properties name is left out and named");
}
// AI-16, RGC-46: an equation file with a good, a bad and another good record keeps both good ones and names the bad one.
void partial_files_keep_their_good_records() {
    auto setup = fixture();
    const std::string equations = "data/xml/ai/perceptualequations/partial.xml";
    const std::string templates = "data/xml/ai/templates/partial.xml";
    const std::string goals = "data/xml/ai/goals/partial.xml";
    const std::string functions = "data/xml/ai/goalfunctions/partial.xml";
    setup.xml[equations] = "<Equations><Before>3</Before><Bad>1 + </Bad><After>5</After></Equations>";
    setup.xml[templates] = "<AITemplates><First><Priority>1</Priority></First>"
        "<Odd><Priority>1</Priority><Tactical_Budget_Allowance><Offensive>often</Offensive></Tactical_Budget_Allowance></Odd>"
        "<Last><Priority>2</Priority></Last></AITemplates>";
    // The other readers refuse no record that is well-formed XML: an unreadable allowance is 0 (LSA-47), an unreadable goal
    // number keeps its default.
    setup.xml[goals] = "<Goals><Early><GameMode>Galactic</GameMode></Early><Odd><Time_Limit>soon</Time_Limit></Odd>"
        "<Late><GameMode>Galactic</GameMode></Late></Goals>";
    setup.xml[functions] = "<FunctionSet><E1><Goal>Early</Goal><Function>Before</Function></E1><E2/>"
        "<E3><Goal>Late</Goal><Function>After</Function></E3></FunctionSet>";
    const auto xml = setup.xml;
    expect(a::include_mounted_ai_files(setup).empty() && setup.xml == xml, "one bad record skips no file");
    const auto data = must(a::load_data(setup));
    expect(data.equations.find("Before") && data.equations.find("After") && !data.equations.find("Bad"),
        "the equations before and after the bad one load");
    expect(data.templates.contains("FIRST") && data.templates.contains("LAST"), "the templates before and after the odd one load");
    expect(data.templates.at("ODD").tactical_allowances.at("OFFENSIVE") == *ai::parse_real("0"), "an unreadable allowance reads as 0");
    expect(data.goals.contains("EARLY") && data.goals.contains("LATE"), "the goals around the odd one load");
    const auto& set = data.function_sets.at("PARTIAL");
    for (const std::string goal : {"EARLY", "LATE"})
        expect(std::any_of(set.begin(), set.end(), [&](const auto& entry) { return entry.goal == goal; }),
            "the goal functions around the empty one load");
    const auto lines = a::unresolved_goal_equations(data, setup.players);
    const auto named = [&](const std::string& start) {
        return std::count_if(lines.begin(), lines.end(), [&](const std::string& line) { return line.starts_with(start); });
    };
    expect(lines.size() == 1 && named("galactic AI record skipped: " + equations + ": equation Bad: ") == 1,
        "the log names the bad record once, with its file");
    std::vector<std::string> skipped;
    const auto perception = must(a::load_perception_equations(setup.xml, skipped));
    expect(perception.find("Before") && perception.find("After") && !perception.find("Bad") && skipped.size() == 1
        && skipped.front().starts_with(equations + ": equation Bad: "), "a host without the goal system keeps the good equations too");
}
// AI-54: a template naming an equation nothing defines (Yoden's budgets) is rejected with a line, and the player that lists it
// still starts; it is never a startup refusal.
void rejected_template() {
    auto setup = fixture();
    auto& player = setup.xml.at("data/xml/ai/players/fixture.xml");
    player.replace(player.find("Default A B C"), 13, "Default A B C Broken");
    setup.xml.at("data/xml/ai/templates/fixture.xml").insert(setup.xml.at("data/xml/ai/templates/fixture.xml").rfind("</"),
        "<Broken><Priority>1</Priority><Budget><Offensive>NobodyWroteThis</Offensive></Budget></Broken>");
    const auto data = must(a::load_data(setup));
    expect(!data.templates.contains("BROKEN") && data.templates.contains("DEFAULT"), "only the broken template is dropped");
    const auto lines = a::unresolved_goal_equations(data, setup.players);
    expect(std::any_of(lines.begin(), lines.end(), [](const std::string& line) {
        return line.find("template rejected: BROKEN") != std::string::npos
            && (line.find("NobodyWroteThis") != std::string::npos || line.find("NOBODYWROTETHIS") != std::string::npos);
    }), "the rejection is a startup diagnostic naming the template and the equation");
    const auto created = a::Manager::create(setup, {std::make_shared<Queries>(), {}, {}, std::make_shared<Services>(), {}, {}, {}});
    expect(static_cast<bool>(created), "the player starts without it: " + (created ? std::string() : created.error().message));
}
// CGS-26: the real start path (Manager::create) accepts a selected level its player type authors no adjustment for: a partial table
// and a type with no adjustments at all both start, and the player keeps the level it was selected at.
void sparse_difficulty_levels() {
    auto partial = fixture();
    partial.players = {{2, "ORDINARY", "HARD", 1, 1}}; // the fixture's type authors the stock levels it names, not necessarily this one
    auto& player = partial.xml.at("data/xml/ai/players/fixture.xml");
    const auto block = player.find("<Difficulty_Adjustments>");
    if (block != std::string::npos) player.erase(block, player.find("</Difficulty_Adjustments>", block) + std::string("</Difficulty_Adjustments>").size() - block);
    const auto created = a::Manager::create(partial, {std::make_shared<Queries>(), {}, {}, std::make_shared<Services>(), {}, {}, {}});
    expect(static_cast<bool>(created), "a selected player type with no adjustment for its level starts: "
        + (created ? std::string() : created.error().message));
    auto levelled = fixture();
    levelled.players = {{2, "ORDINARY", "HARD", 1, 1}};
    const auto other = a::Manager::create(levelled, {std::make_shared<Queries>(), {}, {}, std::make_shared<Services>(), {}, {}, {}});
    expect(static_cast<bool>(other), "a selected level the type's partial table lacks starts: "
        + (other ? std::string() : other.error().message));
    // #6898 review: the level lookup is explicit. An empty level reads the Normal entry; a level the type does not author (or an
    // unknown name) and a missing type play the dummy adjustment, every multiplier 1 (CGS-26).
    const auto data = must(a::load_data(fixture()));
    const auto* type = &data.players.at("ORDINARY");
    const auto normal = ai::resolve_difficulty(data, type, "NORMAL");
    const auto dummy = ai::Difficulty{};
    expect(normal.galactic_contrast_multiplier != dummy.galactic_contrast_multiplier, "the fixture's Normal entry differs from the dummy adjustment");
    expect(ai::resolve_difficulty(data, type, "").galactic_contrast_multiplier == normal.galactic_contrast_multiplier, "an empty level reads the Normal entry");
    expect(ai::resolve_difficulty(data, type, "normal").galactic_contrast_multiplier == normal.galactic_contrast_multiplier, "a level is read in any case");
    expect(ai::resolve_difficulty(data, type, "NOT_A_LEVEL").galactic_contrast_multiplier == dummy.galactic_contrast_multiplier
        && ai::resolve_difficulty(data, type, "HARD").galactic_contrast_multiplier == dummy.galactic_contrast_multiplier
        && ai::resolve_difficulty(data, nullptr, "NORMAL").galactic_contrast_multiplier == dummy.galactic_contrast_multiplier,
        "an unknown or unauthored level and a missing type play the dummy adjustment");
}
void mounted_template_files() {
    auto setup = fixture();
    const auto original_paths = setup.xml_paths;
    expect(a::include_mounted_ai_files(setup).empty() && setup.xml_paths == original_paths,
        "AI-16 a complete initial closure without additional mounted files keeps its paths");
    auto& player = setup.xml.at("data/xml/ai/players/fixture.xml");
    player.replace(player.find("Default A B C"), 13, "MountedDefault");
    expect(static_cast<bool>(a::load_data(setup)), "initial AI data parses despite a missing player-referenced template");
    const auto missing = a::Manager::create(setup, {std::make_shared<Queries>(), {}, {}, std::make_shared<Services>(), {}, {}, {}});
    expect(!missing && missing.error().message.find("MOUNTEDDEFAULT") != std::string::npos,
        "a missing selected template remains a named startup error");
    const std::string extra = "data/xml/ai/templates/additional-templates.xml";
    setup.xml[extra] = "<AITemplates><MountedDefault><Priority>1</Priority><Budget><Offensive>One</Offensive></Budget></MountedDefault>"
        "<Default><Priority>99</Priority></Default><UnusedTemplate><Priority>2</Priority></UnusedTemplate></AITemplates>";
    const std::string malformed = "data/xml/ai/templates/broken-templates.xml";
    setup.xml[malformed] = "<AITemplates><Broken></AITemplates>";
    const auto skipped = a::include_mounted_ai_files(setup);
    expect(skipped.size() == 1 && skipped.front().find(malformed) != std::string::npos && !setup.xml.contains(malformed),
        "malformed mounted templates retain the existing skip diagnostic");
    const auto loaded = must(a::load_data(setup));
    expect(loaded.templates.contains("MOUNTEDDEFAULT") && loaded.templates.contains("UNUSEDTEMPLATE"),
        "AI-16 discovers referenced and unreferenced templates after successful initial parsing");
    expect(loaded.templates.at("DEFAULT").priority == 1,
        "additional template definitions preserve the initial closure's first-wins binding");
    Rig rig(setup);
    rig.step(0, 0);
    expect(rig.manager->lifecycle().players.front().active_templates.size() == 1,
        "the player initializes with its template from an additional mounted file");
    const auto included_paths = setup.xml_paths;
    expect(a::include_mounted_ai_files(setup).empty() && setup.xml_paths == included_paths,
        "repeated discovery does not duplicate mounted paths");
}
void mounted_validation_work() {
    auto setup = fixture();
    std::size_t converted{}, rejected{};
    setup.converters = [&](std::string_view name, std::string_view value) -> std::optional<a::Number> {
        if (name != "Fixture" || value != "ok") { ++rejected; return std::nullopt; }
        ++converted; return a::Number(7);
    };
    const std::string prefix = "data/xml/ai/perceptualequations/";
    setup.xml[prefix + "000-rejected.xml"] = "<Equations><Recovered>1</Recovered><Bad>Fixture[bad]</Bad></Equations>";
    setup.xml[prefix + "001-recovered.xml"] = "<Equations><Recovered>Fixture[ok]</Recovered></Equations>";
    setup.xml[prefix + "002-shadowed.xml"] = "<Equations><One>Fixture[bad]</One></Equations>";
    constexpr std::size_t count = 128;
    for (std::size_t i = 0; i < count; ++i) {
        const auto name = "Bulk" + std::to_string(i);
        setup.xml[prefix + name + ".xml"] = "<Equations><" + name + ">Fixture[ok]</" + name + "></Equations>";
    }
    const auto skipped = a::include_mounted_ai_files(setup);
    expect(skipped.empty() && rejected == 1,
        "first-wins shadowed expressions are not compiled and a bad equation does not skip its file");
    expect(converted == count, "each additional unshadowed equation is compiled once during discovery");
    const auto data = must(a::load_data(setup));
    const auto* recovered = data.equations.find("Recovered");
    const auto* one = data.equations.find("One");
    expect(recovered && one && recovered->program.front().value == a::Number(1)
        && one->program.front().value == a::Number(1),
        "the first readable definition of a name wins, also from a file with a bad equation (RGC-46)");
}
void cadence() {
    Rig rig;
    rig.step(0, 0);
    expect(rig.manager->trace().size() == 6, "GFSA-02 six first services");
    for (std::size_t index = 0; index < 6; ++index) expect(rig.manager->trace()[index].service == static_cast<a::Service>(index), "GFS-A02 ordered service identity");
    expect(rig.services->initialization == std::vector<std::string>{"policy", "ledger"}, "WGA-67 template before initial funding");
    expect(rig.manager->lifecycle().players.front().deadlines == std::array<std::uint64_t, 6>{300, 1, 3, 3, 300, 1}, "GFC-A01..06 exact initial deadlines");
    rig.step(1, 1); rig.step(2, 2);
    expect(rig.manager->trace().size() == 10, "one-frame goal/template floor");
    rig.step(3, 3);
    expect(rig.manager->trace().size() == 14, "inclusive three-frame planning/execution deadline");
    expect(rig.manager->goal_functions(2) == std::vector<std::pair<std::string, std::string>>{{"CONQUER", "One"}}, "WGA-02 mode filter/WGA-93 later Function overrides Zero");
    Rig suppressed;
    suppressed.step(0, 0, {a::Mode::galactic, false, false});
    expect(suppressed.manager->trace().empty(), "suppression does not consume deadlines");
    suppressed.step(1, 0, {a::Mode::galactic, false, true});
    expect(suppressed.manager->trace().size() == 1 && suppressed.manager->trace().front().service == a::Service::planning, "WGA-04 planning-only auto-resolve");
    suppressed.step(2, 0, {a::Mode::space, true, false});
    expect(suppressed.manager->lifecycle().clocks == a::Clocks{1, 0}, "parent clocks remain frozen while another manager is selected");
    suppressed.step(4, 0, {a::Mode::galactic, false, true});
    expect(suppressed.manager->trace().size() == 2 && suppressed.manager->lifecycle().players.front().deadlines[0] == 0, "only planning rearms at frozen mode time");
    expect(suppressed.services->native_landing_services == 0, "WGA-415 suppressed auto-resolve planning never admits the native landing execution owner");
    suppressed.step(5, 1, {a::Mode::galactic, true, false});
    expect(suppressed.services->native_landing_services == 1, "ordinary admitted due execution services the native landing owner after suppression ends");
}
// A2.0: the async schedule's arithmetic and the virtual-tick service window.
void virtual_window() {
    static_assert(a::synchronous_reference_schedule == a::AsyncSchedule{1, 0});
    static_assert(a::standard_async_schedule == a::AsyncSchedule{15, 30});
    const auto ref = a::synchronous_reference_schedule;
    const auto standard = a::standard_async_schedule;
    expect(a::virtual_clocks({10, 7}, 1) == a::Clocks{10, 7} && a::virtual_clocks({10, 7}, 4) == a::Clocks{13, 10},
        "virtual tick 1 is the snapshot itself and later ticks advance both clocks by one");
    expect(a::apply_tick(ref, 100, 1) == 100 && a::stream_phase(ref, 0, 2) == 0 && a::stream_phase(ref, 1, 2) == 0,
        "the synchronous reference applies in the snapshot tick and has no stream phase");
    expect(a::apply_tick(standard, 100, 1) == 130 && a::apply_tick(standard, 100, 15) == 144,
        "standard schedule: slice j applies at snapshot + D + j - 1, latency D .. D+K-1 ticks");
    expect(a::stream_phase(standard, 0, 1) == 0 && a::stream_phase(standard, 0, 2) == 0 && a::stream_phase(standard, 1, 2) == 7
        && a::stream_phase(standard, 1, 3) == 5 && a::stream_phase(standard, 2, 3) == 10 && a::stream_phase(standard, 0, 0) == 0,
        "player streams spread over the K ticks by rank");
    // A window of four virtual ticks over one frozen copy equals four sequential one-tick services.
    Rig sequential;
    for (std::uint64_t tick = 10; tick < 14; ++tick) sequential.step(tick, tick);
    Rig windowed;
    windowed.queries->world.clocks = {10, 10};
    const std::vector<a::Admission> four(4);
    must(windowed.manager->service_window({10, 10}, four, windowed.scripts));
    expect(windowed.manager->trace() == sequential.manager->trace() && windowed.manager->trace().size() == 14,
        "window and sequential services run the same services at the same virtual clocks");
    expect(windowed.manager->lifecycle() == sequential.manager->lifecycle(), "window and sequential services leave the same lifecycle state");
    expect(windowed.manager->trace().back().clocks == a::Clocks{13, 13}, "the last virtual tick of the window is snapshot + 3");
    // The frozen copy is the snapshot's: a copy at another clock is refused, and so is an empty window.
    Rig stale;
    stale.queries->world.clocks = {11, 11};
    expect(!stale.manager->service_window({10, 10}, four, stale.scripts), "the world copy must be at the snapshot clocks");
    Rig empty;
    expect(!empty.manager->service_window({0, 0}, {}, empty.scripts), "an empty window is refused");
    // A non-galactic virtual tick consumes nothing and does not stop the window.
    Rig mixed;
    mixed.queries->world.clocks = {10, 10};
    const std::vector<a::Admission> mixed_admissions{{}, {a::Mode::space, true, false}, {}};
    must(mixed.manager->service_window({10, 10}, mixed_admissions, mixed.scripts));
    expect(mixed.manager->trace().size() == 6 + 2 && mixed.manager->trace().back().clocks == a::Clocks{12, 12},
        "a held virtual tick is skipped while the next one still runs on its own clocks");
    // The schedule is a constant of the build: K must be positive, and only the reference runs inside the barrier yet.
    auto bad = fixture();
    bad.schedule = a::AsyncSchedule{0, 0};
    expect(!a::Manager::create(std::move(bad), {std::make_shared<Queries>(), {}, {}, std::make_shared<Services>(), {}, {}, {}}),
        "a zero-tick batch is refused");
    auto batched = fixture();
    batched.schedule = a::standard_async_schedule;
    Rig batch_rig(std::move(batched));
    expect(batch_rig.manager->schedule() == a::standard_async_schedule && Rig().manager->schedule() == a::synchronous_reference_schedule,
        "the schedule is kept as configured and defaults to the synchronous reference");
}
void phase_rollback() {
    struct FaultServices final : Services {
        bool armed{}, throws{};
        a::gc::PlayerId fault_player{};
        core::Result<void> run(const a::ServiceInput& input, auth::ScriptScheduler& scripts) override {
            auto served = Services::run(input, scripts);
            if (!armed || input.player != fault_player || input.service != a::Service::execution) return served;
            if (throws) throw std::runtime_error("lifecycle phase fixture");
            core::Diagnostic diagnostic; diagnostic.code = "lifecycle-phase-fixture";
            return core::Result<void>::failure(std::move(diagnostic));
        }
    };
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        auto setup = fixture();
        auto next = setup.players.front(); next.player = 3; setup.players.push_back(next);
        next.player = 4; setup.players.push_back(next);
        auto queries = std::make_shared<Queries>(); auto services = std::make_shared<FaultServices>();
        auto manager = must(a::Manager::create(setup, {queries, {}, {}, services, {}, {}, {}}));
        auto scripts = scheduler();
        queries->world.clocks = {0, 0}; must(manager->service({0, 0}, {}, scripts));
        const auto before = must(manager->capture()); const auto state_before = manager->lifecycle();
        const auto trace_before = manager->trace(); const auto dropped_before = manager->trace_dropped();
        queries->values["TriggerA"] = a::Number(1); queries->world.clocks = {3, 3};
        for (const auto player : {2U, 3U, 4U}) for (const bool throws : {false, true}) for (const bool after_mutation : {false, true}) {
            auto phase = must(manager->begin_phase());
            expect(phase->work().player_copies == 0 && phase->work().trace_intents == 0,
                "lifecycle begin copies no player policies or retained diagnostic history");
            expect(!manager->begin_phase() && !manager->restore(before), "lifecycle phase refuses nesting and external restore");
            services->armed = true; services->fault_player = player; services->throws = throws;
            bool caught{};
            try {
                const auto failed = [&]() -> core::Result<void> {
                    if (after_mutation) return manager->service({3, 3}, {}, scripts);
                    if (throws) throw std::runtime_error("lifecycle phase fixture");
                    core::Diagnostic diagnostic; diagnostic.code = "lifecycle-phase-fixture";
                    return core::Result<void>::failure(std::move(diagnostic));
                }();
                expect(!failed && failed.error().code == "lifecycle-phase-fixture", "lifecycle preserves native Result failure");
            } catch (const std::runtime_error& error) { caught = std::string_view(error.what()) == "lifecycle phase fixture"; }
            expect(caught == throws, "lifecycle preserves deterministic exception identity");
            if (after_mutation) {
                expect(manager->faulted_provider() == player && manager->provider_threw() == throws,
                    "lifecycle fault attribution identifies the actual first/middle/last callback and exception kind");
                expect(phase->work().player_copies == player - 1 && phase->work().trace_intents > 0 && manager->lifecycle() != state_before,
                    "first/middle/last native failures retain each first-written player once and mutate deadlines/policy");
                expect(!phase->commit(), "failed lifecycle chain cannot publish traces");
            }
            expect(manager->trace() == trace_before && manager->trace_dropped() == dropped_before,
                "failed lifecycle work never publishes or evicts earlier observer traces");
            must(phase->rollback());
            expect(!manager->faulted_provider() && !manager->provider_threw(), "rollback clears transient provider fault attribution");
            expect(manager->lifecycle() == state_before && must(manager->capture()).components == before.components
                && must(manager->record_sync_hash()) == must(manager->record_sync_hash(true)),
                "lifecycle rollback restores exact deadlines, activation order, policy, scalar clocks and native hash");
        }
        services->armed = false;
        auto retry = must(manager->begin_phase()); must(manager->service({3, 3}, {}, scripts)); must(retry->commit());
        expect(!retry->commit() && manager->trace().size() > trace_before.size(), "lifecycle retry publishes its traces once");
        auto oracle_queries = std::make_shared<Queries>(); auto oracle_services = std::make_shared<Services>();
        auto oracle = must(a::Manager::create(setup, {oracle_queries, {}, {}, oracle_services, {}, {}, {}}));
        auto oracle_scripts = scheduler();
        oracle_queries->world.clocks = {0, 0}; must(oracle->service({0, 0}, {}, oracle_scripts));
        oracle_queries->values["TriggerA"] = a::Number(1); oracle_queries->world.clocks = {3, 3};
        must(oracle->service({3, 3}, {}, oracle_scripts));
        expect(must(oracle->capture()).components == must(manager->capture()).components && oracle->trace() == manager->trace(),
            "lifecycle retry equals independent uninterrupted native policy/deadline/trace oracle");
        // Manager-only calls above do not advance the scheduler service clock.
        auth::ServiceOptions options; options.host_paced = [](std::uint64_t) { return true; };
        must(scripts.service(executor, options)); must(oracle_scripts.service(executor, options));
        const auto digest = must(manager->state_hash()) + must(scripts.state_hash());
        expect(must(oracle_scripts.state_hash()) == must(scripts.state_hash()), "lifecycle retry leaves scheduler continuation identical");
        if (reference.empty()) reference = digest; else expect(digest == reference, "lifecycle phase faults and retry equal on 1/2/4/8 workers");
        const auto revision = manager->state_revision();
        { auto unsettled = must(manager->begin_phase()); static_cast<void>(unsettled); }
        expect(manager->state_revision() != revision && !manager->record_sync_hash() && !manager->lifecycle_hash() && !manager->begin_phase(),
            "unaccounted lifecycle phase invalidates hash memoization and refuses continuation");
    }
}
void native_retirement_state() {
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        auto setup = fixture(); auto next = setup.players.front(); next.player = 3; setup.players.push_back(next);
        next.player = 4; setup.players.push_back(next);
        Rig owner(setup); owner.step(0, 0);
        const auto legacy = must(owner.manager->capture()); const auto legacy_hash = must(owner.manager->state_hash());
        Rig legacy_loaded(setup); must(legacy_loaded.manager->restore(legacy));
        expect(must(legacy_loaded.manager->capture()).components == legacy.components && must(legacy_loaded.manager->state_hash()) == legacy_hash
            && legacy_loaded.manager->retirement_notes().empty(), "old no-tail lifecycle bytes remain canonical on restore");
        expect(!owner.manager->retire_provider(99, a::NativeProviderFault::result)
            && !owner.manager->retire_provider(2, static_cast<a::NativeProviderFault>(3)), "retirement refuses unknown owners and reasons");
        {
            auto phase = must(owner.manager->begin_phase());
            expect(!owner.manager->retire_provider(2, a::NativeProviderFault::result), "retirement is forbidden inside a speculative phase");
            must(phase->commit());
        }
        must(owner.manager->retire_provider(2, a::NativeProviderFault::result));
        must(owner.manager->retire_provider(4, a::NativeProviderFault::deterministic_exception));
        expect(!owner.manager->retire_provider(2, a::NativeProviderFault::result), "duplicate retirement cannot create another transition");
        const auto saved = must(owner.manager->capture()); const auto hash = must(owner.manager->state_hash());
        expect(saved.components != legacy.components && hash != legacy_hash
            && must(owner.manager->record_sync_hash()) == must(owner.manager->record_sync_hash(true)), "retirement participates in native SHA and warm/cold record hashes");
        const auto inspected = must(a::inspect_lifecycle_native_state(saved));
        expect(inspected.retired_providers == owner.manager->lifecycle().retired_providers && inspected.retired_providers.size() == 2
            && inspected.retired_providers.at(2) == a::NativeProviderFault::result
            && inspected.retired_providers.at(4) == a::NativeProviderFault::deterministic_exception
            && inspected.players.size() == 3 && must(a::inspect_lifecycle_native_state(legacy)).retired_providers.empty(),
            "the read-only lifecycle report lists the retired providers of a saved native state, none for a no-tail one");
        const auto notes = owner.manager->retirement_notes();
        expect(notes.size() == 2 && notes[0].authored_value == "result" && notes[1].authored_value == "deterministic-exception"
            && notes[0].phase == core::LoadPhase::runtime && notes[0].effective_value == "retired", "retirement derives ordered runtime notes without exception text");
        Rig loaded(setup); must(loaded.manager->restore(must(a::decode_native_state(must(a::encode_native_state(saved))))));
        expect(must(loaded.manager->capture()).components == saved.components && must(loaded.manager->state_hash()) == hash
            && loaded.manager->retirement_notes().size() == notes.size(), "native retirement component survives canonical envelope reconstruction");
        owner.services->calls.clear(); loaded.services->calls.clear();
        for (std::uint64_t tick = 3; tick <= 12; ++tick) {
            owner.step(tick, tick); loaded.step(tick, tick);
            expect(owner.manager->lifecycle() == loaded.manager->lifecycle(), "restored retirement preserves sibling service deadlines and decisions");
        }
        expect(!owner.services->calls.empty() && std::all_of(owner.services->calls.begin(), owner.services->calls.end(),
            [](const auto& input) { return input.player == 3; }) && !owner.manager->service_due(2, a::Service::execution, 1000),
            "retired first/last native owners stay excluded while the middle sibling continues");
        must(owner.scripts.service(executor)); must(loaded.scripts.service(executor));
        const auto digest = must(owner.manager->state_hash()) + must(owner.scripts.state_hash());
        expect(digest == must(loaded.manager->state_hash()) + must(loaded.scripts.state_hash()), "native retirement continuation keeps scheduler and owner hashes equal");
        if (reference.empty()) reference = digest; else expect(digest == reference, "retirement reconstruction equals on 1/2/4/8 workers");
        const auto malformed = [&](std::string_view tag, std::uint64_t count,
            std::initializer_list<std::pair<std::uint64_t, std::uint64_t>> rows, bool trailing = false) {
            auto state = legacy; auto& bytes = state.components.begin()->second;
            const auto word = [&](std::uint64_t value) { for (unsigned i = 0; i < 8; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8U * i))); };
            word(tag.size()); bytes.insert(bytes.end(), tag.begin(), tag.end()); word(count);
            for (const auto& [player, reason] : rows) { word(player); word(reason); }
            if (trailing) bytes.push_back(0);
            Rig refused(setup);
            expect(!refused.manager->restore(state), "malformed retirement tail is a normal load refusal");
        };
        constexpr std::string_view tag = "native-provider-retirement-v1";
        malformed("unknown", 1, {{2, 1}}); malformed(tag, 0, {}); malformed(tag, 4, {});
        malformed(tag, 2, {{2, 1}, {2, 2}}); malformed(tag, 2, {{4, 1}, {2, 1}});
        malformed(tag, 1, {{99, 1}}); malformed(tag, 1, {{2, 0}}); malformed(tag, 1, {{2, 3}});
        malformed(tag, 1, {}); malformed(tag, 1, {{2, 1}}, true);
    }
}
// WGA-496: the free-store startup window is lifecycle state. It survives a save and reload made inside it, closes after its
// starting batch even when that batch is empty, writes no tail once closed (bytes unchanged) and is refused when malformed.
void startup_window_state() {
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        auto setup = fixture(); auto next = setup.players.front(); next.player = 3; setup.players.push_back(next);
        Rig owner(setup); owner.step(0, 0);
        const auto legacy = must(owner.manager->capture()); const auto legacy_hash = must(owner.manager->state_hash());
        expect(!owner.manager->startup_window_open(2) && !owner.manager->startup_window_open(3), "no window before a fresh attach");
        // Open for both players; the window state is part of the saved lifecycle and of the native hash.
        owner.manager->open_startup_window(2); owner.manager->open_startup_window(3);
        owner.manager->close_delivered_startup_windows();
        expect(owner.manager->startup_window_open(2) && owner.manager->startup_window_open(3), "an undelivered window stays open");
        owner.manager->deliver_startup_window(2); // player 2's starting batch submitted (the batch may be empty)
        const auto inside = must(owner.manager->capture()); const auto inside_hash = must(owner.manager->state_hash());
        expect(inside.components != legacy.components && inside_hash != legacy_hash
            && must(owner.manager->record_sync_hash()) == must(owner.manager->record_sync_hash(true)), "an open window is saved state");
        // Save and reload inside the window: both windows survive, with player 2 already delivered.
        Rig loaded(setup); must(loaded.manager->restore(must(a::decode_native_state(must(a::encode_native_state(inside))))));
        expect(loaded.manager->startup_window_open(2) && loaded.manager->startup_window_open(3)
            && must(loaded.manager->capture()).components == inside.components && must(loaded.manager->state_hash()) == inside_hash,
            "a save inside the window restores it exactly");
        // After the scripts ran: the delivered window closes, the undelivered one stays; then it closes after its own batch.
        for (auto* rig : {&owner, &loaded}) {
            rig->manager->close_delivered_startup_windows();
            expect(!rig->manager->startup_window_open(2) && rig->manager->startup_window_open(3), "only the delivered window closes");
            rig->manager->deliver_startup_window(3); rig->manager->close_delivered_startup_windows();
            expect(!rig->manager->startup_window_open(3), "an empty or later starting batch still closes its window");
            rig->manager->deliver_startup_window(3); rig->manager->close_delivered_startup_windows();
            expect(!rig->manager->startup_window_open(3), "delivering without an open window opens nothing");
            expect(must(rig->manager->capture()).components == legacy.components && must(rig->manager->state_hash()) == legacy_hash,
                "a save after the windows closed writes no tail: bytes equal the never-opened lifecycle");
        }
        const auto digest = legacy_hash + inside_hash + must(loaded.manager->state_hash());
        if (reference.empty()) reference = digest; else expect(digest == reference, "startup window state equals on 1/2/4/8 workers");
        const auto malformed = [&](std::uint64_t count, std::initializer_list<std::pair<std::uint64_t, std::uint64_t>> rows, bool trailing = false) {
            auto state = legacy; auto& bytes = state.components.begin()->second;
            const auto word = [&](std::uint64_t value) { for (unsigned i = 0; i < 8; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8U * i))); };
            constexpr std::string_view tag = "freestore-startup-window-v1";
            word(tag.size()); bytes.insert(bytes.end(), tag.begin(), tag.end()); word(count);
            for (const auto& [player, delivered] : rows) { word(player); word(delivered); }
            if (trailing) bytes.push_back(0);
            Rig refused(setup);
            expect(!refused.manager->restore(state), "malformed startup window tail is a normal load refusal");
        };
        malformed(0, {}); malformed(3, {}); malformed(1, {{99, 0}}); malformed(1, {{2, 2}});
        malformed(2, {{2, 0}, {2, 1}}); malformed(2, {{3, 0}, {2, 0}}); malformed(1, {}); malformed(1, {{2, 0}}, true);
        // A well-formed tail after the retirement tail restores both.
        must(owner.manager->retire_provider(3, a::NativeProviderFault::result)); owner.manager->open_startup_window(2);
        const auto both = must(owner.manager->capture());
        Rig both_loaded(setup); must(both_loaded.manager->restore(both));
        expect(both_loaded.manager->provider_retired(3) && both_loaded.manager->startup_window_open(2)
            && must(both_loaded.manager->capture()).components == both.components, "retirement and startup window tails restore together");
    }
}
// WGS-P10: a player whose faction a human holds is served nothing while its siblings go on; the state is saved, writes no tail once
// the AI plays again, and is refused when malformed.
void stood_down_state() {
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        auto setup = fixture(); auto next = setup.players.front(); next.player = 3; setup.players.push_back(next);
        Rig owner(setup); owner.step(0, 0);
        const auto legacy = must(owner.manager->capture()); const auto legacy_hash = must(owner.manager->state_hash());
        expect(owner.manager->player_served(2) && !owner.manager->player_stood_down(2) && !owner.manager->set_stood_down(99, true),
            "the AI plays its factions and an unknown player is refused");
        {
            auto phase = must(owner.manager->begin_phase());
            expect(!owner.manager->set_stood_down(2, true), "a stand-down is forbidden inside a speculative phase");
            must(phase->commit());
        }
        must(owner.manager->set_stood_down(2, true)); must(owner.manager->set_stood_down(2, true));
        const auto held = must(owner.manager->capture()); const auto held_hash = must(owner.manager->state_hash());
        expect(owner.manager->player_stood_down(2) && !owner.manager->player_served(2) && !owner.manager->provider_retired(2)
            && held.components != legacy.components && held_hash != legacy_hash
            && must(owner.manager->record_sync_hash()) == must(owner.manager->record_sync_hash(true)), "a stand-down is saved and hashed state, not a retirement");
        Rig loaded(setup); must(loaded.manager->restore(must(a::decode_native_state(must(a::encode_native_state(held))))));
        expect(loaded.manager->player_stood_down(2) && must(loaded.manager->capture()).components == held.components
            && must(loaded.manager->state_hash()) == held_hash, "a save made while a human holds the faction restores it exactly");
        for (auto* rig : {&owner, &loaded}) {
            rig->services->calls.clear();
            for (std::uint64_t tick = 3; tick <= 12; ++tick) rig->step(tick, tick);
            expect(!rig->services->calls.empty() && std::all_of(rig->services->calls.begin(), rig->services->calls.end(),
                [](const auto& input) { return input.player == 3; }) && !rig->manager->service_due(2, a::Service::execution, 1000),
                "the stood-down player is served nothing, the other AI goes on");
            must(rig->manager->set_stood_down(2, false)); rig->services->calls.clear();
            for (std::uint64_t tick = 13; tick <= 24; ++tick) rig->step(tick, tick);
            expect(rig->manager->player_served(2) && std::any_of(rig->services->calls.begin(), rig->services->calls.end(),
                [](const auto& input) { return input.player == 2; }), "the AI plays the faction again when no human holds it");
        }
        expect(owner.manager->lifecycle() == loaded.manager->lifecycle() && owner.manager->lifecycle().stood_down.empty(), "live and restored owners agree");
        const auto digest = held_hash + must(owner.manager->state_hash());
        if (reference.empty()) reference = digest; else expect(digest == reference, "stand-down state equals on 1/2/4/8 workers");
        const auto malformed = [&](std::uint64_t count, std::initializer_list<std::uint64_t> rows, bool trailing = false) {
            auto state = legacy; auto& bytes = state.components.begin()->second;
            const auto word = [&](std::uint64_t value) { for (unsigned i = 0; i < 8; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8U * i))); };
            constexpr std::string_view tag = "player-stood-down-v1";
            word(tag.size()); bytes.insert(bytes.end(), tag.begin(), tag.end()); word(count);
            for (const auto player : rows) word(player);
            if (trailing) bytes.push_back(0);
            Rig refused(setup);
            expect(!refused.manager->restore(state), "malformed stand-down tail is a normal load refusal");
        };
        malformed(0, {}); malformed(3, {2, 3, 4}); malformed(1, {99}); malformed(2, {2, 2}); malformed(2, {3, 2}); malformed(1, {}); malformed(1, {2}, true);
        // After the retirement and startup window tails.
        Rig all(setup); must(all.manager->restore(legacy));
        must(all.manager->retire_provider(3, a::NativeProviderFault::result)); all.manager->open_startup_window(2); must(all.manager->set_stood_down(2, true));
        const auto three = must(all.manager->capture());
        Rig all_loaded(setup); must(all_loaded.manager->restore(three));
        expect(all_loaded.manager->provider_retired(3) && all_loaded.manager->startup_window_open(2) && all_loaded.manager->player_stood_down(2)
            && must(all_loaded.manager->capture()).components == three.components, "the three lifecycle tails restore together");
    }
}
void configured_cadence() {
    auto setup = fixture();
    setup.service_periods = {300, 3, 10, 10, 300, 5};
    Rig original(setup);
    original.step(0, 0);
    expect(original.manager->lifecycle().players.front().deadlines == setup.service_periods,
        "configured periods rearm all six services in synchronization frames");
    for (std::uint64_t frame = 1; frame <= 7; ++frame) original.step(frame, frame);
    const auto saved = must(original.manager->capture());
    Rig restored(setup);
    must(restored.manager->restore(saved));
    expect(restored.manager->lifecycle() == original.manager->lifecycle(),
        "configured periods and partially elapsed deadlines survive native restore");
    for (std::uint64_t frame = 8; frame <= 610; ++frame) {
        original.step(frame, frame); restored.step(frame, frame);
        expect(original.manager->lifecycle() == restored.manager->lifecycle(),
            "configured resumed services equal uninterrupted across two perception deadlines");
    }
    Rig other_config;
    must(other_config.manager->restore(saved));
    expect(other_config.manager->lifecycle().service_periods == setup.service_periods,
        "saved session periods replace fresh defaults on restore");
    auto malformed = restored.manager->lifecycle();
    malformed.service_periods[2] = 0;
    expect(!restored.manager->restore_lifecycle(malformed), "zero service period cannot enter restored state");
    setup.service_periods[2] = 0;
    auto queries = std::make_shared<Queries>(); auto services = std::make_shared<Services>();
    expect(!a::Manager::create(setup, {queries, {}, {}, services, {}, {}, {}}),
        "zero service period is rejected at campaign setup");
}
void template_failure_consumers() {
    Rig failed;
    failed.queries->failed_equations.insert("TriggerA");
    failed.step(0, 0);
    expect(!failed.manager->lifecycle().players.front().active_templates[1]
        && !failed.queries->equation("TriggerA", {}),
        "WGA-420 failed trigger keeps initial zero while the owning query still reports failure");

    Rig explicit_leave;
    explicit_leave.queries->values["TriggerA"] = 1;
    explicit_leave.step(0, 0);
    explicit_leave.queries->failed_equations.insert("LeaveA");
    explicit_leave.step(1, 1);
    expect(explicit_leave.manager->lifecycle().players.front().active_templates[1],
        "WGA-420 failed explicit untrigger keeps initial zero and retains the active template");

    auto setup = fixture();
    for (auto& [path, xml] : setup.xml) {
        static_cast<void>(path);
        const std::string untrigger = "<Un_Trigger>LeaveA</Un_Trigger>";
        const auto at = xml.find(untrigger);
        if (at != std::string::npos) xml.erase(at, untrigger.size());
    }
    Rig implicit_leave(std::move(setup));
    implicit_leave.queries->values["TriggerA"] = 1;
    implicit_leave.step(0, 0);
    expect(implicit_leave.manager->lifecycle().players.front().active_templates[1],
        "implicit untrigger retains a positive trigger");
    implicit_leave.queries->failed_equations.insert("TriggerA");
    implicit_leave.step(1, 1);
    expect(!implicit_leave.manager->lifecycle().players.front().active_templates[1]
        && implicit_leave.manager->lifecycle().players.front().activation_order == std::vector<std::size_t>{0},
        "WGA-420 failed implicit trigger test removes the template and reapplies survivors");
}
void templates() {
    Rig rig;
    rig.queries->values["TriggerB"] = 1;
    rig.step(0, 0);
    expect(!rig.manager->goal_enabled(2, "Offensive", "Conquer"), "later equal-priority category/type setting controls one goal entry");
    rig.queries->values["TriggerA"] = 1;
    rig.step(1, 1); // rotating index1 triggers A after B
    auto state = rig.manager->lifecycle();
    expect(state.players.front().activation_order == std::vector<std::size_t>{0, 2, 1}, "activation list differs from authored vector");
    expect(state.players.front().policy.equations.at("OFFENSIVE").value == "WeightA", "equal priority later activation wins");
    expect(rig.manager->goal_enabled(2, "Offensive", "Conquer") && !rig.manager->plan_enabled(2, "Offensive", "Conquer", "Attack"), "off-before-on and specific plan name switch");
    expect(!rig.manager->goal_enabled(2, "Defensive", "Auxiliary"), "WGA-108 type-off follows category-on inside one template");
    const auto earlier_policy = rig.services->calls.back().policy;
    rig.step(2, 2);
    rig.queries->values["TriggerC"] = 1; rig.queries->values["LeaveC"] = 1;
    rig.step(3, 3); // C triggers and leaves in this same final service.
    state = rig.manager->lifecycle();
    expect(state.players.front().activation_order == std::vector<std::size_t>{0, 2, 1}, "same-service trigger/untrigger removes once");
    expect(state.players.front().policy.equations.at("OFFENSIVE").value == "WeightA", "survivors replay in activation order");
    expect(rig.manager->goal_enabled(2, "Defensive", "Defence"), "departing matched switches reset disabled1 before default reapplication");
    rig.queries->values["LeaveA"] = 1;
    rig.step(4, 4);
    state = rig.manager->lifecycle();
    expect(state.players.front().policy.equations.at("OFFENSIVE").value == "WeightB", "reversal restores survivor equation");
    expect(state.players.front().policy.allowances.at("OFFENSIVE").value == *ai::parse_real("0.5") && state.players.front().policy.allowances.at("OFFENSIVE").priority == 4, "allowance value AND priority survive untrigger");
    expect(earlier_policy->equations.at("OFFENSIVE").value == "WeightA", "template input remains an immutable snapshot");
}
// WGA-496: the players initialize one after another inside their own first service. A template whose trigger only holds because
// the asked AI had no perception value yet starts active, and once the real value arrives it leaves and clears the equations.
void pending_ai_start() {
    struct Asking final : Services {
        std::weak_ptr<a::Manager> manager;
        std::vector<std::pair<a::gc::PlayerId, std::size_t>> seen; // while each player initializes: itself, how many still wait
        std::size_t cleared{};
        core::Result<void> initialize(a::gc::PlayerId player) override {
            const auto owner = manager.lock();
            expect(owner->ai_pending(player), "a player still waits while its own AI initializes");
            expect(owner->ai_pending(4), "the last player waits through every earlier initialization");
            expect(player == 2 || !owner->ai_pending(2), "an earlier player answers once its own AI is initialized");
            expect(!owner->ai_pending(1) && owner->ai_pending(3) == (player == 2) && owner->ai_pending(5),
                "human profiles initialize in ID order before, between and after computer turns");
            seen.emplace_back(player, owner->ai_pending_count());
            return core::Result<void>::success();
        }
        core::Result<void> clear_equations(a::gc::PlayerId) override { ++cleared; return core::Result<void>::success(); }
    };
    // The trigger counts the last player's planets through an evaluator: 0 while that AI waits, the count (here: enough) after.
    struct Counting final : a::Queries {
        std::weak_ptr<a::Manager> manager;
        a::WorldInput world;
        std::shared_ptr<const a::WorldInput> copy_world() const override { return std::make_shared<const a::WorldInput>(world); }
        core::Result<a::Number> equation(std::string_view name, const a::QueryContext&) const override {
            const bool waiting = manager.lock()->ai_pending(4);
            return core::Result<a::Number>::success(a::Number((name == "TriggerA" && waiting) || (name == "LeaveA" && !waiting) ? 1 : 0));
        }
        std::optional<a::gc::PlanetId> containing_planet(sim::EntityId) const override { return {}; }
    };
    auto setup = fixture(); auto last = setup.players.front(); last.player = 4; setup.players.push_back(last);
    const auto services = std::make_shared<Asking>(); const auto queries = std::make_shared<Counting>();
    a::Capabilities capabilities{queries, {}, {}, services, {}, {}, {}};
    capabilities.human_profiles = {1, 3, 5};
    const auto manager = must(a::Manager::create(setup, capabilities));
    services->manager = manager; queries->manager = manager;
    auto scripts = scheduler();
    expect(manager->ai_pending(2) && manager->ai_pending(4) && !manager->ai_pending(9) && manager->ai_pending_count() == 5,
        "every AI waits before its first service; a player without one never does");
    must(manager->service({0, 0}, {}, scripts));
    expect(services->seen == std::vector<std::pair<a::gc::PlayerId, std::size_t>>{{2, 4}, {4, 2}}, "the players initialize one after another");
    expect(!manager->ai_pending(2) && !manager->ai_pending(4) && manager->ai_pending_count() == 0, "no AI waits after its first service");
    for (std::uint64_t frame = 1; frame <= 8; ++frame) { queries->world.clocks = {frame, frame}; must(manager->service({frame, frame}, {}, scripts)); }
    const auto state = manager->lifecycle();
    expect(services->cleared == 2 && state.players.front().activation_order == std::vector<std::size_t>{0}
        && state.players.back().activation_order == std::vector<std::size_t>{0},
        "each start-up template leaves when the count arrives and clears its player's equations once");
    // A restored game that already started has nothing waiting; a retired provider never answers later, so it does not wait.
    auto restored = must(a::Manager::create(setup, capabilities));
    must(restored->restore_lifecycle(state));
    expect(!restored->ai_pending(5) && restored->ai_pending_count() == 0, "a restored started game has no waiting AI");
    Rig retired(setup); must(retired.manager->retire_provider(4, a::NativeProviderFault::result));
    expect(!retired.manager->ai_pending(4) && retired.manager->ai_pending(2) && retired.manager->ai_pending_count() == 1, "a retired provider does not wait");
}
void restore() {
    Rig original; original.step(0, 0); original.step(1, 1);
    const auto boundary = original.manager->lifecycle();
    const auto hash = must(original.manager->lifecycle_hash());
    Rig restored; must(restored.manager->restore_lifecycle(boundary));
    expect(must(restored.manager->lifecycle_hash()) == hash, "native lifecycle state/hash at same boundary");
    original.step(4, 4); restored.step(4, 4);
    expect(must(original.manager->lifecycle_hash()) == must(restored.manager->lifecycle_hash()) && restored.services->initialization.empty(), "first resumed consumer retains deadlines without reinitialization");
    auto bad = boundary; bad.players.front().activation_order.push_back(0);
    const auto before = restored.manager->lifecycle();
    expect(!restored.manager->restore_lifecycle(bad) && restored.manager->lifecycle() == before, "corrupt template reference rejected atomically");
    bad = boundary; bad.players.front().initialized = false;
    expect(!restored.manager->restore_lifecycle(bad) && restored.manager->lifecycle() == before, "serviced state cannot request fresh initialization on restore");
}
void category_width() {
    auto setup = fixture();
    setup.xml["data/xml/enum/aigoalcategorytype.xml"] = "<AIGoalCategoryType><Offensive>0</Offensive><Defensive>1</Defensive><MajorItem>9</MajorItem></AIGoalCategoryType>";
    setup.xml["data/xml/enum/gameobjectcategorytype.xml"] = "<GameObjectCategoryType><All>0xFFFFFFFFFFFFFFFF</All><Upper>0x100000000</Upper><Fighter>1</Fighter></GameObjectCategoryType>";
    auto& equations = setup.xml.at("data/xml/ai/perceptualequations/fixture.xml");
    equations.insert(equations.find("</PerceptualEquations>"), "<AllMask>GameObjectCategoryType[All]</AllMask><UpperMask>GameObjectCategoryType[Upper | Fighter]</UpperMask><MajorBudget>AIGoalCategoryType[MajorItem]</MajorBudget>");
    const auto data = must(a::load_data(setup));
    const auto* all = data.equations.find("AllMask");
    const auto* upper = data.equations.find("UpperMask");
    const auto* major = data.equations.find("MajorBudget");
    expect(all && all->program.size() == 1 && all->program.front().value == a::Number(-1), "stock-width All mask preserves signed converter semantics");
    expect(upper && upper->program.size() == 1 && upper->program.front().value == a::Number(4294967297LL), "category OR retains bits above uint32 width");
    expect(major && major->program.size() == 1 && major->program.front().value == a::Number(9), "registered goal category converter uses the parsed category id");
}
void reversal_funding() {
    for (const bool departing : {false, true}) {
        auto queries = std::make_shared<Queries>();
        auto services = std::make_shared<FundingServices>();
        auto manager = must(a::Manager::create(fixture(), {queries, {}, {}, services, {}, {}, {}}));
        auto scripts = scheduler();
        const auto step = [&](std::uint64_t tick) { queries->world.clocks = {tick, tick}; must(manager->service({tick, tick}, {}, scripts)); };
        step(0); step(1); step(2);
        ai::funding::GoalRequest goal;
        goal.id = 7; goal.category = 0; goal.cost = must(ai::funding::Amount::from_integer(100));
        must(services->funding.reserve(2, goal));
        const auto before = services->funding.ledger(2);
        const auto policy = manager->lifecycle().players.front().policy;
        expect(!before->equations_changed, "funding starts with unchanged equations");
        queries->values["TriggerC"] = 1; queries->values["LeaveC"] = departing ? 1 : 0;
        step(3);
        expect(services->clears.size() == (departing ? 1U : 0U), "WGA-103 one clear on departure; trigger-only never clears");
        if (!departing) { expect(!services->funding.ledger(2)->equations_changed && services->funding_writes == 0 && services->policy_writes.back() == a::PolicyWrite::ordinary, "switch-only activation leaves funding marker alone"); continue; }
        const auto after = services->funding.ledger(2);
        expect(manager->lifecycle().players.front().policy == policy && after->equations_changed, "identical survivor policy still marks the real funding consumer changed");
        expect(services->policy_writes.back() == a::PolicyWrite::reversal, "header-faithful consumer receives explicit reversal without hidden clear state");
        expect(after->goals == before->goals && after->dead_goals == before->dead_goals, "reversal retains live/dead goal reservations");
        for (const auto& [id, category] : before->categories) {
            const auto& cleared = services->clears.front().categories.at(id);
            expect(!cleared.evaluated_weight && cleared.equation_priority == 1, "real clear removes every evaluator and resets its priority");
            const auto& replayed = after->categories.at(id);
            expect(replayed.evaluated_weight == category.evaluated_weight && replayed.cash == category.cash && replayed.available_cash == category.available_cash &&
                replayed.allowance == category.allowance && replayed.allowance_priority == category.allowance_priority, "replay retains funds/allowances and reinstalls evaluator");
        }
    }
}
void equal_funding_write() {
    auto setup = fixture();
    auto& player = setup.xml.at("data/xml/ai/players/fixture.xml");
    const auto vector = player.find("Default A B C"); player.replace(vector, 13, "Default Equal");
    auto& templates = setup.xml.at("data/xml/ai/templates/fixture.xml");
    templates.insert(templates.find("</AITemplates>"), "<Equal><Priority>1</Priority><Trigger>TriggerA</Trigger><Budget><Offensive>One</Offensive></Budget></Equal>");
    auto queries = std::make_shared<Queries>(); auto services = std::make_shared<FundingServices>();
    auto manager = must(a::Manager::create(std::move(setup), {queries, {}, {}, services, {}, {}, {}}));
    auto scripts = scheduler();
    queries->world.clocks = {0, 0}; must(manager->service({0, 0}, {}, scripts));
    const auto before = manager->lifecycle().players.front().policy;
    queries->values["TriggerA"] = 1; queries->world.clocks = {1, 1}; must(manager->service({1, 1}, {}, scripts));
    expect(manager->lifecycle().players.front().policy == before && services->funding_writes == 1 && services->clears.empty() &&
        services->funding.ledger(2)->equations_changed, "WGA-68 identical authored setter is delivered without reversal");
}

void worker_equality() {
    std::string reference;
    std::vector<a::ServiceTrace> trace;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        Rig rig;
        for (std::uint64_t tick = 0; tick < 8; ++tick) {
            rig.step(tick, tick);
            auth::ServiceOptions options; options.host_paced = [](std::uint64_t) { return true; };
            must(rig.scripts.service(executor, options));
        }
        const auto digest = must(rig.manager->lifecycle_hash()) + must(rig.scripts.state_hash());
        if (reference.empty()) { reference = digest; trace = rig.manager->trace(); }
        else expect(digest == reference && rig.manager->trace() == trace, "1/2/4/8 lifecycle/scheduler state and ordered service traces");
    }
}

void contributor_state() {
    static_assert(std::is_base_of_v<a::StateContributor, a::Manager>);
    Rig original; original.queries->values["TriggerA"] = 1;
    original.step(0, 0); original.step(1, 1);
    const auto saved = must(original.manager->capture());
    const auto hash = must(original.manager->state_hash());
    const auto wire = must(a::encode_native_state(saved));
    expect(hash == must(a::native_state_hash(saved)), "manager hash uses shared canonical native envelope");
    Rig resumed; resumed.queries->values = original.queries->values;
    must(resumed.manager->restore(must(a::decode_native_state(wire))));
    expect(must(resumed.manager->state_hash()) == hash, "real contributor captures/restores the same boundary");
    original.step(4, 4); resumed.step(4, 4);
    expect(original.manager->lifecycle() == resumed.manager->lifecycle() && resumed.services->initialization.empty(), "contributor first resumed consumer preserves activation order, policy and deadlines");
    expect(must(a::encode_native_state(saved)) == wire, "held native snapshot owns unchanged bytes across later services");
    auto raw = resumed.manager->lifecycle();
    raw.players.front().policy.allowances.at("OFFENSIVE").value = a::Number::from_repr(0x8000000000000000ULL);
    must(resumed.manager->restore_lifecycle(raw));
    const auto exact = must(resumed.manager->capture());
    Rig exact_copy; must(exact_copy.manager->restore(exact));
    expect(exact_copy.manager->lifecycle().players.front().policy.allowances.at("OFFENSIVE").value.repr == 0x8000000000000000ULL, "native state preserves raw Number signed zero");
    const auto before = resumed.manager->lifecycle();
    const auto reject = [&](a::NativeState bad, std::string_view why) {
        expect(!resumed.manager->restore(bad) && resumed.manager->lifecycle() == before, why);
    };
    auto bad = saved; bad.version = a::native_state_version + 1; reject(bad, "unsupported native schema rejected atomically");
    bad = saved; bad.components.clear(); reject(bad, "missing owned component rejected atomically");
    bad = saved; bad.components.at(std::string(a::lifecycle_component)).pop_back(); reject(bad, "truncated component rejected atomically");
    bad = saved; bad.components.at(std::string(a::lifecycle_component)).push_back(0); reject(bad, "trailing component bytes rejected atomically");
    bad = saved;
    auto& flags = bad.components.at(std::string(a::lifecycle_component));
    const std::string lifecycle_domain = "eawr-galactic-ai-lifecycle-v2";
    const auto frame = std::search(flags.begin(), flags.end(), lifecycle_domain.begin(), lifecycle_domain.end());
    expect(frame != flags.end(), "lifecycle domain exists in native fixture");
    if (frame != flags.end()) {
        const auto processing = static_cast<std::size_t>(frame - flags.begin()) + lifecycle_domain.size() + 32;
        flags[processing] = 2;
        reject(bad, "noncanonical flag rejected atomically");
    }
    bad = saved;
    auto& bytes = bad.components.at(std::string(a::lifecycle_component));
    const std::string category = "OFFENSIVE";
    const auto location = std::search(bytes.begin(), bytes.end(), category.begin(), category.end());
    expect(location != bytes.end(), "funding row exists in native fixture");
    if (location != bytes.end()) {
        const auto offset = static_cast<std::size_t>(location - bytes.begin()) + category.size();
        for (std::size_t n = 0; n < 8; ++n) bytes[offset + n] = n == 7 ? 0x7f : 0xff;
        reject(bad, "out-of-range priority rejected atomically");
    }
    auto changed = fixture();
    auto& player = changed.xml.at("data/xml/ai/players/fixture.xml");
    const auto vector = player.find("Default A B C"); player.replace(vector, 13, "Default B A C");
    auto mismatch = must(a::Manager::create(std::move(changed), {std::make_shared<Queries>(), {}, {}, std::make_shared<Services>(), {}, {}, {}}));
    const auto fresh = mismatch->lifecycle();
    expect(!mismatch->restore(saved) && mismatch->lifecycle() == fresh, "same-size changed template vector cannot alias saved indices");
    auto aggregate = saved; aggregate.components["other-owner"] = {1};
    Rig joined; must(joined.manager->restore(aggregate));
    expect(must(joined.manager->state_hash()) == hash, "contributor accepts independently owned aggregate components");
    Rig failed;
    expect(!failed.manager->service({1, 1}, {}, failed.scripts) && !failed.manager->capture() && !failed.manager->state_hash(),
        "failed incomplete service cannot become a checkpoint boundary");
    must(failed.manager->restore(saved));
    expect(must(failed.manager->state_hash()) == hash, "explicit restore recovers only a validated completed state");
}

// This is a fast-forward of observer traffic through the actual append owners,
// not a million-tick retail campaign. Native learning remains authored state.
void bounded_diagnostics(std::size_t workers) {
    constexpr std::uint64_t ticks = 1000000;
    constexpr auto capacity = script::foc::ai_diagnostic_capacity;
    struct WindowServices final : Services {
        std::uint64_t count{};
        core::Result<void> run(const a::ServiceInput& input, auth::ScriptScheduler& scripts) override {
            ++count;
            calls.clear(); // the test observer must not itself grow with time
            return Services::run(input, scripts);
        }
    };
    const auto rig = [] {
        auto result = std::make_unique<Rig>();
        result->services = std::make_shared<WindowServices>();
        result->manager = must(a::Manager::create(fixture(), {result->queries, {}, {}, result->services, {}, {}, {}}));
        return result;
    };
    auto live = rig(), reference = rig();
    platform::ThreadWorkerAdapter executor(workers);
    const auto host = [&] {
        auto result = std::make_shared<script::foc::detail::Host>();
        auto world = std::make_shared<ai::GalacticWorld>(ai::GalacticPerceptionSetup{});
        const auto snapshot = std::make_shared<a::gc::GalacticSnapshot>(0, a::gc::GalacticClock{},
            std::vector<a::gc::GalacticPlayer>{}, std::vector<a::gc::Planet>{}, std::vector<a::gc::Route>{},
            std::vector<a::gc::Fleet>{}, std::vector<a::gc::GalacticEvent>{}, std::nullopt, std::nullopt, nullptr);
        must(world->bind(snapshot, {}, executor, 0, 1000));
        result->ai_world = world;
        result->view = world->view();
        result->setup.journal = std::make_shared<script::foc::AiJournal>();
        return result;
    };
    auto live_host = host(), reference_host = host();
    auto engine = std::make_shared<ai::Engine>(live_host, ai::AiData{}, std::vector<ai::PlanDef>{});
    auto reference_engine = std::make_shared<ai::Engine>(reference_host, ai::AiData{}, std::vector<ai::PlanDef>{});
    const std::string identity(64, '0');
    ai::GoalStateContributor native(engine, identity), reference_native(reference_engine, identity);
    std::array<std::size_t, 6> plateau{};
    const auto storage = [&] {
        const auto& journal = *live_host->setup.journal;
        return std::array<std::size_t, 6>{live->manager->trace().capacity(), engine->records().capacity(),
            engine->costs().capacity(), journal.plans.capacity(), journal.costs.capacity(), journal.services.capacity()};
    };
    for (std::uint64_t tick = 1; tick <= ticks; ++tick) {
        for (auto* current : {live.get(), reference.get()}) {
            // Exercise template activation/reversal decisions while logs wrap.
            current->queries->values["TriggerA"] = a::Number((tick / 64) % 2);
            current->queries->values["LeaveA"] = a::Number(1 - (tick / 64) % 2);
            current->step(tick, tick);
        }
        expect(live->services->calls.back().service == reference->services->calls.back().service
            && *live->services->calls.back().policy == *reference->services->calls.back().policy,
            "diagnostic retention leaves the service decision/policy unchanged");
        expect(ai::EngineContractAccess::choice(*engine) == ai::EngineContractAccess::choice(*reference_engine),
            "diagnostic retention leaves the next synchronized choice unchanged");
        for (const auto& current : {engine, reference_engine}) {
            ai::EngineContractAccess::observe(*current, tick);
            auth::ServiceReport report; report.tick = tick;
            must(current->after_service(report));
            expect(report.commands.empty(), "diagnostics do not introduce commands");
        }
        for (const auto& current : {live_host, reference_host})
            current->setup.journal->append_service({tick, 2, true, true, true});
        const auto& journal = *live_host->setup.journal;
        expect(engine->records().size() + engine->records_dropped() == tick
            && engine->costs().size() + engine->costs_dropped() == tick
            && journal.plans.size() + journal.plans_dropped == tick
            && journal.costs.size() + journal.costs_dropped == tick
            && journal.services.size() + journal.services_dropped == tick,
            "every retained or dropped diagnostic is accounted for");
        expect(engine->costs().back().tick == tick && journal.costs.back().tick == tick
            && journal.plans.back().tick == tick && journal.services.back().frame == tick,
            "the newest diagnostic remains available after compaction");
        if (tick == 2 * capacity) plateau = storage();
        if (tick >= 2 * capacity) expect(storage() == plateau, "all six vector allocations stay flat after warm-up");
        if (tick % 1024 == 0 || tick == ticks) {
            std::array<std::string, 2> lifecycle_hashes, native_hashes;
            must(executor.execute_phase("bounded-ai-diagnostic-checkpoint", 2, [&](std::size_t index) {
                lifecycle_hashes[index] = must((index == 0 ? live : reference)->manager->state_hash());
                native_hashes[index] = must((index == 0 ? native : reference_native).state_hash());
            }));
            expect(lifecycle_hashes[0] == lifecycle_hashes[1] && native_hashes[0] == native_hashes[1],
                "different retained diagnostic histories leave canonical hashes unchanged");
            expect(must(native.capture()).components == must(reference_native.capture()).components,
                "diagnostics and dropped counters remain outside saved native bytes");
            const auto& trace = live->manager->trace();
            expect(trace.size() <= capacity && trace.size() + live->manager->trace_dropped()
                == static_cast<WindowServices&>(*live->services).count, "trace retention/drop accounting");
            expect(std::is_sorted(trace.begin(), trace.end(), [](const auto& left, const auto& right) {
                return left.clocks.synchronization < right.clocks.synchronization;
            }), "compaction preserves chronological service order");
            // Independent reference: discard observations, retain all native state.
            must(reference->manager->restore_lifecycle(reference->manager->lifecycle()));
            ai::EngineContractAccess::clear_diagnostics(*reference_engine);
            reference_host->setup.journal->plans.clear(); reference_host->setup.journal->costs.clear();
            reference_host->setup.journal->services.clear();
        }
    }
    expect(reference->manager->trace_dropped() == 0 && reference_engine->records_dropped() == 0
        && reference_engine->costs_dropped() == 0, "the drained reference never overflows");
    expect(std::all_of(plateau.begin(), plateau.end(), [](auto value) { return value >= capacity; }),
        "the million-tick test actually saturates every diagnostic container");
    for (const auto size : storage()) expect(size <= 2 * capacity, "bounded diagnostic storage envelope");
    const auto checkpoint = must(native.capture());
    auto restored = std::make_shared<ai::Engine>(host(), ai::AiData{}, std::vector<ai::PlanDef>{});
    ai::GoalStateContributor restored_native(restored, identity);
    must(restored_native.restore(checkpoint));
    expect(must(restored_native.state_hash()) == must(native.state_hash())
        && ai::EngineContractAccess::choice(*restored) == ai::EngineContractAccess::choice(*engine),
        "fresh-owner restore continues the same native hash and synchronized choices");
    std::cout << "bounded diagnostics: " << ticks << " ticks, " << workers
        << " workers, six flat storage capacities, unchanged native/lifecycle hashes\n";
}

std::optional<std::string> game_root() {
    return eawr::testing::game_root(eawr::testing::EmptyEnvironment::present);
}
void installed_loading() {
    const auto root = game_root();
    if (!root || root->empty()) throw std::runtime_error("installed galactic AI loading requires EAWR_EAW_GAME_ROOT; unavailable data is not success");
    std::vector<vfs::MountSpec> mounts;
    for (const auto& [layer, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}}) mounts.push_back(must(vfs::resolve_manifest_mount(layer, std::filesystem::path(*root) / folder / "Data")).mount);
    auto files = must(vfs::Vfs::mount(mounts));
    const auto read = [&](std::string_view path) {
        const auto bytes = must(files.open(path));
        return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    };
    a::LifecycleSetup setup;
    for (const auto& path : a::required_xml()) setup.xml[path] = read(path);
    // Compare the previous successful stock closure (players and equations discovered) with all AI directories.
    for (const auto folder : {"players", "perceptualequations"})
        for (const auto& asset : must(files.enumerate(std::string("data/xml/ai/") + folder, ".xml")))
            if (!setup.xml.contains(asset.canonical_path)) setup.xml.emplace(asset.canonical_path, read(asset.canonical_path));
    const auto initial_skipped = a::include_mounted_ai_files(setup);
    const auto initial_data = must(a::load_data(setup));
    const auto initial_count = setup.xml_paths.size();
    for (const auto folder : {"goalfunctions", "goals", "templates"})
        for (const auto& asset : must(files.enumerate(std::string("data/xml/ai/") + folder, ".xml")))
            if (!setup.xml.contains(asset.canonical_path)) setup.xml.emplace(asset.canonical_path, read(asset.canonical_path));
    const auto additional_count = setup.xml.size() - initial_count;
    const auto skipped = a::include_mounted_ai_files(setup);
    expect(setup.xml_paths.size() + skipped.size() == initial_count + additional_count,
        "installed AI directory files are all either accepted or diagnosed");
    std::cout << "mounted stock AI files: additional=" << additional_count << " skipped=" << skipped.size() << '\n';
    for (std::size_t i = initial_count; i < setup.xml_paths.size(); ++i) std::cout << "AI file added: " << setup.xml_paths[i] << '\n';
    for (const auto& line : initial_skipped) std::cout << "AI equation file skipped: " << line << '\n';
    for (const auto& line : skipped) std::cout << "AI file skipped: " << line << '\n';
    const auto data = must(a::load_data(setup));
    for (const auto& [name, entry] : data.templates) { static_cast<void>(entry); if (!initial_data.templates.contains(name)) std::cout << "AI template added: " << name << '\n'; }
    for (const auto& [name, entry] : data.goals) { static_cast<void>(entry); if (!initial_data.goals.contains(name)) std::cout << "AI goal added: " << name << '\n'; }
    for (const auto& [name, entry] : data.function_sets) { static_cast<void>(entry); if (!initial_data.function_sets.contains(name)) std::cout << "AI function set added: " << name << '\n'; }
    expect(data.players.at("BASICEMPIRE").galactic_templates.front() == "BASIC_EMPIRE_DEFAULT", "stock selected Empire template");
    expect(data.players.at("BASICEMPIRENOGALACTICAI").galactic_templates == std::vector<std::string>{"NONE_TEMPLATE"} && !data.players.at("BASICEMPIRENOGALACTICAI").freestore.contains("GALACTIC"), "stock restricted Empire has no ordinary freestore");
    expect(data.players.at("BASICREBELNOGALACTICAI").galactic_templates == std::vector<std::string>{"NONE_TEMPLATE"}, "stock restricted Rebel templates");
    expect(data.players.at("AI_PLAYER_UNDERWORLDSTORYOPPONENT").galactic_templates == std::vector<std::string>{"REMOVE_CORRUPTION_ONLY_TEMPLATE"}, "stock story opponent retains its distinct template");
    expect(data.templates.at("BASIC_EMPIRE_DEFAULT").tactical_allowances.empty(), "commented ordinary allowances are absent");
    expect(data.difficulties.at("NORMAL_DEFAULT").galactic_build_time_multiplier == *ai::parse_real("0.8") && data.difficulties.at("EASY_DEFAULT").galactic_contrast_multiplier == *ai::parse_real("0.67"), "authored galactic difficulty distinct from tactical");
    bool effective_magic{};
    for (const auto& function : data.function_sets.at("BASICDEFENSIVEGALACTICSET")) if (function.goal == "GENERATE_MAGIC_SPACE_DEFENSE") effective_magic = function.function == "Needs_Magic_Space_Defense";
    expect(effective_magic, "stock later Function overrides initial Zero");

    // Supporting loading proof: actual stock chunk/Base_Definitions through the
    // production FoC bindings. This does not claim live freestore action coverage.
    auth::ModuleManifest manifest;
    for (const auto path : {"Data/Scripts/FreeStore/GalacticFreeStore.lua", "Data/Scripts/FreeStore/GalacticHeroFreeStore.lua", "Data/Scripts/Library/PGCommands.lua", "Data/Scripts/Library/PGBaseDefinitions.lua", "Data/Scripts/Library/PGBase.lua", "Data/Scripts/Library/PGDebug.lua", "Data/Scripts/Library/PGAICommands.lua"}) must(manifest.add(path, must(eawr::script::read_script(files, path))));
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auth::SessionConfig config; config.galactic_clock = true; config.tick_duration = {1, 30}; config.script_directories = {"Data/Scripts/Library/", "Data/Scripts/FreeStore/"};
        auto scripts = must(auth::ScriptScheduler::create(config, manifest));
        auto host = std::make_shared<script::foc::detail::Host>();
        host->view = std::make_shared<const script::foc::detail::WorldView>();
        std::vector<core::Diagnostic> errors;
        script::foc::tactical_ai_detail::register_globals(scripts, host, errors);
        script::foc::tactical_ai_detail::register_methods(scripts, host, errors);
        if (!errors.empty()) throw std::runtime_error(errors.front().message);
        must(scripts.create_instance(1002, "Data/Scripts/FreeStore/GalacticFreeStore.lua"));
        auth::ScriptEvent definitions;
        definitions.key = {1, script::foc::producer_foc_engine, 1002, 0}; definitions.target = 1002;
        definitions.kind = auth::ScriptEvent::Kind::call; definitions.name = "Base_Definitions";
        must(scripts.submit_event(definitions));
        platform::ThreadWorkerAdapter executor(workers);
        auth::ServiceOptions options; options.host_paced = [](std::uint64_t) { return true; };
        const auto report = must(scripts.service(executor, options));
        expect(report.diagnostics.empty(), "stock Base_Definitions has no missing API faults");
        const auto rate = must(scripts.read_global(1002, "ServiceRate"));
        const auto unit_rate = must(scripts.read_global(1002, "UnitServiceRate"));
        const auto misspelled = must(scripts.read_global(1002, "UnitServciceRate"));
        expect(rate && std::get<a::Number>(rate->data) == a::Number(8) && unit_rate && std::holds_alternative<std::monostate>(unit_rate->data) && misspelled && std::get<a::Number>(misspelled->data) == a::Number(8), "actual stock main rate and absent numeric unit callback rate");
        const auto digest = must(scripts.state_hash());
        if (reference.empty()) reference = digest; else expect(reference == digest, "1/2/4/8 stock definition graph equality");
    }
}
} // namespace

// #6917 (the control-switch story reward): one player's AI type is replaced by a fresh instance between windows.
void player_type_replacement() {
    auto setup = fixture();
    setup.xml.emplace("data/xml/ai/players/other.xml", R"(<AIPlayerType><Name>Other</Name><Templates><Galactic>Default</Galactic></Templates><Difficulty_Adjustments><Normal>Normal</Normal></Difficulty_Adjustments></AIPlayerType>)");
    setup.xml_paths.push_back("data/xml/ai/players/other.xml");
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        Rig owner(setup); owner.step(0, 0);
        expect(owner.manager->player_type(2) == "ORDINARY" && owner.manager->player_type(99).empty(), "the manager names each player's current AI type");
        expect(owner.manager->knows_player_type("other") && owner.manager->knows_player_type("ORDINARY") && !owner.manager->knows_player_type("Missing"),
            "a type is known in any case, an undefined one is not");
        const auto before = owner.manager->lifecycle();
        expect(!owner.manager->replace_player_type(2, "Missing") && !owner.manager->replace_player_type(99, "Other") && owner.manager->lifecycle() == before,
            "an unknown type or player refuses and changes nothing");
        {
            auto phase = must(owner.manager->begin_phase());
            expect(!owner.manager->replace_player_type(2, "Other"), "a replacement is forbidden inside a speculative phase");
            must(phase->commit());
        }
        expect(before.players.front().initialized, "the first service initialized the old instance");
        must(owner.manager->replace_player_type(2, "Other"));
        const auto replaced = owner.manager->lifecycle().players.front();
        expect(owner.manager->player_type(2) == "OTHER" && !replaced.initialized && replaced.selected.difficulty == before.players.front().selected.difficulty
            && replaced.selected.enemy == before.players.front().selected.enemy && replaced.selected.human == before.players.front().selected.human
            && std::all_of(replaced.deadlines.begin(), replaced.deadlines.end(), [](const auto deadline) { return deadline == 0; })
            && replaced.activation_order.empty() && replaced.active_templates.size() == 1 && replaced.template_cursor == 0,
            "the replacement is a fresh uninitialized instance of the new type at the same level");
        const auto fresh = owner.manager->lifecycle();
        must(owner.manager->replace_player_type(2, "OTHER"));
        expect(owner.manager->lifecycle() == fresh, "naming the current type again leaves a fresh row as it is");
        // A copy restored from the saved state continues exactly like the live manager.
        const auto saved = must(owner.manager->capture());
        Rig loaded(setup); must(loaded.manager->restore(must(a::decode_native_state(must(a::encode_native_state(saved))))));
        expect(loaded.manager->player_type(2) == "OTHER" && loaded.manager->lifecycle() == owner.manager->lifecycle()
            && must(loaded.manager->state_hash()) == must(owner.manager->state_hash()), "the replaced type is part of the saved lifecycle");
        owner.services->initialization.clear(); loaded.services->initialization.clear();
        for (std::uint64_t tick = 1; tick <= 6; ++tick) {
            owner.step(tick, tick); loaded.step(tick, tick);
            expect(owner.manager->lifecycle() == loaded.manager->lifecycle(), "a restored replacement serves the same deadlines as the live one");
        }
        expect(owner.services->initialization == std::vector<std::string>{"policy", "ledger"} && loaded.services->initialization == owner.services->initialization
            && owner.manager->lifecycle().players.front().initialized, "the next service initializes the new instance once");
        must(owner.scripts.service(executor)); must(loaded.scripts.service(executor));
        const auto digest = must(owner.manager->state_hash()) + must(owner.scripts.state_hash());
        if (reference.empty()) reference = digest; else expect(digest == reference, "a type replacement equals on 1/2/4/8 workers");
    }
}
int main(int argc, char** argv) {
    try { if (argc > 1 && std::string_view(argv[1]) == "--bounded") bounded_diagnostics(argc > 2 ? static_cast<std::size_t>(std::stoul(argv[2])) : 1); else if (argc > 1 && std::string_view(argv[1]) == "--state") contributor_state(); else if (argc > 1) installed_loading(); else { mounted_equation_files(); mounted_space_equation_and_unresolved_entries(); mounted_properties_equation(); partial_files_keep_their_good_records(); mounted_template_files(); rejected_template(); sparse_difficulty_levels(); mounted_validation_work(); category_width(); cadence(); virtual_window(); phase_rollback(); native_retirement_state(); startup_window_state(); stood_down_state(); configured_cadence(); templates(); template_failure_consumers(); pending_ai_start(); restore(); reversal_funding(); equal_funding_write(); worker_equality(); player_type_replacement(); } }
    catch (const std::exception& error) { ++failures; std::cerr << error.what() << '\n'; }
    return failures ? 1 : 0;
}
