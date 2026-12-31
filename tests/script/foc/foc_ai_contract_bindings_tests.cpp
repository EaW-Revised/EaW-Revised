#include "../../support/temp_dir.hpp"
#include "../../support/env.hpp"
#include "../../skirmish/land_test_support.hpp"
#include "foc_ai_contract_fixtures.hpp"
#include "tactical_ai_world.hpp"
#include "tactical_ai_internal.hpp"
#include "story_plot_bindings.hpp"
#include "eawr/script/script_text.hpp"
#include "eawr/platform/live_ai.hpp"
#include "eawr/platform/live_scripts.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/platform/story_request.hpp"
#include "galactic_ai_execution.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/skirmish/ai.hpp"
#include "eawr/sim/tactical/damage.hpp"
#include "layerz_fixture.hpp"
#include <set>
#include "eawr/sim/tactical/abilities.hpp"
#include "eawr/sim/tactical/admission.hpp"
#include "../../../src/sim/tactical/checkpoint_fields_internal.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <ios>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace foc_contract {

namespace skirmish = eawr::skirmish;


struct Fixed final : ai::LookupResolver {
    std::optional<Real> resolve(const ai::Lookup& lookup, const std::vector<ai::Binding>& bindings) override {
        std::string path;
        for (const std::string& token : lookup.tokens) path += (path.empty() ? "" : ".") + token;
        last_bindings = bindings;
        if (path == "VARIABLE_TARGET.HEALTH") return ai::real(1) / ai::real(2);
        if (path == "GAME.AGE") return ai::real(30);
        return std::nullopt;
    }
    std::vector<ai::Binding> last_bindings;
};


// EX-31: an object's own Move_To, Attack_Move, Guard_Target, Turn_To_Face or Teleport also stages new_orders for it.
bool is_new_orders(const auth::ScriptCommand& command) {
    return command.verb == ai::verb_ai && !command.arguments.empty()
        && std::holds_alternative<std::string>(command.arguments.front().data)
        && std::get<std::string>(command.arguments.front().data) == "new_orders";
}
// The unit a new_orders operation names (0 for a malformed one).
std::uint64_t new_orders_unit(const auth::ScriptCommand& command) {
    if (command.arguments.size() != 2) return 0;
    const auto* unit = std::get_if<auth::Handle>(&command.arguments[1].data);
    return unit != nullptr && unit->kind == foc::handle_game_object ? unit->id : 0;
}
// The staged commands without the new_orders operations; `units` receives the unit each of them names, in order.
std::vector<auth::ScriptCommand> without_new_orders(const std::vector<auth::ScriptCommand>& commands,
    std::vector<std::uint64_t>* units = nullptr) {
    std::vector<auth::ScriptCommand> kept;
    for (const auth::ScriptCommand& command : commands) {
        if (!is_new_orders(command)) kept.push_back(command);
        else if (units != nullptr) units->push_back(new_orders_unit(command));
    }
    return kept;
}

std::optional<Real> evaluate(std::string_view body) {
    const ai::ConverterFunction converters = [](std::string_view converter, std::string_view value) -> std::optional<Real> {
        if (converter == "GameObjectCategoryType" && ai::trimmed(value) == "Fighter | Bomber") return ai::real(3);
        return std::nullopt;
    };
    auto equation = ai::parse_equation("Test", body, converters);
    if (!equation) return std::nullopt;
    Fixed resolver;
    ai::AiRandom random;
    random.set_seed(7);
    return ai::run(equation.value(), resolver, random);
}


void equations() {
    {
        auto host = std::make_shared<foc::detail::Host>();
        host->setup.xml["data/xml/enum/aigoalcategorytype.xml"] =
            "<AIGoalCategoryType><Offensive>0</Offensive><Defensive>1</Defensive>"
            "<Information>2</Information><Infrastructure>3</Infrastructure>"
            "<MajorItem>11</MajorItem></AIGoalCategoryType>";
        const auto categories = foc::tactical_ai_detail::converters(host);
        for (const auto& [name, value] : std::map<std::string, int>{{"Offensive", 0}, {"Defensive", 1},
                {"Information", 2}, {"Infrastructure", 3}, {"MajorItem", 11}})
            expect(categories("AIGoalCategoryType", name) == std::optional<ai::Real>{ai::real(value)},
                "PE-01: goal categories use the authored enum ordinals");
        expect(!categories("AIGoalCategoryType", "Unknown"), "PE-01: an unknown goal category stays invalid");
        host->setup.xml["data/xml/enum/aigoalcategorytype.xml"] =
            "<EnumDefinition><Offensive>23</Offensive><ModCategory>37</ModCategory></EnumDefinition>";
        const auto mod = foc::tactical_ai_detail::converters(host);
        expect(mod("aigoalcategorytype", " offensive ") == std::optional<ai::Real>{ai::real(23)}
            && mod("AIGoalCategoryType", "ModCategory") == std::optional<ai::Real>{ai::real(37)},
            "PE-01: enum overrides and additional mod names are data driven");
        const auto parsed = ai::parse_equation("budget", "AIGoalCategoryType[Offensive]", mod);
        expect(static_cast<bool>(parsed), "PE-01: a goal-category budget equation compiles without a startup refusal");
    }
    expect(evaluate("1 + 2 * 3") == ai::real(7), "PE-03: * binds tighter than +");
    expect(evaluate("(1 + 2) * 3") == ai::real(9), "PE-03: parentheses");
    expect(evaluate("2 > 1") == ai::real(1) && evaluate("2 < 1") == ai::real(0), "PE-04: comparisons give 1 or 0");
    expect(evaluate("0 / 0") == ai::real(0), "PE-04: 0 / x is 0");
    expect(!evaluate("4 / 0").has_value(), "PE-04: a division by 0 fails the equation");
    expect(evaluate("clamp(5, 0, 3)") == ai::real(3), "PE-04: clamp");
    expect(!evaluate("clamp(1, 3, 0)").has_value(), "PE-04: clamp with high < low fails");
    expect(evaluate("Variable_Target.Health * 4") == ai::real(2), "PE-05: a token chain resolves through the host");
    expect(!evaluate("Variable_Target.Unknown").has_value(), "PE-05: an unknown token fails the equation");
    expect(evaluate("3 # 3") == ai::real(3), "PE-11: a # b draws in [a, b]");
    const auto drawn = evaluate("10 # 20");
    expect(drawn && !(*drawn < ai::real(10)) && !(ai::real(20) < *drawn), "PE-11: the draw stays in range");
    expect(evaluate("Game.Age {Parameter_Category = GameObjectCategoryType[Fighter | Bomber]}") == ai::real(30),
        "PE-01: converter constants bind as parameters");
}


void random_and_hash() {
    // PE-11: seed = seed * 0x41C64E6D + 0xBDF (mod 2^32); the draw is bits 10 to 24.
    ai::AiRandom random;
    random.set_seed(12345);
    std::uint32_t seed = 12345;
    bool same = true;
    for (int step = 0; step < 16; ++step) {
        seed = seed * 0x41C64E6DU + 0xBDFU;
        same = same && random.next() == ((seed >> 10) & 0x7FFFU);
    }
    expect(same, "PE-11: the AI random is the engine's linear congruential generator");
    expect(ai::crc32("123456789") == 0xCBF43926U, "PE-12: the target name hash is CRC-32");
    // PL-01: the plan draw walks the definitions in the order of the original's hash table of their name CRCs, built from
    // its name-keyed definition table, not in load order. Ten names outgrow both tables' first 8 buckets.
    const std::vector<std::string> plans{"DESTROYUNIT", "SWEEPAREA", "BOMBUNIT", "DISABLEUNIT", "ESCORT", "HIDETRANSPORTS",
        "SCOUT", "RETURNTOBASE", "TURBOATTACK", "ARTILLERY"};
    std::vector<std::string> walked;
    for (const auto index : ai::plan_walk_order(plans)) walked.push_back(plans.at(index));
    expect(walked == std::vector<std::string>{"DESTROYUNIT", "SCOUT", "DISABLEUNIT", "RETURNTOBASE", "HIDETRANSPORTS",
               "SWEEPAREA", "BOMBUNIT", "ESCORT", "TURBOATTACK", "ARTILLERY"},
        "PL-01: the plan draw walks the definitions in the original's table order");
    // A reduced fixture for the reported space pair. The ninth name grows both tables.
    // ROOT74 opens the CRC bucket that BOMBINGRUN joins after growth.
    const std::vector<std::string> space{"AREASWEEP", "BOMBINGRUN"};
    expect(ai::plan_walk_order(space) == std::vector<std::size_t>{0, 1}
        && ai::loaded_plan_walk({"ROOT74", "AREASWEEP", "BOMBINGRUN", "C", "D", "E", "F", "G", "H"}, space)
            == std::vector<std::size_t>{1, 0},
        "PL-01: the full registry puts BOMBINGRUN before AREASWEEP despite the space-only walk");
    // PL-01: a draw on a running total picks the entry that total ends; zero picks the first.
    const std::vector<ai::Real> totals{ai::real(1), ai::real(2), ai::real(3)};
    expect(ai::weighted_choice(totals, ai::Real{}) == 0 && ai::weighted_choice(totals, ai::real(1)) == 0
            && ai::weighted_choice(totals, ai::real(2)) == 1 && ai::weighted_choice(totals, ai::real(3)) == 2,
        "PL-01: a draw on a running total picks the entry that total ends");
}


void campaign_game_binding() {
    World world;
    auth::ModuleManifest manifest;
    expect(manifest.add("CAMPAIGN.LUA", "function Run() result = Is_Campaign_Game() "
        "compared = StringCompare('Rebel', 'REBEL') and not StringCompare('Rebel') end "
        "function NoParent() empty = Evaluate_In_Galactic_Context(); continued = true end").has_value(),
        "campaign mode: fixture loads");
    auth::SessionConfig config;
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
    if (!scripts) { expect(false, "campaign mode: scheduler starts"); return; }
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_globals(scripts.value(), world.host, errors);
    expect(errors.empty() && scripts.value().create_instance(1, "CAMPAIGN.LUA").has_value(),
        "campaign mode: production bindings register");
    eawr::platform::ThreadWorkerAdapter executor(1);
    for (const bool campaign : {false, true}) {
        world.host->setup.perception.campaign_game = campaign;
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, 1, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Run";
        expect(scripts.value().submit_event(std::move(event)).has_value(), "campaign mode: call queues");
        const auto report = scripts.value().service(executor);
        const auto result = scripts.value().read_global(1, "result");
        expect(report && report.value().diagnostics.empty() && result && result.value()
            && std::get_if<bool>(&result.value()->data) && std::get<bool>(result.value()->data) == campaign,
            "campaign mode: skirmish returns false and a campaign child returns true");
        const auto compared = scripts.value().read_global(1, "compared");
        expect(compared && compared.value() && std::get_if<bool>(&compared.value()->data) && std::get<bool>(compared.value()->data),
            "L-58: StringCompare is bound in the battle and AI hosts and ignores case");
    }
    world.host->setup.perception.campaign_game = false;
    world.host->in_object_turn = true;
    auth::ScriptEvent event;
    event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, 1, 0};
    event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "NoParent";
    expect(scripts.value().submit_event(std::move(event)).has_value(), "campaign mode: no-parent call queues");
    const auto report = scripts.value().service(executor);
    const auto continued = scripts.value().read_global(1, "continued");
    const auto empty = scripts.value().read_global(1, "empty");
    expect(report && report.value().diagnostics.size() == 1
        && report.value().diagnostics.front().code == auth::codes::script_warning
        && continued && continued.value() && std::get_if<bool>(&continued.value()->data)
        && std::get<bool>(continued.value()->data) && empty && empty.value()
        && std::holds_alternative<std::monostate>(empty.value()->data),
        "campaign mode: no parent warns before argument checks, returns nil and continues in an object turn");
    // L-51: the galactic registration answers true without a battle's campaign flag.
    World galactic;
    auth::ModuleManifest galactic_manifest;
    expect(galactic_manifest.add("GALACTIC.LUA", "function Run() result = Is_Campaign_Game() end").has_value(),
        "campaign mode: galactic fixture loads");
    auto galactic_scripts = auth::ScriptScheduler::create(auth::SessionConfig{}, std::move(galactic_manifest));
    if (!galactic_scripts) { expect(false, "campaign mode: galactic scheduler starts"); return; }
    std::vector<eawr::core::Diagnostic> galactic_errors;
    galactic.host->setup.perception.campaign_game = false;
    foc::tactical_ai_detail::register_globals(galactic_scripts.value(), galactic.host, galactic_errors, true, false);
    expect(galactic_errors.empty() && galactic_scripts.value().create_instance(1, "GALACTIC.LUA").has_value(),
        "campaign mode: galactic bindings register");
    auth::ScriptEvent galactic_event;
    galactic_event.key = {galactic_scripts.value().completed_tick() + 1, auth::first_simulation_producer, 1, 0};
    galactic_event.target = 1; galactic_event.kind = auth::ScriptEvent::Kind::call; galactic_event.name = "Run";
    expect(galactic_scripts.value().submit_event(std::move(galactic_event)).has_value(), "campaign mode: galactic call queues");
    const auto galactic_report = galactic_scripts.value().service(executor);
    const auto galactic_result = galactic_scripts.value().read_global(1, "result");
    expect(galactic_report && galactic_report.value().diagnostics.empty() && galactic_result && galactic_result.value()
        && std::get_if<bool>(&galactic_result.value()->data) && std::get<bool>(galactic_result.value()->data),
        "campaign mode: the galactic mode returns true");
}

// L-51 (legacy #4435): the galactic AI and a battle load the same library module, and Get_Game_Mode answers the mode of
// the host that runs it: Galactic for the campaign's AI, Space or Land for the battle, also in a loaded script.
void game_mode_binding() {
    struct Case { bool galactic; tactical::BattleDomain domain; std::string_view expected; };
    for (const auto& row : {Case{true, tactical::BattleDomain::space, "Galactic"}, Case{false, tactical::BattleDomain::space, "Space"},
             Case{false, tactical::BattleDomain::land, "Land"}}) {
        std::string reference;
        for (const unsigned workers : {1U, 2U, 4U, 8U}) {
            const auto label = "L-51: " + std::string(row.expected) + " host, " + std::to_string(workers) + " workers: ";
            tactical::TacticalSetup setup;
            setup.players = {{1, 1, 1, tactical::player_flag_commandable}};
            tactical::TacticalContent content;
            setup.domain = content.domain = row.domain;
            if (row.domain == tactical::BattleDomain::land) {
                content.land_terrain = eawr::land_test::make_field(std::vector<std::string>(32, std::string(32, '.'))).terrain;
                content.land.clear_bit = eawr::land_test::clear;
            }
            auto battle = tactical::TacticalSession::create(setup, content);
            if (!battle) { expect(false, label + "battle starts: " + battle.error().message); return; }
            auto host = std::make_shared<ai::Host>();
            if (row.galactic) host->ai_world = std::make_shared<ModeWorld>();
            else host->world = &battle.value();
            auth::ModuleManifest manifest;
            expect(manifest.add("SHAREDMODE.LUA", "function Shared_Mode() return Get_Game_Mode() end").has_value()
                && manifest.add("MODE.LUA", "require('SharedMode') function Run() result = Shared_Mode() end").has_value(),
                label + "modules load");
            auto scripts = auth::ScriptScheduler::create({}, std::move(manifest));
            if (!scripts) { expect(false, label + "scheduler starts"); return; }
            std::vector<eawr::core::Diagnostic> errors;
            foc::tactical_ai_detail::register_globals(scripts.value(), host, errors, true, !row.galactic);
            expect(errors.empty() && scripts.value().create_instance(1, "MODE.LUA").has_value(), label + "bindings register");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            for (const bool loaded : {false, true}) {
                if (loaded) {
                    const auto saved = scripts.value().save(executor);
                    expect(saved && scripts.value().load(saved.value()).has_value(), label + "scripts save and load");
                }
                auth::ScriptEvent event;
                event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, 1, 0};
                event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Run";
                expect(scripts.value().submit_event(std::move(event)).has_value(), label + "call queues");
                const auto report = scripts.value().service(executor);
                const auto result = scripts.value().read_global(1, "result");
                const auto* text = result && result.value() ? std::get_if<std::string>(&result.value()->data) : nullptr;
                expect(report && report.value().diagnostics.empty() && text && *text == row.expected, label + "the library reads the mode");
            }
            const auto hash = scripts.value().state_hash();
            if (workers == 1 && hash) reference = hash.value();
            expect(hash && hash.value() == reference, label + "equal state hash");
        }
    }
}

// #13455 (RGC-195/198): GameRandom() and Free_Random() without arguments answer 0 to 32766 in every script of a battle. Each script counts its draws
// outside that range; 400 draws of a wider range cannot all fall inside it.
const std::string no_argument_probe =
    "Outside = 0; High = 0\n"
    "function Probe()\n"
    "  for draw = 1, 400 do\n"
    "    local value = GameRandom()\n"
    "    if value < 0 or value > 32766 then Outside = Outside + 1 end\n"
    "    if value > High then High = value end\n"
    "  end\n"
    "  Next = GameRandom(1, 10)\n"
    "  for draw = 1, 400 do\n"
    "    local value = GameRandom.Free_Random()\n"
    "    if value < 0 or value > 32766 then Outside = Outside + 1 end\n"
    "  end\n"
    "end\n";

// The reference of a draw without arguments: the high 15 bits of a word, and the next word for a 32767.
std::int64_t default_draw(auth::RandomStream& stream) {
    while (true) {
        const auto value = static_cast<std::int64_t>(stream.next_word() >> 49U);
        if (value <= 32766) return value;
    }
}

// The first word of the stream is 32767 for a seed searched here (about one in 32768): the answer comes from the second word,
// in both calls and for a first argument that is no number, and the saved draw count holds the extra word.
void no_argument_draw_repeats() {
    const auto top = [](std::uint64_t seed, std::uint64_t index) { return auth::random_word(seed, 1, 1, index) >> 49U; };
    std::uint64_t seed = 1;
    while (seed < 10'000'000 && !(top(seed, 0) == 32767 && top(seed, 1) != 32767)) ++seed;
    expect(top(seed, 0) == 32767 && top(seed, 1) != 32767, "RGC-198: a stream that starts with 32767 is found");
    for (const char* call : {"GameRandom()", "GameRandom.Free_Random()", "GameRandom('x', 9)", "GameRandom.Free_Random(nil)"}) {
        std::string baseline;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            World world;
            const auto scheduler = [&](bool instance) -> std::optional<auth::ScriptScheduler> {
                auth::ModuleManifest manifest;
                expect(manifest.add("REPEAT.LUA", std::string("function Run() First = ") + call
                    + "; Draws = Count(); Next = GameRandom(1, 10) end\n").has_value(), "RGC-198: repeat module loads");
                auth::SessionConfig config;
                config.seed = seed;
                auto made = auth::ScriptScheduler::create(config, std::move(manifest));
                if (!made) { expect(false, "RGC-198: repeat scheduler starts"); return std::nullopt; }
                std::vector<eawr::core::Diagnostic> errors;
                foc::tactical_ai_detail::register_globals(made.value(), world.host, errors);
                expect(errors.empty() && made.value().register_binding("Count", [](auth::BindingContext& context, const auth::ValueList&) {
                    return eawr::core::Result<auth::ValueList>::success(
                        {auth::Value::number(ai::real(static_cast<std::int64_t>(context.random().draws())))});
                }), "RGC-198: repeat bindings register");
                if (instance) expect(made.value().create_instance(1, "REPEAT.LUA").has_value(), "RGC-198: repeat instance starts");
                return std::move(made).value();
            };
            auto scripts = scheduler(true);
            if (!scripts) return;
            auth::ScriptEvent event;
            event.key = {1, auth::first_simulation_producer, 1, 0};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Run";
            expect(scripts->submit_event(std::move(event)).has_value(), "RGC-198: repeat call queues");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            const auto report = scripts->service(executor);
            const bool bad_argument = std::string_view(call).find("()") == std::string_view::npos;
            expect(report && report.value().diagnostics.size() == (bad_argument ? 1U : 0U),
                std::string("RGC-195/198: only the bad argument is reported, no cut span: ") + call);
            const auto read = [&](const char* name) {
                const auto value = scripts->read_global(1, name);
                const auto* number = value && value.value() ? std::get_if<ai::Real>(&value.value()->data) : nullptr;
                return number ? *number : ai::real(-1);
            };
            auth::RandomStream reference(seed, 1, 1);
            const auto first = ai::real(default_draw(reference));
            const auto draws = ai::real(static_cast<std::int64_t>(reference.draws()));
            const auto next = ai::real(1 + static_cast<std::int64_t>(reference.next_below(10)));
            expect(first == ai::real(static_cast<std::int64_t>(top(seed, 1))) && read("First") == first && draws == ai::real(2)
                && read("Draws") == draws && read("Next") == next,
                std::string("RGC-198: a word of 32767 is drawn again and counted: ") + call);
            const auto saved = scripts->save();
            auto restored = scheduler(false);
            if (!saved || !restored) { expect(false, "RGC-198: the repeated draw saves"); return; }
            expect(restored->load(saved.value()).has_value(), "RGC-198: the repeated draw loads");
            const auto hash = scripts->state_hash(), again = restored->state_hash();
            expect(hash && again && hash.value() == again.value(), "RGC-198: the draw count survives a save");
            if (!hash) return;
            if (baseline.empty()) baseline = hash.value();
            else expect(hash.value() == baseline, "RGC-198: equal state with a repeated draw on 1/2/4/8 workers");
        }
    }
}

// A freestore, a plan and an object instance on the bindings of a battle's scheduler: the exact words, and the draw after them.
void no_argument_draw_words() {
    const std::array<std::uint64_t, 3> ids{foc::freestore_instance(1), ai::first_plan_instance, foc::first_object_instance + 10};
    std::vector<ai::Real> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        World world;
        auth::ModuleManifest manifest;
        expect(manifest.add("PROBE.LUA", no_argument_probe).has_value(), "RGC-198: probe loads");
        auth::SessionConfig config;
        config.seed = 13439;
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) { expect(false, "RGC-198: scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(), world.host, errors);
        expect(errors.empty(), "RGC-198: battle bindings register");
        for (const auto id : ids) {
            expect(scripts.value().create_instance(id, "PROBE.LUA").has_value(), "RGC-198: probe instance starts");
            auth::ScriptEvent event;
            event.key = {1, auth::first_simulation_producer, id, 0};
            event.target = id; event.kind = auth::ScriptEvent::Kind::call; event.name = "Probe";
            expect(scripts.value().submit_event(std::move(event)).has_value(), "RGC-198: probe queues");
        }
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.empty(), "RGC-198: the probes run without a report");
        std::vector<ai::Real> results;
        for (const auto id : ids) {
            for (const char* name : {"Outside", "High", "Next"}) {
                const auto value = scripts.value().read_global(id, name);
                const auto* number = value && value.value() ? std::get_if<ai::Real>(&value.value()->data) : nullptr;
                results.push_back(number ? *number : ai::real(-1));
            }
            auth::RandomStream reference(config.seed, 1, id);
            std::int64_t high = 0;
            for (int draw = 0; draw < 400; ++draw) high = std::max(high, default_draw(reference));
            const auto next = ai::real(1 + static_cast<std::int64_t>(reference.next_below(10)));
            const auto* row = &results[results.size() - 3];
            expect(row[0] == ai::real(0) && row[1] == ai::real(high) && row[2] == next,
                "RGC-198: GameRandom() is 0 to 32766 on the high 15 bits of a word, and the next draw follows it");
        }
        if (baseline.empty()) baseline = results;
        else expect(results == baseline, "RGC-198: equal draws on 1/2/4/8 workers");
    }
}

// The same in a running battle: its freestore script and an object script.
void no_argument_draw_battle() {
    std::vector<std::string> golden;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        foc::AiSetup config;
        config.seed = 13439;
        config.players = {{1, "SYNTHETIC", false, true, ""}};
        config.freestore_module = "Data/Scripts/FreeStore/ProbeFree.lua";
        foc::AiType type; type.type_id = 100; type.lua_script = "PROBE_OBJECT";
        config.content.types = {type};
        const std::string main = "function Base_Definitions() ServiceRate = 0; UnitServiceRate = 0 end\n"
            "function main() Probe(); while true do coroutine.yield(true) end end\n";
        std::map<std::string, std::string> modules{
            {"Data/Scripts/FreeStore/ProbeFree.lua", no_argument_probe + main},
            {"Data/Scripts/GameObject/PROBE_OBJECT.lua", no_argument_probe + main},
            {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};
        for (const auto name : {"PGBaseDefinitions", "PGCommands", "PGBase", "PGDebug", "PGEvents", "PGTaskForce"})
            modules.emplace(std::string("Data/Scripts/Library/") + name + ".lua", "");
        tactical::TacticalSetup setup;
        setup.seed = config.seed;
        setup.players = {{1, 1, 1, tactical::player_flag_commandable}};
        setup.units = {{10, 100, 1}};
        auto world = tactical::TacticalSession::create(setup);
        expect(world.has_value(), "RGC-198: probe battle creates");
        if (!world) return;
        auto session = foc::create_session(std::move(world).value(), config, modules);
        expect(session.has_value(), "RGC-198: probe battle starts its scripts");
        if (!session) return;
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (int frame = 0; frame < 6; ++frame) {
            auto tick = session.value().step(executor);
            expect(tick.has_value(), "RGC-198: probe battle steps");
            if (!tick) return;
            hashes.push_back(tick.value().state_sha256);
        }
        const auto saved = session.value().save_scripts();
        auto inspector = foc::prepare_session(config, modules);
        expect(saved && inspector && inspector.value().scripts.load(saved.value().scheduler), "RGC-198: probe battle saves");
        if (!saved || !inspector) return;
        for (const auto id : {foc::freestore_instance(1), foc::first_object_instance + 10}) {
            const auto read = [&](const char* name) -> std::optional<ai::Real> {
                const auto value = inspector.value().scripts.read_global(id, name);
                const auto* number = value && value.value() ? std::get_if<ai::Real>(&value.value()->data) : nullptr;
                return number ? std::optional(*number) : std::nullopt;
            };
            const auto next = read("Next"), high = read("High");
            expect(next && *next >= ai::real(1) && *next <= ai::real(10) && high && *high > ai::real(255),
                "RGC-198: the freestore and the object script made their draws");
            expect(read("Outside") == ai::real(0), "RGC-198: the draws without arguments stay from 0 to 32766 in a running battle");
        }
        if (golden.empty()) golden = hashes;
        else expect(golden == hashes, "RGC-198: equal battle hashes on 1/2/4/8 workers");
    }
}

void game_random_forms() {
    no_argument_draw_words();
    no_argument_draw_battle();
    no_argument_draw_repeats();
    const std::string source = R"(
function Run()
    Record(GameRandom())
    Record(GameRandom(9))
    Record(GameRandom(7, -3))
    Record(GameRandom(-3.9, 7.9))
    Record(GameRandom(6.9, 6.1))
    Record(GameRandom(0))
    Record(GameRandom.Get_Float())
    Record(GameRandom.Get_Float(4))
    Record(GameRandom.Get_Float(4.5, 2.5))
    Record(GameRandom.Get_Float(3.25, 3.25))
    -- The progressive evaluator needs its supplied range, above the unit interval.
    Record(GameRandom.Get_Float(2, 3))
    Record(GameRandom(32766))
    Record(GameRandom(32767))
    Record(GameRandom(-2147483648, 2147483647))
    Record(GameRandom("bad", 5))
    Record(GameRandom.Get_Float(false, 2))
    Record(GameRandom.Get_Float(nil))
    Record(GameRandom.Get_Float(4, "x"))
    local cycle = {}; cycle.self = cycle
    Record(GameRandom(cycle, 2))
    Record(GameRandom(function() end, 2))
    Record(GameRandom(nil))
    Record(GameRandom(Find_Player("REBEL"), 2))
    -- RGC-195a: the first two arguments decide and the rest are not looked at, a non-number included.
    Record(GameRandom(1, 2, 3))
    Record(GameRandom(3, 5, "not read"))
    -- RGC-195a names GameRandom and Free_Random; Get_Float still refuses a third argument.
    local ok = pcall(function() GameRandom.Get_Float(1, 2, 3) end)
    assert(not ok)
    -- Inferred host behavior: numeric bounds outside int32 convert to INT32_MIN.
    Record(GameRandom(2147483648))
    Record(GameRandom(-2147483649))
    Record(GameRandom(-2147483649, -2147483648))
    Record(GameRandom(2147483648, -2147483649))
    Record(GameRandom(1, 10))
end
)";
    for (const auto seed : {23U, 2392U, 20833U}) {
        std::vector<ai::Real> baseline;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            World world;
            auth::ModuleManifest manifest;
            expect(manifest.add("RANDOM.LUA", source).has_value(), "GR-01: random fixture loads");
            auth::SessionConfig config;
            config.seed = seed;
            auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
            if (!scripts) { expect(false, "GR-01: scheduler starts"); return; }
            std::vector<ai::Real> results;
            std::uint64_t draws = 0;
            expect(scripts.value().register_binding("Record", [&](auth::BindingContext& context, const auth::ValueList& args) {
                results.push_back(std::get<ai::Real>(args.front().data));
                draws = context.random().draws();
                return eawr::core::Result<auth::ValueList>::success({});
            }).has_value(), "GR-01: recorder registers");
            std::vector<eawr::core::Diagnostic> errors;
            foc::detail::register_plan_bindings(scripts.value(), world.host, errors);
            expect(errors.empty() && scripts.value().create_instance(1, "RANDOM.LUA").has_value(),
                "GR-01: production random bindings register");
            auth::ScriptEvent event;
            event.key = {1, auth::first_simulation_producer, 1, 0};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Run";
            expect(scripts.value().submit_event(std::move(event)).has_value(), "GR-01: random calls queue");
            eawr::platform::ThreadWorkerAdapter executor(workers);
            const auto report = scripts.value().service(executor);
            expect(report && report.value().diagnostics.size() == 12,
                "L-54: capped ranges and non-numbers diagnose without suppressing the returned draw");
            auth::RandomStream reference(config.seed, 1, 1);
            std::vector<ai::Real> expected;
            const auto integer = [&](std::int64_t low, std::int64_t high) {
                expected.push_back(ai::real(low + static_cast<std::int64_t>(
                    reference.next_below(static_cast<std::uint64_t>(high - low) + 1))));
            };
            const auto floating = [&](ai::Real low, ai::Real high) {
                expected.push_back(low + (high - low) *
                    ai::Real(reference.next_below(32768)) / ai::real(32767));
            };
            // RGC-195/198: no argument, or a first one that is no number, draws 0 to 32766.
            const auto unranged = [&] { expected.push_back(ai::real(default_draw(reference))); };
            unranged();
            integer(0, 9); integer(-3, 7); integer(-3, 7);
            expected.push_back(ai::real(6));
            expected.push_back(ai::real(0));
            floating(ai::real(0), ai::real(1)); floating(ai::real(0), ai::real(4));
            floating(ai::real(5) / ai::real(2), ai::real(9) / ai::real(2));
            expected.push_back(ai::real(13) / ai::real(4));
            floating(ai::real(2), ai::real(3)); integer(0, 32766); integer(0, 32766);
            integer(-2147483648LL, -2147450882LL);
            unranged();
            // L-54: a first argument that is no number draws 0 to 1 whatever follows, a second one 0 to the first.
            floating(ai::real(0), ai::real(1)); floating(ai::real(0), ai::real(1)); floating(ai::real(0), ai::real(4));
            unranged(); unranged(); unranged(); unranged();
            integer(1, 2); integer(3, 5);
            integer(-2147483648LL, -2147450882LL);
            integer(-2147483648LL, -2147450882LL);
            expected.push_back(ai::real(-2147483648LL));
            expected.push_back(ai::real(-2147483648LL));
            integer(1, 10);
            expect(results == expected && draws == reference.draws(),
                "GR-01: inclusive/truncated/swapped forms preserve the instance stream and equal bounds draw nothing");
            if (results.size() > 6 && seed != 23)
                expect(results[6] == ai::real(seed == 2392 ? 1 : 0), "L-54: both default float endpoints are attainable");
            if (workers == 1) baseline = results;
            else expect(results == baseline, "GR-01: forms agree across worker counts");
        }
    }
}


// #6702: the plan-side object search visits every unit of the view whatever its filters keep, and is charged by the units
// visited: a loop of searches that find nothing in a 2,000-unit view ends at the budget after a few thousand calls, not
// after the hundred thousand its own steps would allow.
void plan_scan_is_charged() {
    World world;
    auto unit = world.view->units.front();
    for (std::uint64_t id = 100; id < 2100; ++id) { unit.id = id; world.view->units.push_back(unit); }
    auth::ModuleManifest manifest;
    expect(manifest.add("SCAN.LUA", "function Run() while true do Scan_Count() Find_All_Objects_Of_Type('FIGHTER') end end").has_value(),
        "scan fixture loads");
    auth::SessionConfig config;
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
    if (!scripts) { expect(false, "scan scheduler starts"); return; }
    std::uint64_t calls = 0;
    expect(scripts.value().register_binding("Scan_Count", [&](auth::BindingContext&, const auth::ValueList&) {
        ++calls;
        return eawr::core::Result<auth::ValueList>::success({});
    }).has_value(), "scan counter registers");
    std::vector<eawr::core::Diagnostic> errors;
    foc::detail::register_plan_bindings(scripts.value(), world.host, errors);
    expect(errors.empty() && scripts.value().create_instance(1, "SCAN.LUA").has_value(), "plan bindings register");
    auth::ScriptEvent event;
    event.key = {1, auth::first_simulation_producer, 1, 0};
    event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Run";
    expect(scripts.value().submit_event(std::move(event)).has_value(), "scan call queues");
    const eawr::sim::InlineExecutor executor;
    const auto begin = std::chrono::steady_clock::now();
    const auto report = scripts.value().service(executor);
    const auto elapsed = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - begin).count();
    const auto units = world.view->units.size();
    // The measurement behind the plan scan's weight (ctest -V): wall time per unit of the view visited.
    std::cout << "host-work-bench: plan object search: " << calls << " searches over " << units << " units, "
              << elapsed / static_cast<double>(std::max<std::uint64_t>(calls * units, 1)) << " ns per unit visited\n";
    expect(report && std::any_of(report.value().diagnostics.begin(), report.value().diagnostics.end(),
            [](const auto& row) { return row.code == auth::codes::instruction_budget; }),
        "a loop of searches ends at the instruction budget");
    // Each call is charged at least one unit per unit of the view, so the 4,000,000-unit budget allows at most
    // budget / units calls; the script's own steps alone would allow far more.
    expect(calls >= 1 && calls <= 4'000'000 / units + 2,
        "the search is charged by the units it visits: " + std::to_string(calls) + " calls over " + std::to_string(units) + " units");
}

void capture_target_application() {
    World world;
    auto nonpad = world.host->setup.content.types.front();
    nonpad.capture_point = true;
    auto pad = nonpad;
    pad.type_id = 2;
    pad.locomotor = false;
    pad.build_pad = true;
    world.host->setup.content.types = {nonpad, pad};
    world.host->types.clear();
    for (const auto& type : world.host->setup.content.types) world.host->types.emplace(type.type_id, &type);
    world.host->setup.players.push_back(foc::AiPlayer{4, "NEUTRAL", true, false, ""});
    world.host->players.clear();
    for (const auto& player : world.host->setup.players) world.host->players.emplace(player.player, &player);
    world.view->players.push_back(foc::detail::ViewPlayer{4, 4, 0});
    world.view->units.clear();
    for (const auto& [id, type] : {std::pair{10U, 1U}, std::pair{11U, 2U}, std::pair{12U, 1U}}) {
        ai::ViewUnit unit;
        unit.id = id; unit.type = type; unit.owner = 4;
        unit.visible_to = 3;
        world.view->units.push_back(unit);
    }
    eawr::sim::tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, eawr::sim::tactical::player_flag_commandable},
        {2, 2, 2, eawr::sim::tactical::player_flag_commandable}, {4, 4, 4, 0}};
    setup.units = {{10, 1, 4}, {11, 2, 4}, {12, 1, 4}};
    eawr::sim::tactical::EconomyRules rules;
    rules.pads.neutral = 4;
    const auto radius = eawr::sim::math::Fixed::from_integer(100).value();
    const auto seconds = eawr::sim::math::Fixed::from_integer(1).value();
    rules.pads.capture = {{1, radius, seconds, {1, 2}, false, true, false},
        {2, radius, seconds, {1, 2}, false, true, true}};
    auto session = eawr::sim::tactical::TacticalSession::create(setup, {}, {}, {}, {}, {}, {}, {}, rules);
    expect(static_cast<bool>(session), "GS-11: capturable non-pad and build-pad world starts");
    if (!session) return;
    world.host->world = &session.value();
    ai::Engine engine(world.host, {}, {});
    ai::Target ordinary; ordinary.object = 10;
    ai::Target build; build.object = 11;
    const std::set<std::string> enemy{"ENEMY_UNIT", "ENEMY_STRUCTURE"};
    const auto matches = [&](const ai::Target& target, const std::set<std::string>& flags) {
        return ai::EngineContractAccess::matches(engine, 2, flags, target);
    };
    expect(matches(ordinary, enemy) && !matches(ordinary, {"ENEMY_BUILD_PAD"}),
        "GS-11: a non-allied capturable non-pad participates in ordinary target evaluation");
    expect(matches(build, {"ENEMY_BUILD_PAD"}) && !matches(build, enemy),
        "GS-11: a real build pad takes the build-pad application flags");
    world.view->units[0].owner = world.view->units[1].owner = 2;
    expect(matches(ordinary, {"FRIENDLY_UNIT"}) && !matches(ordinary, enemy),
        "GS-11: allied capture ownership uses the friendly ordinary target kind");
    expect(matches(build, {"FRIENDLY_BUILD_PAD"}) && !matches(build, {"ENEMY_BUILD_PAD"}),
        "GS-11: allied build pads use friendly pad flags");
    world.view->units[0].owner = world.view->units[1].owner = 4;
    world.host->setup.content.types[0].locomotor = false;
    expect(matches(ordinary, {"ENEMY_STRUCTURE"}) && !matches(ordinary, {"ENEMY_UNIT"}),
        "GS-11: a stationary capturable non-pad is an ordinary structure, not a unit");
    world.view->units[0].owner = 2;
    expect(matches(ordinary, {"FRIENDLY_STRUCTURE"}) && !matches(ordinary, {"FRIENDLY_UNIT"}),
        "GS-11: allied stationary capturable non-pads keep their structure kind");
    auto& still = world.host->setup.content.types[0];
    still.capture_point = false;
    expect(matches(ordinary, {"FRIENDLY_STRUCTURE"}) && !matches(ordinary, {"FRIENDLY_UNIT"}),
        "GS-11: a still object that is neither a pad nor capturable (a defence satellite) is a structure");
    still.moves = true;
    expect(matches(ordinary, {"FRIENDLY_UNIT"}) && !matches(ordinary, {"FRIENDLY_STRUCTURE"}),
        "GS-11: an object with a locomotor is a unit");
    still.moves = false;
    still.capture_point = true;
    world.view->units[0].owner = 4;
    ai::GoalType goal; goal.application = enemy;
    ai::PlayerAi player; player.player = 2; player.per_frame = 3; player.targets = {1, 2, 3};
    for (std::size_t index = 0; index < 7; ++index) {
        ai::GoalFunctionEntry function; function.goal = &goal;
        function.goal_name = "CAPTURE_TARGET_" + std::to_string(index);
        player.functions.push_back(std::move(function));
    }
    ai::EngineContractAccess::target_fixture(engine, 1, 10);
    ai::EngineContractAccess::target_fixture(engine, 2, 12);
    ai::EngineContractAccess::target_fixture(engine, 3, 11);
    std::size_t frames = 0;
    while (!player.maintenance_due && frames < 10) {
        ++frames; ai::EngineContractAccess::propose(engine, player);
    }
    expect(frames == 5 && player.maintenance_due && player.nontrivial == 14
        && ai::EngineContractAccess::evaluated(engine) == 14,
        "GS-04/11: two non-pad targets count against all seven functions even without a desire equation");
    // GS-11: application kind is object behavior, also in combat-only sessions.
    auto combat = eawr::sim::tactical::TacticalSession::create(setup);
    expect(static_cast<bool>(combat), "GS-11: combat-only world starts without pad economy profiles");
    if (!combat) return;
    world.host->world = &combat.value();
    expect(matches(build, {"ENEMY_BUILD_PAD"}) && !matches(build, enemy),
        "GS-11: a neutral real pad never falls through to enemy structure without economy");
    expect(matches(ordinary, {"ENEMY_STRUCTURE"}) && !matches(ordinary, {"ENEMY_BUILD_PAD"}),
        "GS-11: stationary capturable non-pads remain ordinary targets without economy");
    world.view->units[1].owner = 2;
    expect(matches(build, {"FRIENDLY_BUILD_PAD"}) && !matches(build, {"FRIENDLY_STRUCTURE"}),
        "GS-11: an allied real pad keeps its pad kind without economy");
}


void forced_object_fog() {
    const auto handle = [](std::uint32_t kind, std::uint64_t id) { return auth::Value{auth::Handle{kind, id}}; };
    for (const bool requester_ai : {false, true}) for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        World world;
        world.host->setup.players[0].ai = requester_ai;
        world.host->setup.players.push_back(foc::AiPlayer{7, "HUTTS", false, false, ""});
        world.host->setup.players.push_back(foc::AiPlayer{9, "NEUTRAL", true, false, ""});
        world.host->players.clear();
        for (const auto& player : world.host->setup.players) world.host->players.emplace(player.player, &player);
        // Player IDs intentionally differ from the raw visibility bit indexes.
        world.view->players = {{1, 1, 0}, {2, 2, 1}, {7, 7, 2}, {9, 9, 3}};
        auto container = world.host->setup.content.types.front();
        container.name = "CONTAINER"; container.category_bits = 4; container.property_bits = 8;
        container.locomotor = false; container.space_evaluator = false;
        auto station = container;
        station.type_id = 2; station.name = "STATION"; station.property_bits = 0;
        station.star_base = true; station.space_evaluator = true;
        // FH-20: a build pad carries a category and a type name but no UNIT_AI behaviour.
        auto pad = container;
        pad.type_id = 3; pad.name = "PAD"; pad.property_bits = 0; pad.unit_ai = false;
        world.host->setup.content.types = {container, station, pad};
        world.host->setup.content.categories.emplace("STRUCTURE", 4);
        world.host->setup.content.properties.emplace("NOTOPPORTUNITYTARGET", 8);
        world.host->types.clear(); world.host->types_by_name.clear();
        for (const auto& type : world.host->setup.content.types) {
            world.host->types.emplace(type.type_id, &type);
            world.host->types_by_name.emplace(type.name, &type);
        }
        world.view->units.clear();
        const auto add = [&](sim::EntityId id, tactical::TypeId type, tactical::PlayerId owner, int x, int z) {
            ai::ViewUnit unit; unit.id = id; unit.type = type; unit.owner = owner; unit.visible_to = 1;
            unit.position.x = eawr::sim::math::Fixed::from_integer(x).value();
            unit.position.z = eawr::sim::math::Fixed::from_integer(z).value();
            world.view->units.push_back(unit);
        };
        add(10, 1, 1, 0, 0); add(11, 2, 2, 20, 0); add(12, 2, 2, 20, 0);
        add(13, 1, 7, 10, 0); add(14, 2, 9, 1, 0);
        add(15, 2, 2, 1, 0);
        world.view->units.back().planetary_weapon = tactical::TacticalInstance::PlanetaryWeaponView{};
        // An enemy pad and the source's own pad, both nearer than every other structure.
        add(31, 3, 2, 2, 0); add(32, 3, 1, 3, 0);
        auth::ModuleManifest manifest;
        expect(manifest.add("FOG.LUA", "function Check(source, mask, player, ally)\n"
            "if player then Record(Find_Nearest(source, mask, player, ally))\n"
            "else Record(Find_Nearest(source, mask)) end end\n").has_value(), "WNO-11: nearest fixture loads");
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) { expect(false, "WNO-11: nearest scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(), world.host, errors);
        expect(scripts.value().register_binding("Record", [](auth::BindingContext& context, const auth::ValueList& args) {
            context.issue_command("nearest", args);
            return eawr::core::Result<auth::ValueList>::success({});
        }).has_value(), "WNO-11: nearest result recorder registers");
        expect(errors.empty() && scripts.value().create_instance(1, "FOG.LUA").has_value(), "WNO-11: nearest instance starts");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto query = [&](const std::string& mask, std::optional<tactical::PlayerId> player, bool ally,
            sim::EntityId expected, const char* message) {
            auth::ScriptEvent event;
            event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, 1, 0};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
            event.arguments = {handle(foc::handle_game_object, 10), auth::Value{mask},
                player ? handle(foc::handle_player, *player) : auth::Value{}, auth::Value{ally}};
            expect(scripts.value().submit_event(std::move(event)).has_value(), "WNO-11: query submits");
            const auto report = scripts.value().service(executor);
            expect(report && report.value().diagnostics.empty() && report.value().commands.size() == 1,
                "WNO-11: production nearest query runs");
            if (!report || report.value().commands.size() != 1) return;
            const auto& args = report.value().commands.front().arguments;
            const auto* result = args.empty() ? nullptr : std::get_if<auth::Handle>(&args.front().data);
            expect(expected == 0 ? result == nullptr : result != nullptr && result->id == expected, message);
        };
        query("Structure", 1, false, 13, "WNO-11: visible Hutt container beats enemy structures despite property/evaluator");
        query("PAD", std::nullopt, false, 0, "FH-20: a type without UNIT_AI is not found by its type name, own or enemy");
        world.view->units[3].visible_to = 2;
        query("Structure", 1, false, 11, "WNO-11: Hutt fog uses requester bits and equal-distance retains first enemy");
        query("NotOpportunityTarget", 1, false, 0, "WNO-11: property filter respects raw fog");
        query("CONTAINER", 1, false, 0, "WNO-11: exact type filter respects raw fog");
        query("Structure", std::nullopt, false, 13, "WNO-11: no player filter ignores fog and still skips Neutral");
        query("NotOpportunityTarget", std::nullopt, false, 13, "WNO-11: property query excludes its source");
        world.view->units[1].visible_to = world.view->units[2].visible_to = 2;
        query("Structure", 1, false, 0, "WNO-11: hidden enemy structures excluded for human and AI");
        query("STATION", std::nullopt, false, 11, "WNO-11: no-filter exact type retains first tie");
        world.view->units[3].visible_to = 1;
        query("CONTAINER", 1, false, 13, "WNO-11: visible exact Hutt type admitted");
        query("NotOpportunityTarget", 1, false, 13, "WNO-11: visible Hutt property admitted");
        query("Corvette", 1, false, 0, "WNO-11: category masks stay intact");
        query("Structure", 1, true, 0, "WNO-11: allied mask and source exclusion stay intact");
        world.view->units[1].visible_to = world.view->units[2].visible_to = 1;
        world.view->units[3].position.z = eawr::sim::math::Fixed::from_integer(30).value();
        query("Structure", 1, false, 11, "WNO-11: nearest uses height as well as planar distance");
        world.view->units[3].position.z = {};
        ai::Engine engine(world.host, {}, {});
        ai::Target target; target.object = 11;
        for (unsigned flags = 0; flags != 4; ++flags) {
            auto& type = world.host->setup.content.types[1];
            type.initial_state_visible_under_fow = (flags & 1U) != 0;
            type.last_state_visible_under_fow = (flags & 2U) != 0;
            for (const std::uint64_t visibility : {0U, 1U, 2U}) {
                world.view->units[1].visible_to = visibility;
                expect(ai::EngineContractAccess::matches(engine, 1, {"ENEMY_STRUCTURE"}, target) ==
                    (visibility == 1 || flags != 0), "WNO-13: raw requester fog or either authored flag admits goal");
                expect(!ai::EngineContractAccess::matches(engine, 1, {"ENEMY_UNIT"}, target),
                    "WNO-13: fog exception preserves category classification");
            }
        }
        world.host->setup.content.types[1].initial_state_visible_under_fow = false;
        world.host->setup.content.types[1].last_state_visible_under_fow = false;
        world.host->setup.content.types[1].star_base = false;
        world.host->setup.content.types[1].capture_point = true;
        world.view->units[1].visible_to = 1; world.view->units[1].owner = 9;
        expect(ai::EngineContractAccess::matches(engine, 1, {"ENEMY_STRUCTURE"}, target),
            "WNO-14: visible Neutral merchant remains a nonallied structure goal");
        world.view->units[1].visible_to = 0;
        expect(!ai::EngineContractAccess::matches(engine, 1, {"ENEMY_STRUCTURE"}, target),
            "WNO-13: hidden Neutral merchant without authored exception is rejected");
        world.host->setup.content.types[1].never_fogged = true;
        world.view->units[1].owner = 2;
        expect(ai::EngineContractAccess::matches(engine, 1, {"ENEMY_STRUCTURE"}, target),
            "WNO-45: a type fog never hides stays a goal target outside the requester's sensors");
        world.view->units[2].visible_to = world.view->units[3].visible_to = 0;
        query("Structure", 1, false, 11, "WNO-45: forced nearest admits a type fog never hides");
        world.host->setup.content.types[1].never_fogged = false;
        query("Structure", 1, false, 0, "WNO-45: hidden types that fog hides stay excluded");
        world.view->units[1].owner = 9; world.view->units[2].visible_to = 1; world.view->units[3].visible_to = 1;
        target.object = 0;
        expect(ai::EngineContractAccess::matches(engine, 1, {"TACTICAL_LOCATION"}, target),
            "WNO-13: region goals retain their separate admission");
        ai::ThreatGrid grid;
        grid.partition(foc::AiBounds{ai::real(-100), ai::real(100), ai::real(100), ai::real(-100)}, 5, 5, ai::Constants{});
        world.view->units[1].owner = 2;
        for (auto& unit : world.view->units) unit.visible_to = 0;
        grid.service(*world.view, *world.host, 0);
        const auto tracked = grid.objects();
        expect(std::find(tracked.begin(), tracked.end(), 15) == tracked.end(),
            "WSW-01: planetary source stays outside ordinary threat and distance queries");
        ai::PlayerAi player; player.player = 1;
        ai::EngineContractAccess::build_targets(engine, player);
        expect(engine.target_of_object(15) == nullptr,
            "WSW-01: even an evaluator-marked planetary source is not an ordinary goal target");
        auto source = world.view->units[5]; source.id = 33; // unit 15, the planetary source
        world.view->units.push_back(source);
        ai::EngineContractAccess::update_targets(engine);
        expect(engine.target_of_object(33) == nullptr,
            "WSW-01: a newly observed planetary source stays outside ordinary goal targets");
        const ai::Rect area{ai::real(-100), ai::real(-100), ai::real(200), ai::real(200)};
        const auto force = grid.force(*world.host, *world.view, area, 4, 1, false, Real{}, 0);
        expect(requester_ai ? force > Real{} : force == Real{},
            "SK-45: unforced planning force keeps its independent AI fog preference");

        // PG-03/FH-20: a skirmish's starting station is on no object list, so no call form finds it; its upgrade,
        // created after the first service, is found. A campaign battle keeps the starting station.
        world.host->engine = &engine;
        world.host->ai_world = std::make_shared<ModeWorld>(); // next entity ID 701
        for (auto& unit : world.view->units) unit.visible_to = 3;
        world.host->setup.content.types[1].star_base = true;
        world.host->setup.perception.campaign_game = false; // a skirmish
        auto& service = ai::EngineContractAccess::grid(engine);
        service.partition(foc::AiBounds{ai::real(-100), ai::real(100), ai::real(100), ai::real(-100)}, 5, 5, ai::Constants{});
        service.service(*world.view, *world.host, 0);
        query("STATION", std::nullopt, false, 0, "PG-03: the starting station is not found without a player filter");
        query("STATION", 1, false, 0, "PG-03: the enemy's starting station is not found by type name");
        query("Structure", 1, false, 13, "PG-03: the starting station is not found by category");
        world.host->setup.perception.campaign_game = true;
        query("STATION", 1, false, 11, "PG-03: a campaign battle's starting station is found");
        world.host->setup.perception.campaign_game = false;
        auto upgrade = world.view->units[1]; upgrade.id = 800; // created after the grid's first service (limit 701)
        world.view->units.erase(world.view->units.begin() + 1, world.view->units.begin() + 3);
        world.view->units.push_back(upgrade);
        query("STATION", 1, false, 800, "PG-03: the upgraded station is found by type name");
        query("STATION", std::nullopt, false, 800, "PG-03: the upgraded station is found without a player filter");
        world.host->engine = nullptr;
    }
}


// FH-11, AI-08 (#782): the freestore's unit service skips the units a goal has reserved for its
// plan, as well as those a TaskForce holds, until the plan's Produce_Force takes them.
void freestore_unit_service() {
    {
        World dummy_world;
        auto& type = dummy_world.host->setup.content.types.front();
        const auto baseline = foc::tactical_ai_detail::native_configuration(dummy_world.host->setup);
        ai::Engine dummy_engine(dummy_world.host, {}, {});
        dummy_world.host->engine = &dummy_engine;
        const auto& unit = dummy_world.view->units.front();
        expect(dummy_engine.in_freestore(unit, 2), "DCL-01: ordinary moving type is admitted");
        type.dummy = true;
        expect(!dummy_engine.in_freestore(unit, 2) && !dummy_engine.unit_service(unit, 2),
            "DCL-01: current-type Is_Dummy excludes the unit from freestore and unit service");
        const auto changed = foc::tactical_ai_detail::native_configuration(dummy_world.host->setup);
        expect(baseline && changed && baseline.value() != changed.value(),
            "DCL-01: effective dummy refusal changes immutable AI configuration identity");
        type.space_special_weapon = true;
        type.locomotor = false;
        expect(dummy_engine.in_freestore(unit, 2), "DCL-01: special weapon bypasses dummy and locomotor refusals");
        const auto exempt = foc::tactical_ai_detail::native_configuration(dummy_world.host->setup);
        type.dummy = false;
        const auto exempt_control = foc::tactical_ai_detail::native_configuration(dummy_world.host->setup);
        expect(exempt && exempt_control && exempt.value() == exempt_control.value(),
            "DCL-01: the exempt dummy flag adds no AI configuration domain");
        type.space_special_weapon = false;
        expect(!dummy_engine.in_freestore(unit, 2), "DCL-01: an ordinary immobile type remains excluded");
    }
    World world;
    const auto initial = world.view->units.front();
    world.view->units.clear();
    for (eawr::sim::EntityId id = 10; id <= 16; ++id) {
        auto unit = initial;
        unit.id = id;
        world.view->units.push_back(unit);
    }
    ai::Engine engine(world.host, {}, {});
    world.host->engine = &engine;
    auto& player = ai::EngineContractAccess::collect_fixture(engine); // 14 held; 15 and 16 reserved
    const auto& units = world.view->units;
    expect(engine.unit_service(units[0], 2), "FH-11: a free unit gets the unit service");
    expect(engine.in_freestore(units[5], 2) && !engine.unit_service(units[5], 2),
        "FH-11/AI-08: a unit a goal has reserved stays in the freestore but gets no unit service");
    expect(!engine.unit_service(units[6], 2), "FH-11/AI-08: a unit the running plan's goal reserved gets none");
    expect(!engine.unit_service(units[4], 2), "FH-11: a unit a TaskForce holds gets none");
    expect(!engine.unit_service(units[0], 1), "FH-13: another player's unit gets none");
    {
        // TL-08: a unit under Prevent_AI_Usage(true) is outside the freestore, so no selection path offers it.
        auto excluded = units[0];
        excluded.ai_excluded = true;
        expect(engine.in_freestore(units[0], 2) && !engine.in_freestore(excluded, 2) && !engine.unit_service(excluded, 2),
            "TL-08: an AI-excluded unit leaves the freestore and gets no unit service");
    }
    // WTA-02 (#783): the service tests run with the player's execution service.
    player.next_execution = 33;
    expect(!engine.execution_due(2, 31) && !engine.execution_due(2, 32) && engine.execution_due(2, 33),
        "WTA-02: the freestore's service tests wait for the player's execution service");
    expect(engine.execution_due(1, 31), "WTA-02: a player the goal system does not run is tested every frame");
}


// WTA-30, WTA-32, DT-04 (#733): Get_Rate_Of_Damage_Taken and Get_Time_Till_Dead answer from the
// unit's damage tracking. An AI Acclamator taking 300 hull and shield a second with 5,000 left over
// its destroyable hardpoints plus its shield answers about 16.7 s, below Default_Unit_Damaged's 20.
void time_till_dead_bindings() {
    namespace tactical = eawr::sim::tactical;
    namespace math = eawr::sim::math;
    const auto units = [](std::int64_t n) { return math::Fixed::from_integer(n).value(); };
    tactical::DurabilityProfile profile;
    profile.max_hull = units(9000);
    profile.hardpoints.resize(4);
    profile.hardpoints[0].destroyable = profile.hardpoints[1].destroyable = profile.hardpoints[2].destroyable = true;
    tactical::DurabilityState state;
    state.hull = units(9000);
    state.hardpoints = {units(2000), units(1500), {}, {}}; // the third is destroyed; the fourth is not destroyable
    state.shields = units(1500);
    expect(!tactical::time_to_death(profile, state), "WCC-15: no time to death at a zero rate");
    state.damage_rate = units(300);
    const auto time = tactical::time_to_death(profile, state);
    expect(time && *time == math::divide(units(5000), units(300)).value(),
        "WCC-15: destroyable hardpoints plus shield, over the rate; the hull does not count");
    auto hull_only = profile;
    hull_only.hardpoints.clear();
    auto hull_state = state;
    hull_state.hardpoints.clear();
    hull_state.hull = units(600);
    hull_state.shields = {};
    const auto hull_time = tactical::time_to_death(hull_only, hull_state);
    expect(hull_time && *hull_time == units(2), "WCC-15: without destroyable hardpoints the hull counts");

    World world;
    auto& tracked = world.view->units.front();
    tracked.damage_rate = state.damage_rate;
    tracked.time_till_dead = time;
    tracked.hull = units(4500);
    tracked.max_hull = units(9000);
    auto untracked = tracked;
    untracked.id = 11;
    untracked.damage_rate = {};
    untracked.time_till_dead.reset();
    untracked.hull.reset();
    untracked.max_hull.reset();
    world.view->units.push_back(untracked);
    auth::ModuleManifest manifest;
    expect(manifest.add("DAMAGE.LUA", "function Check(a, b, dead)\n"
        "  tracked_time = a.Get_Time_Till_Dead(); tracked_rate = a.Get_Rate_Of_Damage_Taken()\n"
        "  idle_time = b.Get_Time_Till_Dead(); idle_rate = b.Get_Rate_Of_Damage_Taken()\n"
        "  flees = tracked_time < 20\n"
        "  health = a.Get_Health(); hull = a.Get_Hull(); extra = a.Get_Health('ignored')\n"
        "  no_durability = b.Get_Health(); dead_is_nil = dead.Get_Health() == nil\n"
        "end\n").has_value(), "DT-04: binding fixture loads");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
    if (!scripts) { expect(false, "DT-04: scheduler starts"); return; }
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_methods(scripts.value(), world.host, errors);
    foc::tactical_ai_detail::register_battle_object_bindings(scripts.value(), world.host, errors);
    expect(errors.empty() && scripts.value().create_instance(1, "DAMAGE.LUA").has_value(), "DT-04: bindings register");
    auth::ScriptEvent event;
    event.key = {1, auth::first_simulation_producer, 1, 0};
    event.target = 1;
    event.kind = auth::ScriptEvent::Kind::call;
    event.name = "Check";
    event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 10}}, auth::Value{auth::Handle{foc::handle_game_object, 11}},
        auth::Value{auth::Handle{foc::handle_game_object, 9999}}};
    expect(scripts.value().submit_event(std::move(event)).has_value(), "DT-04: call queues");
    const eawr::platform::ThreadWorkerAdapter executor(1);
    auto report = scripts.value().service(executor);
    expect(report && report.value().diagnostics.empty(), "DT-04: the queries run");
    const auto number = [&](std::string_view name) -> std::optional<double> {
        const auto value = scripts.value().read_global(1, name);
        if (!value || !value.value()) return std::nullopt;
        const auto* found = std::get_if<Real>(&value.value()->data);
        if (found == nullptr) return std::nullopt;
        return std::bit_cast<double>(found->repr);
    };
    const auto tracked_time = number("tracked_time");
    expect(tracked_time && *tracked_time > 16.6 && *tracked_time < 16.7, "WTA-32: Get_Time_Till_Dead answers about 16.7 s");
    expect(number("tracked_rate") == 300.0, "WTA-32: Get_Rate_Of_Damage_Taken answers the tracked rate");
    expect(number("idle_time") == 1e18 && number("idle_rate") == 0.0, "WTA-32: an untracked or undamaged unit answers 10^18 and 0");
    expect(number("health") == 0.5 && number("hull") == number("health") && number("extra") == number("health"),
        "Get_Health aliases Get_Hull for damaged objects and ignores extra arguments");
    expect(number("no_durability") == 1.0, "Get_Health preserves Get_Hull's no-durability result");
    const auto dead = scripts.value().read_global(1, "dead_is_nil");
    expect(dead && dead.value() && std::get_if<bool>(&dead.value()->data) && std::get<bool>(dead.value()->data),
        "Get_Health answers nil for a dead object");
    const auto flees = scripts.value().read_global(1, "flees");
    expect(flees && flees.value() && std::get_if<bool>(&flees.value()->data) != nullptr
        && std::get<bool>(flees.value()->data), "WTA-36: the time test of Default_Unit_Damaged fires");
}


// FH-23, DT-04: a team object answers for its live members. Get_Hull is their average health share,
// Get_Rate_Of_Damage_Taken the summed rate of its DAMAGE_TRACKING members and Get_Time_Till_Dead
// their summed hull over that rate, so Default_Unit_Damaged's 20 s test can fire for a fighter team.
// A lone flyer is not a team: it answers from its own durability.
void team_health_bindings() {
    namespace math = eawr::sim::math;
    const auto units = [](std::int64_t n) { return math::Fixed::from_integer(n).value(); };
    World world;
    const auto base = world.view->units.front();
    auto team = base;
    team.id = 20;
    team.container = true;
    team.members = {21, 22, 23};
    world.view->units.push_back(team);
    const auto craft = [&](eawr::sim::EntityId id, std::int64_t hull, bool tracked, std::int64_t rate) {
        auto member = base;
        member.id = id;
        member.craft = true;
        member.squadron = 20;
        member.hull = units(hull);
        member.max_hull = units(100);
        member.health = ai::real(hull) / ai::real(100);
        member.damage_tracking = tracked;
        member.damage_rate = units(rate);
        world.view->units.push_back(member);
    };
    craft(21, 50, true, 4);
    craft(22, 100, true, 6);
    craft(23, 75, false, 0);
    auto calm = team;
    calm.id = 24;
    calm.members = {25};
    world.view->units.push_back(calm);
    auto calm_member = base;
    calm_member.id = 25;
    calm_member.craft = true;
    calm_member.squadron = 24;
    calm_member.damage_tracking = true;
    world.view->units.push_back(calm_member);
    auto lone = base;
    lone.id = 30;
    lone.container = true;
    lone.members = {30};
    lone.hull = units(40);
    lone.max_hull = units(100);
    lone.health = ai::real(2) / ai::real(5);
    lone.damage_tracking = true;
    lone.damage_rate = units(2);
    lone.time_till_dead = units(20);
    world.view->units.push_back(lone);
    auth::ModuleManifest manifest;
    expect(manifest.add("TEAM.LUA", "function Check(team, calm, lone)\n"
        "  team_hull = team.Get_Hull(); team_health = team.Get_Health()\n"
        "  team_rate = team.Get_Rate_Of_Damage_Taken(); team_time = team.Get_Time_Till_Dead()\n"
        "  flees = team_time < 20\n"
        "  calm_time = calm.Get_Time_Till_Dead(); calm_rate = calm.Get_Rate_Of_Damage_Taken()\n"
        "  lone_hull = lone.Get_Hull(); lone_time = lone.Get_Time_Till_Dead(); lone_rate = lone.Get_Rate_Of_Damage_Taken()\n"
        "end\n").has_value(), "FH-23: team fixture loads");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
    if (!scripts) { expect(false, "FH-23: scheduler starts"); return; }
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_methods(scripts.value(), world.host, errors);
    foc::tactical_ai_detail::register_battle_object_bindings(scripts.value(), world.host, errors);
    expect(errors.empty() && scripts.value().create_instance(1, "TEAM.LUA").has_value(), "FH-23: bindings register");
    auth::ScriptEvent event;
    event.key = {1, auth::first_simulation_producer, 1, 0};
    event.target = 1;
    event.kind = auth::ScriptEvent::Kind::call;
    event.name = "Check";
    event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 20}}, auth::Value{auth::Handle{foc::handle_game_object, 24}},
        auth::Value{auth::Handle{foc::handle_game_object, 30}}};
    expect(scripts.value().submit_event(std::move(event)).has_value(), "FH-23: call queues");
    const eawr::platform::ThreadWorkerAdapter executor(1);
    auto report = scripts.value().service(executor);
    expect(report && report.value().diagnostics.empty(), "FH-23: the queries run");
    const auto number = [&](std::string_view name) -> std::optional<double> {
        const auto value = scripts.value().read_global(1, name);
        if (!value || !value.value()) return std::nullopt;
        const auto* found = std::get_if<Real>(&value.value()->data);
        if (found == nullptr) return std::nullopt;
        return std::bit_cast<double>(found->repr);
    };
    const auto near = [](std::optional<double> value, double want) { return value && *value > want - 1e-6 && *value < want + 1e-6; };
    expect(near(number("team_hull"), 0.75) && number("team_health") == number("team_hull"),
        "FH-23: a team's Get_Hull (and Get_Health) is its members' average health share, untracked members included");
    expect(near(number("team_rate"), 10.0), "DT-04: a team's rate of damage taken is its tracked members' sum");
    expect(near(number("team_time"), 15.0), "DT-04: a team's time till dead is its tracked members' summed hull over their summed rate");
    const auto flees = scripts.value().read_global(1, "flees");
    expect(flees && flees.value() && std::get_if<bool>(&flees.value()->data) != nullptr && std::get<bool>(flees.value()->data),
        "WTA-36: the time test of Default_Unit_Damaged fires for a fighter team");
    expect(number("calm_time") == 1e18 && number("calm_rate") == 0.0, "DT-04: an undamaged team answers 10^18 and 0");
    expect(near(number("lone_hull"), 0.4) && near(number("lone_time"), 20.0) && near(number("lone_rate"), 2.0),
        "FH-23: a lone flyer answers from its own durability, not as a team");
}

// Take_Damage(amount, hardpoint) resolves the mesh from the type with the LOWEST TypeId that names the hardpoint
// (the order an ordered type table gave); Host::types is a hash table, so the choice must not follow its iteration.
void hardpoint_mesh_lowest_type() {
    World world;
    auto base = world.host->setup.content.types.front();
    std::vector<foc::AiType> types;
    for (const std::uint64_t id : {41u, 7u, 93u, 18u, 3u, 77u, 56u, 12u, 64u, 29u, 88u, 35u, 5u, 70u, 21u, 99u, 46u, 14u, 60u, 9u}) {
        auto type = base;
        type.type_id = id;
        type.name = "T" + std::to_string(id);
        type.hardpoint_ids = {"HP_OTHER", "HP_SHARED"};
        type.hardpoint_meshes = {"OTHER_" + std::to_string(id), "MESH_" + std::to_string(id)};
        types.push_back(type);
    }
    types.back().hardpoint_ids = {"HP_ONLY_NINE"};
    types.back().hardpoint_meshes = {"MESH_NINE"};
    world.host->setup.content.types = types;
    world.host->types.clear();
    for (const auto& entry : world.host->setup.content.types) world.host->types.emplace(entry.type_id, &entry);
    expect(world.host->hardpoint_mesh("HP_SHARED") == std::optional<std::string>("MESH_3"),
        "Take_Damage: a hardpoint several types name resolves from the lowest TypeId (3)");
    expect(world.host->hardpoint_mesh("HP_ONLY_NINE") == std::optional<std::string>("MESH_NINE"),
        "Take_Damage: a hardpoint one type names resolves from that type");
    expect(!world.host->hardpoint_mesh("HP_NONE").has_value(), "Take_Damage: an unknown hardpoint has no mesh");
}

// FH-23: Get_Hull answers the lower of the health share and the destroyable hardpoints' share for a type that dies with its
// hardpoints, the health share for any other. TL-09: the calling script reads its own Take_Damage at once, and each read is
// what the session leaves once it applies the queued commands. A team reads its members the same way: its answer is their
// damaged health shares averaged, whether the team or one member took the hit.
void hull_read_bindings() {
    namespace tactical = eawr::sim::tactical;
    namespace math = eawr::sim::math;
    const auto units = [](std::int64_t n) { return math::Fixed::from_integer(n).value(); };
    tactical::DurabilityTable table;
    table.rules.hull_vs_hardpoints = units(1); // the hull coupling's cap stays 1 (HS-02), so the hull keeps what the hits leave
    tactical::DurabilityProfile ship;
    ship.type_id = 1;
    ship.max_hull = units(1000);
    ship.destroyed_with_hardpoints = true;
    ship.hardpoints.resize(3); // two destroyable hardpoints of 100 and one that is not destroyable
    ship.hardpoints[0].destroyable = ship.hardpoints[1].destroyable = true;
    ship.hardpoints[0].max_health = ship.hardpoints[1].max_health = units(100);
    auto plain = ship;
    plain.type_id = 2;
    plain.destroyed_with_hardpoints = false;
    tactical::DurabilityProfile fighter; // unshielded 100 of 100, no hardpoints
    fighter.type_id = 3;
    fighter.max_hull = units(100);
    table.profiles = {ship, plain, fighter};
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    setup.units = {{10, 1, 2}, {11, 2, 2}, {12, 3, 2}, {13, 3, 2}, {14, 3, 2}};
    auto created = tactical::TacticalSession::create(setup, {}, table);
    expect(static_cast<bool>(created), "FH-23: the session builds" + (created ? std::string{} : ": " + created.error().message));
    if (!created) return;
    auto& session = created.value();

    World world;
    auto first = world.host->setup.content.types.front();
    first.hardpoint_ids = {"HP_A", "HP_B", "HP_FIXED"};
    first.hardpoint_meshes = {"MESH_A", "MESH_B", "MESH_C"};
    first.hardpoint_destroyable = {true, true, false};
    auto second = first; // dies with its hardpoints or not by its durability profile
    second.type_id = 2;
    second.name = "PLAIN";
    auto third = world.host->setup.content.types.front();
    third.type_id = 3;
    third.name = "FIGHTER";
    third.craft = true;
    world.host->setup.content.types = {first, second, third};
    world.host->types.clear();
    world.host->types_by_name.clear();
    for (const auto& entry : world.host->setup.content.types) {
        world.host->types.emplace(entry.type_id, &entry);
        world.host->types_by_name.emplace(entry.name, &entry);
    }
    const auto bind = [&] {
        world.host->world = &session;
        world.host->snapshot = session.snapshot();
        // Team 40 holds fighters 12 and 13, team 41 fighter 14: view-only containers over the session's objects.
        auto view = std::make_shared<ai::WorldView>(*foc::detail::build_view(session, *world.host->snapshot));
        for (const auto& [id, members] : {std::pair<eawr::sim::EntityId, std::vector<eawr::sim::EntityId>>{40, {12, 13}},
                 std::pair<eawr::sim::EntityId, std::vector<eawr::sim::EntityId>>{41, {14}}}) {
            auto team = *view->find(members.front());
            team.id = id;
            team.container = true;
            team.craft = false;
            team.members = members;
            view->units.push_back(team);
            if (!view->capture_candidates.empty()) view->capture_candidates.push_back(view->capture_candidates.back());
        }
        for (const eawr::sim::EntityId id : {12, 13, 14})
            for (auto& unit : view->units)
                if (unit.id == id) unit.squadron = id == 14 ? 41 : 40;
        world.host->view = view;
    };
    bind();

    auth::ModuleManifest manifest;
    expect(manifest.add("HULL.LUA", "function Hit(a, b)\n"
        "  full = a.Get_Hull()\n"
        "  a.Take_Damage(250); hull_hit = a.Get_Hull()\n"
        "  a.Take_Damage(100000, 'HP_A'); part_hit = a.Get_Hull(); part_health = a.Get_Health()\n"
        "  a.Set_Cannot_Be_Killed(true); a.Take_Damage(100000); rescued = a.Get_Hull()\n"
        "  b.Take_Damage(100000, 'HP_A'); plain_part = b.Get_Hull()\n"
        "end\n"
        "function Read(a, b) later = a.Get_Hull(); plain_later = b.Get_Hull() end\n"
        "function Team(team, solo, first, second, single)\n"
        "  team_full = team.Get_Hull()\n"
        "  team.Take_Damage(25); team_hull = team.Get_Hull(); team_health = team.Get_Health()\n"
        "  first_hull = first.Get_Hull(); second_health = second.Get_Health()\n"
        "  first.Take_Damage(50); member_hit = team.Get_Hull(); member_health = team.Get_Health()\n"
        "  solo.Take_Damage(40); solo_hull = solo.Get_Hull(); solo_health = solo.Get_Health(); single_hull = single.Get_Hull()\n"
        "  single.Take_Damage(20); solo_member = solo.Get_Hull(); solo_member_health = solo.Get_Health()\n"
        "end\n"
        "function Team_Read(team, solo) team_later = team.Get_Hull(); solo_later = solo.Get_Health() end\n").has_value(),
        "FH-23: fixture loads");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
    if (!scripts) { expect(false, "FH-23: scheduler starts"); return; }
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_methods(scripts.value(), world.host, errors);
    foc::tactical_ai_detail::register_battle_object_bindings(scripts.value(), world.host, errors);
    expect(errors.empty() && scripts.value().create_instance(1, "HULL.LUA").has_value(), "FH-23: bindings register");
    const auto call = [&](const char* name, std::vector<eawr::sim::EntityId> objects = {10, 11}, std::uint64_t order = 0) {
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, 1, order};
        event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call;
        event.name = name;
        for (const auto id : objects) event.arguments.push_back(auth::Value{auth::Handle{foc::handle_game_object, id}});
        expect(scripts.value().submit_event(std::move(event)).has_value(), std::string("FH-23: ") + name + " queues");
    };
    const eawr::platform::ThreadWorkerAdapter executor(1);
    const auto number = [&](std::string_view name) -> std::optional<double> {
        const auto value = scripts.value().read_global(1, name);
        if (!value || !value.value()) return std::nullopt;
        const auto* found = std::get_if<Real>(&value.value()->data);
        if (found == nullptr) return std::nullopt;
        return std::bit_cast<double>(found->repr);
    };

    call("Hit");
    call("Team", {40, 41, 12, 13, 14}, 1);
    const auto report = scripts.value().service(executor);
    if (report) for (const auto& note : report.value().diagnostics) std::cerr << "FH-23 diagnostic: " << note.code << ": " << note.message << "\n";
    expect(report && report.value().diagnostics.empty() && report.value().commands.size() == 10,
        "TL-09: Hit queues five commands, the team calls one hit per craft (two), one member hit and two single-craft hits");
    expect(number("full") == 1.0, "FH-23: an undamaged ship reads 1");
    expect(number("hull_hit") == 0.75, "TL-09: the hull damage reads at once (750 of 1000)");
    expect(number("part_hit") == 0.5 && number("part_health") == 0.5,
        "FH-23: a destroyed hardpoint leaves the hardpoint share (100 of 200) below the health share; Get_Health is the same read");
    expect(number("rescued") == 0.5, "TL-09: the staged Set_Cannot_Be_Killed rescues the lethal hit as the command does");
    expect(number("plain_part") == 1.0, "FH-23: a type that does not die with its hardpoints reads its hull alone");
    expect(number("team_full") == 1.0, "FH-23: an undamaged team reads 1");
    expect(number("team_hull") == 0.75 && number("team_health") == 0.75,
        "TL-09: a team's Get_Hull and Get_Health read its own Take_Damage at once (each craft 75 of 100)");
    expect(number("first_hull") == 0.75 && number("second_health") == 0.75, "TL-09: each craft reads the team's hit at once");
    expect(number("member_hit") == 0.5 && number("member_health") == 0.5,
        "TL-09: a hit on one member reads at once in its team's Get_Hull and Get_Health (25 and 75 of 100, averaged)");
    const auto near = [](std::optional<double> value, double want) { return value && *value > want - 1e-6 && *value < want + 1e-6; };
    expect(near(number("solo_hull"), 0.6) && number("solo_health") == number("solo_hull") && near(number("single_hull"), 0.6),
        "TL-09: a one-craft team's Get_Hull and Get_Health read its hit at once, as its craft does");
    expect(near(number("solo_member"), 0.4) && number("solo_member_health") == number("solo_member"),
        "TL-09: a hit on a one-craft team's member reads at once in the team's Get_Hull and Get_Health");
    if (!report) return;

    std::uint64_t sequence = 0;
    const auto tick = session.completed_tick(); // the tick the next step runs
    for (const auto& request : report.value().commands) {
        const auto order = foc::tactical_ai_detail::translate_order(request);
        expect(static_cast<bool>(order), "TL-09: the queued command translates");
        if (!order) return;
        expect(session.submit({{tick, order.value().issuer, ++sequence}, order.value().units, order.value().payload}).has_value(),
            "TL-09: the queued command submits");
    }
    const eawr::sim::InlineExecutor inline_executor;
    expect(session.step(inline_executor).has_value(), "TL-09: the session applies the commands");
    const auto applied = session.durability_state(10);
    expect(applied && applied->hull == units(750) && applied->hardpoints.size() == 3 && applied->hardpoints[0].raw() == 0
        && applied->hardpoints[1] == units(100), "TL-09: the session leaves what the reads answered (hull 750, HP_A destroyed)");
    const auto craft_hull = [&](eawr::sim::EntityId id) { const auto state = session.durability_state(id); return state ? state->hull : units(-1); };
    expect(craft_hull(12) == units(25) && craft_hull(13) == units(75) && craft_hull(14) == units(40),
        "TL-09: the session leaves the craft what the team reads answered (25, 75 and 40)");
    bind();
    call("Read");
    call("Team_Read", {40, 41}, 1);
    const auto later = scripts.value().service(executor);
    expect(later && later.value().diagnostics.empty() && later.value().commands.empty(), "FH-23: the later reads queue nothing");
    expect(number("later") == number("rescued") && number("plain_later") == number("plain_part"),
        "TL-09: the next service reads the same values from the session");
    expect(number("team_later") == number("member_hit") && near(number("solo_later"), 0.4),
        "TL-09: the next service reads the same team values from the session");
}

// WTA-36: the damage response's type queries answer the type's authored minimum and maximum
// attack distances and whether it is a hero.
void type_range_and_hero_bindings() {
    for (const bool hero : {false, true}) {
        World world;
        auto& type = world.host->setup.content.types.front();
        type.hero = hero;
        type.min_attack_distance = ai::real(hero ? 150 : 0);
        auth::ModuleManifest manifest;
        expect(manifest.add("TYPE.LUA", "function Check(a)\n"
            "  local t = a.Get_Type()\n"
            "  hero = t.Is_Hero(); min_range = t.Get_Min_Range(); max_range = t.Get_Max_Range()\n"
            "end\n").has_value(), "WTA-36: type fixture loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) { expect(false, "WTA-36: scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_methods(scripts.value(), world.host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "TYPE.LUA").has_value(), "WTA-36: bindings register");
        auth::ScriptEvent event;
        event.key = {1, auth::first_simulation_producer, 1, 0};
        event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call;
        event.name = "Check";
        event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 10}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "WTA-36: call queues");
        const eawr::platform::ThreadWorkerAdapter executor(1);
        auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.empty(), "WTA-36: the type queries run");
        const auto number = [&](std::string_view name) -> std::optional<double> {
            const auto value = scripts.value().read_global(1, name);
            if (!value || !value.value()) return std::nullopt;
            const auto* found = std::get_if<Real>(&value.value()->data);
            if (found == nullptr) return std::nullopt;
            return std::bit_cast<double>(found->repr);
        };
        expect(number("min_range") == (hero ? 150.0 : 0.0), "WTA-36: Get_Min_Range answers Targeting_Min_Attack_Distance");
        expect(number("max_range") == 500.0, "WTA-36: Get_Max_Range answers Targeting_Max_Attack_Distance");
        const auto answer = scripts.value().read_global(1, "hero");
        expect(answer && answer.value() && std::get_if<bool>(&answer.value()->data) != nullptr
            && std::get<bool>(answer.value()->data) == hero, "WTA-36: Is_Hero answers the type's hero flag");
    }
}


void collect_free_categories() {
    struct Case { std::string arguments; std::vector<eawr::sim::EntityId> members; bool valid; };
    const std::array<Case, 6> cases{{
        {"'Fighter | Corvette'", {10, 12, 16, 19}, true},
        {"", {10, 11, 12, 16, 19}, true},
        {"'None'", {}, true},
        {"123", {}, false},
        {"'Unknown'", {}, false},
        {"'Fighter', 'Bomber'", {}, false},
    }};
    for (const auto& test : cases) for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        World world;
        auto base = world.host->setup.content.types.front();
        world.host->setup.content.types.clear();
        world.host->setup.content.categories = {{"FIGHTER", std::uint64_t{1} << 63}, {"BOMBER", 2},
            {"CORVETTE", 4}, {"NONE", 0}};
        for (std::uint32_t id = 1; id <= 5; ++id) {
            auto type = base;
            type.type_id = id;
            type.category_bits = id == 2 ? 2 : id == 3 ? 4 : id == 5 ? 0 : std::uint64_t{1} << 63;
            type.locomotor = id != 4;
            world.host->setup.content.types.push_back(type);
        }
        world.host->types.clear();
        for (const auto& type : world.host->setup.content.types) world.host->types.emplace(type.type_id, &type);
        base = world.host->setup.content.types.front();
        const auto initial = world.view->units.front();
        world.view->units.clear();
        for (eawr::sim::EntityId id = 10; id <= 18; ++id) {
            auto unit = initial;
            unit.id = id;
            unit.type = id == 11 ? 2 : id == 12 ? 3 : id == 17 ? 4 : id == 18 ? 5 : 1;
            unit.owner = id == 13 ? 1 : 2;
            world.view->units.push_back(unit);
        }
        auto source = initial; source.id = 19;
        source.planetary_weapon = tactical::TacticalInstance::PlanetaryWeaponView{};
        world.view->units.push_back(source);
        ai::Engine engine(world.host, {}, {});
        world.host->engine = &engine;
        auto& player = ai::EngineContractAccess::collect_fixture(engine);
        auth::ModuleManifest manifest;
        expect(manifest.add("COLLECT.LUA", "function Check(tf) tf.Collect_All_Free_Units(" + test.arguments + ") end\n")
            .has_value(), "EX-12: collect fixture loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) { expect(false, "EX-12: collect scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::detail::register_plan_bindings(scripts.value(), world.host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "COLLECT.LUA").has_value(),
            "EX-12: real TaskForce binding registers");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (std::uint64_t repeat = 0; repeat < (test.valid ? 2U : 1U); ++repeat) {
            auth::ScriptEvent event;
            event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, 1, repeat};
            event.target = 1;
            event.kind = auth::ScriptEvent::Kind::call;
            event.name = "Check";
            event.arguments = {auth::Value{auth::Handle{ai::handle_taskforce, 1}}};
            expect(scripts.value().submit_event(std::move(event)).has_value(), "EX-12: collection call queues");
            auto report = scripts.value().service(executor);
            expect(report.has_value(), "EX-12: collection binding runs");
            if (!report) return;
            expect(report.value().diagnostics.empty() == test.valid, "EX-12: invalid category arguments fail");
            if (!test.valid) expect(report.value().commands.empty(), "EX-12: a rejected call stages no collection");
            expect(engine.after_service(report.value()).has_value(), "EX-12: staged collection applies");
            expect(engine.taskforce(1)->units == test.members,
                "EX-12/WSW-47: collection matches free objects independently of firing enablement and never duplicates members");
            expect(player.assigned.at(14) == 99 && !player.assigned.contains(13) && !player.assigned.contains(15)
                && !player.assigned.contains(17) && !player.assigned.contains(18),
                "EX-12: ownership, other assignments/reservations, non-movers and category-none stay excluded");
        }
    }
}


// PL-46: TaskForce.Test_Target_Contrast(boolean), the method stock and mod AI plans call after a conquest. It switches the contrast
// test of the plan's goal on or off; the wrong number or type of parameters is a script error; no goal only warns.
void test_target_contrast_binding() {
    struct Case { std::string call; std::vector<auth::Value> arguments; bool valid; std::optional<bool> disabled; bool goal{true}; };
    const std::array<Case, 6> cases{{
        {"Check1", {auth::Value{false}}, true, true},
        {"Check1", {auth::Value{true}}, true, false},
        {"Check0", {}, false, std::nullopt},
        {"Check2", {auth::Value{false}}, false, std::nullopt},
        {"Check1", {auth::Value::text("no")}, false, std::nullopt},
        {"Check1", {auth::Value{false}}, true, std::nullopt, false},
    }};
    for (const auto& test : cases) for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        World world;
        ai::Engine engine(world.host, {}, {});
        world.host->engine = &engine;
        auto& player = ai::EngineContractAccess::collect_fixture(engine);
        if (test.goal) {
            ai::Goal goal; goal.id = 1; goal.plan = 1; goal.active = true; goal.potential.emplace();
            player.active.push_back(std::move(goal));
        }
        auth::ModuleManifest manifest;
        expect(manifest.add("CONTRAST.LUA", "function Check0(tf) tf.Test_Target_Contrast() end\n"
            "function Check1(tf, v) tf.Test_Target_Contrast(v) end\n"
            "function Check2(tf, v) tf.Test_Target_Contrast(v, v) end\n").has_value(), "PL-46: contrast module loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) { expect(false, "PL-46: scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::detail::register_plan_bindings(scripts.value(), world.host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "CONTRAST.LUA").has_value(), "PL-46: production bindings register");
        auth::ScriptEvent event;
        event.key = {1, auth::first_simulation_producer, 1, 0};
        event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call;
        event.name = test.call;
        event.arguments = {auth::Value{auth::Handle{ai::handle_taskforce, 1}}};
        for (const auto& argument : test.arguments) event.arguments.push_back(argument);
        expect(scripts.value().submit_event(std::move(event)).has_value(), "PL-46: the call queues");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto report = scripts.value().service(executor);
        if (!report) { expect(false, "PL-46: service succeeds"); return; }
        expect(report.value().diagnostics.empty() == test.valid, "PL-46: only one boolean parameter is accepted: " + test.call);
        if (!test.valid) { expect(report.value().commands.empty(), "PL-46: a rejected call stages nothing"); continue; }
        expect(engine.after_service(report.value()).has_value(), "PL-46: the staged operation applies");
        if (test.goal) {
            const auto& potential = player.active.front().potential;
            expect(potential && potential->target_contrast_disabled == test.disabled.value(),
                "PL-46: the boolean switches the potential plan's contrast test (false disables it)");
        }
    }
}

void goal_type_name_binding() {
    // PL-47: the TaskForce method returns the authored name of the goal its plan serves, "" when the goal is gone.
    struct Case { std::string expected; bool goal; bool result; };
    const std::array<Case, 4> cases{{
        {"Corrupt_Planet", true, true},
        {"Sabotage_Planet", true, false},
        {"corrupt_planet", true, false}, // the name keeps its authored case
        {"", false, true},
    }};
    for (const auto& test : cases) for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        World world;
        ai::Engine engine(world.host, {}, {});
        world.host->engine = &engine;
        auto& player = ai::EngineContractAccess::collect_fixture(engine);
        ai::GoalType type;
        type.name = "Corrupt_Planet";
        if (test.goal) {
            player.functions.push_back({&type, "CORRUPT_PLANET", nullptr, {}});
            ai::Goal goal; goal.id = 1; goal.plan = 1; goal.active = true; goal.function = player.functions.size() - 1;
            player.active.push_back(std::move(goal));
        }
        auth::ModuleManifest manifest;
        expect(manifest.add("GOALNAME.LUA", "function Name(tf, expected) tf.Set_Plan_Result(tf.Get_Goal_Type_Name() == expected) end\n").has_value(),
            "PL-47: goal-name module loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) { expect(false, "PL-47: scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::detail::register_plan_bindings(scripts.value(), world.host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "GOALNAME.LUA").has_value(), "PL-47: production bindings register");
        auth::ScriptEvent event;
        event.key = {1, auth::first_simulation_producer, 1, 0};
        event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call;
        event.name = "Name";
        event.arguments = {auth::Value{auth::Handle{ai::handle_taskforce, 1}}, auth::Value::text(test.expected)};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "PL-47: the call queues");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto report = scripts.value().service(executor);
        if (!report) { expect(false, "PL-47: service succeeds"); return; }
        expect(report.value().diagnostics.empty(), "PL-47: Get_Goal_Type_Name is a bound TaskForce method: " + test.expected);
        if (!report.value().diagnostics.empty()) continue;
        expect(engine.after_service(report.value()).has_value(), "PL-47: the staged plan result applies");
        const auto* plan = engine.plan(1);
        expect(plan && plan->result == test.result, "PL-47: the name equals the goal type's authored name (empty without a goal): " + test.expected);
    }
}

// EX-31: an object's accepted Attack_Target gives it new orders; a refused one, and one of an object that cannot move, do not.
void attack_target_new_orders() {
    struct Case { const char* name; tactical::PlayerId target_owner; bool moves; bool accepted; };
    for (const auto& test : {Case{"an enemy", 2, true, true}, Case{"its own side", 1, true, false}, Case{"an ally", 3, true, false},
            Case{"an enemy, from an object that cannot move", 2, false, false}}) {
        World world;
        foc::AiType type;
        type.type_id = 700; type.locomotor = test.moves; type.targeting = true;
        world.host->types.insert_or_assign(type.type_id, &type);
        world.view->players = {{1, 1, 0, {}, {}}, {2, 2, 1, {}, {}}, {3, 1, 2, {}, {}}};
        auto& attacker = world.view->units.front();
        attacker.type = type.type_id;
        attacker.owner = 1;
        auto target = attacker;
        target.id = 11;
        target.owner = test.target_owner;
        world.view->units.push_back(target);
        auth::ModuleManifest manifest;
        expect(manifest.add("ATTACK.LUA", "function Check(attacker, target) attacker.Attack_Target(target) end\n").has_value(),
            "EX-31: the attack module loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        expect(scripts.has_value(), "EX-31: the attack scheduler creates");
        if (!scripts) return;
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_methods(scripts.value(), world.host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "ATTACK.LUA").has_value(), "EX-31: the attack bindings register");
        auth::ScriptEvent event;
        event.key = {1, auth::first_simulation_producer, 1, 0};
        event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call;
        event.name = "Check";
        event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 10}},
            auth::Value{auth::Handle{foc::handle_game_object, 11}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "EX-31: the attack queues");
        auto report = scripts.value().service(eawr::sim::InlineExecutor{});
        expect(report && report.value().diagnostics.empty(), "EX-31: the attack runs");
        if (!report) return;
        std::vector<std::uint64_t> units;
        const auto orders = without_new_orders(report.value().commands, &units);
        expect(orders.size() == 1 && units.size() == (test.accepted ? 1U : 0U),
            std::string("EX-31: new orders of an attack on ") + test.name);
    }
}

void order_destinations() {
    struct Case {
        std::uint32_t receiver;
        std::string method;
        auth::Value target;
        std::vector<eawr::sim::EntityId> members;
        bool valid;
        std::uint64_t object;
        int x, y, z;
        bool command{true};
        bool parent{};
        bool enemy{}; // the named object (11) belongs to an opposing player
    };
    const auto handle = [](std::uint32_t kind, std::uint64_t id) { return auth::Value{auth::Handle{kind, id}}; };
    const auto point = foc::detail::position_value({eawr::sim::math::Fixed::from_integer(7).value(),
        eawr::sim::math::Fixed::from_integer(8).value(), eawr::sim::math::Fixed::from_integer(9).value()});
    const auto force = handle(ai::handle_taskforce, 1);
    const auto object = handle(foc::handle_game_object, 11);
    const auto target = handle(ai::handle_ai_target, 1);
    const auto region = handle(ai::handle_ai_target, 2);
    const std::vector<Case> cases{
        {foc::handle_game_object, "Attack_Move", force, {10, 11}, true, 0, 20, 30, 40},
        {foc::handle_game_object, "Move_To", force, {10, 11}, true, 0, 20, 30, 40},
        {foc::handle_game_object, "Guard_Target", force, {10, 11}, true, 11, 0, 0, 0},
        {foc::handle_game_object, "Guard_Target", force, {10, 11, 12}, true, 12, 0, 0, 0, true, true},
        {foc::handle_game_object, "Guard_Target", object, {10, 11}, true, 0, 30, 40, 50, true, true},
        {foc::handle_game_object, "Guard_Target", force, {10}, true, 0, 10, 20, 30},
        {foc::handle_game_object, "Attack_Move", force, {}, true, 0, 0, 0, 0},
        {foc::handle_game_object, "Guard_Target", force, {}, true, 0, 0, 0, 0},
        {foc::handle_game_object, "Attack_Move", target, {10}, true, 0, 30, 40, 50}, // FH-41: a friendly object is a move to it
        {foc::handle_game_object, "Attack_Move", target, {10}, true, 11, 0, 0, 0, true, false, true},
        {foc::handle_game_object, "Guard_Target", target, {10}, true, 11, 0, 0, 0},
        {foc::handle_game_object, "Move_To", target, {10}, true, 0, 30, 40, 50},
        {foc::handle_game_object, "Attack_Move", region, {10}, true, 0, 0, 0, 0},
        {foc::handle_game_object, "Guard_Target", point, {10}, true, 0, 7, 8, 9},
        {foc::handle_game_object, "Attack_Move", object, {10}, true, 0, 30, 40, 50}, // FH-41: a friendly object is a move to it
        {foc::handle_game_object, "Attack_Move", object, {10}, true, 11, 0, 0, 0, true, false, true},
        {foc::handle_game_object, "Attack_Target", object, {10}, true, 11, 0, 0, 0},
        {foc::handle_game_object, "Attack_Target", target, {10}, true, 11, 0, 0, 0},
        {foc::handle_game_object, "Attack_Target", region, {10}, false, 0, 0, 0, 0},
        {foc::handle_game_object, "Attack_Target", force, {10}, false, 0, 0, 0, 0},
        {foc::handle_game_object, "Attack_Target", point, {10}, false, 0, 0, 0, 0},
        {ai::handle_taskforce, "Attack_Target", object, {10}, true, 11, 0, 0, 0},
        {ai::handle_taskforce, "Attack_Target", target, {10}, true, 11, 0, 0, 0},
        {ai::handle_taskforce, "Attack_Target", region, {10}, true, 0, 0, 0, 0},
        {ai::handle_taskforce, "Attack_Target", force, {10}, false, 0, 0, 0, 0},
        {ai::handle_taskforce, "Attack_Target", point, {10}, false, 0, 0, 0, 0},
        {foc::handle_game_object, "Attack_Move", handle(foc::handle_game_object, 10), {10}, true, 0, 10, 20, 30},
        {foc::handle_game_object, "Attack_Move", handle(ai::handle_ai_target, 3), {10}, false, 0, 0, 0, 0},
        {foc::handle_game_object, "Attack_Move", auth::Value{}, {10}, false, 0, 0, 0, 0},
        {ai::handle_taskforce, "Attack_Move", force, {10, 11}, true, 0, 20, 30, 40},
        {ai::handle_taskforce, "Guard_Target", force, {11}, true, 11, 0, 0, 0},
        {ai::handle_taskforce, "Guard_Target", force, {10, 11}, true, 999, 0, 0, 0},
        {ai::handle_taskforce, "Guard_Target", point, {10}, false, 0, 0, 0, 0},
        {ai::handle_taskforce, "Guard_Target", auth::Value{}, {10}, false, 0, 0, 0, 0},
        {ai::handle_taskforce, "Guard_Target", handle(ai::handle_ai_target, 99), {10}, true, 0, 0, 0, 0, false},
        {ai::handle_taskforce, "Guard_Target", handle(ai::handle_ai_target, 3), {10}, true, 0, 0, 0, 0, false},
        {ai::handle_taskforce, "Guard_Target", force, {}, true, 0, 0, 0, 0, false},
        // #12265 (EX-51): a call that takes a position takes an AI target and a TaskForce too.
        {foc::handle_game_object, "Turn_To_Face", object, {10}, true, 0, 30, 40, 50},
        {foc::handle_game_object, "Turn_To_Face", point, {10}, true, 0, 7, 8, 9},
        {foc::handle_game_object, "Turn_To_Face", target, {10}, true, 0, 30, 40, 50},
        {foc::handle_game_object, "Turn_To_Face", target, {10}, true, 0, 30, 40, 50, true, false, true},
        {foc::handle_game_object, "Turn_To_Face", region, {10}, true, 0, 0, 0, 0},
        {foc::handle_game_object, "Turn_To_Face", force, {10, 11}, true, 0, 20, 30, 40},
        {foc::handle_game_object, "Turn_To_Face", handle(ai::handle_ai_target, 3), {10}, false, 0, 0, 0, 0},
        {foc::handle_game_object, "Turn_To_Face", handle(ai::handle_ai_target, 99), {10}, false, 0, 0, 0, 0},
        {foc::handle_game_object, "Turn_To_Face", auth::Value{}, {10}, false, 0, 0, 0, 0},
        {foc::handle_game_object, "Teleport", target, {10}, true, 0, 30, 40, 50},
        {foc::handle_game_object, "Teleport", force, {10, 11}, true, 0, 20, 30, 40},
    };
    for (const auto& test : cases) {
      std::optional<std::uint64_t> random_member;
      for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        World world;
        auto& first = world.view->units.front();
        first.position = {eawr::sim::math::Fixed::from_integer(10).value(), eawr::sim::math::Fixed::from_integer(20).value(),
            eawr::sim::math::Fixed::from_integer(30).value()};
        auto second = first;
        if (test.parent) first.squadron = 11;
        second.id = 11;
        second.position = {eawr::sim::math::Fixed::from_integer(30).value(), eawr::sim::math::Fixed::from_integer(40).value(),
            eawr::sim::math::Fixed::from_integer(50).value()};
        if (test.enemy) second.owner = static_cast<eawr::sim::tactical::PlayerId>(first.owner + 1);
        world.view->units.push_back(second);
        second.id = 12;
        world.view->units.push_back(second);
        ai::Engine engine(world.host, {}, {});
        world.host->engine = &engine;
        ai::EngineContractAccess::order_fixture(engine, test.members);
        auth::ModuleManifest manifest;
        expect(manifest.add("ORDER.LUA", "function Check(receiver, target) receiver." + test.method + "(target) end\n")
            .has_value(), "FH-41/EX-32: order module loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) { expect(false, "FH-41/EX-32: scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::detail::register_plan_bindings(scripts.value(), world.host, errors);
        foc::tactical_ai_detail::register_methods(scripts.value(), world.host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "ORDER.LUA").has_value(),
            "FH-41/EX-32: production bindings register");
        auth::ScriptEvent event;
        event.key = {1, auth::first_simulation_producer, 1, 0};
        event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call;
        event.name = "Check";
        event.arguments = {handle(test.receiver, test.receiver == ai::handle_taskforce ? 1 : 10), test.target};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "FH-41/EX-32: order queues");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto report = scripts.value().service(executor);
        if (!report) { expect(false, "FH-41/EX-32: service succeeds"); return; }
        const auto label = test.method + " receiver=" + std::to_string(test.receiver);
        expect(report.value().diagnostics.empty() == test.valid, "FH-41/EX-32: permitted/rejected conversions: " + label);
        std::vector<std::uint64_t> new_orders;
        const auto staged = without_new_orders(report.value().commands, &new_orders);
        expect(staged.size() == (test.valid && test.command ? 1U : 0U),
            "FH-41/EX-32: rejected/dead destinations stage no orders: " + label);
        expect(new_orders == (!staged.empty() && test.receiver == foc::handle_game_object && test.method != "Attack_Target"
                ? std::vector<std::uint64_t>{10} : std::vector<std::uint64_t>{}),
            "EX-31: an object's own movement order, not a TaskForce's or a refused Attack_Target, stages new orders: " + label);
        if (staged.empty()) continue;
        const auto& args = staged.front().arguments;
        if (test.receiver == ai::handle_taskforce) {
            expect(args.size() == 4, "EX-32: TaskForce stages one movement block");
            if (args.size() != 4) continue;
            if (test.object != 0) {
                const auto member = std::get<auth::Handle>(args[3].data).id;
                if (test.object == 999) {
                    if (!random_member) random_member = member;
                    expect((member == 10 || member == 11) && member == *random_member,
                        "EX-32: random member selection is equal on 1/2/4/8 workers");
                } else expect(member == test.object, "EX-32: guard retains member");
            }
            else {
                const auto& coordinates = std::get<std::vector<auth::Value>>(args[3].data);
                expect(coordinates.size() == 3 && std::get<Real>(coordinates[0].data) == ai::real(test.x)
                    && std::get<Real>(coordinates[1].data) == ai::real(test.y)
                    && std::get<Real>(coordinates[2].data) == ai::real(test.z), "EX-32: attack-move takes centroid");
            }
        } else if (test.object != 0) {
            expect(args.size() == 3 && std::get<auth::Handle>(args[2].data).id == test.object, "FH-41: follow object");
        } else {
            expect(args.size() == 5 && std::get<Real>(args[2].data) == ai::real(test.x)
                && std::get<Real>(args[3].data) == ai::real(test.y) && std::get<Real>(args[4].data) == ai::real(test.z),
                "FH-41: movement/attack-move/guard takes point: " + label);
        }
    }
    }
}


void special_weapon_bindings() {
    namespace tactical = eawr::sim::tactical;
    namespace math = eawr::sim::math;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
      for (const int state : {0, 1, 2, 3, 4, 5}) {
        World world;
        auto& type = world.host->setup.content.types.front();
        type.space_special_weapon = true;
        type.locomotor = false;
        auto& source = world.view->units.front();
        source.planetary_weapon = tactical::TacticalInstance::PlanetaryWeaponView{};
        source.planetary_weapon->valid_targets = state == 3 ? 1 : 2;
        source.planetary_weapon->readiness = math::Fixed::from_raw(state == 2 ? math::Fixed::scale - 1 : math::Fixed::scale);
        auto enemy = source;
        enemy.id = 11; enemy.owner = state == 4 ? 2 : 1;
        enemy.planetary_weapon.reset(); enemy.visible_to = 0;
        enemy.position.x = math::Fixed::from_integer(100000).value();
        world.view->units.push_back(enemy);
        tactical::EconomyView account; account.player = 2; account.special_weapons_enabled = state != 1;
        world.host->snapshot = std::make_shared<tactical::TacticalSnapshot>(0,
            std::vector<tactical::SnapshotPlayer>{}, std::vector<tactical::TacticalInstance>{},
            std::vector<tactical::Event>{}, std::vector<tactical::CombatEvent>{}, std::vector<tactical::Projectile>{},
            std::nullopt, std::vector<tactical::SpinningCraft>{}, std::vector<tactical::SquadronTarget>{},
            std::vector<tactical::Squadron>{}, std::vector<tactical::EconomyView>{account});
        ai::Engine engine(world.host, {}, {});
        world.host->engine = &engine;
        ai::EngineContractAccess::order_fixture(engine, {10});
        auth::ModuleManifest manifest;
        expect(manifest.add("SPECIAL.LUA", "function Check(tf, object, target, player)\n"
            "tf_result = tf.Fire_Special_Weapon('SHIP', target)\n"
            "object_result = object.Fire_Special_Weapon(target, player)\nend\n").has_value(), "WSW: binding fixture loads");
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) { expect(false, "WSW: scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::detail::register_plan_bindings(scripts.value(), world.host, errors);
        foc::tactical_ai_detail::register_methods(scripts.value(), world.host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "SPECIAL.LUA").has_value(), "WSW: bindings register");
        auth::ScriptEvent event;
        event.key = {1, auth::first_simulation_producer, 1, 0}; event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
        event.arguments = {auth::Value{auth::Handle{ai::handle_taskforce, 1}},
            auth::Value{auth::Handle{foc::handle_game_object, 10}},
            auth::Value{auth::Handle{state == 5 ? foc::handle_game_object : ai::handle_ai_target, state == 5 ? 11U : 1U}},
            auth::Value{auth::Handle{foc::handle_player, 2}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "WSW: calls queue");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.empty(), "WSW: both routes service cleanly");
        if (!report) return;
        const bool accepted = state == 0 || state == 5;
        expect(report.value().commands.size() == (accepted ? 2U : 0U), "WSW-14/16: full readiness, permission, category and relationship gates");
        for (const auto& command : report.value().commands) {
            auto order = foc::tactical_ai_detail::translate_order(command);
            expect(order && std::holds_alternative<tactical::SpecialFirePayload>(order.value().payload), "WSW: staged request translates");
            if (!order) continue;
            const auto& payload = std::get<tactical::SpecialFirePayload>(order.value().payload);
            expect(payload.target == 11 && order.value().units == std::vector<eawr::sim::EntityId>{10}, "WSW: source and resolved target retained");
            expect(payload.admission == (command.sequence == 0 ? tactical::SpecialFireAdmission::ai_taskforce : tactical::SpecialFireAdmission::ai_object),
                "WSW: distinct replay admission retained");
        }
        const auto tf_result = scripts.value().read_global(1, "tf_result");
        const auto object_result = scripts.value().read_global(1, "object_result");
        expect(tf_result && tf_result.value() && (accepted ? std::holds_alternative<auth::Handle>(tf_result.value()->data)
            : std::holds_alternative<bool>(tf_result.value()->data) && !std::get<bool>(tf_result.value()->data)), "WSW-41: handle/false contract");
        expect(object_result && (accepted ? object_result.value().has_value() && std::holds_alternative<auth::Handle>(object_result.value()->data)
            : object_result.value().has_value() && std::holds_alternative<std::monostate>(object_result.value()->data)), "WSW-40: handle/nil contract");
        expect(world.view->units.front().planetary_weapon->state == tactical::SpecialWeaponState{}, "WSW: bindings leave frozen state unchanged");
      }
    }
}


void manual_special_weapon_binding() {
    namespace tactical = eawr::sim::tactical;
    namespace math = eawr::sim::math;
    for (const int state : {0, 1, 2, 3, 4, 5, 6, 7, 8}) {
        World world;
        world.host->setup.content.types.front().star_base = true;
        auto enemy = world.view->units.front(); enemy.id = 11; enemy.owner = 1;
        world.view->units.push_back(enemy);
        tactical::TacticalInstance source, target;
        source.entity_id = 10; source.type_id = 1; source.owner = 2; source.team = 2;
        target.entity_id = 11; target.type_id = 1; target.owner = state == 4 ? 2 : 1; target.team = target.owner;
        source.fixed_transform = math::to_matrix(math::identity_quat(), {}).value();
        target.fixed_transform = math::to_matrix(math::identity_quat(), {math::Fixed::from_integer(state == 6 ? 2000 : 500).value(), {}, {}}).value();
        target.category_bits = 2; target.visible_to = state == 5 ? 0 : 3;
        auto profile = std::make_shared<tactical::WeaponProfile>();
        profile->hardpoint = 0; profile->requires_manual_target = true; profile->range = math::Fixed::from_integer(1000).value();
        profile->category_restrictions = state == 7 ? 2 : 0; profile->shot.emplace();
        tactical::ManualWeaponView gun;
        gun.available = state != 3; gun.countdown = state == 1 ? 1U : 0U; gun.target = state == 2 ? 11U : 0U;
        gun.admission_profile = profile;
        if (state != 8) source.manual_weapons.push_back(gun);
        tactical::EconomyView account; account.player = 2; account.special_weapons_enabled = true;
        tactical::ManualPlayerClock clock; clock.last_fired_frame = 599; clock.cooldown_frames = 3600;
        world.host->snapshot = std::make_shared<tactical::TacticalSnapshot>(600,
            std::vector<tactical::SnapshotPlayer>{{1, 1, false}, {2, 2, false}}, std::vector<tactical::TacticalInstance>{source, target},
            std::vector<tactical::Event>{}, std::vector<tactical::CombatEvent>{}, std::vector<tactical::Projectile>{},
            std::nullopt, std::vector<tactical::SpinningCraft>{}, std::vector<tactical::SquadronTarget>{},
            std::vector<tactical::Squadron>{}, std::vector<tactical::EconomyView>{account}, std::vector<tactical::PadView>{},
            std::vector<tactical::PlayerQuit>{}, nullptr, nullptr, std::vector<std::pair<tactical::PlayerId, tactical::ManualPlayerClock>>{{2, clock}});
        auth::ModuleManifest manifest;
        expect(manifest.add("MANUAL.LUA", "function Check(object, target, player) result = object.Fire_Special_Weapon(target, player) end\n").has_value(), "WSW-40: station fixture loads");
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) return;
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_methods(scripts.value(), world.host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "MANUAL.LUA").has_value(), "WSW-40: object binding registers");
        auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, 1, 0}; event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
        event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 10}}, auth::Value{auth::Handle{foc::handle_game_object, 11}},
            auth::Value{auth::Handle{foc::handle_player, 2}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "WSW-40: station call queues");
        const eawr::sim::InlineExecutor executor;
        const auto report = scripts.value().service(executor);
        expect(report && (state == 8 ? report.value().diagnostics.size() == 1 : report.value().diagnostics.empty())
            && report.value().commands.size() == (state == 0 ? 1U : 0U),
            "WSW-17/18/40: station uses frozen gun/target gates while human clock recharges");
        if (state == 8 && report) expect(report.value().diagnostics.front().message == "Station has no manual special gun",
            "WSW-40: missing gun warns and returns nil");
        const auto result = scripts.value().read_global(1, "result");
        expect(result && (state == 0 ? result.value().has_value() && std::holds_alternative<auth::Handle>(result.value()->data)
            : result.value().has_value() && std::holds_alternative<std::monostate>(result.value()->data)), "WSW-40: station returns its handle only for an admitted assignment");
    }
}


// HA-01, HA-03, HA-05: a plan that admits heroes never chooses a hero candidate (a named or generic hero with an
// object script, such as the Millennium Falcon); one that denies heroes takes it through its team, and a hero without
// an object script (Thrawn's Admonitor) is an ordinary unit.
void hero_candidates() {
    World world;
    auto& type = world.host->setup.content.types.front();
    type.hero = true;
    const auto plan_globals = [](bool deny) {
        std::vector<auth::Value> taskforce{auth::Value::text("MainForce")};
        if (deny) taskforce.push_back(auth::Value::text("DenyHeroAttach"));
        taskforce.push_back(auth::Value::text("SHIP = 1"));
        auth::ValueList globals{auth::Value::text("SPACE_SCOUT"),
            auth::Value{std::vector<auth::Value>{auth::Value{std::move(taskforce)}}}};
        globals.resize(10);
        globals[2] = auth::Value{true};
        return globals;
    };
    const auto choose = [&](bool deny) {
        std::vector<std::string> notes;
        const auto definition = ai::build_plan(*world.host, "scout", "scout.lua", plan_globals(deny), notes);
        expect(definition && definition.value().allow_heroes == !deny, "HA-01: DenyHeroAttach clears the plan's hero permission");
        if (!definition) return std::optional<std::vector<eawr::sim::EntityId>>{};
        ai::Engine engine(world.host, {}, {definition.value()});
        ai::PlayerAi player; player.player = 2;
        ai::PotentialPlan potential;
        if (!ai::EngineContractAccess::selection(engine, player, potential, 7)) return std::optional<std::vector<eawr::sim::EntityId>>{};
        return std::optional{potential.freestore};
    };
    const auto before = foc::tactical_ai_detail::native_configuration(world.host->setup);
    expect(choose(false) == std::vector<eawr::sim::EntityId>{10}, "HA-03: a hero without an object script is an ordinary unit");
    type.hero_candidate = true;
    const auto after = foc::tactical_ai_detail::native_configuration(world.host->setup);
    expect(before && after && before.value() != after.value(), "HA-03: a hero candidate binds the AI configuration identity");
    expect(!choose(false), "HA-05: a plan that admits heroes never chooses a scripted hero");
    expect(choose(true) == std::vector<eawr::sim::EntityId>{10}, "HA-01: a plan that denies heroes takes the hero through its team");
    world.host->setup.perception.campaign_game = true;
    expect(!choose(false), "HA-03: in a campaign battle a hero in the free store is still a candidate");
    world.host->setup.perception.campaign_game = false;
    // HA-03 (#12781): a type without a script of its own is a candidate only while its live object runs its object script.
    type.hero_candidate = false; type.hero_object_script = true; type.lua_script = "HERO";
    const auto untagged = foc::tactical_ai_detail::native_configuration(world.host->setup);
    expect(untagged && after && untagged.value() != after.value(), "HA-03: the type script binds the AI configuration identity");
    for (const bool campaign : {false, true}) {
        world.host->setup.perception.campaign_game = campaign;
        world.host->ended_object_scripts.clear();
        expect(!choose(false), "HA-03: a live hero whose object script runs is a candidate");
        expect(choose(true) == std::vector<eawr::sim::EntityId>{10}, "HA-01: a plan that denies heroes takes that hero too");
        world.host->ended_object_scripts = {10};
        expect(choose(false) == std::vector<eawr::sim::EntityId>{10}, "HA-03: a hero whose object script ended is an ordinary unit");
        type.hero_candidate = true;
        expect(!choose(false), "HA-03: the type's own script answers when the object's has ended");
        type.hero_candidate = false;
        world.host->ended_object_scripts.clear();
        world.host->omitted_object_scripts = {"Data/Scripts/GameObject/HERO.lua"};
        expect(choose(false) == std::vector<eawr::sim::EntityId>{10}, "SOS-46: a script that never loaded is no object script");
        world.host->omitted_object_scripts.clear();
    }
    {
        // A squadron answers through its first craft's script, not through its container's identity.
        auto& unit = world.view->units.front();
        auto craft = unit; craft.id = 12; craft.craft = true; craft.squadron = 10;
        unit.container = true; unit.members = {12};
        world.view->units.push_back(craft);
        world.host->ended_object_scripts = {10};
        expect(!choose(false), "HA-03: a squadron is a candidate while its first craft's script runs");
        world.host->ended_object_scripts = {12};
        expect(choose(false) == std::vector<eawr::sim::EntityId>{10}, "HA-03: a squadron whose craft's script ended is ordinary");
        world.view->units.pop_back();
        world.view->units.front().container = false; world.view->units.front().members.clear();
    }
    world.host->ended_object_scripts.clear();
    world.host->setup.perception.campaign_game = false;
    type.hero_candidate = true; type.hero_object_script = false; type.lua_script.clear();
    {
        // An ordinary unit of another type in the same team is chosen instead.
        foc::AiType ship = world.host->setup.content.types.front();
        ship.type_id = 2; ship.name = "SHIP_TWO"; ship.hero = false; ship.hero_candidate = false;
        world.host->setup.content.types.push_back(ship);
        world.host->types.clear(); world.host->types_by_name.clear();
        for (const foc::AiType& entry : world.host->setup.content.types) {
            world.host->types.emplace(entry.type_id, &entry);
            world.host->types_by_name.emplace(entry.name, &entry);
        }
        auto other = world.view->units.front(); other.id = 11; other.type = 2;
        world.view->units.push_back(other);
        std::vector<std::string> notes;
        auto globals = plan_globals(false);
        globals[1] = auth::Value{std::vector<auth::Value>{auth::Value{std::vector<auth::Value>{
            auth::Value::text("MainForce"), auth::Value::text("SHIP | SHIP_TWO = 1, 2")}}}};
        const auto definition = ai::build_plan(*world.host, "scout", "scout.lua", globals, notes);
        expect(definition.has_value(), "HA-05: the two-type plan builds");
        if (!definition) return;
        ai::Engine engine(world.host, {}, {definition.value()});
        ai::PlayerAi player; player.player = 2;
        ai::PotentialPlan potential;
        expect(ai::EngineContractAccess::selection(engine, player, potential, 7) && potential.freestore == std::vector<eawr::sim::EntityId>{11},
            "HA-05: a team with room for both takes only the ordinary unit beside the refused hero");
    }
}

void special_weapon_attachment() {
    namespace tactical = eawr::sim::tactical;
    World world;
    auto& type = world.host->setup.content.types.front();
    type.locomotor = false; type.space_special_weapon = true;
    world.view->units.front().planetary_weapon = tactical::TacticalInstance::PlanetaryWeaponView{};
    world.view->units.front().planetary_weapon->readiness = eawr::sim::math::Fixed::from_raw(eawr::sim::math::Fixed::scale);
    const auto plan_globals = [](bool deny) {
        std::vector<auth::Value> taskforce{auth::Value::text("MainForce")};
        if (deny) taskforce.push_back(auth::Value::text("DenySpecialWeaponAttach"));
        taskforce.push_back(auth::Value::text("SHIP = 1"));
        auth::ValueList globals{auth::Value::text("GROUND_TO_SPACE_DAMAGE"),
            auth::Value{std::vector<auth::Value>{auth::Value{std::move(taskforce)}}}};
        globals.resize(10);
        globals[2] = auth::Value{true};
        return globals;
    };
    const auto publish = [&](bool enabled, std::vector<tactical::Event> events = {}) {
        tactical::EconomyView account; account.player = world.view->units.front().owner; account.special_weapons_enabled = enabled;
        world.host->snapshot = std::make_shared<tactical::TacticalSnapshot>(1,
            std::vector<tactical::SnapshotPlayer>{}, std::vector<tactical::TacticalInstance>{}, std::move(events),
            std::vector<tactical::CombatEvent>{}, std::vector<tactical::Projectile>{}, std::nullopt,
            std::vector<tactical::SpinningCraft>{}, std::vector<tactical::SquadronTarget>{},
            std::vector<tactical::Squadron>{}, std::vector<tactical::EconomyView>{account});
    };
    // HA-01/WSW-47: DenySpecialWeaponAttach clears the plan's extra-attach permission, but a source
    // its team lists stays admitted (the stock planetary plans deny and list their source); the
    // match's superweapon admission is the gate.
    for (const auto& [deny, admitted] : {std::pair{true, true}, std::pair{false, true}, std::pair{false, false}}) {
        world.host->setup.allow_special_weapons = admitted;
        std::vector<std::string> notes;
        const auto definition = ai::build_plan(*world.host, "ground", "ground.lua", plan_globals(deny), notes);
        expect(definition && definition.value().allow_special_weapons == !deny, "HA-01: DenySpecialWeaponAttach clears the extra attach");
        const bool allow = admitted;
        if (!definition) return;
        ai::Engine engine(world.host, {}, {definition.value()});
        ai::PlayerAi player; player.player = 2;
        ai::PotentialPlan potential;
        publish(false);
        expect(!ai::EngineContractAccess::selection(engine, player, potential, 7),
            "WSW-47: disabled source stays unavailable to proposal selection");
        publish(true);
        potential = {};
        expect(ai::EngineContractAccess::selection(engine, player, potential, 7) == allow,
            "WSW-34/47: unlock makes the nonmoving source eligible for the first shot in a permitting plan");
        if (allow) expect(potential.freestore == std::vector<eawr::sim::EntityId>{10} && potential.sources == std::vector<std::uint8_t>{0},
            "WSW-47: attachment keeps the live source identity without purchase");
        world.view->units.front().planetary_weapon->readiness = eawr::sim::math::Fixed::from_raw(eawr::sim::math::Fixed::scale - 1);
        potential = {};
        expect(!ai::EngineContractAccess::selection(engine, player, potential, 7), "WSW-47: charging source cannot enter a new proposal");
        world.view->units.clear();
        potential = {};
        expect(!ai::EngineContractAccess::selection(engine, player, potential, 7), "WSW-47: absent source is never manufactured");
        ai::ViewUnit source; source.id = 10; source.type = 1; source.owner = 2;
        source.planetary_weapon = tactical::TacticalInstance::PlanetaryWeaponView{};
        source.planetary_weapon->readiness = eawr::sim::math::Fixed::from_raw(eawr::sim::math::Fixed::scale);
        world.view->units.push_back(source);
    }
    world.host->setup.allow_special_weapons = true;
    auth::ModuleManifest manifest;
    expect(manifest.add("ONLINE.LUA", "function Default_Special_Weapon_Online(tf, object) online = object end\n").has_value(), "WSW-37: online handler loads");
    auth::SessionConfig config; config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
    if (!scripts) return;
    expect(scripts.value().create_instance(1, "ONLINE.LUA").has_value(), "WSW-37: online instance starts");
    const eawr::sim::InlineExecutor executor;
    expect(scripts.value().service(executor).has_value(), "WSW-37: online handler definition executes");
    ai::Engine engine(world.host, {}, {ai::PlanDef{}});
    world.view->units.front().owner = 1; // event_force creates a player 1 plan.
    ai::EngineContractAccess::event_force(engine, scripts.value(), {10});
    publish(false);
    expect(ai::EngineContractAccess::run_events(engine).empty() && engine.taskforce(1)->units == std::vector<eawr::sim::EntityId>{10},
        "WSW-34/37: disabled recharge remains attached without a fabricated online signal");
    tactical::Event event;
    event.kind = tactical::EventKind::special_weapon_ready; event.unit = 10;
    publish(true, {event});
    const auto events = ai::EngineContractAccess::run_events(engine);
    expect(events.size() == 1 && events.front().name == "Default_Special_Weapon_Online"
        && engine.taskforce(1)->units == std::vector<eawr::sim::EntityId>{10},
        "WSW-34/37: re-enable online event reaches the retained source's plan");
}


void plan_definition_paths() {
    World world;
    const std::string path = "Data/Scripts/AI/ai_plan_expansiongeneric_generatemagiccashdrop.lua";
    const std::map<std::string, std::string> modules{{path, R"LUA(
function Base_Definitions()
    Category = "Skirmish_Generate_Magic_Cash_Drop_Space"
    TaskForce = { { "CashForce", "MinimumTotalSize = 0" } }
    MagicPlan = true
    IgnoreTarget = true
    AllowFreeStoreUnits = false
end
)LUA"}};
    std::vector<std::string> notes;
    ai::AiData catalog;
    catalog.goals.try_emplace("SKIRMISH_GENERATE_MAGIC_CASH_DROP_SPACE");
    const auto plans = foc::tactical_ai_detail::load_plans(world.host, catalog, modules, notes);
    expect(plans && plans.value().size() == 1,
        "L-03a / PL-10: an admitted plan outside SpaceMode loads from its logical path");
    if (!plans || plans.value().size() != 1) return;
    const auto& plan = plans.value().front();
    expect(plan.module == path && plan.magic && plan.ignore_target && !plan.allow_free_store
        && plan.goals == std::vector<std::string>{"SKIRMISH_GENERATE_MAGIC_CASH_DROP_SPACE"},
        "PL-10: root-level cash definition retains its category and flags");
    expect(std::none_of(notes.begin(), notes.end(), [](const auto& note) {
        return note.starts_with("ai_plan_expansiongeneric_generatemagiccashdrop:");
    }), "L-03a: the cash plan has no module-resolution diagnostic");
    // A mod gives two plans the same goal. An unrelated root plan opens MODB's CRC bucket first.
    const std::map<std::string, std::string> mod{
        {"Data/Scripts/AI/SpaceMode/ModA.lua", modules.at(path)},
        {"Data/Scripts/AI/SpaceMode/ModB.lua", modules.at(path)},
        {"Data/Scripts/AI/d.lua", "function Base_Definitions() Category='Other' TaskForce={{'Team'}} end"},
        {"Data/Scripts/AI/LandMode/L.lua", modules.at(path)},
        {"Data/Scripts/AI/LandMode/Helper.lua", "return 1"}};
    const std::set<std::string> selected{plan.goals.front()};
    std::vector<std::string> registered;
    catalog.goals.try_emplace("OTHER");
    const auto kept = foc::tactical_ai_detail::load_plans(world.host, catalog, mod, notes, &selected, nullptr, &registered);
    const std::vector<std::string> candidates{"MODA", "MODB"};
    expect(kept && kept.value().size() == 2 && registered == std::vector<std::string>{"D", "MODA", "MODB", "L"}
        && ai::plan_walk_order(candidates) == std::vector<std::size_t>{0, 1}
        && ai::loaded_plan_walk(registered, candidates) == std::vector<std::size_t>{1, 0},
        "PL-01: register across modes before selecting goals and retain the full walk for a shared goal");
    const std::set<std::string> unrelated{"ANOTHER_SPACE_GOAL"};
    notes.clear();
    const auto filtered = foc::tactical_ai_detail::load_plans(world.host, catalog, modules, notes, &unrelated);
    expect(filtered && filtered.value().empty() && notes.size() == 1
        && notes.front() == "AI selected space plan definitions loaded=0, outside selection=1",
        "AI-16: unselected definition categories are counted before force validation");
    // #9246: a caller that publishes `notes` as battle diagnostics takes the count apart, so a clean load publishes nothing.
    notes.clear();
    std::vector<std::string> summary;
    const auto separated = foc::tactical_ai_detail::load_plans(world.host, catalog, modules, notes, &unrelated, &summary);
    expect(separated && notes.empty() && summary.size() == 1
        && summary.front() == "AI selected space plan definitions loaded=0, outside selection=1",
        "AI-16: the selection count is kept apart from the definition faults a caller publishes");

    const std::map<std::string, std::string> unknown{
        {"Data/Scripts/AI/Absent.lua", R"(function Base_Definitions()
            Category = "Missing|Absent"
            TaskForce = { { "Force", "MinimumTotalSize = 0" } }
        end)"},
        {"Data/Scripts/AI/Mixed.lua", R"(function Base_Definitions()
            Category = "Missing|Known"
            TaskForce = { { "Force", "MinimumTotalSize = 0" } }
        end)"}};
    notes.clear();
    catalog.goals.try_emplace("KNOWN");
    const auto known_only = foc::tactical_ai_detail::load_plans(world.host, catalog, unknown, notes);
    expect(known_only && known_only.value().size() == 1 && known_only.value().front().module.ends_with("Mixed.lua")
        && std::any_of(notes.begin(), notes.end(), [](const auto& note) { return note.starts_with("Absent: no known goal"); }),
        "PL-02: an unknown-only plan leaves a diagnostic and no slot, a mixed category still registers");
}


// #11879: Is_Multiplayer_Mode is the battle's own agreed fact, through the production host the viewer and the headless runner
// mount: an AI script shaped like the retail give-up scripts reveals the map to the local player in a local skirmish only.
void network_match_mode_contract() {
    namespace fs = std::filesystem;
    namespace tac = eawr::sim::tactical;
    const auto root = fs::temp_directory_path() / ("eawr-network-mode-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { fs::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{root};
    const auto write = [&](const std::string& path, const std::string& text) {
        const auto file = root / path;
        fs::create_directories(file.parent_path());
        std::ofstream out(file, std::ios::binary); out << text;
        if (!out) throw std::runtime_error("cannot write network mode fixture");
    };
    write("xml/ai/players/controller.xml", R"XML(<AIPlayerType><Name>Custom</Name>
        <SpaceFreeStoreScript>CustomFree</SpaceFreeStoreScript></AIPlayerType>)XML");
    write("xml/ai/perceptualequations/custom.xml", "<Equations><Score>1</Score></Equations>");
    write("xml/difficultyadjustments.xml", "<Root/>");
    write("xml/gameconstants.xml", "<Root/>");
    write("xml/enum/aigoalcategorytype.xml", "<EnumDefinition><Offensive>1</Offensive></EnumDefinition>");
    for (const auto name : {"PGCommands", "PGBaseDefinitions", "PGBase", "PGDebug", "PGEvents", "PGTaskForce"})
        write(std::string("scripts/library/") + name + ".lua", "");
    write("scripts/library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes = {} FriendlyContrastTypes = {} end");
    write("scripts/freestore/CustomFree.lua", R"LUA(
at_load = Is_Multiplayer_Mode()
function Base_Definitions() ServiceRate = 0; UnitServiceRate = 0; passes = 0 end
function main()
    while true do
        passes = passes + 1
        if passes == 8 and at_load == Is_Multiplayer_Mode() and not Is_Multiplayer_Mode() then
            FogOfWar.Reveal_All(Find_Player("local"))
        end
        coroutine.yield(true)
    end
end
)LUA");
    const std::array mounts{eawr::vfs::MountSpec{"mod", root, "data", {}}};
    auto files = eawr::vfs::Vfs::mount(mounts);
    expect(files.has_value(), "#11879: the script fixture mounts");
    if (!files) return;
    skirmish::SkirmishStart start;
    skirmish::StartInputs inputs;
    for (const auto* name : {"FIRST", "SECOND", "THIRD"}) {
        skirmish::StartFaction faction; faction.name = name; faction.playable = true; faction.basic_ai = "Custom";
        inputs.factions.push_back(std::move(faction));
        skirmish::StartPlayer player;
        const auto id = static_cast<tac::PlayerId>(inputs.factions.size());
        player.player = {id, id, id, tac::player_flag_commandable};
        player.faction = name; player.lobby = true; player.human = id != 3;
        start.players.push_back(std::move(player));
        start.setup.players.push_back({id, id, id, tac::player_flag_commandable});
    }
    // As in the viewer, the AI is mounted from the plain start; only the session's own setup carries the network facts.
    auto ai = eawr::platform::live_ai(start, inputs, {}, files.value());
    expect(ai.has_value(), "#11879: the production AI host mounts" + (ai ? std::string{} : ": " + ai.error().message));
    if (!ai) return;
    const auto reveals = [](const auth::ScriptedTacticalSession& session) {
        const auto commands = session.world().record().commands;
        return std::count_if(commands.begin(), commands.end(), [](const auto& command) { return command.key.player_id != 0; });
    };
    struct Case { const char* name; bool network; std::ptrdiff_t reveals; };
    for (const Case row : {Case{"a local skirmish", false, 1}, Case{"a network match", true, 0}}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto battle = start.setup;
            if (row.network) battle.departure_policy = tac::MultiplayerDeparturePolicy{{1, 2}};
            const std::string name = std::string("#11879: ") + row.name + ", workers=" + std::to_string(workers);
            const auto run = [&](const unsigned restore_at) -> std::optional<std::vector<std::string>> {
                auto world = tac::TacticalSession::create(battle);
                if (!world) return std::nullopt;
                auto session = ai.value().scripts->wrap(std::move(world).value());
                if (!session) { std::cerr << session.error().message << '\n'; return std::nullopt; }
                std::vector<std::string> hashes;
                for (unsigned frame = 1; frame <= 14; ++frame) {
                    auto tick = session.value().step(executor);
                    if (!tick) { std::cerr << tick.error().message << '\n'; return std::nullopt; }
                    hashes.push_back(tick.value().state_sha256);
                    if (frame != restore_at) continue;
                    auto bytes = ai.value().scripts->save(session.value());
                    if (!bytes) { std::cerr << bytes.error().message << '\n'; return std::nullopt; }
                    session = ai.value().scripts->restore(bytes.value(), battle,
                        [](const tac::TacticalReplay& log) { return tac::TacticalSession::create(log.setup); }, executor);
                    if (!session) { std::cerr << session.error().message << '\n'; return std::nullopt; }
                }
                expect(reveals(session.value()) == row.reveals, name + (restore_at ? ", loaded from a save" : "")
                    + ": the script reveals the map to the local player exactly when the match is not a network one");
                // A recording replays its commands without the scripts, so an old recording keeps its result.
                const auto log = session.value().world().record();
                auto again = tac::TacticalSession::from_replay(log);
                while (again && again.value().completed_tick() < log.final_tick_count)
                    if (!again.value().step(executor)) break;
                expect(again && again.value().state_sha256() == session.value().world().state_sha256(),
                    name + ": the recording replays to the same state");
                return hashes;
            };
            const auto straight = run(0), reloaded = run(4);
            expect(straight && reloaded && *straight == *reloaded, name + ": a loaded save continues identically");
            if (!straight) return;
            if (reference.empty()) reference = *straight;
            expect(*straight == reference, name + ": the answer is the same for every worker count");
        }
    }
}

void mounted_ai_discovery() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("eawr-ai-discovery-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { fs::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{root};
    const auto write = [&](const std::string& layer, const std::string& path, const std::string& text) {
        const auto file = root / layer / path;
        fs::create_directories(file.parent_path());
        std::ofstream out(file, std::ios::binary); out << text;
        if (!out) throw std::runtime_error("cannot write AI discovery fixture");
    };
    write("parent", "xml/ai/players/controller.xml", "<AIPlayerType><Name>Parent</Name></AIPlayerType>");
    write("leaf", "xml/ai/players/controller.xml", R"XML(<AIPlayerType><Name>Custom</Name>
        <SpaceFreeStoreScript>CustomFree</SpaceFreeStoreScript><GoalSetExtensionSize>7</GoalSetExtensionSize>
        <GoalProposalFunctionSets>CustomSet</GoalProposalFunctionSets>
        <Templates><Space>CustomTemplate</Space></Templates></AIPlayerType>)XML");
    write("parent", "xml/ai/players/another.xml", R"XML(<AIPlayerType><Name>Other</Name>
        <SpaceFreeStoreScript>OtherFree</SpaceFreeStoreScript></AIPlayerType>)XML");
    write("leaf", "xml/ai/templates/custom.xml", "<AITemplates><CustomTemplate><Budget><Offensive>Score</Offensive></Budget></CustomTemplate></AITemplates>");
    write("leaf", "xml/ai/goalfunctions/customset.xml", "<GoalFunctions><Entry><Goal>CustomGoal</Goal><Function>Score</Function></Entry></GoalFunctions>");
    write("leaf", "xml/ai/goals/custom.xml", "<Goals><CustomGoal><GameMode>Space</GameMode><Category>Offensive</Category></CustomGoal></Goals>");
    write("leaf", "xml/ai/perceptualequations/custom.xml", "<Equations><Score>1</Score></Equations>");
    write("leaf", "xml/difficultyadjustments.xml", "<Root/>");
    write("leaf", "xml/gameconstants.xml", "<Root/>");
    write("leaf", "xml/enum/aigoalcategorytype.xml", "<EnumDefinition><Offensive>1</Offensive></EnumDefinition>");
    for (const auto name : {"PGCommands", "PGBaseDefinitions", "PGBase", "PGDebug", "PGEvents", "PGTaskForce"})
        write("leaf", std::string("scripts/library/") + name + ".lua", "");
    write("leaf", "scripts/library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes = {} FriendlyContrastTypes = {} end");
    write("leaf", "scripts/freestore/CustomFree.lua", "require('LeafHelper')\nrequire('Build-Evaluation/Nested')\nselected = leaf_value + parent_value\n");
    write("parent", "scripts/freestore/OtherFree.lua", "selected = 99\n");
    write("parent", "scripts/library/LeafHelper.lua", "error('shadowed module must not execute')");
    write("leaf", "scripts/library/LeafHelper.lua", "require('ParentHelper') leaf_value = 7");
    write("parent", "scripts/library/ParentHelper.lua", "parent_value = 11");
    write("leaf", "scripts/ai/spacemode/Build-Evaluation/Nested.lua", "nested_value = 19");
    write("leaf", "scripts/ai/spacemode/customplan.lua", R"LUA(function Base_Definitions()
        Category = 'CustomGoal'; TaskForce = {{'CustomForce', 'MinimumTotalSize = 0'}}
        MagicPlan = true
    end)LUA");
    const std::array mounts{eawr::vfs::MountSpec{"leaf", root / "leaf", "data", {}}, eawr::vfs::MountSpec{"parent", root / "parent", "data", {}}};
    auto files = eawr::vfs::Vfs::mount(mounts);
    expect(files.has_value(), "AI-16: layered AI fixture mounts");
    if (!files) return;
    foc::AiSetup setup;
    setup.players = {{1, "FIRST", false, true, "Custom"}, {2, "SECOND", false, true, "Other"}};
    expect(eawr::skirmish::enable_goal_system(files.value(), setup).has_value(), "AI-16: mounted AI directories load");
    const auto data = ai::load_ai_data(setup.xml, {});
    expect(data && data.value().players.contains("CUSTOM") && data.value().players.contains("OTHER")
        && !data.value().players.contains("PARENT") && data.value().templates.contains("CUSTOMTEMPLATE")
        && data.value().function_sets.contains("CUSTOMSET") && data.value().goals.contains("CUSTOMGOAL")
        && data.value().equations.find("Score"), "AI-16: VFS winner and every authored AI category enter the parser");
    expect(data && data.value().players.at("CUSTOM").goal_set_extension == 7
        && data.value().players.at("OTHER").goal_set_extension == 2,
        "GS-30: authored goal extension overrides the omitted-tag engine default");
    // LSA-46: an integer read, so a fraction is dropped, text is 0 and an empty value keeps the engine default.
    for (const auto& [text, value] : {std::pair{" 3 ", 3}, std::pair{"+4", 4}, std::pair{"5.9", 5}, std::pair{"-2", -2},
             std::pair{"text", 0}, std::pair{"", 2}}) {
        auto extension_xml = setup.xml;
        for (auto& [file, body] : extension_xml) {
            constexpr std::string_view authored = "<GoalSetExtensionSize>7";
            const auto at = body.find(authored);
            if (at != std::string::npos) body.replace(at, authored.size(), std::string("<GoalSetExtensionSize>") + text);
        }
        const auto extended = ai::load_ai_data(extension_xml, {});
        expect(extended && extended.value().players.at("CUSTOM").goal_set_extension == value,
            std::string("LSA-46: GoalSetExtensionSize '") + text + "'");
    }
    // LSA-47: an allowance is a float read without a check.
    {
        auto allowance_xml = setup.xml;
        allowance_xml["data/xml/ai/templates/allowances.xml"] = "<Templates><Allowance_Template><Tactical_Budget_Allowance>"
            "<Whole>12</Whole><Suffixed>1.5f</Suffixed><Text>none</Text><Empty></Empty>"
            "</Tactical_Budget_Allowance></Allowance_Template></Templates>";
        const auto allowed = ai::load_ai_data(allowance_xml, {});
        const bool present = allowed && allowed.value().templates.contains("ALLOWANCE_TEMPLATE");
        expect(present, "LSA-47: an allowance never fails the load");
        if (present) {
            const auto& allowances = allowed.value().templates.at("ALLOWANCE_TEMPLATE").tactical_allowances;
            expect(allowances.size() == 4 && allowances.at("WHOLE") == Real(12)
                && allowances.at("SUFFIXED") + allowances.at("SUFFIXED") == Real(3)
                && allowances.at("TEXT") == Real{} && allowances.at("EMPTY") == Real{},
                "LSA-47: the leading number counts and text is 0");
        }
    }
    // GS-02: ten entries outgrow the table's first 8 buckets. The goals come out in the table's order, not the file's,
    // and a repeated entry name keeps the first.
    auto ordered_xml = setup.xml;
    std::string entries = "<GoalFunctions>";
    for (const auto name : {"Destroy_Unit", "Destroy_Unit_Minimal", "Disable_Unit", "Bomb_Unit", "Sweep_Area",
             "Space_Escort_Goal", "Space_Scout", "Hide_Transports", "Hide_Surprise_Units", "Return_To_Base"})
        entries += std::string("<") + name + "><Goal>" + name + "</Goal><Function>Score</Function></" + name + ">";
    entries += "<BOMB_UNIT><Goal>Ignored</Goal><Function>Score</Function></BOMB_UNIT></GoalFunctions>";
    ordered_xml["data/xml/ai/goalfunctions/ordered.xml"] = entries;
    const auto ordered = ai::load_ai_data(ordered_xml, {});
    std::vector<std::string> goals;
    if (ordered) for (const auto& function : ordered.value().function_sets.at("ORDERED")) goals.push_back(function.goal);
    expect(goals == std::vector<std::string>{"DESTROY_UNIT", "DESTROY_UNIT_MINIMAL", "SWEEP_AREA", "DISABLE_UNIT", "BOMB_UNIT",
               "SPACE_ESCORT_GOAL", "HIDE_TRANSPORTS", "SPACE_SCOUT", "HIDE_SURPRISE_UNITS", "RETURN_TO_BASE"},
        "GS-02: a goal function set is walked in the original's table order");
    expect(foc::freestore_module(setup, setup.players[0]) == "Data/Scripts/FreeStore/CustomFree.lua"
        && foc::freestore_module(setup, setup.players[1]) == "Data/Scripts/FreeStore/OtherFree.lua",
        "AI-16: each controller selects its own authored freestore");
    auto modules = eawr::skirmish::ai_modules(files.value(), setup, true);
    expect(modules.has_value(), "ML-34: selected roots and mounted dependencies enter the bounded manifest");
    if (!modules) return;
    const auto plans = foc::selected_plans(modules.value());
    expect(plans == std::vector<std::string>{"data/scripts/ai/spacemode/customplan.lua"},
        "PL-02: a new plan is discovered while a nested helper stays a dependency");
    auto selected = eawr::skirmish::select_ai_modules(modules.value(), setup, true);
    expect(selected && selected.value() == modules.value(), "ML-34: cached sessions preserve the frozen dependency inventory");
    auto aliases = modules.value();
    aliases["DATA/SCRIPTS/LIBRARY/LEAFHELPER.LUA"] = aliases.at("data/scripts/library/leafhelper.lua");
    const auto same_bytes = eawr::skirmish::select_ai_modules(aliases, setup, true);
    expect(same_bytes && same_bytes.value().size() == modules.value().size(),
        "ML-34: cached optional-root additions collapse identical logical aliases");
    aliases["DATA/SCRIPTS/LIBRARY/LEAFHELPER.LUA"] = "error('conflicting bytes')";
    expect(!eawr::skirmish::select_ai_modules(aliases, setup, true),
        "ML-34: conflicting cached aliases are rejected instead of overriding the mounted winner");
    auto prepared = foc::prepare_session(setup, modules.value());
    expect(prepared.has_value(), "ML-34: new library and space-directory dependencies execute through production setup");
    if (prepared) {
        const auto first = prepared.value().scripts.read_global(foc::freestore_instance(1), "selected");
        const auto second = prepared.value().scripts.read_global(foc::freestore_instance(2), "selected");
        const auto nested = prepared.value().scripts.read_global(foc::freestore_instance(1), "nested_value");
        expect(first && first.value() && std::get<Real>(first.value()->data) == ai::real(18)
            && second && second.value() && std::get<Real>(second.value()->data) == ai::real(99)
            && nested && nested.value() && std::get<Real>(nested.value()->data) == ai::real(19),
            "AI-16 / ML-34: isolated freestores use leaf, parent and space-directory modules");
    }
    // SOS-46: optional object roots differ from the selected AI/library closure.
    write("leaf", "scripts/library/PGStateMachine.lua", "");
    write("leaf", "scripts/gameobject/AliveControl.lua", "function Base_Definitions() end function main() end");
    auto object_files = eawr::vfs::Vfs::mount(mounts);
    expect(object_files.has_value(), "SOS-46: object-root fixture mounts");
    if (!object_files) return;
    auto object_setup = setup;
    foc::AiType missing; missing.type_id = 700; missing.name = "ZED"; missing.lua_script = "AbsentRoot";
    foc::AiType inherited = missing; inherited.type_id = 701; inherited.name = "ALPHA"; inherited.lua_script = "absentroot";
    foc::AiType control; control.type_id = 702; control.name = "CONTROL"; control.lua_script = "AliveControl";
    object_setup.content.types = {missing, inherited, control};
    std::vector<eawr::core::Diagnostic> load_notes;
    auto object_modules = eawr::skirmish::ai_modules(object_files.value(), object_setup, true, &load_notes);
    expect(object_modules && load_notes.size() == 1 && load_notes.front().severity == eawr::core::Severity::warning
        && load_notes.front().code == auth::codes::script_warning && load_notes.front().logical_path
        && load_notes.front().logical_path->find("ABSENTROOT") != std::string::npos
        && load_notes.front().message.find("ALPHA, ZED") != std::string::npos,
        "SOS-46: fresh admission groups referencing types in one warning without inventing a root");
    if (!object_modules) return;
    expect(std::none_of(object_modules.value().begin(), object_modules.value().end(), [](const auto& row) {
        return row.first.find("ABSENTROOT") != std::string::npos;
    }), "SOS-46: an omitted root has no replacement bytes");
    std::vector<eawr::core::Diagnostic> cached_notes;
    const auto cached_objects = eawr::skirmish::select_ai_modules(object_modules.value(), object_setup, true, &cached_notes);
    expect(cached_objects && cached_objects.value() == object_modules.value() && cached_notes.size() == 1
        && cached_notes.front().severity == eawr::core::Severity::warning
        && cached_notes.front().message == load_notes.front().message,
        "SOS-46: cached admission keeps the same omission and warning");
    auto required_missing = object_modules.value();
    std::erase_if(required_missing, [](const auto& row) {
        return auth::ModuleManifest::normalise(row.first) == "DATA/SCRIPTS/LIBRARY/PGCOMMANDS.LUA";
    });
    expect(!eawr::skirmish::select_ai_modules(required_missing, object_setup, true),
        "SOS-46: a missing required library still refuses cached admission");
    auto invalid_path_setup = object_setup;
    invalid_path_setup.content.types.front().lua_script = "../escape";
    expect(!eawr::skirmish::ai_modules(object_files.value(), invalid_path_setup, true),
        "SOS-46: invalid authored paths are not treated as optional missing files");
    write("leaf", "scripts/gameobject/AbsentRoot.lua", "this is invalid lua !");
    auto broken_root_files = eawr::vfs::Vfs::mount(mounts);
    load_notes.clear();
    auto broken_root = eawr::skirmish::ai_modules(broken_root_files.value(), object_setup, true, &load_notes);
    expect(broken_root && load_notes.empty(), "SOS-46: a present invalid script is retained for its existing compile-error path");

    // Owner rule 2026-12-08: a freestore that no mounted file holds is one more script that cannot load: the battle
    // admits its modules and prepares, and the players simply have no freestore.
    auto absent_setup = setup;
    absent_setup.freestore_module = "Data/Scripts/FreeStore/NoSuchFree.lua";
    auto absent_files = eawr::vfs::Vfs::mount(mounts);
    auto absent_modules = absent_files ? eawr::skirmish::ai_modules(absent_files.value(), absent_setup)
        : decltype(modules)::failure(absent_files.error());
    expect(absent_modules.has_value(), "strictness: an absent freestore file does not refuse the module admission");
    if (absent_modules) {
        expect(eawr::skirmish::select_ai_modules(absent_modules.value(), absent_setup, true).has_value(),
            "strictness: cached admission tolerates the absent freestore the same way");
        auto absent = foc::prepare_session(absent_setup, absent_modules.value());
        expect(absent.has_value(), "strictness: an absent freestore file does not refuse the battle");
        if (absent) {
            const auto live = absent.value().scripts.instances();
            expect(std::none_of(live.begin(), live.end(), [](const auto id) {
                return id == foc::freestore_instance(1) || id == foc::freestore_instance(2);
            }), "strictness: no player has a freestore instance when the file is absent");
        }
    }
    write("leaf", "scripts/library/ParentHelper.lua", "this is invalid lua !");
    auto invalid = eawr::vfs::Vfs::mount(mounts);
    auto invalid_modules = invalid ? eawr::skirmish::ai_modules(invalid.value(), setup) : decltype(modules)::failure(invalid.error());
    // Owner rule 2026-12-08: a script that cannot load is as strict as retail, never stricter. L-03a still holds (no
    // fallback to the valid parent), but the broken freestore only stays unloaded: the battle prepares, the other
    // player's freestore runs, and nothing refuses the session.
    auto after_break = invalid_modules ? foc::prepare_session(setup, invalid_modules.value())
        : decltype(foc::prepare_session(setup, modules.value()))::failure(invalid_modules.error());
    expect(after_break.has_value(), "strictness: a freestore that cannot load does not refuse the battle");
    if (after_break) {
        auto& scripts = after_break.value().scripts;
        expect(!scripts.read_global(foc::freestore_instance(1), "selected"),
            "L-03a: the broken freestore stays unloaded; nothing falls back to the valid parent");
        const auto other = scripts.read_global(foc::freestore_instance(2), "selected");
        expect(other && other.value() && std::get<Real>(other.value()->data) == ai::real(99),
            "strictness: the other player's freestore still loads and runs");
    }
    // Owner rule 2026-12-08 (FH-17): step real battles with two AI players whose script cannot load. Each case runs on
    // 1/2/4/8 workers with equal hashes, reports its faults as EAWR-SCRIPT-0217 rows (one summary row "entries=N" plus one
    // row per note), and the player whose freestore did load keeps running.
    namespace tac = eawr::sim::tactical;
    struct Stepped {
        bool ok{false};
        std::vector<std::string> rows;
        std::optional<Real> first_passes, second_passes;
    };
    const auto read_passes = [](foc::PreparedAiSession& inspector, const tac::PlayerId player) -> std::optional<Real> {
        auto value = inspector.scripts.read_global(foc::freestore_instance(player), "passes");
        if (!value || !value.value()) return std::nullopt;
        const auto* real = std::get_if<Real>(&value.value()->data);
        return real ? std::optional<Real>(*real) : std::nullopt;
    };
    const auto step_battle = [&](const foc::AiSetup& config, const eawr::script::ScriptModules& battle_modules) {
        Stepped out;
        std::vector<std::string> reference_hashes, reference_rows;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            tac::TacticalSetup battle;
            battle.players = {{1, 1, 1, tac::player_flag_commandable}, {2, 2, 2, tac::player_flag_commandable}};
            auto world = tac::TacticalSession::create(battle);
            expect(world.has_value(), "strictness: the AI battle world creates");
            if (!world) return out;
            auto session = foc::create_session(std::move(world).value(), config, battle_modules);
            expect(session.has_value(), "strictness: a battle with a script that cannot load starts");
            if (!session) return out;
            std::vector<std::string> hashes, rows;
            for (unsigned frame = 0; frame < 6; ++frame) {
                auto tick = session.value().step(executor);
                expect(tick.has_value(), "strictness: the battle keeps advancing after the script fault");
                if (!tick) return out;
                hashes.push_back(tick.value().state_sha256);
                for (const auto& diagnostic : tick.value().scripts.diagnostics)
                    if (diagnostic.code == auth::codes::script_warning) rows.push_back(diagnostic.message);
            }
            if (reference_hashes.empty()) {
                reference_hashes = hashes; reference_rows = rows; out.rows = rows;
                auto saved = session.value().save_scripts();
                auto inspector = foc::prepare_session(config, battle_modules);
                expect(saved && inspector && inspector.value().scripts.load(saved.value().scheduler).has_value(),
                    "strictness: the faulted battle's scripts save and load");
                if (!saved || !inspector) return out;
                out.first_passes = read_passes(inspector.value(), 1);
                out.second_passes = read_passes(inspector.value(), 2);
            } else {
                expect(hashes == reference_hashes, "strictness: the faulted battle is identical on 1/2/4/8 workers");
                expect(rows == reference_rows, "strictness: the reported faults are identical on 1/2/4/8 workers");
            }
        }
        out.ok = true;
        return out;
    };
    // The notes of a run: the summary row "entries=N" names exactly the other rows (none at all when there is no note).
    const auto notes_of = [](const std::vector<std::string>& rows) -> std::optional<std::vector<std::string>> {
        constexpr std::string_view prefix = "AI discovery diagnostic entries=";
        std::vector<std::string> notes;
        std::optional<std::size_t> declared;
        for (const auto& row : rows) {
            if (row.rfind(prefix, 0) == 0) { declared = std::stoul(row.substr(prefix.size())); continue; }
            notes.push_back(row);
        }
        if (rows.empty() || (declared && *declared == notes.size())) return notes;
        return std::nullopt;
    };
    const auto count_notes = [](const std::vector<std::string>& notes, const std::string& text) {
        return std::count_if(notes.begin(), notes.end(), [&](const auto& note) { return note.find(text) != std::string::npos; });
    };
    const std::string counter = "function Base_Definitions() ServiceRate=0; UnitServiceRate=0; passes=0 end\n"
        "function main() while true do passes=passes+1; coroutine.yield(true) end end\n";
    write("leaf", "scripts/library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes = {} FriendlyContrastTypes = {} end");
    write("leaf", "scripts/freestore/CustomFree.lua", counter);
    write("leaf", "scripts/freestore/OtherFree.lua", counter);
    const auto mount_modules = [&](const foc::AiSetup& config) {
        auto mounted = eawr::vfs::Vfs::mount(mounts);
        return mounted ? eawr::skirmish::ai_modules(mounted.value(), config, true)
            : decltype(modules)::failure(mounted.error());
    };
    // Baseline: both freestores load; whatever notes the plan library alone writes are the reference count.
    auto healthy_modules = mount_modules(setup);
    expect(healthy_modules.has_value(), "strictness: the healthy two-player fixture admits its modules");
    if (!healthy_modules) return;
    const auto healthy = step_battle(setup, healthy_modules.value());
    const auto healthy_notes = notes_of(healthy.rows);
    expect(healthy.ok && healthy_notes && healthy.first_passes && *healthy.first_passes > ai::real(0)
        && healthy.second_passes && *healthy.second_passes > ai::real(0),
        "strictness: baseline, both players' freestores run and the rows are consistent");
    if (!healthy.ok || !healthy_notes) return;
    const auto baseline = healthy_notes->size();
    // (a) The first player's freestore has a syntax error.
    write("leaf", "scripts/freestore/CustomFree.lua", "this is invalid lua !");
    auto syntax_modules = mount_modules(setup);
    expect(syntax_modules.has_value(), "strictness: a present syntax-broken freestore is admitted");
    if (!syntax_modules) return;
    const auto syntax = step_battle(setup, syntax_modules.value());
    const auto syntax_notes = notes_of(syntax.rows);
    expect(syntax.ok && syntax_notes && syntax_notes->size() == baseline + 1
        && count_notes(*syntax_notes, "player 1 freestore Data/Scripts/FreeStore/CustomFree.lua not loaded: EAWR-SCRIPT-0207") == 1
        && count_notes(*syntax_notes, "player 2 freestore") == 0 && count_notes(*syntax_notes, "freestore") == 1,
        "strictness: a syntax-broken freestore is one EAWR-SCRIPT-0217 note naming the player, module and code, plus the summary row");
    expect(syntax.rows.size() == baseline + 2,
        "strictness: the report is the summary row plus one row per note");
    expect(!syntax.first_passes && syntax.second_passes && *syntax.second_passes > ai::real(0),
        "strictness: the broken freestore's player does nothing while the other player's freestore keeps running");
    // (b) A freestore file the mod names but no layer holds: two players, one shared absent file, two notes.
    auto absent_modules2 = mount_modules(absent_setup);
    expect(absent_modules2.has_value(), "strictness: an absent freestore file is admitted");
    if (!absent_modules2) return;
    const auto absent_run = step_battle(absent_setup, absent_modules2.value());
    const auto absent_notes = notes_of(absent_run.rows);
    expect(absent_run.ok && absent_notes && absent_notes->size() == baseline + 2
        && count_notes(*absent_notes, "player 1 freestore Data/Scripts/FreeStore/NoSuchFree.lua not loaded: EAWR-SCRIPT-0207") == 1
        && count_notes(*absent_notes, "player 2 freestore Data/Scripts/FreeStore/NoSuchFree.lua not loaded: EAWR-SCRIPT-0207") == 1
        && !absent_run.first_passes && !absent_run.second_passes,
        "strictness: an absent freestore file is one EAWR-SCRIPT-0217 note per player and neither player has a freestore");
    // (c) The contrast library (PGAICommands) cannot load, with the plan library admitted (plans=true).
    write("leaf", "scripts/freestore/CustomFree.lua", counter);
    write("leaf", "scripts/library/PGAICommands.lua", "this is invalid lua !");
    auto library_modules = mount_modules(setup);
    expect(library_modules.has_value() && foc::prepare_session(setup, library_modules.value()).has_value(),
        "strictness: a contrast library that cannot load does not refuse the battle");
    if (!library_modules) return;
    const auto library = step_battle(setup, library_modules.value());
    const auto library_notes = notes_of(library.rows);
    expect(library.ok && library_notes.has_value(), "strictness: the broken-library battle runs and its 0217 rows are consistent");
    if (!library_notes) { for (const auto& row : library.rows) std::cerr << "0217 row: " << row << '\n'; return; }
    // The contrast loader requires PGAICommands, so a library that does not parse fails the loader's root chunk (a script
    // error) rather than the root module itself; either is a script's own fault and reads the same.
    const auto contrast_rows = count_notes(*library_notes, "AI contrast definitions not loaded: EAWR-SCRIPT-0207")
        + count_notes(*library_notes, "AI contrast definitions not loaded: EAWR-SCRIPT-0211");
    if (contrast_rows != 1) for (const auto& row : library.rows) std::cerr << "0217 row: " << row << '\n';
    expect(contrast_rows == 1, "strictness: a broken PGAICommands is one EAWR-SCRIPT-0217 note naming the contrast definitions and the fault code");
    expect(library.first_passes && *library.first_passes > ai::real(0) && library.second_passes && *library.second_passes > ai::real(0),
        "strictness: with the library broken (plans skipped) both freestores keep running");
}


// #3780: the closure is selected by the battle domain from the mounted data; space stays exactly as before.
void mode_selected_closure() {
    using eawr::sim::tactical::BattleDomain;
    const std::map<std::string, std::string> modules{
        {"data/scripts/ai/spacemode/spaceplan.lua", ""}, {"data/scripts/ai/spacemode/Nested/helper.lua", ""},
        {"data/scripts/ai/landmode/landplan.lua", ""}, {"data/scripts/ai/landmode/Nested/helper.lua", ""},
        {"data/scripts/ai/storyarc/story.lua", ""}, {"data/scripts/ai/rootplan.lua", ""},
        {"data/scripts/library/pgcommands.lua", ""}};
    const std::vector<std::string> space_paths{"data/scripts/ai/rootplan.lua", "data/scripts/ai/spacemode/spaceplan.lua",
        "data/scripts/ai/storyarc/story.lua"};
    const std::vector<std::string> land_paths{"data/scripts/ai/landmode/landplan.lua", "data/scripts/ai/rootplan.lua",
        "data/scripts/ai/storyarc/story.lua"};
    auto sorted = [](std::vector<std::string> paths) { std::sort(paths.begin(), paths.end()); return paths; };
    expect(foc::selected_plans(modules) == foc::selected_plans(modules, BattleDomain::space)
        && sorted(foc::selected_plans(modules, BattleDomain::space)) == space_paths,
        "#3780: space plan selection reads the space directory, root plans and story arcs");
    expect(sorted(foc::selected_plans(modules, BattleDomain::land)) == land_paths,
        "#3780: land plan selection reads the land directory, root plans and story arcs");
    const auto space_xml = foc::required_xml();
    expect(space_xml == foc::required_xml(BattleDomain::space) && space_xml.size() == 18
        && space_xml.front() == "data/xml/ai/players/basicempireplayer.xml"
        && space_xml[4] == "data/xml/ai/goalfunctions/basicoffensivespaceset.xml"
        && space_xml.back() == "data/xml/enum/aigoalcategorytype.xml",
        "#3780: the space XML closure keeps today's paths and order");
    expect(foc::required_xml(BattleDomain::land).size() < space_xml.size(),
        "#3780: land does not list space goal sets");

    // A land closure loads from mode data: Templates/Land, land difficulty and constant tags, land plans.
    std::map<std::string, std::string, std::less<>> xml;
    xml["data/xml/ai/players/lander.xml"] = R"XML(<AIPlayerType><Name>Lander</Name>
        <LandFreeStoreScript>LandFree</LandFreeStoreScript><SpaceFreeStoreScript>SpaceFree</SpaceFreeStoreScript>
        <Templates><Space>SpaceT</Space><Land>LandT, LandU</Land></Templates>
        <Difficulty_Adjustments><HARD>Hard</HARD></Difficulty_Adjustments></AIPlayerType>)XML";
    xml["data/xml/difficultyadjustments.xml"] = R"XML(<Root><Adj Name="Hard"><Space_AI_Contrast_Multiplier>2</Space_AI_Contrast_Multiplier>
        <Land_AI_Contrast_Multiplier>3</Land_AI_Contrast_Multiplier><Land_AI_Goal_Cycle_Sleep_Duration>15</Land_AI_Goal_Cycle_Sleep_Duration>
        <Land_Build_Time_Multiplier>0.5</Land_Build_Time_Multiplier></Adj></Root>)XML";
    xml["data/xml/gameconstants.xml"] = "<Root><AI_LandEvaluatorRegionSize>640</AI_LandEvaluatorRegionSize></Root>";
    const auto data = ai::load_ai_data(xml, {});
    expect(data.has_value(), "#3780: a land closure's data loads");
    if (!data) return;
    const auto& player = data.value().players.at("LANDER");
    expect(player.land_templates == std::vector<std::string>{"LANDT", "LANDU"}
        && player.space_templates == std::vector<std::string>{"SPACET"}
        && ai::mode_templates(player, BattleDomain::land) == player.land_templates
        && ai::mode_templates(player, BattleDomain::space) == player.space_templates,
        "#3780: templates are read and selected by mode");
    const auto level = ai::resolve_difficulty(data.value(), &player, "hard");
    expect(level.space_contrast_multiplier == ai::real(2) && level.land_contrast_multiplier == ai::real(3)
        && level.land_goal_cycle_sleep == ai::real(15) && level.land_build_time_multiplier == ai::parse_real("0.5").value()
        && data.value().constants.land_region_size == ai::real(640),
        "#3780: land difficulty and constants are read beside the space ones");
    expect(ai::mode_contrast_multiplier(level, BattleDomain::land) == ai::real(3)
        && ai::mode_contrast_multiplier(level, BattleDomain::space) == ai::real(2)
        && ai::mode_goal_cycle_sleep(level, BattleDomain::land) == ai::real(15)
        && ai::mode_goal_cycle_sleep(level, BattleDomain::space) == level.space_goal_cycle_sleep,
        "#3207 G1-a: sleep and contrast are picked by the session's battle domain, space unchanged");
    foc::AiSetup land_setup;
    land_setup.domain = BattleDomain::land;
    land_setup.players = {{1, "FIRST", false, true, "Lander"}};
    land_setup.xml = xml;
    foc::AiSetup space_setup = land_setup;
    space_setup.domain = BattleDomain::space;
    expect(foc::freestore_module(land_setup, land_setup.players[0]) == "Data/Scripts/FreeStore/LandFree.lua"
        && foc::freestore_module(space_setup, space_setup.players[0]) == "Data/Scripts/FreeStore/SpaceFree.lua",
        "#3780: the freestore lookup follows the mode tag");

    // Plan definitions load from the land directory under a land host, and not under a space host.
    const std::string plan_path = "Data/Scripts/AI/LandMode/landplan.lua";
    const std::map<std::string, std::string> plan_modules{{plan_path, R"LUA(
function Base_Definitions()
    Category = "Land_Goal"
    TaskForce = { { "LandForce", "MinimumTotalSize = 0" } }
    MagicPlan = true
    IgnoreTarget = true
end
)LUA"}};
    World land;
    land.host->setup.domain = BattleDomain::land;
    std::vector<std::string> notes;
    const std::set<std::string> land_goals{"LAND_GOAL"};
    ai::AiData catalog;
    catalog.goals.try_emplace("LAND_GOAL");
    const auto land_plans = foc::tactical_ai_detail::load_plans(land.host, catalog, plan_modules, notes, &land_goals);
    expect(land_plans && land_plans.value().size() == 1 && land_plans.value().front().module == plan_path
        && notes.size() == 1 && notes.front() == "AI selected land plan definitions loaded=1, outside selection=0",
        "#3780: a land closure loads its LandMode plan in a unit test");
    World space;
    notes.clear();
    const auto space_plans = foc::tactical_ai_detail::load_plans(space.host, catalog, plan_modules, notes, &land_goals);
    expect(space_plans && space_plans.value().empty() && notes.size() == 1
        && notes.front() == "AI selected space plan definitions loaded=0, outside selection=0",
        "#3780: a space host does not select land plans");
}


void authored_goal_extension() {
    for (const auto extension : {0, 2, 7}) {
        World world;
        ai::Engine engine(world.host, {}, {});
        ai::PlayerType controller; controller.goal_set_extension = extension;
        ai::PlayerAi player; player.player = 2; player.type = &controller;
        ai::GoalType kind; kind.category = "HIGH"; kind.application = {"GLOBAL"};
        for (std::size_t index = 0; index < 8; ++index) {
            const auto name = "GOAL_" + std::to_string(index);
            player.functions.push_back({&kind, name, nullptr, {}});
            ai::Goal goal; goal.id = index + 1; goal.function = index; goal.desire = ai::real(1);
            player.proposed.push_back(goal);
        }
        ai::EngineContractAccess::maintain(engine, player);
        expect(player.active.size() == static_cast<std::size_t>(extension),
            "GS-30: actual proposal culling and retention honor the authored extension");
    }
}


void unit_concentration() {
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    const foc::AiBounds bounds{ai::real(-1000), ai::real(1000), ai::real(1000), ai::real(-1000)};
    const ai::Rect all{ai::real(-1000), ai::real(-1000), ai::real(2000), ai::real(2000)};
    std::vector<Real> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        World world;
        world.host->setup.content.types.front().weapons = {{0, ai::real(500), ai::real(500), true, true},
            {1, ai::real(500), ai::real(500), true, true}};
        auto small = world.host->setup.content.types.front(); small.type_id = 2; small.name = "SMALL";
        small.combat_power = ai::real(500); small.weapons.clear();
        world.host->setup.content.types.push_back(small);
        world.host->types.clear(); world.host->types_by_name.clear();
        for (const auto& type : world.host->setup.content.types) {
            world.host->types.emplace(type.type_id, &type); world.host->types_by_name.emplace(type.name, &type);
        }
        auto friendly = world.view->units.front(); friendly.id = 20; friendly.type = 2; friendly.owner = 1;
        friendly.position = {q(600), q(600), {}}; friendly.health = ai::real(1) / ai::real(2);
        world.view->units.push_back(friendly);
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
        auto equations = ai::EquationSet::parse({{"concentration.xml", R"xml(<Root>
          <FriendlyRaw>Variable_Target.FriendlyUnitConcentrationUnnormalized</FriendlyRaw>
          <EnemyRaw>Variable_Target.EnemyUnitConcentrationUnnormalized</EnemyRaw>
          <Friendly>Variable_Target.FriendlyUnitConcentration</Friendly>
          <Enemy>Variable_Target.EnemyUnitConcentration</Enemy>
          <FriendlyNbtd>Variable_Target.FriendlyUnitConcentrationNBTD</FriendlyNbtd>
          <EnemyNbtd>Variable_Target.EnemyUnitConcentrationNBTD</EnemyNbtd>
          <Attenuated>Variable_Target.FriendlyUnitConcentration {Parameter_Attenuator=1}</Attenuated>
          <ObjectLocation>Variable_Target.Location.EnemyUnitConcentrationUnnormalized</ObjectLocation>
        </Root>)xml"}}, converters);
        expect(equations.has_value(), "PE-28: concentration token equations parse"); if (!equations) return;
        ai::AiData data; data.equations = std::move(equations).value();
        ai::Engine engine(world.host, std::move(data), {});
        auto& grid = ai::EngineContractAccess::grid(engine);
        grid.partition(bounds, 5, 5, ai::Constants{}); grid.service(*world.view, *world.host, 0);
        ai::Target region; region.region = all;
        const auto values = [&] {
            std::vector<Real> result;
            for (const auto* name : {"FriendlyRaw", "EnemyRaw", "Friendly", "Enemy", "FriendlyNbtd", "EnemyNbtd", "Attenuated"}) {
                const auto value = engine.evaluate(name, 1, &region);
                expect(value.has_value(), "PE-28: selected concentration token is hosted");
                result.push_back(value.value_or(Real{}));
            }
            return result;
        };
        const auto cold = values();
        expect(cold == std::vector<Real>{ai::real(500), ai::real(2000), ai::real(1) / ai::real(3), ai::real(1),
            ai::real(1), ai::real(1), ai::real(1) / ai::real(3)},
            "PG-09/PE-28: full company power per base entry; game/side normalizers clamp; the attenuator weighs neither the "
            "concentration nor its whole-force normaliser (PE-07)");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        {
            const auto preparation = grid.prepare(&executor, *world.host, *world.view);
            expect(values() == cold, "PE-28: cold prepared queries match the const Lua path");
            grid.prepare_contributions();
            expect(values() == cold, "PE-28: warmed force normalizers preserve concentration answers");
        }
        if (reference.empty()) reference = cold;
        else expect(reference == cold, "PE-28: all token bits agree across 1/2/4/8 workers");
        const ai::Rect spread_only{ai::real(400), ai::real(-100), ai::real(100), ai::real(100)};
        expect(grid.concentration(*world.host, *world.view, spread_only, 2, 1, false) == Real{}
            && grid.force(*world.host, *world.view, spread_only, 2, 1, false, Real{}, 0) > Real{},
            "PG-09: spread threat cells do not also count as the entry's base cell");
        const ai::Rect base_cell{ai::real(200), ai::real(-400), ai::real(10), ai::real(10)};
        expect(grid.concentration(*world.host, *world.view, base_cell, 2, 1, false) == ai::real(2000),
            "PG-09: base-cell coordinates round after adding one half, rather than truncate the object position");
        expect(grid.concentration(*world.host, *world.view, all, 1, 1, false) == Real{}, "PG-09: category mask filters entries");
        ai::Target object; object.object = 10;
        expect(engine.evaluate("ObjectLocation", 1, &object) == ai::real(2000), "PE-28: an object-location concentration includes the object itself");
        world.host->setup.players.push_back(foc::AiPlayer{3, "ALLY", false, true, ""});
        world.host->setup.players.push_back(foc::AiPlayer{4, "NEUTRAL", true, false, ""});
        world.host->players.clear();
        for (const auto& player : world.host->setup.players) world.host->players.emplace(player.player, &player);
        world.view->players.push_back({3, 1, 2}); world.view->players.push_back({4, 4, 3});
        friendly.id = 21; friendly.owner = 3; world.view->units.push_back(friendly);
        friendly.id = 22; friendly.owner = 4; world.view->units.push_back(friendly);
        grid.service(*world.view, *world.host, 1);
        expect(grid.concentration(*world.host, *world.view, all, 2, 1, true) == ai::real(1000)
            && grid.concentration(*world.host, *world.view, all, 2, 1, false) == ai::real(2000), "PG-09: allies count, neutral owners do not");
        world.view->units.front().position.x = q(400); grid.service(*world.view, *world.host, 2);
        expect(grid.concentration(*world.host, *world.view, base_cell, 2, 1, false) == ai::real(2000), "PG-09: base cell retains the existing grid service cadence");
        grid.service(*world.view, *world.host, 300);
        expect(grid.concentration(*world.host, *world.view, base_cell, 2, 1, false) == Real{}, "PG-09: due movement refresh moves concentration to its new base cell");
        for (auto& weapon : world.host->setup.content.types.front().weapons) weapon.range = ai::real(2000);
        auto edge_constants = ai::Constants{}; edge_constants.threat_range_cap = ai::real(2000);
        world.view->units.front().position = {q(999), {}, {}};
        grid.partition(bounds, 5, 5, edge_constants); grid.service(*world.view, *world.host, 0);
        const ai::Rect wrapped_cell{ai::real(-1000), ai::real(-1000), ai::real(10), ai::real(10)};
        const ai::Rect right_cell{ai::real(990), ai::real(-10), ai::real(10), ai::real(10)};
        expect(grid.concentration(*world.host, *world.view, wrapped_cell, 2, 1, false) == ai::real(2000)
            && grid.concentration(*world.host, *world.view, right_cell, 2, 1, false) == Real{},
            "PG-09: the retail right-edge rounded coordinate wraps into the next row when its zone covers that cell");
        world.view->units.front().position = {{}, q(-999), {}};
        grid.partition(bounds, 5, 5, edge_constants); grid.service(*world.view, *world.host, 0);
        expect(grid.concentration(*world.host, *world.view, all, 2, 1, false) == Real{},
            "PG-09: bottom-edge flattened overflow is safely unmatched, never used as a memory index");
    }
}


void coroutine_module_loading() {
    auth::ModuleManifest modules;
    expect(modules.add("Root.lua", R"LUA(
        function Lazy()
            local outer = require('Outer')
            value = outer.answer
            cached = require('Outer') == outer
            restored_name = _REQUIREDNAME == nil
            coroutine.yield(true)
            local ok, message = pcall(require, 'Broken')
            syntax_failed = not ok and string.find(message, 'BROKEN.LUA') ~= nil
            ok, message = pcall(require, 'RuntimeBad')
            runtime_failed = not ok and string.find(message, 'lazy sentinel') ~= nil
            continued = true
        end
    )LUA").has_value(), "L-03a: lazy coroutine root enters manifest");
    expect(modules.add("Outer.lua", "local inner = require('Inner'); outer_name = _REQUIREDNAME == 'Outer'; return {answer = inner.value + 1}").has_value()
        && modules.add("Inner.lua", "inner_name = _REQUIREDNAME == 'Inner'; inner_runs = (inner_runs or 0) + 1; return {value = 41}").has_value()
        && modules.add("Broken.lua", "local = broken").has_value()
        && modules.add("RuntimeBad.lua", "error('lazy sentinel')").has_value(), "L-03a: nested and failing lazy modules enter manifest");
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto made = auth::ScriptScheduler::create({}, modules);
        expect(made.has_value(), "L-03a: lazy module scheduler creates"); if (!made) return;
        auto scripts = std::move(made).value();
        expect(scripts.create_instance(1, "Root.lua").has_value(), "L-03a: lazy root loads without loading its dependencies");
        auth::ScriptEvent start; start.key = {1, foc::producer_foc_engine, 1, 0}; start.target = 1;
        start.kind = auth::ScriptEvent::Kind::start_thread; start.name = "Lazy";
        expect(scripts.submit_event(start).has_value(), "L-03a: lazy coroutine starts");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto first = scripts.service(executor);
        expect(first && first.value().diagnostics.empty(), "L-03a: first coroutine require uses its own stack and yields");
        const auto saved = scripts.save(executor);
        auto restored = auth::ScriptScheduler::create({}, modules);
        expect(saved && restored && restored.value().load(saved.value()).has_value(), "L-03a: loaded modules and suspended coroutine restore");
        if (!saved || !restored) return;
        auto direct = scripts.service(executor);
        auto resumed = restored.value().service(executor);
        expect(direct && resumed && direct.value().diagnostics.empty() && resumed.value().diagnostics.empty(),
            "L-03a: syntax and runtime require failures reach pcall on the calling coroutine");
        for (const auto* name : {"cached", "restored_name", "outer_name", "inner_name", "syntax_failed", "runtime_failed", "continued"}) {
            const auto value = scripts.read_global(1, name);
            expect(value && value.value() && std::get<bool>(value.value()->data), "L-03a: nested names, cache and failure controls succeed");
        }
        for (const auto& [name, expected] : {std::pair{"value", 42}, {"inner_runs", 1}}) {
            const auto value = scripts.read_global(1, name);
            expect(value && value.value() && std::get<Real>(value.value()->data) == ai::real(expected),
                "L-03a: coroutine receives the returned table and executes a cached dependency once");
        }
        const auto digest = scripts.state_hash(executor), resumed_digest = restored.value().state_hash(executor);
        expect(digest && resumed_digest && digest.value() == resumed_digest.value(), "L-03a: resumed lazy module graph has the uninterrupted bit identity");
        if (!digest) return;
        if (reference.empty()) reference = digest.value();
        else expect(reference == digest.value(), "L-03a: lazy module digest agrees across 1/2/4/8 workers");
    }
}


void movement_query_projection() {
    namespace t = eawr::sim::tactical;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    t::TacticalSetup start;
    start.players = {{1, 1, 100, t::player_flag_commandable}};
    start.units = {{1, 100, 1}, {2, 101, 1}};
    t::MotionTable motion;
    motion.rules = {q(30), q(100)};
    motion.profiles = {{100, q(1), q(1), q(1), q(1), q(1)}};
    t::AbilityProfile shield;
    shield.kind = t::AbilityKind::missile_shield; shield.disable_movement = true; shield.effective_radius = q(750);
    auto made = t::TacticalSession::create(start, {}, {}, motion, std::nullopt, {}, {},
        t::AbilityTable{{{100, {shield}}}, {1}});
    expect(made.has_value(), "EX-57: mobile ship and stationary type fixture creates");
    if (!made) { std::cerr << made.error().message << '\n'; return; }
    auto& world = made.value();
    const eawr::sim::InlineExecutor executor;
    for (std::uint64_t tick = 0; tick < 3; ++tick) {
        if (tick != 0) expect(world.submit({{tick - 1, 1, tick}, {1}, t::AbilityPayload{
            t::AbilityKind::missile_shield, tick == 1 ? t::AbilityAction::activate : t::AbilityAction::deactivate}}).has_value(),
            "EX-57: deployment toggle submits");
        if (tick != 0) expect(world.step(executor).has_value(), "EX-57: deployment toggle commits");
        const auto view = foc::detail::build_view(world, *world.snapshot());
        expect(view->find(1)->can_move == (tick != 1) && !view->find(2)->can_move,
            "EX-57: native ship admission respects active deployment and release while stationary type stays excluded");
    }
}


void script_creation_contracts() {
    namespace t = eawr::sim::tactical;
    using Q = eawr::sim::math::Fixed;
    const auto q = [](std::int64_t value) { return Q::from_integer(value).value(); };
    {
        foc::detail::WorldView previous;
        foc::detail::ViewUnit physical;
        physical.id = t::script_creation_namespace + 100;
        previous.units.push_back(physical);
        const eawr::sim::InlineExecutor executor;
        const auto projected = foc::detail::build_turn_view(executor, t::ObjectTurnView{}, previous);
        expect(projected->units.empty(), "SSU-03: a physical high-ID row is not retained as a hidden creation");
    }
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        // A later factory fault must discard an earlier successful staged creation.
        for (const auto failure : {0U, 1U, 2U}) {
            t::TacticalSetup negative_setup;
            negative_setup.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 2, t::player_flag_commandable}};
            const bool exhausted = failure == 1;
            negative_setup.units = {{exhausted ? t::script_creation_namespace - 2 : 10, 1, 2}};
            t::EconomyRules negative_economy;
            negative_economy.players = {{1, q(29), 0, true}, {2, q(137), 0, true}};
            t::UpgradeProfile negative_upgrade; negative_upgrade.type = 50;
            negative_economy.upgrades.push_back(negative_upgrade);
            auto negative = t::TacticalSession::create(negative_setup, {}, {}, {}, std::nullopt,
                {}, {}, {}, negative_economy);
            expect(negative.has_value(), "SSU-03: atomic failure session creates");
            if (!negative) return;
            auto& rejected = negative.value();
            const auto first_reference = t::script_creation_namespace | (1ULL << 20);
            for (std::uint64_t sequence = 0; sequence < 2; ++sequence) {
                t::PlayerCommand command;
                command.key = {0, 2, sequence};
                command.payload = t::ScriptCreateObjectPayload{
                    failure == 2 && sequence == 1 ? 999U : 50U, 2, {},
                    first_reference + (failure == 0 ? 0 : sequence)};
                expect(rejected.submit(command).has_value(), "SSU-03: negative engine factory commands submit");
            }
            const std::vector<t::PlayerEconomy> before_ledgers(rejected.ledgers().begin(), rejected.ledgers().end());
            const auto before_snapshot = rejected.snapshot();
            const auto before_hash = rejected.state_sha256();
            const auto before_next_id = rejected.next_entity_id();
            for (const auto attempt : {0U, 1U}) {
                (void)attempt;
                const auto failed = rejected.step(executor);
                expect(!failed && rejected.completed_tick() == 0 && rejected.snapshot() == before_snapshot
                    && rejected.next_entity_id() == before_next_id && rejected.state_sha256() == before_hash
                    && std::equal(before_ledgers.begin(), before_ledgers.end(), rejected.ledgers().begin(), rejected.ledgers().end()),
                    "SSU-03: duplicate, exhausted and unsupported factories fail atomically, including retry; ledger, tick and publication stay unchanged");
            }
        }
        t::TacticalSetup setup;
        setup.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 2, t::player_flag_commandable}};
        setup.units = {{10, 1, 2}};
        t::EconomyRules economy;
        // No funds, room or menu: a successful direct creation cannot have used Buy.
        economy.players = {{1, {}, 0, true}, {2, {}, 0, true}};
        t::UpgradeProfile upgrade;
        upgrade.type = 50;
        upgrade.increments_tech = true;
        upgrade.removes_previous = 51;
        t::UpgradeBonus bonus;
        bonus.applicable = {1}; bonus.percentages[0] = Q::from_raw(Q::scale / 2);
        upgrade.bonuses.push_back(bonus);
        economy.upgrades.push_back(upgrade);
        auto previous = upgrade; previous.type = 51; previous.increments_tech = false; previous.removes_previous = 0;
        economy.upgrades.push_back(previous);
        auto level = previous; level.type = 52; level.level_up = true; economy.upgrades.push_back(level);
        auto paying = previous; paying.type = 54; paying.bounties.push_back(t::UpgradeProfile::Bounty{Q::from_raw(Q::scale / 4), 0, {1}, false});
        economy.upgrades.push_back(paying);
        t::DurabilityTable durability;
        t::DurabilityProfile health; health.type_id = 1; health.max_hull = q(100);
        durability.profiles.push_back(health);
        auto made = t::TacticalSession::create(setup, {}, durability, {}, std::nullopt, {}, {}, {}, economy);
        expect(made.has_value(), "SSU-03: direct-creation session creates");
        if (!made) { std::cerr << made.error().message << '\n'; return; }
        auto& world = made.value();
        World fixture;
        auto& host = fixture.host;
        host->world = &world;
        host->snapshot = world.snapshot();
        host->setup.local_player = 2;
        host->setup.perception.campaign_game = false;
        // A commandable seat the simulation has no economy account for (defeated or account-less).
        host->setup.players.push_back(foc::AiPlayer{3, "NOACCOUNT", false, false, ""});
        host->players.clear();
        for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
        foc::AiType type; type.type_id = 50; type.name = "RESEARCH"; type.upgrade_object = true;
        type.tactical_cost = q(137); type.tactical_campaign_cost = q(251);
        host->setup.content.types.push_back(type);
        type.type_id = 51; type.name = "PREVIOUS"; host->setup.content.types.push_back(type);
        type.type_id = 52; type.name = "LEVEL"; host->setup.content.types.push_back(type);
        type.type_id = 54; type.name = "BOUNTY"; host->setup.content.types.push_back(type);
        // An ordinary object with neither an upgrade profile nor a spawn footprint stays refused.
        type.type_id = 53; type.name = "PLAIN"; type.upgrade_object = false; host->setup.content.types.push_back(type);
        host->types.clear(); host->types_by_name.clear();
        for (const auto& row : host->setup.content.types) {
            host->types.emplace(row.type_id, &row); host->types_by_name.emplace(row.name, &row);
        }
        host->view = foc::detail::build_view(world, *world.snapshot());
        auth::ModuleManifest modules;
        expect(modules.add("CREATE.LUA", R"lua(
function ReadWallet() wallet = Find_Player('local').Get_Credits() end
function Axis(object, index) local axes = {object.Get_Position().Get_XYZ()} return axes[index] end
function Create()
    local p = Find_Player('local')
    local ty = Find_Object_Type('RESEARCH')
    cost = ty.Get_Tactical_Build_Cost('ignored')
    prior = Create_Generic_Object('previous', {7, 8, 9}, p)
    created = Create_Generic_Object(ty, prior, p)
    immediate = created.Is_Valid() and created.Get_Type() == ty
        and created.Get_Owner() == p and Axis(created, 3) == 9
    lookup_pending = Find_First_Object('RESEARCH') == created
        and Find_First_Object('PREVIOUS') == prior
    invalid = not pcall(function() Create_Generic_Object(ty, {0, 0, 0}, p, 1) end)
        and not pcall(function() Create_Generic_Object('missing', {0, 0, 0}, p) end)
        and not pcall(function() Create_Generic_Object(ty, false, p) end)
        and not pcall(function() Create_Generic_Object(ty, {0, 0, 0}, nil) end)
        and not pcall(function() Create_Generic_Object('SHIP', {0, 0, 0}, p) end)
        and not pcall(function() Create_Generic_Object('LEVEL', {0, 0, 0}, p) end)
        and not pcall(function() Create_Generic_Object('BOUNTY', {0, 0, 0}, p) end)
        and not pcall(function() Create_Generic_Object('PLAIN', {0, 0, 0}, p) end)
    local orphan = Find_Player('NOACCOUNT')
    noaccount = orphan ~= nil and not pcall(function() Create_Generic_Object(ty, {0, 0, 0}, orphan) end)
end
-- SSU-10: a station doctrine script creates its hidden upgrade object at the station's own position and owner.
function Doctrine(object)
    doctrine = Create_Generic_Object('RESEARCH', object.Get_Position(), object.Get_Owner())
    doctrine_ok = doctrine.Is_Valid() and doctrine.Get_Type() == Find_Object_Type('RESEARCH')
        and doctrine.Get_Owner() == object.Get_Owner()
end
function Check()
    retained = created.Is_Valid() and prior.Is_Valid()
        and created.Get_Type().Get_Name() == 'RESEARCH'
        and created.Get_Owner().Get_ID() == 2
        and Axis(created, 1) == 7 and Axis(created, 2) == 8
    campaign_cost = Find_Object_Type('RESEARCH').Get_Tactical_Build_Cost()
end
)lua").has_value(), "SSU-03: creation script loads");
        auto scripts = auth::ScriptScheduler::create({}, modules);
        expect(scripts.has_value(), "SSU-03: creation scheduler starts"); if (!scripts) return;
        const auto bind = [&](auth::ScriptScheduler& scheduler) {
            std::vector<eawr::core::Diagnostic> errors;
            foc::tactical_ai_detail::register_globals(scheduler, host, errors);
            foc::tactical_ai_detail::register_methods(scheduler, host, errors);
            expect(errors.empty(), "SSU-03: production bindings register");
        };
        bind(scripts.value());
        const auto service = [&](auth::ScriptScheduler& scheduler, const std::string& name) {
            for (const auto instance : {1ULL, 2ULL}) {
                auth::ScriptEvent event;
                event.key = {scheduler.completed_tick() + 1, foc::producer_foc_engine, instance, 0};
                event.target = instance; event.kind = auth::ScriptEvent::Kind::call; event.name = name;
                expect(scheduler.submit_event(event).has_value(), "SSU-03: creation event submits");
            }
            return scheduler.service(executor);
        };
        for (const auto instance : {1ULL, 2ULL})
            expect(scripts.value().create_instance(instance, "CREATE.LUA").has_value(), "SSU-03: independent callers create");
        std::vector<t::ObjectTurnWallet> wallets{{1, q(29)}, {2, q(137)}};
        const t::ObjectTurnView wallet_turn{1, {}, wallets};
        host->view = foc::detail::build_turn_view(executor, wallet_turn, *host->view);
        wallets[1].credits = q(911); // the published turn view owns its immutable copy
        host->in_object_turn = true;
        const auto wallet_report = service(scripts.value(), "ReadWallet");
        expect(wallet_report && wallet_report.value().diagnostics.empty() && !host->rejected_turn_read.load(),
            "SOS-T1: staged wallet reads do not enter the completed-world reader");
        for (const auto instance : {1ULL, 2ULL}) {
            const auto value = scripts.value().read_global(instance, "wallet");
            expect(value && value.value() && std::get<Real>(value.value()->data) == ai::real(137),
                "SOS-T1: every worker reads the immutable staged wallet, not the zero completed wallet");
        }
        host->in_object_turn = false;
        host->view = foc::detail::build_view(world, *host->snapshot);
        const auto completed_wallet = service(scripts.value(), "ReadWallet");
        expect(completed_wallet && completed_wallet.value().diagnostics.empty(), "SOS-T1: completed wallet route remains admitted");
        for (const auto instance : {1ULL, 2ULL}) {
            const auto value = scripts.value().read_global(instance, "wallet");
            expect(value && value.value() && std::get<Real>(value.value()->data) == ai::real(0),
                "SOS-T1: completed calls retain their original wallet route and do not leak the staged projection");
        }
        auto report = service(scripts.value(), "Create");
        expect(report && report.value().diagnostics.empty() && report.value().commands.size() == 4,
            "SSU-03: parallel creation returns wrappers and rejects malformed or unsupported factories");
        if (!report) return;
        for (const auto instance : {1ULL, 2ULL}) for (const auto* name : {"immediate", "lookup_pending", "invalid", "noaccount"}) {
            const auto value = scripts.value().read_global(instance, name);
            expect(value && value.value() && std::get<bool>(value.value()->data), "SSU-03: same-call facts and invalid-argument controls; an owner without an economy account is a Lua error, not a tick abort");
        }
        const auto multiplayer_cost = scripts.value().read_global(1, "cost");
        expect(multiplayer_cost && multiplayer_cost.value() && std::get<Real>(multiplayer_cost.value()->data) == ai::real(137),
            "SSU-04: skirmish cost uses multiplayer data even when the type also has a campaign price");
        {
            // SSU-10: the Remake station doctrine call, with the station's own position and owner handles.
            auth::ScriptEvent doctrine_event;
            doctrine_event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 1, 0};
            doctrine_event.target = 1; doctrine_event.kind = auth::ScriptEvent::Kind::call; doctrine_event.name = "Doctrine";
            doctrine_event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 10}}};
            expect(scripts.value().submit_event(doctrine_event).has_value(), "SSU-10: doctrine event submits");
            const auto doctrine = scripts.value().service(executor);
            expect(doctrine && doctrine.value().diagnostics.empty() && doctrine.value().commands.size() == 1,
                "SSU-10: a doctrine script creates its upgrade object at the station's position and owner");
            const auto ok = scripts.value().read_global(1, "doctrine_ok");
            expect(ok && ok.value() && std::get<bool>(ok.value()->data), "SSU-10: the created doctrine object answers type and owner");
        }
        {
            // TSC-02: a camera key on an object the script created earlier in the same call reads the position it was made at
            // (M02's intro creates a Skipray and keys the camera on it at once); no position warning.
            auth::ModuleManifest keyed_modules;
            expect(keyed_modules.add("KEYED.LUA", R"lua(
function Keyed()
    local made = Create_Generic_Object('RESEARCH', {40, 50, 60}, Find_Player('local'))
    Set_Cinematic_Camera_Key(made, 90, 40, 0, 0, 0, 0, 0)
end
)lua").has_value(), "TSC-02: keyed creation script loads");
            auto keyed = auth::ScriptScheduler::create({}, keyed_modules);
            expect(keyed.has_value(), "TSC-02: keyed scheduler starts"); if (!keyed) return;
            bind(keyed.value());
            std::vector<eawr::core::Diagnostic> errors;
            foc::tactical_ai_detail::register_tactical_presentation(keyed.value(), host, errors);
            expect(errors.empty() && keyed.value().create_instance(1, "KEYED.LUA").has_value(), "TSC-02: keyed bindings register");
            auth::ScriptEvent event;
            event.key = {keyed.value().completed_tick() + 1, foc::producer_foc_engine, 1, 0};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Keyed";
            expect(keyed.value().submit_event(event).has_value(), "TSC-02: keyed event submits");
            const auto keyed_report = keyed.value().service(executor);
            std::optional<eawr::platform::StoryRequest> key;
            if (keyed_report) for (const auto& command : keyed_report.value().commands)
                if (const auto request = eawr::platform::parse_story_command(command)) key = *request;
            expect(keyed_report && keyed_report.value().diagnostics.empty() && key && key->kind == eawr::platform::StoryRequestKind::camera_key
                    && std::abs(key->position[0] - 40) < 1e-4 && std::abs(key->position[1] - 50) < 1e-4 && std::abs(key->position[2] - 60) < 1e-4,
                "TSC-02: a key on an object created earlier in the call reads where it was made, without the position warning");
        }
        std::uint64_t sequence{};
        for (const auto& request : report.value().commands) {
            const auto translated = foc::tactical_ai_detail::translate_order(request);
            expect(translated.has_value(), "SSU-03: creation translates"); if (!translated) return;
            t::PlayerCommand command{{0, translated.value().issuer, sequence++}, {}, translated.value().payload};
            const auto encoded = t::encode_command_body(command, setup);
            const auto decoded = encoded ? t::decode_command_body(encoded.value(), setup) : eawr::core::Result<t::PlayerCommand>::failure(encoded.error());
            expect(encoded && decoded && decoded.value() == command, "SSU-03: opcode 39 command round-trips");
            expect(!t::human_wire_payload(command.payload), "SSU-03: generic creation is engine-only");
            auto invalid = command; invalid.units = {10};
            expect(!t::encode_command_body(invalid, setup), "SSU-03: a factory command cannot carry an ordinary unit order");
            invalid = command; std::get<t::ScriptCreateObjectPayload>(invalid.payload).identity = 1;
            expect(!t::encode_command_body(invalid, setup), "SSU-03: creation references use their dedicated namespace");
            invalid = command; invalid.origin = t::CommandOrigin::seat;
            expect(!t::encode_command_body(invalid, setup), "SSU-03: a human seat cannot forge a factory command");
            if (encoded) {
                // The word after the identity holds the creation flags: 0, 1 (a story battle's Reinforce_Unit, TL-20), 3 (one the
                // script keeps) or 4 (a Spawn_Unit creation that faces the map origin, SSU-06), and 0, 1 and 3 with 8 (a
                // Reinforce_Unit that obeys the reinforcement rules, TL-20); any of these may add 16 (the creation takes its
                // owner's population); any other value is rejected.
                auto corrupt = encoded.value(); corrupt[36] = 2;
                expect(!t::decode_command_body(corrupt, setup), "SSU-03: a creation word outside the flag set is rejected");
                corrupt[36] = 5;
                expect(!t::decode_command_body(corrupt, setup), "SSU-06: the facing flag does not combine with the reinforcement flags");
                corrupt[36] = 12;
                expect(!t::decode_command_body(corrupt, setup), "TL-20: the facing flag does not combine with the obey-rules flag");
                corrupt[36] = 10;
                expect(!t::decode_command_body(corrupt, setup), "TL-20: the kept flag needs the reinforcement flag with obey-rules too");
                corrupt[36] = 28;
                expect(!t::decode_command_body(corrupt, setup), "TL-20: the facing flag does not combine with obey-rules under the population flag");
                corrupt[36] = 32;
                expect(!t::decode_command_body(corrupt, setup), "TL-20: a bit above the population flag is rejected");
                for (const std::uint8_t flags : {std::uint8_t{1}, std::uint8_t{3}, std::uint8_t{4}, std::uint8_t{8}, std::uint8_t{9}, std::uint8_t{11},
                         std::uint8_t{16}, std::uint8_t{20}, std::uint8_t{25}, std::uint8_t{27}}) {
                    auto flagged = encoded.value(); flagged[36] = flags;
                    const auto read = t::decode_command_body(flagged, setup);
                    expect(read && std::get<t::ScriptCreateObjectPayload>(read.value().payload).reinforcement == flags,
                        "SSU-03/TL-20: the creation flags 1, 3, 4, 8, 9 and 11 decode, alone and with 16");
                }
                for (std::size_t size = 0; size < encoded.value().size(); ++size)
                    expect(!t::decode_command_body(std::span(encoded.value()).first(size), setup), "SSU-03: truncated creation body is rejected");
            }
            expect(world.submit(command).has_value(), "SSU-03: creation submits without a station");
        }
        auto step = world.step(executor);
        expect(step && world.ledgers()[1].completed.size() == 4 && world.ledgers()[1].credits.raw() == 0
            && world.ledgers()[1].lifetime.empty() && world.ledgers()[1].tech_level == 0,
            "SSU-03: factory keeps prior upgrades and bypasses debit, queue, lifetime and tech bookkeeping");
        expect(step && step.value().snapshot->instances().front().durability->max_hull == q(150),
            "SSU-03/WPR-51: direct-created objects deliver their ordinary health bonus");
        if (!step) return;
        const auto state = world.save_checkpoint_state();
        const auto log = world.record();
        auto replay = t::TacticalSession::from_replay(log, {}, durability, {}, std::nullopt, {}, {}, {}, economy);
        expect(replay && replay.value().step(executor).has_value()
            && replay.value().state_sha256() == world.state_sha256(), "SSU-03: recorded factory commands reproduce the same world");
        auto resumed = t::TacticalSession::from_replay(log, {}, durability, {}, std::nullopt, {}, {}, {}, economy);
        expect(state && resumed && resumed.value().load_checkpoint_state(state.value()).has_value(), "SSU-03: creation metadata restores");
        if (!state || !resumed) return;
        {
            // SSU-05: a direct-created upgrade's physical object ID belongs to it alone. The corrupt checkpoints come from
            // the public writer after the held rows are edited through the checkpoint access seam, never from patched bytes.
            const auto refused = [&](const auto& edit, const std::string_view label) {
                auto source = t::TacticalSession::from_replay(log, {}, durability, {}, std::nullopt, {}, {}, {}, economy);
                auto target = t::TacticalSession::from_replay(log, {}, durability, {}, std::nullopt, {}, {}, {}, economy);
                if (!source || !target || !source.value().load_checkpoint_state(state.value()).has_value()) {
                    expect(false, std::string(label) + ": the corrupting fixture restores its clean checkpoint");
                    return;
                }
                auto& impl = t::checkpoint_detail::Access::state_for_testing(source.value());
                std::vector<t::CompletedBuild*> created;
                for (auto& account : impl.ledgers) for (auto& held : account.completed)
                    if (held.script_identity != 0) created.push_back(&held);
                expect(created.size() >= 2, std::string(label) + ": the fixture holds direct-created upgrades");
                if (created.size() < 2) return;
                edit(created, impl);
                const auto bytes = source.value().save_checkpoint_state();
                const auto loaded = bytes ? target.value().load_checkpoint_state(bytes.value()) : eawr::core::Result<void>::failure(bytes.error());
                expect(bytes && !loaded.has_value() && loaded.error().message.find("invalid direct-created upgrade identity") != std::string::npos,
                    std::string(label) + ": the load names the direct-created identity");
            };
            refused([](auto& held, auto&) { held[0]->object = 10U; },
                "SSU-05: a held object equal to a live unit ID is refused");
            refused([](auto& held, auto&) { held[1]->object = held[0]->object; },
                "SSU-05: two held objects with one ID are refused");
        }
        host->world = &resumed.value(); host->snapshot = resumed.value().snapshot();
        host->view = foc::detail::build_view(resumed.value(), *host->snapshot);
        t::ObjectTurnView turn;
        const auto turn_view = foc::detail::build_turn_view(executor, turn, *host->view);
        expect(turn_view->units.size() == 4, "SSU-03: hidden object references remain visible across object-turn projections");
        host->setup.perception.campaign_game = true;
        auto saved = scripts.value().save(executor);
        auto restored = auth::ScriptScheduler::create({}, modules);
        expect(saved && restored, "SSU-03: Lua wrapper save creates"); if (!saved || !restored) return;
        bind(restored.value());
        expect(restored.value().load(saved.value()).has_value(), "SSU-03: returned handles restore with Lua state");
        const auto checked = service(restored.value(), "Check");
        expect(checked && checked.value().diagnostics.empty(), "SSU-03: restored wrappers query committed objects");
        for (const auto instance : {1ULL, 2ULL}) {
            const auto retained = restored.value().read_global(instance, "retained");
            const auto cost = restored.value().read_global(instance, "campaign_cost");
            expect(retained && retained.value() && std::get<bool>(retained.value()->data)
                && cost && cost.value() && std::get<Real>(cost.value()->data) == ai::real(251),
                "SSU-03/04: saved wrappers retain type, owner and all position axes; campaign cost selects override");
        }
        expect(resumed.value().step(executor).has_value() && resumed.value().ledgers()[1].completed.size() == 4,
            "SSU-03: direct objects survive holder pruning");
        const auto hash = resumed.value().state_sha256();
        expect(!hash.empty(), "SSU-03: created world hashes");
        if (reference.empty()) reference = hash;
        else expect(reference == hash, "SSU-03: factory state agrees on 1/2/4/8 workers");
    }
}

void script_created_attachment_contracts() {
    namespace t = eawr::sim::tactical;
    using Q = eawr::sim::math::Fixed;
    t::TacticalSetup setup;
    setup.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 2, t::player_flag_commandable}};
    setup.units = {{10, 100, 2}};
    t::EconomyRules economy;
    economy.players = {{1, {}, 0, true}, {2, {}, 0, true}};
    t::UpgradeProfile upgrade; upgrade.type = 50; economy.upgrades.push_back(upgrade);
    foc::AiSetup config;
    config.players = {{1, "REBEL", false, false, ""}, {2, "EMPIRE", false, false, ""}};
    config.local_player = 2;
    foc::AiType station; station.type_id = 100; station.name = "STATION"; station.lua_script = "FACTORY_CREATOR";
    foc::AiType research; research.type_id = 50; research.name = "RESEARCH";
    research.lua_script = "CREATED_UPGRADE"; research.upgrade_object = true;
    config.content.types = {station, research};
    const std::map<std::string, std::string> modules{
        {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"},
        {"Data/Scripts/GameObject/FACTORY_CREATOR.lua", R"lua(
function Base_Definitions() ServiceRate=0 end
function main()
    child=Create_Generic_Object('RESEARCH',Object,Object.Get_Owner())
    assert(child.Is_Valid())
    while true do coroutine.yield(true) end
end
)lua"},
        {"Data/Scripts/GameObject/CREATED_UPGRADE.lua", R"lua(
function Base_Definitions() ServiceRate=0 end
function main()
    while true do
        assert(Object.Is_Valid() and Object.Get_Type()==Find_Object_Type('RESEARCH'))
        assert(Object.Get_Owner()==Find_Player('local'))
        Object.Get_Owner().Give_Money(7)
        coroutine.yield(true)
    end
end
)lua"}};
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = t::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, {}, economy);
        expect(world.has_value(), "SSU-05: created attachment world starts"); if (!world) return;
        auto session = foc::create_session(std::move(world).value(), config, modules);
        expect(session.has_value(), "SSU-05: production attachment bridge starts"); if (!session) return;
        std::optional<auth::ScriptedTacticalSession> uninterrupted;
        std::vector<std::string> hashes;
        for (std::uint64_t frame = 0; frame < 12; ++frame) {
            const auto tick = session.value().step(executor);
            expect(tick && tick.value().scripts.diagnostics.empty(), "SSU-05: authored created-upgrade script attaches and pumps without identity or binding faults");
            if (!tick) { std::cerr << tick.error().message << '\n'; return; }
            hashes.push_back(tick.value().state_sha256);
            if (uninterrupted) {
                const auto control = uninterrupted->step(executor);
                expect(control && control.value().state_sha256 == tick.value().state_sha256,
                    "SSU-05: restored created attachment continues with identical world and Lua state");
            }
            if (frame != 6) continue;
            const auto saved = session.value().save_scripts();
            const auto checkpoint = session.value().world().save_checkpoint_state();
            auto prepared = foc::prepare_session(config, modules);
            auto restored_world = t::TacticalSession::from_replay(session.value().record(), {}, {}, {}, std::nullopt, {}, {}, {}, economy);
            expect(saved && checkpoint && prepared && restored_world, "SSU-05: created attachment checkpoint captures");
            if (!saved || !checkpoint || !prepared || !restored_world) return;
            expect(prepared.value().scripts.load(saved.value().scheduler).has_value(), "SSU-05: unchanged save format restores a full 64-bit attachment handle");
            const auto held_ledgers = session.value().world().ledgers();
            const auto& held = held_ledgers[1].completed;
            expect(held.size() == 1, "SSU-05: creator produces exactly one upgrade"); if (held.size() != 1) return;
            const auto object = prepared.value().scripts.read_global(foc::first_object_instance + held.front().object, "Object");
            const auto child = prepared.value().scripts.read_global(foc::first_object_instance + 10, "child");
            expect(object && child && object.value() && child.value()
                && std::get<auth::Handle>(object.value()->data) == std::get<auth::Handle>(child.value()->data)
                && std::get<auth::Handle>(object.value()->data).id == held.front().script_identity,
                "SSU-05: attachment Object is the creator's exact returned wrapper; instance uses physical allocation");
            expect(restored_world.value().load_checkpoint_state(checkpoint.value()).has_value(), "SSU-05: hidden allocation restores");
            auto restored = auth::ScriptedTacticalSession::restore(std::move(restored_world).value(), std::move(prepared.value().scripts), saved.value());
            expect(restored && prepared.value().bind(restored.value()), "SSU-05: restored bridge derives due pumps from full object handles");
            if (!restored) return;
            uninterrupted.emplace(std::move(session).value());
            session = std::move(restored);
        }
        expect(session.value().world().ledgers()[1].credits > Q{},
            "SSU-05: created-upgrade object-turn pumps keep delivering their authored effects after restore");
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "SSU-05: created attachment and save-load agree on 1/2/4/8 workers");
    }
}

// SSU-08, PG-03, PG-06: a script that creates its force and asks Variable_Self.Force in the same service sees it (a mode
// script that creates its station and then tests "am I defeated" must not read an empty side).
void script_creation_force_contracts() {
    namespace t = eawr::sim::tactical;
    using Q = eawr::sim::math::Fixed;
    using Real = eawr::script::numeric::LuaNumber;
    const auto q = [](std::int64_t value) { return Q::from_integer(value).value(); };
    constexpr t::TypeId ship_type = 60;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        t::TacticalSetup setup;
        setup.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 2, t::player_flag_commandable}};
        setup.units = {{10, ship_type, 2}};
        t::EconomyRules economy;
        economy.players = {{1, {}, 0, true}, {2, {}, 0, true}};
        economy.footprints.push_back(t::FootprintProfile{ship_type, std::nullopt, Q{}});
        t::DurabilityTable durability;
        t::DurabilityProfile health; health.type_id = ship_type; health.max_hull = q(100);
        durability.profiles.push_back(health);
        auto made = t::TacticalSession::create(setup, {}, durability, {}, std::nullopt, {}, {}, {}, economy);
        expect(made.has_value(), "SSU-08: force session creates");
        if (!made) { std::cerr << made.error().message << '\n'; return; }
        World fixture;
        auto& host = fixture.host;
        host->world = &made.value();
        host->snapshot = made.value().snapshot();
        host->setup.local_player = 1;
        host->players.clear();
        for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
        foc::AiType type; type.type_id = ship_type; type.name = "SHIPX"; type.unit_ai = true;
        type.category_bits = 1; type.combat_power = ai::real(100);
        auto silent = type; silent.type_id = ship_type + 1; silent.name = "SILENT"; silent.unit_ai = false;
        host->setup.content.types = {type, silent};
        host->types.clear(); host->types_by_name.clear();
        for (const auto& row : host->setup.content.types) {
            host->types.emplace(row.type_id, &row); host->types_by_name.emplace(row.name, &row);
        }
        host->view = foc::detail::build_view(made.value(), *host->snapshot);
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
        auto equations = ai::EquationSet::parse({{"force.xml", "<Root><Own>Variable_Self.ForceUnnormalized</Own>"
            "<Gone>Variable_Self.Force == 0.0</Gone></Root>"}}, converters);
        expect(equations.has_value(), "SSU-08: force equations parse"); if (!equations) return;
        ai::AiData data; data.equations = std::move(equations).value();
        ai::Engine engine(host, std::move(data), {});
        host->engine = &engine;
        auth::ModuleManifest modules;
        expect(modules.add("FORCE.LUA", R"lua(
function Check()
    local me = Find_Player('local')
    before = EvaluatePerception('Own', me)
    gone_before = EvaluatePerception('Gone', me)
    Spawn_Unit(Find_Object_Type('SHIPX'), {100, 0, 0}, me)
    after = EvaluatePerception('Own', me)
    gone_after = EvaluatePerception('Gone', me)
end
)lua").has_value(), "SSU-08: force script loads");
        auto scripts = auth::ScriptScheduler::create({}, modules);
        expect(scripts.has_value(), "SSU-08: scheduler starts"); if (!scripts) return;
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
        foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
        foc::tactical_ai_detail::register_battle_object_bindings(scripts.value(), host, errors); // Spawn_Unit
        expect(errors.empty() && scripts.value().create_instance(1, "FORCE.LUA").has_value(), "SSU-08: bindings register");
        auth::ScriptEvent event;
        event.key = {1, foc::producer_foc_engine, 1, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
        expect(scripts.value().submit_event(event).has_value(), "SSU-08: event submits");
        const auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.empty(), "SSU-08: the check services without a diagnostic");
        if (report) for (const auto& row : report.value().diagnostics) std::cerr << row.code << ' ' << row.message << '\n';
        for (const auto& [name, expected] : {std::pair{"before", 0}, std::pair{"gone_before", 1}, std::pair{"after", 100},
                 std::pair{"gone_after", 0}}) {
            const auto value = scripts.value().read_global(1, name);
            const auto* number = value && value.value() ? std::get_if<Real>(&value.value()->data) : nullptr;
            expect(number != nullptr && *number == ai::real(expected),
                "SSU-08: the staged ship counts in its owner's total force in the same service");
        }
        host->engine = nullptr;
    }
}

// WGS-P11 (legacy #10527): on a side two seats share, the units an object script creates go to the seat that controls
// its object; a script with no object leaves them one of the side's seats.
void object_spawn_seat_contracts() {
    namespace t = eawr::sim::tactical;
    using Q = eawr::sim::math::Fixed;
    const auto q = [](std::int64_t value) { return Q::from_integer(value).value(); };
    constexpr t::TypeId ship_type = 60;
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        t::TacticalSetup setup;
        setup.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 2, t::player_flag_commandable}};
        setup.units = {{10, ship_type, 1}, {11, ship_type, 2}};
        t::EconomyRules economy;
        economy.campaign = true;
        for (const auto owner : {1U, 2U}) {
            t::EconomyPlayer account;
            account.player = owner; account.credit_cap = Q{}; account.population_cap = 20; account.ai = owner == 2;
            economy.players.push_back(account);
        }
        economy.footprints.push_back(t::FootprintProfile{ship_type, std::nullopt, Q{}});
        setup.first_free_entity_id = 12;
        setup.campaign.emplace(); setup.campaign->players = economy.players;
        setup.controllers.emplace();
        setup.controllers->factions = {{1, t::FactionController::humans}, {2, t::FactionController::ai}};
        for (const std::uint32_t seat : {1U, 2U}) setup.controllers->seats.push_back({{seat}, 1, eawr::sim::SeatKind::human, true});
        setup.controllers->seats.push_back({{3}, 2, eawr::sim::SeatKind::ai, true});
        for (auto& unit : setup.units) {
            unit.control = t::UnitControl::mobile;
            unit.controller_seat = {unit.owner == 1 ? 2U : 3U};
        }
        t::MotionTable motion;
        t::DurabilityTable durability;
        t::DurabilityProfile health; health.type_id = ship_type; health.max_hull = q(100);
        durability.profiles.push_back(health);
        auto made = t::TacticalSession::create(setup, {}, durability, motion, std::nullopt, {}, {}, {}, economy);
        expect(made.has_value(), "WGS-P11: shared-side session creates");
        if (!made) { std::cerr << made.error().message << '\n'; return; }
        auto& world = made.value();
        World fixture;
        auto& host = fixture.host;
        host->world = &world;
        host->snapshot = world.snapshot();
        host->setup.local_player = 1;
        host->players.clear();
        for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
        foc::AiType type; type.type_id = ship_type; type.name = "SHIPX"; type.selectable = true; type.locomotor = true;
        host->setup.content.types.push_back(type);
        host->types.clear(); host->types_by_name.clear();
        for (const auto& row : host->setup.content.types) {
            host->types.emplace(row.type_id, &row); host->types_by_name.emplace(row.name, &row);
        }
        host->view = foc::detail::build_view(world, *host->snapshot);
        auth::ModuleManifest modules;
        expect(modules.add("ESCORT.LUA", R"lua(
function Spawn()
    for i = 1, 3 do Spawn_Unit(Find_Object_Type('SHIPX'), {i * 100, 0, 0}, Find_Player('local')) end
end
)lua").has_value(), "WGS-P11: script loads");
        auto scripts = auth::ScriptScheduler::create({}, modules);
        expect(scripts.has_value(), "WGS-P11: scheduler starts"); if (!scripts) return;
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
        foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
        foc::tactical_ai_detail::register_battle_object_bindings(scripts.value(), host, errors);
        // The object script of unit 10, and a script that belongs to no object.
        const auto object_instance = foc::first_object_instance + 10;
        std::uint64_t sequence{};
        for (const auto instance : {object_instance, std::uint64_t{1}}) {
            expect(scripts.value().create_instance(instance, "ESCORT.LUA").has_value(), "WGS-P11: instance creates");
            auth::ScriptEvent event;
            event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, instance, 0};
            event.target = instance; event.kind = auth::ScriptEvent::Kind::call; event.name = "Spawn";
            expect(scripts.value().submit_event(event).has_value(), "WGS-P11: event submits");
            const auto report = scripts.value().service(executor);
            expect(report && report.value().diagnostics.empty(), "WGS-P11: the call services without a diagnostic");
            if (!report) return;
            std::size_t creations{};
            for (const auto& request : report.value().commands) {
                if (request.verb != foc::verb_create_object) continue;
                const auto translated = foc::tactical_ai_detail::translate_order(request);
                expect(translated.has_value(), "WGS-P11: the creation translates"); if (!translated) return;
                expect(translated.value().units == (instance == object_instance ? std::vector<eawr::sim::EntityId>{10}
                        : std::vector<eawr::sim::EntityId>{}),
                    "WGS-P11: only an object script's creation names its object");
                t::PlayerCommand creation{{0, translated.value().issuer, sequence++}, translated.value().units,
                    translated.value().payload};
                creation.origin = t::CommandOrigin::engine; // as the scripted session names it in a shared-side battle
                const auto submitted = world.submit(creation);
                expect(submitted.has_value(), "WGS-P11: the creation submits");
                if (!submitted) std::cerr << submitted.error().message << '\n';
                ++creations;
            }
            expect(creations == 3, "WGS-P11: three creations are queued");
        }
        const auto step = world.step(executor);
        expect(static_cast<bool>(step), "WGS-P11: the creation tick commits");
        if (!step) return;
        std::size_t followed{}, shared{};
        for (const auto& unit : world.snapshot()->instances()) {
            if (unit.entity_id < 12) continue;
            expect(unit.control == t::UnitControl::mobile && (unit.controller_seat.value == 1 || unit.controller_seat.value == 2),
                "WGS-P11: every created unit belongs to a seat of its side");
            // The object script's creations run first, so they hold the lowest new identities.
            if (unit.entity_id < 15) followed += unit.controller_seat.value == 2 ? 1U : 0U;
            else shared += unit.controller_seat.value == 1 ? 1U : 0U;
        }
        expect(followed == 3, "WGS-P11: an object's escort follows the seat that controls the object");
        expect(shared >= 1 && shared < 3, "WGS-P11: without an object the side's seats take the units in turn");
        if (reference.empty()) reference = step.value().state_sha256;
        expect(reference == step.value().state_sha256, "WGS-P11: the creation agrees at 1/2/4/8 workers");
    }
}

void script_spawn_contracts() {
    // Spawn_Unit / Spawn_Special_Weapon: the handles answer at once, the staged grouping equals the committed one, same-step
    // commands on the staged objects reach the committed objects, malformed calls are refused, and the whole run is
    // replayed (it goes through the ordered creation command) and agrees at every worker count.
    namespace t = eawr::sim::tactical;
    using Q = eawr::sim::math::Fixed;
    const auto q = [](std::int64_t value) { return Q::from_integer(value).value(); };
    constexpr t::TypeId craft_type = 101, wing_type = 100, ship_type = 60, weapon_type = 70, large_type = 102, empty_type = 103,
        wing_team_type = 104;
    constexpr std::size_t wing_members = 5, wing_team = 2;
    std::string reference, raid_reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        t::TacticalSetup setup;
        setup.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 2, t::player_flag_commandable}};
        setup.players.push_back({3, 3, 3, 0}); // background owner, no seat or account
        setup.units = {{10, 1, 2}};
        t::EconomyRules economy;
        economy.players = {{1, {}, 0, true}, {2, {}, 0, true}};
        for (const auto type : {ship_type, weapon_type, craft_type})
            economy.footprints.push_back(t::FootprintProfile{type, std::nullopt, Q{}});
        t::MotionTable motion;
        t::CraftProfile craft;
        craft.type_id = craft_type; craft.max_speed = q(5); craft.min_speed = q(1); craft.rate_of_turn = q(6);
        craft.lift = q(6); craft.thrust = q(1); craft.roll_rate = q(6); craft.bank_angle = q(70); craft.strafe_distance = q(200);
        motion.squadrons.craft = {craft};
        t::SquadronProfile wing;
        wing.type_id = wing_type;
        wing.members.assign(wing_members, craft_type);
        wing.offsets.assign(wing_members, eawr::sim::math::Vec3{});
        wing.max_squad_size = wing_team;
        auto large = wing;
        large.type_id = large_type;
        large.members.assign(t::script_reference_member_limit, craft_type);
        large.offsets.assign(large.members.size(), eawr::sim::math::Vec3{});
        auto empty = wing;
        empty.type_id = empty_type;
        motion.squadrons.squadrons = {wing, large, empty};
        const auto layout = motion.squadrons.spawn_layout(wing_type);
        expect(layout && layout->members == 5 && layout->teams == std::vector<std::size_t>({2, 2, 1}),
            "Spawn_Unit: the shared grouping splits five craft by the authored maximum into 2, 2 and 1");
        const auto lone = motion.squadrons.spawn_layout(ship_type);
        expect(lone && lone->members == 1 && lone->teams.empty(), "Spawn_Unit: a ship is one object and no team");
        t::DurabilityTable durability;
        for (const auto type : {ship_type, weapon_type, craft_type}) {
            t::DurabilityProfile health; health.type_id = type; health.max_hull = q(100);
            durability.profiles.push_back(health);
        }
        auto made = t::TacticalSession::create(setup, {}, durability, motion, std::nullopt, {}, {}, {}, economy);
        expect(made.has_value(), "Spawn_Unit: session creates");
        if (!made) { std::cerr << made.error().message << '\n'; return; }
        auto& world = made.value();
        // Session validation normally prevents empty squadrons; inject one to exercise the binding's defensive seam.
        auto& fixture_squadrons = const_cast<t::MotionTable&>(world.motion()).squadrons.squadrons;
        fixture_squadrons.back().members.clear(); fixture_squadrons.back().offsets.clear();
        World fixture;
        auto& host = fixture.host;
        host->world = &world;
        host->snapshot = world.snapshot();
        host->setup.local_player = 2;
        host->setup.perception.campaign_game = false;
        host->setup.special_weapon_source = eawr::sim::math::Vec3{q(300), q(400), q(0)};
        host->setup.players.push_back({3, "HOSTILE", false, false, ""});
        host->players.clear();
        for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
        const auto add_type = [&](const t::TypeId id, const char* name) {
            foc::AiType type; type.type_id = id; type.name = name; type.selectable = true; type.locomotor = true; type.moves = true;
            host->setup.content.types.push_back(type);
        };
        add_type(craft_type, "CRAFT"); add_type(wing_type, "WING"); add_type(ship_type, "SHIPX"); add_type(weapon_type, "WEAPONX");
        add_type(large_type, "LARGE"); add_type(empty_type, "EMPTY"); add_type(wing_team_type, "WINGTEAM");
        for (auto& row : host->setup.content.types) if (row.type_id == wing_type) row.represented_type = wing_team_type;
        host->types.clear(); host->types_by_name.clear();
        for (const auto& row : host->setup.content.types) {
            host->types.emplace(row.type_id, &row); host->types_by_name.emplace(row.name, &row);
        }
        host->view = foc::detail::build_view(world, *host->snapshot);
        // The local player (2) runs an AI, so a script's reinforcement leaves its free store (TL-20).
        ai::Engine engine(host, {}, {});
        ai::EngineContractAccess::proposal_fixture(engine);
        host->engine = &engine;
        expect(engine.runs_player(2), "TL-20: the reinforcing player runs an AI");
        auth::ModuleManifest modules;
        expect(modules.add("SPAWN.LUA", R"lua(
function Axis(object, index) local axes = {object.Get_Position().Get_XYZ()} return axes[index] end
function Spawn()
    local p = Find_Player('local')
    local wing = Find_Object_Type('WING')
    -- SSU-06: craft that form teams are answered as their teams; the craft are found by type.
    teams = Spawn_Unit(wing, {5, 6, 7}, p)
    -- RGC-113: the list answers the newest first; members holds the craft in creation order.
    local crafts = Find_All_Objects_Of_Type(Find_Object_Type('CRAFT'))
    members = {crafts[5], crafts[4], crafts[3], crafts[2], crafts[1]}
    count_ok = crafts[5] ~= nil and crafts[6] == nil and teams[3] ~= nil and teams[4] == nil
    handles_ok = members[1].Is_Valid() and members[1].Get_Type() == Find_Object_Type('CRAFT')
        and members[1].Get_Owner() == p and Axis(members[1], 1) == 5
    local a = members[1].Get_Parent_Object()
    local b = members[2].Get_Parent_Object()
    local c = members[3].Get_Parent_Object()
    local d = members[4].Get_Parent_Object()
    local e = members[5].Get_Parent_Object()
    grouping_ok = a == b and c == d and a ~= c and e ~= c and e ~= a and a.Get_Type() == wing and a.Is_Valid()
        and a == teams[1] and c == teams[2] and e == teams[3]
    -- RGC-113: the newest object answers, so the last craft and the last team
    lookup_ok = Find_First_Object('CRAFT') == members[5] and Find_First_Object('WING') == e
    local named = Find_All_Objects_Of_Type('CRAFT')
    lookup_ok = lookup_ok and named[1] == members[5] and named[5] == members[1]
    -- SSU-06: extra trailing arguments are ignored, as in the original
    ship = Spawn_Unit(Find_Object_Type('SHIPX'), members[1], p, true, 'extra')[1]
    ship.Teleport({50, 60, 0})
    ship.Make_Invulnerable(true)
    weapon = Spawn_Special_Weapon('WEAPONX', p)
    weapon_ok = weapon.Is_Valid() and weapon.Get_Type() == Find_Object_Type('WEAPONX') and Axis(weapon, 1) == 300
        and Axis(weapon, 2) == 400
    invalid = not pcall(function() Spawn_Unit('WING', {0, 0, 0}, p) end)
        and not pcall(function() Spawn_Unit(wing, {0, 0, 0}) end)
        and not pcall(function() Spawn_Unit(wing, false, p) end)
        and not pcall(function() Spawn_Unit(wing, {0, 0, 0}, nil) end)
        and not pcall(function() Spawn_Special_Weapon(Find_Object_Type('WEAPONX'), p) end)
        and not pcall(function() Spawn_Special_Weapon('WEAPONX', p, p) end)
        and not pcall(function() Spawn_Special_Weapon('MISSING', p) end)
    oversized_refused = not pcall(function() Spawn_Unit(Find_Object_Type('LARGE'), {0, 0, 0}, p) end)
    empty_refused = not pcall(function() Spawn_Unit(Find_Object_Type('EMPTY'), {0, 0, 0}, p) end)
    -- Reinforce_Unit (#8632): a block that is not finished in the step that made it, and checked arguments.
    local reinforcement = Reinforce_Unit(Find_Object_Type('CRAFT'), {9, 9, 0}, p)
    reinforce_pending = reinforcement ~= nil and reinforcement.IsFinished() == false and reinforcement.Result() == false
    reinforce_invalid = not pcall(function() Reinforce_Unit('CRAFT', {0, 0, 0}, p) end)
        and not pcall(function() Reinforce_Unit(Find_Object_Type('CRAFT'), {0, 0, 0}) end)
        and not pcall(function() Reinforce_Unit(Find_Object_Type('CRAFT'), {0, 0, 0}, 5) end)
        and not pcall(function() Reinforce_Unit(Find_Object_Type('CRAFT'), 'not a position', p) end)
end
-- SSU-12: once committed, the objects the queries hand out are the wrappers the creation answered. RGC-113: the newest
-- craft is Reinforce_Unit's, then the wing's from its last to its first.
function Same()
    local craft = Find_All_Objects_Of_Type(Find_Object_Type('CRAFT'))
    same_ok = Find_First_Object('SHIPX') == ship and craft[2].Get_Parent_Object() == teams[3]
    -- RGC-113a: the wing's teams answer by their Create_Team_Type container, by name and by type handle, not by the wing's type
    local by_team = Find_All_Objects_Of_Type('WINGTEAM')
    team_ok = table.getn(by_team) == 3 and by_team[1] == teams[3] and by_team[3] == teams[1]
        and table.getn(Find_All_Objects_Of_Type(Find_Object_Type('WINGTEAM'))) == 3
        and table.getn(Find_All_Objects_Of_Type('WING')) == 0 and table.getn(Find_All_Objects_Of_Type(Find_Object_Type('WING'))) == 0
        and table.getn(Find_All_Objects_Of_Type('SHIPX')) == 1
        and craft[6].Get_Parent_Object() == teams[1] and Find_First_Object('WING') == teams[3]
end
function Reinforce_Story()
    story_block = Reinforce_Unit(Find_Object_Type('SHIPX'), {9, 9, 0}, Find_Player('local'), false)
end
function Raid()
    local raider = Find_Player('Hostile')
    raider.Enable_As_Actor()
    local vessel = Spawn_Unit(Find_Object_Type('SHIPX'), {600, 600, 0}, raider)[1]
    if vessel.Get_Owner() == raider and raider.Is_Enemy(Find_Player('Rebel')) and raider.Is_Enemy(Find_Player('Empire')) then
        members[1].Change_Owner(raider)
    end
end
-- A mod's station script hides the helper ship it spawned in the same step (#10251).
function Spawn_Hidden()
    local helper = Spawn_Unit(Find_Object_Type('SHIPX'), {1, 2, 0}, Find_Player('local'))[1]
    Hide_Object(helper, 1)
end
function Reinforce_Story_Anywhere()
    anywhere_block = Reinforce_Unit(Find_Object_Type('SHIPX'), {9, 9, 0}, Find_Player('local'), true, false)
end
)lua").has_value(), "Spawn_Unit: script loads");
        auto scripts = auth::ScriptScheduler::create({}, modules);
        expect(scripts.has_value(), "Spawn_Unit: scheduler starts"); if (!scripts) return;
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
        foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
        foc::tactical_ai_detail::register_battle_object_bindings(scripts.value(), host, errors);
        foc::tactical_ai_detail::register_tactical_presentation(scripts.value(), host, errors);
        expect(errors.empty(), "Spawn_Unit: production bindings register");
        expect(scripts.value().create_instance(1, "SPAWN.LUA").has_value(), "Spawn_Unit: caller instance creates");
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 1, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Spawn";
        expect(scripts.value().submit_event(event).has_value(), "Spawn_Unit: event submits");
        const auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.empty(), "Spawn_Unit: the call services without a diagnostic");
        if (report) for (const auto& note : report.value().diagnostics) std::cerr << "Spawn_Unit diagnostic: " << note.code << ": " << note.message << "\n";
        if (!report) return;
        for (const auto* name : {"count_ok", "handles_ok", "grouping_ok", "lookup_ok", "weapon_ok", "invalid", "oversized_refused", "empty_refused", "reinforce_pending", "reinforce_invalid"}) {
            const auto value = scripts.value().read_global(1, name);
            expect(value && value.value() && std::get_if<bool>(&value.value()->data) && *std::get_if<bool>(&value.value()->data), std::string("Spawn_Unit: ") + name);
        }
        // Three creations, then the two commands on the staged ship, in script order; then Reinforce_Unit's creation, its
        // free-store exclusion and the poll its IsFinished makes (TL-20).
        std::vector<std::uint64_t> spawn_new_orders;
        const auto spawn_commands = without_new_orders(report.value().commands, &spawn_new_orders);
        const auto spawn_teleport = std::find_if(spawn_commands.begin(), spawn_commands.end(),
            [](const auth::ScriptCommand& command) { return command.verb == foc::verb_teleport_position; });
        const auto* teleported = spawn_teleport != spawn_commands.end() && spawn_teleport->arguments.size() > 1
            ? std::get_if<auth::Handle>(&spawn_teleport->arguments[1].data) : nullptr;
        expect(teleported != nullptr && spawn_new_orders == std::vector<std::uint64_t>{teleported->id},
            "EX-31: the staged ship's Teleport stages new orders for it");
        expect(spawn_commands.size() == 8, "Spawn_Unit: creations (Reinforce_Unit's included) and same-step commands are queued in script order");
        if (spawn_commands.size() == 8) {
            const auto& exclusion = spawn_commands[6];
            const auto excluded = foc::tactical_ai_detail::translate_order(exclusion);
            const auto* payload = excluded ? std::get_if<t::ScriptPreventAiPayload>(&excluded.value().payload) : nullptr;
            expect(exclusion.verb == foc::verb_prevent_ai_usage && payload != nullptr && payload->excluded,
                "TL-20: the reinforcement's creation is followed by its free-store exclusion");
            expect(spawn_commands.back().verb == foc::verb_poll_creations, "TL-20: IsFinished polls the block made in the same step");
        }
        std::uint64_t sequence{};
        std::uint64_t wing_base{}, ship_base{}, reinforce_base{};
        for (const auto& request : spawn_commands) {
            const auto translated = foc::tactical_ai_detail::translate_order(request);
            expect(translated.has_value(), "Spawn_Unit: the command translates"); if (!translated) return;
            const auto* creation = std::get_if<t::ScriptCreateObjectPayload>(&translated.value().payload);
            if (creation && (creation->type == wing_type || creation->type == ship_type))
                expect(creation->reinforcement == (t::script_creation_faces_origin | t::script_creation_population),
                    "SSU-06: a Spawn_Unit creation faces the map origin and takes its owner's population");
            else if (creation)
                expect((creation->reinforcement & t::script_creation_faces_origin) == 0,
                    "SSU-06: Spawn_Special_Weapon and Reinforce_Unit creations do not take the Spawn_Unit facing");
            if (creation && creation->type == wing_type) wing_base = creation->identity;
            else if (creation && creation->type == ship_type) ship_base = creation->identity;
            else if (creation && creation->type == craft_type) reinforce_base = creation->identity;
            expect(world.submit(t::PlayerCommand{{0, translated.value().issuer, sequence++}, translated.value().units, translated.value().payload}).has_value(),
                "Spawn_Unit: the command submits");
        }
        fixture_squadrons.back() = empty;
        auto step = world.step(executor);
        expect(static_cast<bool>(step), "Spawn_Unit: the creation tick commits");
        if (!step) return;
        // The committed grouping is the staged one: member k carries wing_base + k, its team wing_base + 5 + team index.
        const auto references = world.script_references();
        std::map<std::uint64_t, eawr::sim::EntityId> by_reference(references.begin(), references.end());
        std::vector<std::size_t> committed_teams;
        bool grouped = by_reference.size() >= wing_members + 3;
        for (const auto& squadron : world.squadrons()) {
            const auto team = by_reference.find(wing_base + wing_members + committed_teams.size());
            if (squadron.members.size() == 0 || team == by_reference.end() || team->second != squadron.container) continue;
            for (std::size_t at = 0; at < squadron.members.size(); ++at) {
                const auto member = by_reference.find(wing_base + committed_teams.size() * wing_team + at);
                grouped = grouped && member != by_reference.end() && member->second == squadron.members[at];
            }
            committed_teams.push_back(squadron.members.size());
        }
        expect(grouped && committed_teams == layout->teams, "Spawn_Unit: the staged grouping equals the committed grouping");
        const auto ship_ref = by_reference.find(ship_base);
        const auto landed = ship_ref == by_reference.end() ? std::optional<t::UnitState>{} : world.unit_state(ship_ref->second);
        expect(landed && landed->type_id == ship_type && landed->position.x == q(50) && landed->position.y == q(60),
            "Spawn_Unit: a same-step Teleport on the staged ship reaches the committed ship");
        {
            host->snapshot = world.snapshot();
            host->view = foc::detail::build_view(world, *host->snapshot);
            auth::ScriptEvent same;
            same.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 1, 0};
            same.target = 1; same.kind = auth::ScriptEvent::Kind::call; same.name = "Same";
            expect(scripts.value().submit_event(same).has_value(), "SSU-12: the later call submits");
            const auto same_report = scripts.value().service(executor);
            const auto same_ok = scripts.value().read_global(1, "same_ok");
            expect(same_report && same_report.value().diagnostics.empty() && same_ok && same_ok.value()
                    && std::get_if<bool>(&same_ok.value()->data) && *std::get_if<bool>(&same_ok.value()->data),
                "SSU-12: a committed creation compares equal to the handle its creation answered");
            const auto team_ok = scripts.value().read_global(1, "team_ok");
            expect(team_ok && team_ok.value() && std::get_if<bool>(&team_ok.value()->data) && *std::get_if<bool>(&team_ok.value()->data),
                "RGC-113a: a squadron with a team container is found by the container's type, not its own");
        }
        {
            const auto reinforced = by_reference.find(reinforce_base);
            const auto snapshot = world.snapshot();
            const auto instances = snapshot->instances();
            const auto row = reinforced == by_reference.end() ? instances.end() : std::find_if(instances.begin(), instances.end(),
                [&](const auto& instance) { return instance.entity_id == reinforced->second; });
            const auto plain = ship_ref == by_reference.end() ? instances.end() : std::find_if(instances.begin(), instances.end(),
                [&](const auto& instance) { return instance.entity_id == ship_ref->second; });
            expect(row != instances.end() && row->script_ai_excluded && plain != instances.end() && !plain->script_ai_excluded,
                "TL-20: the committed reinforcement is outside its owner's free store; a Spawn_Unit object is not");
        }
        const auto log = world.record();
        auto replay = t::TacticalSession::from_replay(log, {}, durability, motion, std::nullopt, {}, {}, {}, economy);
        expect(replay && replay.value().step(executor).has_value() && replay.value().state_sha256() == world.state_sha256(),
            "Spawn_Unit: the recorded creation reproduces the same world");
        const auto hash = world.state_sha256();
        if (reference.empty()) reference = hash;
        else expect(reference == hash, "Spawn_Unit: the spawned world agrees on 1 and 8 workers");
        {
            // TL-20 in a story battle (a campaign battle that runs a mission plot, WST-45): the creation carries the
            // reinforcement flags, and the free-store exclusion follows it all the same.
            host->setup.perception.campaign_game = true;
            host->setup.story_plots = std::make_shared<const foc::StoryPlotLink>();
            auth::ScriptEvent story;
            story.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 1, 0};
            story.target = 1; story.kind = auth::ScriptEvent::Kind::call; story.name = "Reinforce_Story";
            expect(scripts.value().submit_event(story).has_value(), "TL-20: the story battle's call submits");
            const auto story_report = scripts.value().service(executor);
            expect(story_report && story_report.value().diagnostics.empty() && story_report.value().commands.size() == 2,
                "TL-20: a story battle's Reinforce_Unit queues its creation and one exclusion");
            if (story_report && story_report.value().commands.size() == 2) {
                const auto created = foc::tactical_ai_detail::translate_order(story_report.value().commands.front());
                const auto* creation = created ? std::get_if<t::ScriptCreateObjectPayload>(&created.value().payload) : nullptr;
                expect(creation != nullptr && creation->type == ship_type
                        && creation->reinforcement == (t::script_creation_reinforcement | t::script_creation_kept | t::script_creation_obey_rules
                            | t::script_creation_population),
                    "TL-20: the story battle's creation carries the kept reinforcement flags and, by default, obeys the rules");
                const auto excluded = foc::tactical_ai_detail::translate_order(story_report.value().commands.back());
                const auto* payload = excluded ? std::get_if<t::ScriptPreventAiPayload>(&excluded.value().payload) : nullptr;
                expect(story_report.value().commands.back().verb == foc::verb_prevent_ai_usage && payload != nullptr
                        && payload->excluded && creation != nullptr && excluded.value().units.size() == 1
                        && excluded.value().units.front() == creation->identity,
                    "TL-20: the story battle's reinforcement leaves its owner's free store");
            }
            // A fifth argument false (the debug build reads it only as a Boolean): the creation does not obey the rules.
            story.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 1, 0};
            story.name = "Reinforce_Story_Anywhere";
            expect(scripts.value().submit_event(story).has_value(), "TL-20: the not-obeying call submits");
            const auto anywhere = scripts.value().service(executor);
            const auto created = anywhere && !anywhere.value().commands.empty()
                ? foc::tactical_ai_detail::translate_order(anywhere.value().commands.front())
                : eawr::core::Result<auth::TacticalOrder>::failure(eawr::core::Diagnostic{});
            const auto* creation = created ? std::get_if<t::ScriptCreateObjectPayload>(&created.value().payload) : nullptr;
            expect(creation != nullptr && creation->reinforcement == (t::script_creation_reinforcement | t::script_creation_population),
                "TL-20: a fifth argument false leaves the obey-rules flag off (the creation still takes its owner's population)");
            story.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 1, 0};
            story.name = "Spawn_Hidden";
            expect(scripts.value().submit_event(story).has_value(), "SSU-08: the spawn-and-hide call submits");
            const auto hidden = scripts.value().service(executor);
            expect(hidden && hidden.value().diagnostics.empty()
                && std::count_if(hidden.value().commands.begin(), hidden.value().commands.end(),
                    [](const auth::ScriptCommand& command) { return command.verb == foc::verb_hide; }) == 1,
                "SSU-08: Hide_Object takes a ship spawned in the same step");
            story.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 1, 0};
            story.name = "Raid";
            host->setup.players.back().profile = true;
            expect(scripts.value().submit_event(story).has_value(), "SSU-11: submit the raid with an assigned AI type");
            const auto assigned = scripts.value().service(executor);
            expect(assigned && assigned.value().removed_instances.empty() && assigned.value().commands.size() == 2
                && assigned.value().diagnostics.size() == 1 && assigned.value().diagnostics.front().code == auth::codes::unsupported_api,
                "SSU-11: a profile without a running controller gives the TL-27 note and allows the raid");
            host->setup.players.back().profile = false;
            story.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 1, 0};
            expect(scripts.value().submit_event(story).has_value(), "SSU-11: submit the raid");
            const auto raid = scripts.value().service(executor);
            expect(raid && raid.value().removed_instances == std::vector<std::uint64_t>{1}
                && raid.value().diagnostics.size() == 1 && raid.value().diagnostics.front().code == auth::codes::invalid_request
                && raid.value().commands.size() == 2, "SSU-11: the missing AI ends the script after the spawn and transfer");
            if (!raid) return;
            for (const auto& request : raid.value().commands) {
                const auto order = foc::tactical_ai_detail::translate_order(request);
                expect(order && world.submit(t::PlayerCommand{{1, order.value().issuer, sequence++},
                    order.value().units, order.value().payload}), "SSU-11: submit a background player's order");
            }
            expect(world.step(executor).has_value(), "SSU-11: commit the raid");
            const auto saved = world.save_checkpoint_state();
            auto loaded = t::TacticalSession::from_replay(world.record(), {}, durability, motion, std::nullopt, {}, {}, {}, economy);
            expect(saved && loaded && loaded.value().load_checkpoint_state(saved.value())
                && loaded.value().state_sha256() == world.state_sha256(), "SSU-11: load after spawning for a background player");
            if (!loaded) return;
            const auto instances = loaded.value().snapshot()->instances();
            expect(std::any_of(instances.begin(), instances.end(), [&](const auto& unit) {
                return unit.type_id == ship_type && unit.owner == 3;
            }), "SSU-11: the raid ship belongs to Hostile");
            for (const std::size_t offset : std::array<std::size_t, 3>{0, 1, wing_members}) {
                const auto unit = loaded.value().unit_state(by_reference.at(wing_base + offset));
                expect(unit && unit->owner == 3, "SSU-11: both members and their squadron change together");
            }
            if (raid_reference.empty()) raid_reference = world.state_sha256();
            expect(raid_reference == world.state_sha256(), "SSU-11: matching raid on 1, 2, 4 and 8 workers");
        }
    }
}

// TL-20: the forms of Reinforce_Unit this host lacks (a false position, a battle with a parent galactic mode that runs no story
// plot, a land battle) answer nothing, report one unsupported_api note, create nothing and let the script go on.
void refused_reinforcement_forms() {
    namespace t = eawr::sim::tactical;
    struct Case { const char* position; bool campaign; t::BattleDomain domain; const char* note; };
    for (const Case& item : {Case{"false", false, t::BattleDomain::space, "pool-only form"},
             Case{"{9, 9, 0}", true, t::BattleDomain::space, "parent galactic mode"},
             Case{"{9, 9, 0}", false, t::BattleDomain::land, "land reinforcement"}}) {
        const std::string label = std::string("TL-20 refused (") + item.note + ")";
        World world;
        world.host->setup.perception.campaign_game = item.campaign;
        world.host->setup.domain = item.domain;
        auth::ModuleManifest modules;
        expect(modules.add("REFUSED.LUA", "function Run(kind, player)\n    block = Reinforce_Unit(kind, " + std::string(item.position)
            + ", player)\n    went_on = block == nil\nend\n").has_value(), label + ": script loads");
        auto scripts = auth::ScriptScheduler::create({}, modules);
        expect(scripts.has_value(), label + ": scheduler starts"); if (!scripts) return;
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(), world.host, errors);
        foc::tactical_ai_detail::register_methods(scripts.value(), world.host, errors);
        foc::tactical_ai_detail::register_battle_object_bindings(scripts.value(), world.host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "REFUSED.LUA").has_value(), label + ": production bindings register");
        auth::ScriptEvent event;
        event.key = {1, foc::producer_foc_engine, 1, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Run";
        event.arguments = {auth::Value{auth::Handle{foc::handle_type, 1}}, auth::Value{auth::Handle{foc::handle_player, 1}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), label + ": event submits");
        const eawr::platform::ThreadWorkerAdapter executor(1);
        const auto report = scripts.value().service(executor);
        expect(report && report.value().commands.empty() && report.value().diagnostics.size() == 1
            && report.value().diagnostics.front().code == auth::codes::unsupported_api
            && report.value().diagnostics.front().message.find(item.note) != std::string::npos,
            label + ": one unsupported_api note and no command");
        const auto went_on = scripts.value().read_global(1, "went_on");
        expect(went_on && went_on.value() && std::get_if<bool>(&went_on.value()->data) && std::get<bool>(went_on.value()->data),
            label + ": the call answers nothing and the script goes on");
    }
}

void script_creation_issuer_contracts() {
    // SSU-08, TL-20: a unit's creation goes out in the name its object's same-step orders use, whatever the owner's economy
    // account, so the battle (which runs a tick's commands by issuer first) runs those orders after it. As in the Kuat story
    // battle, the reinforced side (1) is a background AI side that cannot issue orders and holds no account, and the only
    // account holder (3) sorts after the first commandable player (2): the Reinforce_Unit arrival is outside its owner's
    // free store from the tick it arrives. Player 2 (commandable, no account) spawns a unit that takes its same-step
    // Prevent_AI_Usage(true) (the spawn library's SpawnList), Hide (an engine-only order) and Move_To (an order checked
    // against the owner) in its arrival tick.
    namespace t = eawr::sim::tactical;
    using Q = eawr::sim::math::Fixed;
    const auto q = [](std::int64_t value) { return Q::from_integer(value).value(); };
    constexpr t::TypeId ship_type = 60;
    const eawr::platform::ThreadWorkerAdapter executor(1);
    t::TacticalSetup setup;
    setup.players = {{1, 1, 1, 0}, {2, 2, 2, t::player_flag_commandable}, {3, 3, 3, t::player_flag_commandable}};
    setup.units = {{10, 1, 3}};
    t::EconomyRules economy;
    economy.players = {{3, {}, 0, true}};
    economy.footprints.push_back(t::FootprintProfile{ship_type, std::nullopt, Q{}});
    t::DurabilityTable durability;
    t::DurabilityProfile health; health.type_id = ship_type; health.max_hull = q(100);
    durability.profiles.push_back(health);
    auto made = t::TacticalSession::create(setup, {}, durability, {}, std::nullopt, {}, {}, {}, economy);
    expect(made.has_value(), "TL-20 issuer: session creates");
    if (!made) { std::cerr << made.error().message << '\n'; return; }
    auto& world = made.value();
    World fixture;
    auto& host = fixture.host;
    host->world = &world;
    host->snapshot = world.snapshot();
    host->setup.perception.campaign_game = true;
    host->setup.story_plots = std::make_shared<const foc::StoryPlotLink>();
    host->setup.players = {foc::AiPlayer{1, "REBEL", false, true, ""}, foc::AiPlayer{2, "PIRATE", false, true, ""},
        foc::AiPlayer{3, "EMPIRE", false, true, ""}};
    host->players.clear();
    for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
    foc::AiType ship; ship.type_id = ship_type; ship.name = "SHIPX"; ship.selectable = true; ship.locomotor = true; ship.moves = true;
    host->setup.content.types.push_back(ship);
    host->types.clear(); host->types_by_name.clear();
    for (const auto& row : host->setup.content.types) { host->types.emplace(row.type_id, &row); host->types_by_name.emplace(row.name, &row); }
    host->view = foc::detail::build_view(world, *host->snapshot);
    ai::Engine engine(host, {}, {});
    ai::EngineContractAccess::add_player(engine, 1);
    ai::EngineContractAccess::add_player(engine, 2);
    host->engine = &engine;
    expect(engine.runs_player(1) && engine.runs_player(2), "TL-20 issuer: the reinforced and the spawning players run an AI");
    auth::ModuleManifest modules;
    expect(modules.add("ISSUER.LUA", R"lua(
function Arrive()
    local rebel = Find_Player('REBEL')
    block = Reinforce_Unit(Find_Object_Type('SHIPX'), {9, 9, 0}, rebel)
    block.IsFinished()
    local spawned = Spawn_Unit(Find_Object_Type('SHIPX'), {40, 40, 0}, Find_Player('PIRATE'))[1]
    spawned.Prevent_AI_Usage(true)
    spawned.Hide(true)
    spawned.Move_To({60, 60, 0})
end
)lua").has_value(), "TL-20 issuer: script loads");
    auto scripts = auth::ScriptScheduler::create({}, modules);
    expect(scripts.has_value(), "TL-20 issuer: scheduler starts"); if (!scripts) return;
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
    foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
    foc::tactical_ai_detail::register_battle_object_bindings(scripts.value(), host, errors);
    expect(errors.empty(), "TL-20 issuer: production bindings register");
    expect(scripts.value().create_instance(1, "ISSUER.LUA").has_value(), "TL-20 issuer: caller instance creates");
    auth::ScriptEvent event;
    event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 1, 0};
    event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Arrive";
    expect(scripts.value().submit_event(event).has_value(), "TL-20 issuer: event submits");
    const auto report = scripts.value().service(executor);
    if (report) for (const auto& note : report.value().diagnostics) std::cerr << "TL-20 issuer diagnostic: " << note.message << "\n";
    // Hide also queues its presentation sound request, which is no battle order.
    // EX-31: the spawned object's Move_To also stages its new-orders note, which is no battle order.
    const auto issued = report ? without_new_orders(report.value().commands) : std::vector<auth::ScriptCommand>{};
    expect(report && report.value().diagnostics.empty() && issued.size() == 8,
        "TL-20 issuer: two creations, each followed by its same-step orders");
    if (!report || issued.size() != 8) return;
    // Keyed as the battle bridge keys a script's orders: the issuer, then that issuer's own sequence.
    std::map<t::PlayerId, std::uint64_t> sequences;
    std::vector<std::uint64_t> created;
    for (const auto& request : issued) {
        if (request.verb == foc::verb_hide_sound) continue;
        const auto translated = foc::tactical_ai_detail::translate_order(request);
        expect(translated.has_value(), "TL-20 issuer: the command translates"); if (!translated) return;
        if (const auto* creation = std::get_if<t::ScriptCreateObjectPayload>(&translated.value().payload)) {
            expect(translated.value().issuer == 2 && (creation->owner == 1 || creation->owner == 2),
                "SSU-08: a creation goes out in its owner's name, or for a side that cannot issue orders the first commandable player's");
            created.push_back(creation->identity);
        }
        const auto issuer = translated.value().issuer;
        expect(world.submit(t::PlayerCommand{{0, issuer, sequences[issuer]++}, translated.value().units, translated.value().payload}).has_value(),
            "TL-20 issuer: the command submits");
    }
    auto step = world.step(executor);
    expect(static_cast<bool>(step), "TL-20 issuer: the arrival tick commits");
    if (!step || created.size() != 2) return;
    const auto references = world.script_references();
    const std::map<std::uint64_t, eawr::sim::EntityId> by_reference(references.begin(), references.end());
    const auto snapshot = world.snapshot();
    const auto instances = snapshot->instances();
    const auto excluded = [&](const std::uint64_t reference) {
        const auto found = by_reference.find(reference);
        const auto row = found == by_reference.end() ? instances.end() : std::find_if(instances.begin(), instances.end(),
            [&](const auto& instance) { return instance.entity_id == found->second; });
        return row != instances.end() && row->script_ai_excluded;
    };
    expect(excluded(created[0]), "TL-20 issuer: the story battle's reinforcement is outside its owner's free store from its arrival tick");
    expect(excluded(created[1]), "TL-20 issuer: a same-step Prevent_AI_Usage(true) on a Spawn_Unit object takes it out from its arrival tick");
    const auto arrival = by_reference.find(created[1]);
    const auto arrived = arrival == by_reference.end() ? instances.end() : std::find_if(instances.begin(), instances.end(),
        [&](const auto& instance) { return instance.entity_id == arrival->second; });
    expect(arrived != instances.end() && arrived->script_hidden, "SSU-08: a same-step Hide reaches the spawned object in its arrival tick");
    const auto events = step.value().snapshot->events();
    const auto moved = std::find_if(events.begin(), events.end(), [](const t::Event& row) { return row.order == t::OrderKind::move; });
    expect(moved != events.end() && moved->player == 2 && arrival != by_reference.end() && moved->unit == arrival->second
            && moved->reason != t::RejectReason::unit_not_live,
        "SSU-08: a same-step Move_To in the owner's name reaches the spawned object in its arrival tick");
}

// TL-20: a script's polls. One service's IsFinished calls on waiting blocks share one order per issuer, in poll order; a block
// polled twice starts a second order (its second try); a failed call takes its polls back, also those added to an earlier
// call's order; a script that stops polling issues nothing more.
// `lone_flyer`: the ship flies with the fighter locomotor and no squadron lists it, so the sim flies it as the one member
// of its own flight group (WHE-SQ-02, legacy #10142).
void script_creation_poll_contracts(const bool lone_flyer) {
    namespace t = eawr::sim::tactical;
    using Q = eawr::sim::math::Fixed;
    constexpr t::TypeId ship_type = 60;
    const eawr::platform::ThreadWorkerAdapter executor(1);
    t::TacticalSetup setup;
    setup.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 2, t::player_flag_commandable}};
    setup.units = {{10, 1, 2}};
    t::EconomyRules economy;
    economy.players = {{1, {}, 0, true}, {2, {}, 0, true}};
    economy.footprints.push_back(t::FootprintProfile{ship_type, std::nullopt, Q{}});
    t::DurabilityTable durability;
    t::DurabilityProfile health; health.type_id = ship_type; health.max_hull = Q::from_integer(100).value();
    durability.profiles.push_back(health);
    t::MotionTable motion;
    if (lone_flyer) {
        const auto units = [](std::int64_t value) { return Q::from_integer(value).value(); };
        t::CraftProfile craft;
        craft.type_id = ship_type;
        craft.max_speed = units(3); craft.min_speed = units(2); craft.rate_of_turn = units(6); craft.lift = units(6);
        craft.thrust = units(1); craft.roll_rate = units(3); craft.bank_angle = units(70); craft.strafe_distance = units(500);
        motion.squadrons.craft.push_back(craft);
        motion.squadrons.squadrons = {{ship_type, {ship_type}, {eawr::sim::math::Vec3{}}, units(1000), units(200), units(300), units(25)}};
    }
    auto created = t::TacticalSession::create(setup, {}, durability, motion, std::nullopt, {}, {}, {}, economy);
    expect(created.has_value(), "TL-20 poll: session creates"); if (!created) return;
    auto& world = created.value();
    const auto prepare = [&](const std::shared_ptr<ai::Host>& host, const t::TacticalSession& battle) {
        host->world = &battle;
        host->snapshot = battle.snapshot();
        host->setup.perception.campaign_game = true;
        host->setup.story_plots = std::make_shared<const foc::StoryPlotLink>();
        host->setup.players = {foc::AiPlayer{1, "REBEL", false, true, ""}, foc::AiPlayer{2, "EMPIRE", false, true, ""}};
        host->players.clear();
        for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
        foc::AiType ship; ship.type_id = ship_type; ship.name = "SHIPX"; ship.selectable = true; ship.locomotor = true; ship.moves = true;
        host->setup.content.types.push_back(ship);
        host->types.clear(); host->types_by_name.clear();
        for (const auto& row : host->setup.content.types) { host->types.emplace(row.type_id, &row); host->types_by_name.emplace(row.name, &row); }
        host->view = foc::detail::build_view(battle, *host->snapshot);
    };
    World fixture;
    auto& host = fixture.host;
    prepare(host, world);
    ai::Engine engine(host, {}, {});
    host->engine = &engine;
    auth::ModuleManifest modules;
    expect(modules.add("POLL.LUA", R"lua(
function Make()
    local ship, rebel, empire = Find_Object_Type('SHIPX'), Find_Player('REBEL'), Find_Player('EMPIRE')
    a = Reinforce_Unit(ship, {9, 9, 0}, rebel)
    b = Reinforce_Unit(ship, {9, 9, 0}, empire)
    c = Reinforce_Unit(ship, {9, 9, 0}, rebel)
end
function Poll_All() a.IsFinished() b.IsFinished() c.IsFinished() end
function Poll_Again() a.IsFinished() end
function Poll_First() a.IsFinished() end
function Poll_Between() Poll_All() d = Reinforce_Unit(Find_Object_Type('SHIPX'), {9, 9, 0}, Find_Player('REBEL')) Poll_All() end
function Poll_Often() for i = 1, 1030 do a.IsFinished() end end
function Read_Block() finished = a.IsFinished() result = a.Result() listed = type(result) == 'table' and table.getn(result) == 1 end
function Read_Team() result = a.Result() team = type(result) == 'table' and table.getn(result) == 1 and result[1].Get_Type().Get_Name() == 'SQUADX' end
function Poll_Failing() c.IsFinished() b.IsFinished() error('a failed poll') end
)lua").has_value(), "TL-20 poll: script loads");
    auto scripts = auth::ScriptScheduler::create({}, modules);
    expect(scripts.has_value(), "TL-20 poll: scheduler starts"); if (!scripts) return;
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
    foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
    foc::tactical_ai_detail::register_battle_object_bindings(scripts.value(), host, errors);
    expect(errors.empty() && scripts.value().create_instance(1, "POLL.LUA").has_value(), "TL-20 poll: the script instance creates");
    const auto service = [&](const std::vector<std::string>& calls) {
        std::uint64_t at = 0;
        for (const auto& name : calls) {
            auth::ScriptEvent event;
            event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 1, at++};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = name;
            expect(scripts.value().submit_event(event).has_value(), "TL-20 poll: the call submits");
        }
        auto report = scripts.value().service(executor);
        return report ? report.value().commands : std::vector<auth::ScriptCommand>{};
    };
    struct Poll { t::PlayerId issuer{}; std::vector<eawr::sim::EntityId> units; };
    const auto polls = [&](const std::vector<auth::ScriptCommand>& commands) {
        std::vector<Poll> result;
        for (const auto& request : commands) {
            const auto translated = foc::tactical_ai_detail::translate_order(request);
            expect(translated && std::holds_alternative<t::ScriptPollCreationsPayload>(translated.value().payload), "TL-20 poll: only polls are issued");
            if (translated) result.push_back({translated.value().issuer, translated.value().units});
        }
        return result;
    };
    std::vector<std::uint64_t> made;
    std::map<t::PlayerId, std::uint64_t> sequences;
    for (const auto& request : service({"Make"})) {
        const auto translated = foc::tactical_ai_detail::translate_order(request);
        expect(translated.has_value(), "TL-20 poll: the creation translates"); if (!translated) return;
        if (const auto* creation = std::get_if<t::ScriptCreateObjectPayload>(&translated.value().payload)) made.push_back(creation->identity);
        const auto issuer = translated.value().issuer;
        expect(world.submit(t::PlayerCommand{{0, issuer, sequences[issuer]++}, translated.value().units, translated.value().payload}).has_value(),
            "TL-20 poll: the creation submits");
    }
    expect(made.size() == 3 && world.step(executor).has_value(), "TL-20 poll: three creations run"); if (made.size() != 3) return;
    expect(world.script_references().empty() && world.waiting_creation_owner(made[0]) == 1 && world.waiting_creation_owner(made[1]) == 2,
        "TL-20: a Reinforce_Unit no script has polled waits");
    host->snapshot = world.snapshot();
    host->view = foc::detail::build_view(world, *host->snapshot);

    const auto shared = polls(service({"Poll_All"}));
    expect(shared.size() == 2 && shared[0].issuer == 1 && shared[0].units == std::vector<eawr::sim::EntityId>{made[0], made[2]}
            && shared[1].issuer == 2 && shared[1].units == std::vector<eawr::sim::EntityId>{made[1]},
        "TL-20: one service's polls share one order per issuer");
    const auto again = polls(service({"Poll_All", "Poll_Again"}));
    expect(again.size() == 3 && again[2].issuer == 1 && again[2].units == std::vector<eawr::sim::EntityId>{made[0]},
        "TL-20: a block polled twice in a service is tried twice");
    const auto failed = polls(service({"Poll_First", "Poll_Failing"}));
    expect(failed.size() == 1 && failed[0].units == std::vector<eawr::sim::EntityId>{made[0]},
        "TL-20: a failed call's polls are taken back, also from the order an earlier call began");
    expect(service({}).empty(), "TL-20: a script that stops polling issues nothing more");
    for (const auto& request : shared)
        expect(world.submit(t::PlayerCommand{{1, request.issuer, sequences[request.issuer]++}, request.units, t::ScriptPollCreationsPayload{}}).has_value(),
            "TL-20 poll: the poll submits");
    expect(world.step(executor).has_value() && world.script_references().size() == 3, "TL-20: the polled creations arrive");
    host->snapshot = world.snapshot();
    host->view = foc::detail::build_view(world, *host->snapshot);
    expect(service({"Poll_All"}).empty(), "TL-20: a finished block needs no poll");
    // The block is finished at the end of the arrival flight: before it the ship stands, its result is true, not the list.
    const auto flag = [&](const char* name) {
        const auto value = scripts.value().read_global(1, name);
        const bool* read = value && value.value() ? std::get_if<bool>(&value.value()->data) : nullptr;
        return read != nullptr && *read;
    };
    // The created ship comes in through a reinforcement's hyperspace arrival (TL-20, PU-35), so its block finishes only when
    // that arrival is over.
    const auto* flying = host->view->find(made[0]);
    expect(flying != nullptr && flying->arrival_exit && service({"Read_Block"}).empty() && !flag("finished") && flag("result"),
        "TL-20: a polled Reinforce_Unit flies its hyperspace arrival and its block is not finished yet");
    for (int frame = 0; frame < 200; ++frame) {
        const auto* ship = host->view->find(made[0]);
        if (ship == nullptr || !ship->arrival_exit) break;
        expect(world.step(executor).has_value(), "TL-20 flight: the battle steps");
        host->snapshot = world.snapshot();
        host->view = foc::detail::build_view(world, *host->snapshot);
    }
    const auto landed = host->view;
    const auto with_ship = [&](const bool present) {
        auto view = std::make_shared<foc::detail::WorldView>(*landed);
        const auto* ship = landed->find(made[0]);
        expect(ship != nullptr, "TL-20 flight: the ship stands"); if (ship == nullptr) return;
        const auto row = std::find_if(view->units.begin(), view->units.end(), [&](const auto& unit) { return unit.id == ship->id; });
        if (present) row->arrival_exit = eawr::sim::math::Vec3{};
        else view->units.erase(row);
        host->view = view;
    };
    with_ship(true);
    expect(service({"Read_Block"}).empty() && !flag("finished") && flag("result") && !flag("listed"),
        "TL-20: a ship in its arrival flight has not finished its block, and its result is true");
    with_ship(false);
    expect(service({"Read_Block"}).empty() && !flag("finished"), "TL-20: a ship shot down in its arrival flight never finishes its block");
    host->view = landed;
    expect(service({"Read_Block"}).empty() && flag("finished") && flag("listed"),
        "TL-20: the block finishes with the arrival flight and answers the ship");
    // A squadron's block made its team and the team's craft (references base + 1 and + 2): the result is the team alone.
    {
        foc::AiType squadron; squadron.type_id = ship_type + 1; squadron.name = "SQUADX"; squadron.selectable = true;
        host->setup.content.types.push_back(squadron);
        host->types.clear(); host->types_by_name.clear();
        for (const auto& row : host->setup.content.types) { host->types.emplace(row.type_id, &row); host->types_by_name.emplace(row.name, &row); }
        auto view = std::make_shared<foc::detail::WorldView>(*landed);
        const auto* base = landed->find(made[0]);
        expect(base != nullptr, "TL-20 squadron: the block's object stands"); if (base == nullptr) return;
        const eawr::sim::EntityId team_id = base->id, first_craft = view->units.back().id + 1;
        for (eawr::sim::EntityId k = 0; k < 2; ++k) {
            foc::detail::ViewUnit craft = *base;
            craft.id = first_craft + k; craft.craft = true; craft.squadron = team_id; craft.arrival_exit.reset();
            view->units.push_back(craft);
            view->script_references.emplace_back(made[0] + 1 + k, craft.id);
        }
        std::sort(view->script_references.begin(), view->script_references.end());
        const auto team = std::find_if(view->units.begin(), view->units.end(), [&](const auto& unit) { return unit.id == team_id; });
        team->type = ship_type + 1; team->container = true; team->craft = false; team->members = {first_craft, first_craft + 1};
        host->view = view;
        expect(service({"Read_Team"}).empty() && flag("team"),
            "TL-20: a squadron's finished block answers its team object, not its craft");
        host->view = landed;
    }

    // Through the bridge: a tick's repeats of one list are one order's rounds, and a list of every creation its issuer has
    // waiting is an empty list. Any other command of the issuer ends the order, and so does the round bound.
    struct Caller final : auth::ScriptEngine {
        using ScriptEngine::before_service;
        std::shared_ptr<ai::Host> host;
        std::map<std::uint64_t, std::vector<std::string>> calls;
        eawr::core::Result<auth::ServiceOptions> before_service(
            const t::TacticalSession& battle, const t::TacticalTick&, auth::ScriptScheduler& instances) override {
            host->snapshot = battle.snapshot();
            host->view = foc::detail::build_view(battle, *host->snapshot);
            std::uint64_t at = 0;
            for (const auto& name : calls[battle.completed_tick()]) {
                auth::ScriptEvent event;
                event.key = {instances.completed_tick() + 1, foc::producer_foc_engine, 1, at++};
                event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = name;
                expect(instances.submit_event(event).has_value(), "TL-20 bridge: the call submits");
            }
            return eawr::core::Result<auth::ServiceOptions>::success({});
        }
    };
    const auto bridged = [&](const std::vector<std::string>& calls) {
        std::vector<t::PlayerCommand> result;
        World surroundings;
        auto battle = t::TacticalSession::create(setup, {}, durability, motion, std::nullopt, {}, {}, {}, economy);
        auto instances = auth::ScriptScheduler::create({}, modules);
        expect(battle && instances, "TL-20 bridge: the battle and the scripts create"); if (!battle || !instances) return result;
        ai::Engine placements(surroundings.host, {}, {});
        surroundings.host->engine = &placements;
        std::vector<eawr::core::Diagnostic> problems;
        foc::tactical_ai_detail::register_globals(instances.value(), surroundings.host, problems);
        foc::tactical_ai_detail::register_methods(instances.value(), surroundings.host, problems);
        foc::tactical_ai_detail::register_battle_object_bindings(instances.value(), surroundings.host, problems);
        expect(problems.empty() && instances.value().create_instance(1, "POLL.LUA").has_value(), "TL-20 bridge: the script instance creates");
        auto session = auth::ScriptedTacticalSession::create(std::move(battle).value(), std::move(instances).value());
        expect(session.has_value(), "TL-20 bridge: the scripted battle creates"); if (!session) return result;
        for (const auto verb : {foc::verb_create_object, foc::verb_poll_creations})
            expect(session.value().register_verb(verb, foc::tactical_ai_detail::translate_order).has_value(), "TL-20 bridge: the verb registers");
        prepare(surroundings.host, session.value().world());
        auto caller = std::make_shared<Caller>();
        caller->host = surroundings.host;
        caller->calls = {{1, {"Make"}}, {2, calls}};
        expect(session.value().set_engine(caller).has_value(), "TL-20 bridge: the engine installs");
        for (int tick = 0; tick < 3; ++tick) {
            const auto stepped = session.value().step(executor, {});
            expect(stepped.has_value(), "TL-20 bridge: the battle steps"); if (!stepped) return result;
            for (const auto& routed : stepped.value().script_input) expect(routed.submitted, "TL-20 bridge: every script command is answered");
        }
        for (const auto& command : session.value().record().commands)
            if (command.key.tick == 2) result.push_back(command);
        std::stable_sort(result.begin(), result.end(), [](const auto& left, const auto& right) { return left.key < right.key; });
        return result;
    };
    const auto rounds = [](const t::PlayerCommand& command) {
        const auto* carried = std::get_if<t::ScriptPollCreationsPayload>(&command.payload);
        return carried ? carried->rounds : 0U;
    };
    const auto repeated = bridged({"Poll_All", "Poll_All", "Poll_All"});
    expect(repeated.size() == 2 && repeated[0].key.player_id == 1 && repeated[0].units.empty() && rounds(repeated[0]) == 3
            && repeated[1].key.player_id == 2 && repeated[1].units.empty() && rounds(repeated[1]) == 3,
        "TL-20: a script that polls every waiting block three times in a tick makes one order of three rounds per issuer");
    const auto partly = bridged({"Poll_First", "Poll_First"});
    expect(partly.size() == 1 && partly[0].units.size() == 1 && rounds(partly[0]) == 2,
        "TL-20: a script that leaves a waiting block out names the ones it polls");
    const auto between = bridged({"Poll_Between"});
    expect(between.size() == 4 && between[0].units.empty() && rounds(between[0]) == 1
            && std::holds_alternative<t::ScriptCreateObjectPayload>(between[1].payload) && between[2].units.size() == 2
            && rounds(between[2]) == 1 && between[3].key.player_id == 2 && rounds(between[3]) == 2,
        "TL-20: an issuer's other command between two polls keeps them apart, and the later one is written out");
    const auto often = bridged({"Poll_Often"});
    expect(often.size() == 2 && rounds(often[0]) == t::max_script_poll_rounds && rounds(often[1]) == 1030 - t::max_script_poll_rounds,
        "TL-20: polls over the round bound go on in a second order");
}

// #10144: a mod's death-penalty dummy reads its own type's Build_Cost_Credits, adjusts its owner's wallet and
// despawns. A type without a cost reads 0, and Give_Money(0) is a no-op, so nothing faults.
void script_zero_penalty_contracts() {
    namespace t = eawr::sim::tactical;
    using Q = eawr::sim::math::Fixed;
    t::TacticalSetup setup;
    setup.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 2, t::player_flag_commandable}};
    setup.units = {{10, 100, 1}, {11, 100, 2}};
    t::EconomyRules economy;
    const auto fifty = Q::from_integer(50).value();
    economy.players = {{1, fifty, 0, false}, {2, fifty, 0, true}};
    foc::AiSetup config;
    // AiPlayer order is {player, faction, neutral, ai, player_type}: player 1 is the human, player 2 the AI.
    config.players = {{1, "REBEL", false, false, ""}, {2, "EMPIRE", false, true, ""}};
    config.players[0].human = true;
    config.local_player = 1;
    foc::AiType dummy; dummy.type_id = 100; dummy.name = "PENALTY_DUMMY"; dummy.lua_script = "DEATHPENALTY";
    dummy.build_cost = 0;
    config.content.types = {dummy};
    const std::map<std::string, std::string> modules{
        {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"},
        {"Data/Scripts/FreeStore/BusyTacticalFreeStore.lua",
            R"lua(
function Base_Definitions() ServiceRate=0; UnitServiceRate=0 end
function main() while true do coroutine.yield(true) end end
)lua"},
        {"Data/Scripts/GameObject/DEATHPENALTY.lua", R"lua(
function Base_Definitions() ServiceRate=0 end
function main()
    local cost = Object.Get_Type().Get_Build_Cost()
    assert(cost == 0)
    Object.Get_Owner().Give_Money(-cost)
    Object.Get_Owner().Give_Money(0)
    Object.Despawn()
end
)lua"}};
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = t::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, {}, economy);
        expect(world.has_value(), "#10144: penalty world starts"); if (!world) return;
        auto session = foc::create_session(std::move(world).value(), config, modules);
        expect(session.has_value(), "#10144: penalty session starts"); if (!session) return;
        std::vector<std::string> hashes;
        for (std::uint64_t frame = 0; frame < 6; ++frame) {
            const auto tick = session.value().step(executor);
            expect(tick && tick.value().scripts.diagnostics.empty(), "#10144: a zero penalty runs without a script error");
            if (tick) for (const auto& note : tick.value().scripts.diagnostics) std::cerr << note.message << "\n";
            if (!tick) { std::cerr << tick.error().message << '\n'; return; }
            hashes.push_back(tick.value().state_sha256);
        }
        expect(session.value().world().snapshot()->instances().empty(), "#10144: both dummies despawn after their penalty");
        const auto ledgers = session.value().world().ledgers();
        expect(ledgers.size() == 2 && ledgers[0].credits == fifty && ledgers[1].credits == fifty,
            "#10144: Give_Money(0) changes no balance, human or AI");
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "#10144: penalty states agree on 1/2/4/8 workers");
    }
}

// #10144: the death-penalty dummy charges its owner the type's Build_Cost_Credits in the tick of its object turn,
// human or AI, floored at zero; the reversing variant credits it, where only the AI's income multiplier applies.
void script_death_penalty_contracts() {
    namespace t = eawr::sim::tactical;
    using Q = eawr::sim::math::Fixed;
    const auto credits = [](std::int64_t value) { return Q::from_integer(value).value(); };
    struct Case { const char* script; std::int32_t cost; std::int64_t human; std::int64_t ai; };
    const std::map<std::string, std::string> modules{
        {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"},
        {"Data/Scripts/FreeStore/BusyTacticalFreeStore.lua", R"lua(
function Base_Definitions() ServiceRate=0; UnitServiceRate=0 end
function main() while true do coroutine.yield(true) end end
)lua"},
        {"Data/Scripts/GameObject/DEATHPENALTY.lua", R"lua(
function Base_Definitions() ServiceRate=0 end
function main()
    Object.Get_Owner().Give_Money(-Object.Get_Type().Get_Build_Cost())
    Object.Despawn()
end
)lua"},
        {"Data/Scripts/GameObject/DEATHPENALTYUNOREVERSE.lua", R"lua(
function Base_Definitions() ServiceRate=0 end
function main()
    Object.Get_Owner().Give_Money(Object.Get_Type().Get_Build_Cost())
    Object.Despawn()
end
)lua"}};
    for (const auto& row : {Case{"DEATHPENALTY", 20, 30, 30}, Case{"DEATHPENALTY", 80, 0, 0},
             Case{"DEATHPENALTYUNOREVERSE", 20, 70, 90}}) {
        t::TacticalSetup setup;
        setup.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 2, t::player_flag_commandable}};
        setup.units = {{10, 100, 1}, {11, 100, 2}};
        t::EconomyRules economy;
        economy.players = {{1, credits(50), 0, false}, {2, credits(50), 0, true}};
        economy.players[1].credit_multiplier = credits(2);
        foc::AiSetup config;
        config.players = {{1, "REBEL", false, false, ""}, {2, "EMPIRE", false, true, ""}};
        config.players[0].human = true;
        config.local_player = 1;
        foc::AiType dummy; dummy.type_id = 100; dummy.name = "PENALTY_DUMMY"; dummy.lua_script = row.script;
        dummy.build_cost = row.cost;
        config.content.types = {dummy};
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto world = t::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, {}, economy);
            expect(world.has_value(), "#10144: death-penalty world starts"); if (!world) return;
            auto session = foc::create_session(std::move(world).value(), config, modules);
            expect(session.has_value(), "#10144: death-penalty session starts"); if (!session) return;
            std::vector<std::string> hashes;
            std::vector<std::string> world_hashes;
            for (std::uint64_t frame = 0; frame < 6; ++frame) {
                const auto tick = session.value().step(executor);
                expect(tick && tick.value().scripts.diagnostics.empty(), "#10144: the penalty runs without a script error");
                if (!tick) { std::cerr << tick.error().message << '\n'; return; }
                hashes.push_back(tick.value().state_sha256);
                world_hashes.push_back(tick.value().world.state_sha256);
            }
            expect(session.value().world().snapshot()->instances().empty(), "#10144: both dummies despawn");
            const auto ledgers = session.value().world().ledgers();
            expect(ledgers.size() == 2 && ledgers[0].credits == credits(row.human) && ledgers[1].credits == credits(row.ai),
                "#10144: the human and the AI owner are charged or credited by the type's build cost");
            auto replay = t::TacticalSession::from_replay(session.value().record(), {}, {}, {}, std::nullopt, {}, {}, {}, economy);
            expect(replay.has_value(), "#10144: the penalty replay starts"); if (!replay) return;
            for (const auto& hash : world_hashes) {
                const auto tick = replay.value().step(executor);
                expect(tick && tick.value().state_sha256 == hash, "#10144: the replay charges at the same tick");
            }
            if (reference.empty()) reference = hashes;
            else expect(reference == hashes, "#10144: penalty states agree on 1/2/4/8 workers");
        }
    }
}

void mod_ai_calls() {
    script_death_penalty_contracts();
    script_zero_penalty_contracts();
    script_creation_contracts();
    script_spawn_contracts();
    object_spawn_seat_contracts();
    script_creation_force_contracts();
    script_creation_issuer_contracts();
    refused_reinforcement_forms();
    script_creation_poll_contracts(false);
    script_creation_poll_contracts(true);
    script_created_attachment_contracts();
    World world;
    world.host->setup.players[1].name = "Admiral Test";
    world.host->setup.players.front().human = true;
    world.host->setup.players.front().ai = false;
    world.view->players.push_back({3, 2, 2});
    world.host->setup.players.push_back(foc::AiPlayer{3, "ALLY", false, true, ""});
    world.host->players.clear();
    for (const auto& player : world.host->setup.players) world.host->players.emplace(player.player, &player);
    world.host->setup.content.types.front().combat_power = ai::real(16777216);
    world.host->setup.content.types.front().property_bits = 2;
    world.host->setup.content.types.front().hardpoint_ids = {"MAIN_TURRET", "SIDE_MOUNT"};
    world.host->setup.content.types.front().hardpoint_meshes = {"MESH_A", "MESH_B"};
    world.host->setup.content.types.front().hardpoint_destroyable = {true, false};
    world.host->setup.content.types.front().base_level = 37;
    world.host->setup.content.types.front().tech_level = 3; // GA-20
    world.host->setup.content.types.front().tactical_cost = eawr::sim::math::Fixed::from_integer(1234).value();
    world.host->setup.content.types.front().build_cost = 77; // #10144: Build_Cost_Credits, not the tactical price
    world.host->setup.content.properties = {{"FIRST", 1}, {"SECOND", 2}};
    auto small = world.host->setup.content.types.front(); small.type_id = 2; small.name = "SMALL"; small.combat_power = ai::real(1);
    small.base_level = 0;
    small.tech_level = 0;
    small.tactical_cost = eawr::sim::math::Fixed{};
    small.build_cost = 0;
    world.host->setup.content.types.push_back(small);
    auto missing_cost = small; missing_cost.type_id = 3; missing_cost.name = "MISSING_COST";
    missing_cost.tech_level = static_cast<std::uint32_t>(-1); // the unit tables keep an authored -1 in the unsigned field (PR-C4)
    missing_cost.tactical_cost.reset();
    missing_cost.build_cost.reset();
    missing_cost.category_bits = 0; missing_cost.property_bits = 0;
    world.host->setup.content.types.push_back(missing_cost);
    world.host->setup.content.types.front().affiliations = std::vector<std::string>{"OTHER", "EMPIRE"}; // WST-127
    world.host->setup.content.types[1].affiliations = std::vector<std::string>{}; // SMALL lists no faction
    using CatalogNames = std::vector<std::pair<std::string, eawr::sim::tactical::TypeId>>;
    world.host->setup.content.catalog_types = std::make_shared<const CatalogNames>(CatalogNames{
        {"CATALOG_ONLY", 4}, {"EMPIRE_STAR_BASE_1", 777}});
    world.host->setup.content.categories.emplace("ALL", std::numeric_limits<std::uint64_t>::max());
    world.host->setup.content.categories.emplace("ALL32", 0xffffffffULL);
    world.host->setup.content.properties.emplace("PROP_ALL", std::numeric_limits<std::uint64_t>::max());
    world.host->setup.content.priority_sets.emplace("CUSTOM_SET", 4); // WTA-21
    world.host->types.clear(); world.host->types_by_name.clear();
    for (const auto& type : world.host->setup.content.types) {
        world.host->types.emplace(type.type_id, &type); world.host->types_by_name.emplace(type.name, &type);
    }
    auto extra = world.view->units.front(); extra.id = 11; extra.type = 2;
    world.view->units.push_back(extra); extra.id = 12; world.view->units.push_back(extra);
    extra.id = 13; extra.owner = 1; world.view->units.push_back(extra);
    ai::Engine engine(world.host, {}, {});
    ai::EngineContractAccess::proposal_fixture(engine); world.host->engine = &engine;
    auth::ModuleManifest manifest;
    expect(manifest.add("CALLS.LUA", R"LUA(
        function Block(tf) tf.Block_Goal_Proposal() end
        function PlayerName(player)
            stored_name = player.Get_Name()
        end
        function LocalQuery()
            local p = Find_Player('LoCaL')
            local_id = p and p.Get_ID() or -1
            local_human = p and p.Is_Human() or false
        end
        function CampaignPlayerQuery()
            local absent = Find_Player('Underworld')
            campaign_id = absent and absent.Get_ID() or -1
            campaign_objects = absent and table.getn(Find_All_Objects_Of_Type(absent)) or -1
            background_id = Find_Player('Hostile').Get_ID()
        end
        function AlliedAfterName(object, player)
            -- Exercise the name-to-log-to-alliance path used by Shared/Util.lua.
            logged_name = tostring(player.Get_Name())
            stored_faction = player.Get_Faction_Name()
            allied_after_name = object.Get_Owner().Is_Ally(player)
        end
        function Unblock(tf) tf.Unblock_Goal_Proposal() end
        function TeamQuery(player) team_value = player.Get_Team() end
        function TargetSetOk(object)
            target_set_exact = object.Set_Targeting_Priorities('Custom_Set') == nil
            target_set_case = object.Set_Targeting_Priorities('cUsToM_sEt') == nil
            target_set_done = true
        end
        function TargetSetDead(dead) dead.Set_Targeting_Priorities('Custom_Set') end
        function TargetSetUnknown(object) object.Set_Targeting_Priorities('No_Such_Set') end
        function TargetSetNoArgs(object) object.Set_Targeting_Priorities() end
        function TargetSetNumber(object) object.Set_Targeting_Priorities(5) end
        function TargetSetTwoArgs(object) object.Set_Targeting_Priorities('Custom_Set', 'Fighter') end
        function Selectable(object, other, dead)
            selectable_type = object.Is_Selectable()
            selectable_other = other.Is_Selectable()
            selectable_dead_nil = dead.Is_Selectable() == nil
        end
        function AnimOk(object, dead)
            anim_two = object.Play_Animation('Cinematic', false) == nil
            anim_three = object.Play_Animation('Idle', true, 1.5) == nil
            anim_dead = dead.Play_Animation('Idle', true) == nil
            anim_done = true
        end
        function AnimBadCount(object) object.Play_Animation('Idle') end
        function AnimBadName(object) object.Play_Animation(5, false) end
        function AnimBadLoop(object) object.Play_Animation('Idle', 'yes') end
        function AnimBadIndex(object) object.Play_Animation('Idle', false, 'x') end
        function TfSetUnknown(tf) tf.Set_Targeting_Priorities('No_Such_Set') end
        function TfSetNoArgs(tf) tf.Set_Targeting_Priorities() end
        function TfSetNumber(tf) tf.Set_Targeting_Priorities(5) end
        function TfSetBadFilter(tf) tf.Set_Targeting_Priorities('Custom_Set', 'No_Such_Filter') end
        function TfSetThreeArgs(tf) tf.Set_Targeting_Priorities('Custom_Set', 'Fighter', 'More') end
        function LockOne(object) lock_done = object.Lock_Current_Orders() == nil end
        function LockForce(tf) tf.Lock_Current_Orders() lock_force_done = true end
        function InvulnOk(object, dead)
            invuln_on = object.Make_Invulnerable(true) == nil
            invuln_again = object.Make_Invulnerable(true) == nil
            invuln_off = object.Make_Invulnerable(false) == nil
            invuln_dead = dead.Make_Invulnerable(true) == nil
            invuln_done = true
        end
        function CannotDieOk(object, dead)
            cannot_die_on = object.Set_Cannot_Be_Killed(true) == nil
            cannot_die_off = object.Set_Cannot_Be_Killed(false) == nil
            cannot_die_dead = dead.Set_Cannot_Be_Killed(true) == nil
            cannot_die_done = true
        end
        function SpeedOk(object, dead)
            speed_set = object.Override_Max_Speed(2.5) == nil
            speed_clear = object.Override_Max_Speed(false) == nil
            speed_true = object.Override_Max_Speed(true) == nil
            speed_text = object.Override_Max_Speed('fast') == nil
            speed_dead = dead.Override_Max_Speed(2.5) == nil
            speed_done = true
        end
        function SpeedNoArgs(object) object.Override_Max_Speed() end
        function SpeedNegative(object) object.Override_Max_Speed(-1) end
        function CannotDieNoArgs(object) object.Set_Cannot_Be_Killed() end
        function OpportunityOk(object, dead)
            opportunity_on = object.Prevent_Opportunity_Fire(true) == nil
            opportunity_off = object.Prevent_Opportunity_Fire(false) == nil
            opportunity_dead = dead.Prevent_Opportunity_Fire(1) == nil
            opportunity_done = true
        end
        function OpportunityNoArgs(object) object.Prevent_Opportunity_Fire() end
        function OpportunityTwoArgs(object) object.Prevent_Opportunity_Fire(true, true) end
        function OpportunityNumber(object) object.Prevent_Opportunity_Fire(1) end
        function OpportunityNil(object) object.Prevent_Opportunity_Fire(nil) end
        function CannotDieTwoArgs(object) object.Set_Cannot_Be_Killed(true, true) end
        function CannotDieNumber(object) object.Set_Cannot_Be_Killed(1) end
        function CannotDieNil(object) object.Set_Cannot_Be_Killed(nil) end
        function InvulnNoArgs(object) object.Make_Invulnerable() end
        function InvulnTwoArgs(object) object.Make_Invulnerable(true, true) end
        function InvulnNumber(object) object.Make_Invulnerable(1) end
        function InvulnString(object) object.Make_Invulnerable('true') end
        function InvulnNil(object) object.Make_Invulnerable(nil) end
        function DespawnOk(object, dead)
            despawn_live = object.Despawn() == nil
            despawn_dead = dead.Despawn() == nil
            despawn_done = true
        end
        function DespawnOneArg(object) object.Despawn(true) end
        function DamageOk(object, dead)
            damage_hull = object.Take_Damage(50) == nil
            damage_part = object.Take_Damage(25, 'Main_Turret') == nil
            damage_fixed_part = object.Take_Damage(5, 'Side_Mount') == nil
            damage_negative = object.Take_Damage(-3) == nil
            damage_dead = dead.Take_Damage(9) == nil
            damage_done = true
        end
        function HoldOk(object, dead)
            hold_on = object.Prevent_All_Fire(true) == nil
            hold_off = object.Prevent_All_Fire(false) == nil
            hold_dead = dead.Prevent_All_Fire(true) == nil
            hold_done = true
        end
        function HoldNoArgs(object) object.Prevent_All_Fire() end
        function HoldNumber(object) object.Prevent_All_Fire(1) end
        function HoldTwoArgs(object) object.Prevent_All_Fire(true, true) end
        function FaceOk(object, other)
            object.Turn_To_Face(other)
            object.Turn_To_Face(other.Get_Position())
            object.Turn_To_Face({0, 100, 0})
        end
        function FaceMissing(object) object.Turn_To_Face() end
        function LocoOk(object) object.Suspend_Locomotor(true); object.Suspend_Locomotor(false) end
        function LocoBad(object) object.Suspend_Locomotor(1) end
        function TeleportNoArgs(object) object.Teleport_And_Face() end
        function TeleportNumber(object) object.Teleport_And_Face(5) end
        function TeleportTwoArgs(object, other) object.Teleport_And_Face(other, other) end
        function TeleportDead(object, dead) object.Teleport_And_Face(dead) end
        function OwnerOk(object, dead, player)
            owner_ok = object.Change_Owner(player) == nil
            owner_dead = dead.Change_Owner(player) == nil
            owner_done = true
        end
        function OwnerNoArgs(object) object.Change_Owner() end
        function OwnerTwoArgs(object, player) object.Change_Owner(player, player) end
        function OwnerNumber(object) object.Change_Owner(5) end
        function OwnerObject(object) object.Change_Owner(object) end
        function DamageSquadron(container) container.Take_Damage(7, 'Main_Turret') end
        function DamageHuge(object) object.Take_Damage(1e30) end
        function DamageNoArgs(object) object.Take_Damage() end
        function DamageThreeArgs(object) object.Take_Damage(1, 'Main_Turret', 2) end
        function DamageString(object) object.Take_Damage('1') end
        function DamageBadName(object) object.Take_Damage(1, 5) end
        function DamageUnknownPart(object) object.Take_Damage(1, 'No_Such_Part') end
        function Query(tf, object)
            threat = tf.Get_Self_Threat_Sum()
            online = object.Are_Engines_Online()
            mobile = object.Can_Move()
            ally_self = object.Get_Owner().Is_Ally(object.Get_Owner())
            ally_team = object.Get_Owner().Is_Ally(Find_Player('ALLY'))
            ally_enemy = object.Get_Owner().Is_Ally(Find_Player('REBEL'))
            own_count = table.getn(Find_All_Objects_Of_Type(object.Get_Owner(), 'CORVETTE'))
            total_count = table.getn(Find_All_Objects_Of_Type('CORVETTE'))
            local owner = object.Get_Owner()
            local forward = Find_All_Objects_Of_Type(owner, 'CORVETTE')
            local reverse = Find_All_Objects_Of_Type('CORVETTE', owner)
            same_order = table.getn(forward) == table.getn(reverse)
            for i, found in ipairs(forward) do
                same_order = same_order and found == reverse[i]
            end
            player_only = table.getn(Find_All_Objects_Of_Type(owner))
            exact_type = table.getn(Find_All_Objects_Of_Type(object.Get_Type(), owner))
            combined = table.getn(Find_All_Objects_Of_Type('Second', 'CORVETTE', owner, object.Get_Type()))
            absent = table.getn(Find_All_Objects_Of_Type('First', owner))
            catalog_absent = table.getn(Find_All_Objects_Of_Type('Empire_Star_Base_1', owner))
            generic_cost = object.Get_Type().Get_Build_Cost()
            tactical_cost = object.Get_Type().Get_Tactical_Build_Cost()
            base_level = object.Get_Type().Get_Base_Level('ignored')
            zero_base_level = Find_Object_Type('SMALL').Get_Base_Level()
            tech_level = object.Get_Type().Get_Tech_Level('ignored')
            zero_tech_level = Find_Object_Type('SMALL').Get_Tech_Level()
            signed_tech_level = Find_Object_Type('MISSING_COST').Get_Tech_Level()
            zero_cost = Find_Object_Type('SMALL').Get_Build_Cost()
            zero_tactical_cost = Find_Object_Type('SMALL').Get_Tactical_Build_Cost()
            category_union = object.Is_Category('Fighter | Corvette')
            category_absent = object.Is_Category('Fighter')
            property_union = object.Has_Property('First | Second')
        end
        function SentinelQuery(object)
            local owner = object.Get_Owner()
            all_owner = table.getn(Find_All_Objects_Of_Type('ALL', owner))
            plain_owner = table.getn(Find_All_Objects_Of_Type(owner))
            all_then_category = table.getn(Find_All_Objects_Of_Type('ALL', 'CORVETTE', owner))
            all_properties = table.getn(Find_All_Objects_Of_Type('PROP_ALL', owner))
            all_then_property = table.getn(Find_All_Objects_Of_Type('PROP_ALL', 'Second', owner))
            finite_mask = table.getn(Find_All_Objects_Of_Type('ALL32', owner))
            catalog_live = table.getn(Find_All_Objects_Of_Type('CATALOG_ONLY', owner))
        end
        function LateCategoryAllQuery() Find_All_Objects_Of_Type('CORVETTE', 'ALL', Find_Player('EMPIRE')) end
        function LatePropertyAllQuery() Find_All_Objects_Of_Type('First', 'PROP_ALL', Find_Player('EMPIRE')) end
        function AllOnlyQuery() Find_All_Objects_Of_Type('ALL') end
        function PropertyOnlyQuery() Find_All_Objects_Of_Type('PROP_ALL') end
        function InvalidQuery() Find_All_Objects_Of_Type('UNDEFINED_FILTER') end
        function EmptyQuery() Find_All_Objects_Of_Type() end
        function DuplicateQuery() Find_All_Objects_Of_Type('CORVETTE', 'CORVETTE') end
        function MissingCost() Find_Object_Type('MISSING_COST').Get_Build_Cost() end
        function MissingTacticalCost() Find_Object_Type('MISSING_COST').Get_Tactical_Build_Cost() end
        function Affiliation(object)
            local kind = object.Get_Type()
            type_valid = kind.Is_Valid()
            listed = kind.Is_Affiliated_With(Find_Player('EMPIRE'))
            unlisted = kind.Is_Affiliated_With(Find_Player('REBEL'))
            empty_list = Find_Object_Type('SMALL').Is_Affiliated_With(Find_Player('EMPIRE'))
            campaign_listed = kind.Is_Affiliated_With(Find_Player('OTHER'))
            player_valid = Find_Player('EMPIRE').Is_Valid ~= nil and Find_Player('EMPIRE').Is_Valid()
            campaign_player_valid = Find_Player('OTHER').Is_Valid ~= nil and Find_Player('OTHER').Is_Valid()
        end
        function PlayerValid(player) unknown_player_valid = player.Is_Valid ~= nil and player.Is_Valid() end
        function TechLevelUnread() Find_Object_Type('SMALL').Get_Tech_Level() end
        function TechLevelRead() assert(Find_Object_Type('SMALL').Get_Tech_Level() == 5) end
        function AffiliationUnread() Find_Object_Type('MISSING_COST').Is_Affiliated_With(Find_Player('EMPIRE')) end
        function AffiliationCatalogOnly() Find_Object_Type('CATALOG_ONLY').Is_Affiliated_With(Find_Player('EMPIRE')) end
        function AffiliationNoPlayer() Find_Object_Type('SMALL').Is_Affiliated_With() end
    )LUA").has_value(), "EX-53/54/55: call fixture enters manifest");
    auto scripts = auth::ScriptScheduler::create({}, std::move(manifest));
    expect(scripts.has_value(), "EX-53/54/55: call scheduler starts"); if (!scripts) return;
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_globals(scripts.value(), world.host, errors);
    foc::tactical_ai_detail::register_methods(scripts.value(), world.host, errors);
    expect(errors.empty(), "EX-53/54/55: production Lua methods register");
    expect(scripts.value().create_instance(1, "CALLS.LUA").has_value()
        && scripts.value().create_instance(2, "CALLS.LUA").has_value(), "EX-55: two independent plan callers");
    const eawr::sim::InlineExecutor executor;
    std::uint64_t sequence{};
    const auto invoke = [&](std::uint64_t instance, const std::string& name, auth::ValueList arguments, std::size_t diagnostics = 0) {
        auth::ScriptEvent event; event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, instance, sequence++};
        event.target = instance; event.kind = auth::ScriptEvent::Kind::call; event.name = name; event.arguments = std::move(arguments);
        expect(scripts.value().submit_event(std::move(event)).has_value(), "EX-55: call event queues");
        auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.size() == diagnostics, "EX-53/54/55: sourced calls report the expected diagnostics");
        if (report && diagnostics != 0)
            expect(std::all_of(report.value().diagnostics.begin(), report.value().diagnostics.end(),
                [](const auto& diagnostic) { return diagnostic.code == auth::codes::unsupported_api; }),
                "EX-59: every skipped override or order lock is explicitly unsupported");
        if (report) expect(engine.after_service(report.value()).has_value(), "EX-55: ordered proposal effect commits");
    };
    const auto force = [](std::uint64_t id) { return auth::Value{auth::Handle{ai::handle_taskforce, id}}; };
    const auto player_handle = [](std::uint64_t id) { return auth::Value{auth::Handle{foc::handle_player, id}}; };
    const auto object_handle = auth::Value{auth::Handle{foc::handle_game_object, 10}};
    for (const auto local : std::array<std::optional<tactical::PlayerId>, 4>{std::nullopt, 99, 1, 3}) {
        world.host->setup.local_player = local;
        invoke(1, "LocalQuery", {});
        const auto id = scripts.value().read_global(1, "local_id");
        const auto human = scripts.value().read_global(1, "local_human");
        expect(id && id.value() && std::get<Real>(id.value()->data) == ai::real(local == 3 ? 3 : local == 1 ? 1 : -1),
            "SSU-02: local lookup uses the selected slot, with nil for absent or invalid selection");
        expect(human && human.value() && std::get<bool>(human.value()->data) == (local == 1),
            "SSU-02: local lookup preserves a human or AI seat's independent control flag");
    }
    world.host->setup.local_player = std::nullopt;
    world.host->setup.campaign_players = {{"UNDERWORLD", 7}, {"HOSTILE", 8}};
    invoke(1, "CampaignPlayerQuery", {});
    {
        const auto id = scripts.value().read_global(1, "campaign_id");
        const auto objects = scripts.value().read_global(1, "campaign_objects");
        const auto background = scripts.value().read_global(1, "background_id");
        expect(id && id.value() && std::get<Real>(id.value()->data) == ai::real(7),
            "SSU-11: a campaign player with no side in the battle is found by faction");
        expect(objects && objects.value() && std::get<Real>(objects.value()->data) == ai::real(0),
            "SSU-11: such a player owns nothing in the battle (an empty table, not nil)");
        expect(background && background.value() && std::get<Real>(background.value()->data) == ai::real(8),
            "SSU-11: an inactive faction also answers its player");
    }
    world.host->setup.campaign_players.clear();
    for (const auto& [id, name, faction] : {std::tuple{2U, "Admiral Test", "EMPIRE"}, std::tuple{3U, "", "ALLY"}}) {
        invoke(1, "AlliedAfterName", {object_handle, player_handle(id)});
        const auto logged = scripts.value().read_global(1, "logged_name");
        const auto stored_faction = scripts.value().read_global(1, "stored_faction");
        const auto allied = scripts.value().read_global(1, "allied_after_name");
        expect(logged && logged.value() && std::get_if<std::string>(&logged.value()->data)
            && std::get<std::string>(logged.value()->data) == name,
            "RGC-126: name logging accepts distinct and empty stored names without aborting the caller");
        expect(stored_faction && stored_faction.value() && std::get_if<std::string>(&stored_faction.value()->data)
            && std::get<std::string>(stored_faction.value()->data) == faction,
            "RGC-126: the faction query stays independent of the stored name");
        expect(allied && allied.value() && std::get_if<bool>(&allied.value()->data)
            && std::get<bool>(allied.value()->data), "RGC-126: alliance evaluation continues after player-name logging");
    }
    invoke(1, "PlayerName", {player_handle(99)});
    const auto absent_name = scripts.value().read_global(1, "stored_name");
    expect(absent_name && absent_name.value() && std::holds_alternative<std::monostate>(absent_name.value()->data),
        "RGC-126: an unavailable player returns no name");
    invoke(1, "Block", {force(1)}); invoke(1, "Block", {force(1)}); invoke(2, "Block", {force(2)});
    expect(ai::EngineContractAccess::player(engine, 2)->proposal_blocks == 3, "EX-55: repeated and independent holders are counted");
    invoke(1, "Unblock", {force(1)});
    const auto* player = ai::EngineContractAccess::player(engine, 2);
    expect(player->proposal_blocks == 1 && player->proposal_blockers == std::map<std::uint64_t, std::uint32_t>{{2, 1}},
        "EX-55: unblock removes all of the caller's holders and retains another goal's holder");
    invoke(1, "Unblock", {force(1)});
    expect(player->proposal_blocks == 1, "EX-55: repeated unblock cannot release another goal or underflow");
    invoke(2, "Unblock", {force(2)});
    expect(player->proposal_blocks == 0 && player->proposal_blockers.empty(), "EX-55: final owner releases proposals");
    world.view->units.front().engines_online = false;
    world.view->units.front().can_move = true;
    invoke(1, "Query", {force(1), auth::Value{auth::Handle{foc::handle_game_object, 10}}});
    world.host->setup.campaign_players = {{"OTHER", 7}};
    invoke(1, "Affiliation", {auth::Value{auth::Handle{foc::handle_game_object, 10}}});
    world.host->setup.campaign_players.clear();
    for (const auto& [name, expected] : {std::pair{"listed", true}, std::pair{"unlisted", false}, std::pair{"empty_list", false}, std::pair{"type_valid", true},
            std::pair{"campaign_listed", true}}) {
        const auto value = scripts.value().read_global(1, name);
        expect(value && value.value() && std::get<bool>(value.value()->data) == expected,
            "WST-127: Type.Is_Affiliated_With is a list test of the player's faction");
    }
    // GOL-15: the base library's TestValid(player) needs the player's own Is_Valid; without it a mod's object scripts give up.
    invoke(1, "PlayerValid", {player_handle(99)});
    for (const auto& [name, expected] : {std::pair{"player_valid", true}, std::pair{"campaign_player_valid", true},
            std::pair{"unknown_player_valid", false}}) {
        const auto value = scripts.value().read_global(1, name);
        expect(value && value.value() && std::get<bool>(value.value()->data) == expected,
            "GOL-15: a battle or campaign player is valid, an unknown one is not");
    }
    const auto threat = scripts.value().read_global(1, "threat");
    const auto online = scripts.value().read_global(1, "online");
    const auto own = scripts.value().read_global(1, "own_count");
    const auto total = scripts.value().read_global(1, "total_count");
    const auto category_union = scripts.value().read_global(1, "category_union");
    const auto category_absent = scripts.value().read_global(1, "category_absent");
    const auto property_union = scripts.value().read_global(1, "property_union");
    expect(threat && threat.value() && std::get<Real>(threat.value()->data) == ai::real(16777216),
        "EX-54: threat sum rounds after every member, rather than once after an exact sum");
    expect(online && online.value() && !std::get<bool>(online.value()->data), "EX-53: disabled engines report false independently of combat power");
    for (const auto& [name, expected] : {std::pair{"mobile", true}, {"ally_self", true}, {"ally_team", true}, {"ally_enemy", false}}) {
        const auto value = scripts.value().read_global(1, name);
        expect(value && value.value() && std::get<bool>(value.value()->data) == expected,
            "EX-57/58: completed movement eligibility and player alliances retain independent meanings");
    }
    expect(own && own.value() && std::get<Real>(own.value()->data) == ai::real(3)
        && total && total.value() && std::get<Real>(total.value()->data) == ai::real(4),
        "AI-16: player-first object lookup preserves ownership and category matching");
    for (const auto& [name, expected] : {std::pair{"player_only", 3}, {"exact_type", 1},
            {"combined", 1}, {"absent", 0}, {"catalog_absent", 0}, {"generic_cost", 77}, {"zero_cost", 0},
            {"base_level", 37}, {"zero_base_level", 0}, {"tech_level", 3}, {"zero_tech_level", 0}, {"signed_tech_level", -1}, {"tactical_cost", 1234}, {"zero_tactical_cost", 0}}) {
        const auto value = scripts.value().read_global(1, name);
        expect(value && value.value() && std::get<Real>(value.value()->data) == ai::real(expected),
            "RGC-112: owner, exact type, property and category filters intersect; generic cost reads type data");
    }
    const auto same_order = scripts.value().read_global(1, "same_order");
    expect(same_order && same_order.value() && std::get<bool>(same_order.value()->data),
        "RGC-112/113: either argument order returns the same objects in manager traversal order");
    // RGC-210: a player's team number is the match's team for that player, shared by allies; an unknown player is -1.
    for (const auto& [id, expected] : {std::pair{1U, 1}, {2U, 2}, {3U, 2}, {99U, -1}}) {
        invoke(1, "TeamQuery", {player_handle(id)});
        const auto team = scripts.value().read_global(1, "team_value");
        expect(team && team.value() && std::get<Real>(team.value()->data) == ai::real(expected),
            "RGC-210: Get_Team answers the player's team, and -1 for a player the match does not know");
    }
    std::uint64_t invalid_instance = 3;
    extra.id = 14; extra.owner = 2; extra.type = 3; world.view->units.push_back(extra);
    extra.id = 15; extra.type = 4; world.view->units.push_back(extra);
    invoke(1, "SentinelQuery", {auth::Value{auth::Handle{foc::handle_game_object, 10}}});
    for (const auto& [name, expected] : {std::pair{"all_owner", 5}, {"plain_owner", 5}, {"all_then_category", 3},
            {"all_properties", 5}, {"all_then_property", 3}, {"finite_mask", 3}, {"catalog_live", 1}}) {
        const auto value = scripts.value().read_global(1, name);
        expect(value && value.value() && std::get<Real>(value.value()->data) == ai::real(expected),
            "RGC-112: sentinel-first replacement and metadata-free owner queries retain live ID matches");
    }
    {
        // GA-20: a land battle answers from the setup's level table; without one the call is a named error, never a 0.
        world.host->setup.domain = tactical::BattleDomain::land;
        const auto ask = [&](const char* name) {
            expect(scripts.value().create_instance(invalid_instance, "CALLS.LUA").has_value(), "GA-20: the land query has its own instance");
            auth::ScriptEvent event;
            event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, invalid_instance, sequence++};
            event.target = invalid_instance++; event.kind = auth::ScriptEvent::Kind::call; event.name = name;
            expect(scripts.value().submit_event(std::move(event)).has_value(), "GA-20: the land query queues");
            return scripts.value().service(executor);
        };
        const auto unread = ask("TechLevelUnread");
        expect(unread && unread.value().diagnostics.size() == 1
            && unread.value().diagnostics.front().message.find("Type.Get_Tech_Level: tech level metadata unavailable") != std::string::npos,
            "GA-20: a land battle names the unread tech level");
        using Levels = std::vector<std::pair<tactical::TypeId, std::int32_t>>;
        world.host->setup.content.catalog_tech_levels = std::make_shared<const Levels>(Levels{{2, 5}});
        const auto read = ask("TechLevelRead");
        expect(read && read.value().diagnostics.empty(), "GA-20: a land battle answers a ground type's level from the table");
        world.host->setup.content.catalog_tech_levels.reset();
        world.host->setup.domain = tactical::BattleDomain::space;
    }
    for (const char* query : {"InvalidQuery", "EmptyQuery", "DuplicateQuery", "MissingCost", "MissingTacticalCost",
            "AllOnlyQuery", "PropertyOnlyQuery", "LateCategoryAllQuery", "LatePropertyAllQuery",
            "AffiliationUnread", "AffiliationCatalogOnly", "AffiliationNoPlayer"}) {
        expect(scripts.value().create_instance(invalid_instance, "CALLS.LUA").has_value(),
            "RGC-112: each failing query has an independent instance");
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, invalid_instance, sequence++};
        event.target = invalid_instance++; event.kind = auth::ScriptEvent::Kind::call; event.name = query;
        expect(scripts.value().submit_event(std::move(event)).has_value(), "RGC-112: invalid query queues");
        const auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.size() == 1,
            "RGC-112/125: invalid filters and unavailable cost metadata report a Lua error");
        if (std::string_view(query) == "InvalidQuery" && report && !report.value().diagnostics.empty())
            expect(report.value().diagnostics.front().message == "FindAllObjectsOfType -- unknown filter parameter 1."
                && report.value().diagnostics.front().code == auth::codes::invalid_request
                && report.value().removed_instances == std::vector<std::uint64_t>{invalid_instance - 1},
                "RGC-112/RS-01, L-61: rejected filters identify the argument position in the original's text and end the script");
        if (report && !report.value().diagnostics.empty()) {
            const std::string_view late_filter = std::string_view(query) == "LateCategoryAllQuery" ? "unknown filter parameter 2."
                : std::string_view(query) == "LatePropertyAllQuery" ? "unknown filter parameter 2." : "";
            if (!late_filter.empty()) expect(report.value().diagnostics.front().message.find(late_filter) != std::string::npos,
                "RGC-112: a finite mask prevents decoding a later sentinel in the same namespace");
        }
    }
    expect(category_union && category_union.value() && std::get<bool>(category_union.value()->data)
        && category_absent && category_absent.value() && !std::get<bool>(category_absent.value()->data)
        && property_union && property_union.value() && std::get<bool>(property_union.value()->data),
        "EX-56: authored category and property unions test any matching bit");
    // WTA-21 / EX-59: the object's Set_Targeting_Priorities(set) queues one replay command per valid call, with the set's
    // index; an unknown set, a wrong argument shape and a dead object queue nothing and report a script error.
    {
        expect(scripts.value().create_instance(9060, "CALLS.LUA").has_value(), "WTA-21: valid-call instance");
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 9060, sequence++};
        event.target = 9060; event.kind = auth::ScriptEvent::Kind::call; event.name = "TargetSetOk";
        event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 10}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "WTA-21: valid call queues");
        const auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.empty() && report.value().commands.size() == 2,
            "WTA-21: two valid calls (the set name in any letter case) queue two commands");
        if (report && report.value().commands.size() == 2) {
            for (const auto& command : report.value().commands)
                expect(command.verb == foc::verb_set_targeting_set && command.arguments.size() == 3
                    && std::get_if<Real>(&command.arguments[2].data) && std::get<Real>(command.arguments[2].data) == ai::real(4),
                    "WTA-21: each command carries the issuer, the object and the set's index");
        }
        for (const auto* name : {"target_set_exact", "target_set_case", "target_set_done"}) {
            const auto value = scripts.value().read_global(9060, name);
            expect(value && value.value() && std::get_if<bool>(&value.value()->data) && std::get<bool>(value.value()->data),
                "WTA-21: valid calls answer nothing and let the script continue");
        }
        std::uint64_t bad_instance = 9070;
        for (const char* bad : {"TargetSetUnknown", "TargetSetNoArgs", "TargetSetNumber", "TargetSetTwoArgs"}) {
            expect(scripts.value().create_instance(bad_instance, "CALLS.LUA").has_value(), "WTA-21: each failing call has an instance");
            auth::ScriptEvent failing;
            failing.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, bad_instance, sequence++};
            failing.target = bad_instance++; failing.kind = auth::ScriptEvent::Kind::call; failing.name = bad;
            failing.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 10}}};
            expect(scripts.value().submit_event(std::move(failing)).has_value(), "WTA-21: bad call queues");
            const auto bad_report = scripts.value().service(executor);
            expect(bad_report && bad_report.value().diagnostics.size() == 1 && bad_report.value().commands.empty()
                && bad_report.value().diagnostics.front().message.find("Set_Targeting_Priorities") != std::string::npos,
                "WTA-21: an unknown set or a wrong argument shape is a script error naming Set_Targeting_Priorities");
        }
        expect(scripts.value().create_instance(9090, "CALLS.LUA").has_value(), "WTA-21: dead-object instance");
        auth::ScriptEvent dead;
        dead.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 9090, sequence++};
        dead.target = 9090; dead.kind = auth::ScriptEvent::Kind::call; dead.name = "TargetSetDead";
        dead.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 9999}}};
        expect(scripts.value().submit_event(std::move(dead)).has_value(), "WTA-21: dead call queues");
        const auto dead_report = scripts.value().service(executor);
        expect(dead_report && dead_report.value().diagnostics.size() == 1 && dead_report.value().commands.empty(),
            "WTA-21: a dead object queues no command and reports a script error");
    }
    // POF-01: Prevent_Opportunity_Fire(bool) queues one replay command per valid call; a dead object answers nothing before
    // its argument is read; every other argument shape is a script error naming the call and queues nothing.
    {
        expect(scripts.value().create_instance(9200, "CALLS.LUA").has_value(), "POF-01: valid-call instance");
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 9200, sequence++};
        event.target = 9200; event.kind = auth::ScriptEvent::Kind::call; event.name = "OpportunityOk";
        event.arguments = {object_handle, auth::Value{auth::Handle{foc::handle_game_object, 9999}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "POF-01: valid call queues");
        const auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.empty() && report.value().commands.size() == 2,
            "POF-01: two valid calls queue two commands; the dead object queues none and reports nothing");
        if (report && report.value().commands.size() == 2) {
            const bool flags[] = {true, false};
            for (std::size_t i = 0; i < 2; ++i) {
                const auto& command = report.value().commands[i];
                expect(command.verb == foc::verb_prevent_opportunity_fire && command.arguments.size() == 3
                    && std::get_if<bool>(&command.arguments[2].data) && std::get<bool>(command.arguments[2].data) == flags[i],
                    "POF-01: each command carries the issuer, the object and the requested flag");
            }
        }
        const auto done = scripts.value().read_global(9200, "opportunity_done");
        expect(done && done.value() && std::get_if<bool>(&done.value()->data) && std::get<bool>(done.value()->data),
            "POF-01: valid calls answer nothing and let the script continue");
        std::uint64_t bad_instance = 9210;
        for (const char* bad : {"OpportunityNoArgs", "OpportunityTwoArgs", "OpportunityNumber", "OpportunityNil"}) {
            expect(scripts.value().create_instance(bad_instance, "CALLS.LUA").has_value(), "POF-01: each failing call has an instance");
            auth::ScriptEvent failing;
            failing.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, bad_instance, sequence++};
            failing.target = bad_instance++; failing.kind = auth::ScriptEvent::Kind::call; failing.name = bad;
            failing.arguments = {object_handle};
            expect(scripts.value().submit_event(std::move(failing)).has_value(), "POF-01: bad call queues");
            const auto bad_report = scripts.value().service(executor);
            expect(bad_report && bad_report.value().diagnostics.size() == 1 && bad_report.value().commands.empty()
                && bad_report.value().diagnostics.front().message.find("Prevent_Opportunity_Fire") != std::string::npos,
                "POF-01: a wrong argument count or type is a script error naming Prevent_Opportunity_Fire and queues no command");
        }
    }
    // WSU-21: Is_Selectable answers the type's SELECTABLE behaviour; a dead object answers nothing.
    world.host->setup.content.types.front().selectable = true;
    invoke(1, "Selectable", {object_handle, auth::Value{auth::Handle{foc::handle_game_object, 15}},
        auth::Value{auth::Handle{foc::handle_game_object, 9999}}});
    for (const auto& [name, expected] : {std::pair{"selectable_type", true}, {"selectable_other", false}, {"selectable_dead_nil", true}}) {
        const auto value = scripts.value().read_global(1, name);
        expect(value && value.value() && std::get_if<bool>(&value.value()->data) && std::get<bool>(value.value()->data) == expected,
            "WSU-21: Is_Selectable reports the SELECTABLE behaviour of the object's type and nothing for a dead object");
    }
    // TL-02: Play_Animation validates its arguments and is otherwise a silent presentation no-op.
    invoke(1, "AnimOk", {object_handle, auth::Value{auth::Handle{foc::handle_game_object, 9999}}});
    for (const auto* name : {"anim_two", "anim_three", "anim_dead", "anim_done"}) {
        const auto value = scripts.value().read_global(1, name);
        expect(value && value.value() && std::get_if<bool>(&value.value()->data) && std::get<bool>(value.value()->data),
            "TL-02: valid Play_Animation calls answer nothing without a diagnostic and let the script continue");
    }
    std::uint64_t anim_instance = 100;
    for (const char* bad : {"AnimBadCount", "AnimBadName", "AnimBadLoop", "AnimBadIndex"}) {
        expect(scripts.value().create_instance(anim_instance, "CALLS.LUA").has_value(), "TL-02: each failing call has an instance");
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, anim_instance, sequence++};
        event.target = anim_instance++; event.kind = auth::ScriptEvent::Kind::call; event.name = bad; event.arguments = {object_handle};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "TL-02: bad call queues");
        const auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.size() == 1
            && report.value().diagnostics.front().message.find("Play_Animation") != std::string::npos,
            "TL-02: a wrong argument count or type is a script error naming Play_Animation");
    }
    // WTA-21: the TaskForce's Set_Targeting_Priorities is hosted (its staged effect is tested with the engine). Here only its
    // script errors are checked (an unknown set or filter, a wrong argument shape): each is a script error naming the call
    // and queues nothing.
    std::uint64_t tf_instance = 9100;
    for (const char* bad : {"TfSetUnknown", "TfSetNoArgs", "TfSetNumber", "TfSetBadFilter", "TfSetThreeArgs"}) {
        expect(scripts.value().create_instance(tf_instance, "CALLS.LUA").has_value(), "WTA-21: each failing TaskForce call has an instance");
        auth::ScriptEvent failing;
        failing.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, tf_instance, sequence++};
        failing.target = tf_instance++; failing.kind = auth::ScriptEvent::Kind::call; failing.name = bad;
        failing.arguments = {force(1)};
        expect(scripts.value().submit_event(std::move(failing)).has_value(), "WTA-21: bad TaskForce call queues");
        const auto bad_report = scripts.value().service(executor);
        expect(bad_report && bad_report.value().diagnostics.size() == 1 && bad_report.value().commands.empty()
            && bad_report.value().diagnostics.front().message.find("Set_Targeting_Priorities") != std::string::npos,
            "WTA-21: an unknown set or filter or a wrong argument shape is a script error naming Set_Targeting_Priorities");
    }
    // TL-03: Make_Invulnerable(bool) queues one replay command per valid call (a dead object queues none);
    // every other argument shape is a script error naming the call and queues nothing.
    {
        expect(scripts.value().create_instance(200, "CALLS.LUA").has_value(), "TL-03: valid-call instance");
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 200, sequence++};
        event.target = 200; event.kind = auth::ScriptEvent::Kind::call; event.name = "InvulnOk";
        event.arguments = {object_handle, auth::Value{auth::Handle{foc::handle_game_object, 9999}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "TL-03: valid call queues");
        const auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.empty() && report.value().commands.size() == 3,
            "TL-03: three valid calls on a live object queue three commands and the dead object queues none");
        if (report && report.value().commands.size() == 3) {
            const bool flags[] = {true, true, false};
            for (std::size_t i = 0; i < 3; ++i) {
                const auto& command = report.value().commands[i];
                expect(command.verb == foc::verb_make_invulnerable && command.arguments.size() == 3
                    && std::get_if<bool>(&command.arguments[2].data) && std::get<bool>(command.arguments[2].data) == flags[i],
                    "TL-03: each command carries the issuer, the object and the requested flag");
            }
        }
        const auto done = scripts.value().read_global(200, "invuln_done");
        expect(done && done.value() && std::get_if<bool>(&done.value()->data) && std::get<bool>(done.value()->data),
            "TL-03: valid calls answer nothing and let the script continue");
        std::uint64_t bad_instance = 210;
        for (const char* bad : {"InvulnNoArgs", "InvulnTwoArgs", "InvulnNumber", "InvulnString", "InvulnNil"}) {
            expect(scripts.value().create_instance(bad_instance, "CALLS.LUA").has_value(), "TL-03: each failing call has an instance");
            auth::ScriptEvent failing;
            failing.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, bad_instance, sequence++};
            failing.target = bad_instance++; failing.kind = auth::ScriptEvent::Kind::call; failing.name = bad;
            failing.arguments = {object_handle};
            expect(scripts.value().submit_event(std::move(failing)).has_value(), "TL-03: bad call queues");
            const auto bad_report = scripts.value().service(executor);
            expect(bad_report && bad_report.value().diagnostics.size() == 1 && bad_report.value().commands.empty()
                && bad_report.value().diagnostics.front().message.find("Make_Invulnerable") != std::string::npos,
                "TL-03: a wrong argument count or type is a script error naming Make_Invulnerable and queues no command");
        }
    }
    // SCK-01: Set_Cannot_Be_Killed(bool) queues one replay command per valid call (a dead object queues none); every
    // other argument shape is a script error naming the call and queues nothing.
    {
        expect(scripts.value().create_instance(9020, "CALLS.LUA").has_value(), "SCK-01: valid-call instance");
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 9020, sequence++};
        event.target = 9020; event.kind = auth::ScriptEvent::Kind::call; event.name = "CannotDieOk";
        event.arguments = {object_handle, auth::Value{auth::Handle{foc::handle_game_object, 9999}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "SCK-01: valid call queues");
        const auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.empty() && report.value().commands.size() == 2,
            "SCK-01: two valid calls on a live object queue two commands and the dead object queues none");
        if (report && report.value().commands.size() == 2) {
            const bool flags[] = {true, false};
            for (std::size_t i = 0; i < 2; ++i) {
                const auto& command = report.value().commands[i];
                expect(command.verb == foc::verb_set_cannot_be_killed && command.arguments.size() == 3
                    && std::get_if<bool>(&command.arguments[2].data) && std::get<bool>(command.arguments[2].data) == flags[i],
                    "SCK-01: each command carries the issuer, the object and the requested flag");
            }
        }
        const auto done = scripts.value().read_global(9020, "cannot_die_done");
        expect(done && done.value() && std::get_if<bool>(&done.value()->data) && std::get<bool>(done.value()->data),
            "SCK-01: valid calls answer nothing and let the script continue");
        std::uint64_t bad_instance = 9030;
        for (const char* bad : {"CannotDieNoArgs", "CannotDieTwoArgs", "CannotDieNumber", "CannotDieNil"}) {
            expect(scripts.value().create_instance(bad_instance, "CALLS.LUA").has_value(), "SCK-01: each failing call has an instance");
            auth::ScriptEvent failing;
            failing.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, bad_instance, sequence++};
            failing.target = bad_instance++; failing.kind = auth::ScriptEvent::Kind::call; failing.name = bad;
            failing.arguments = {object_handle};
            expect(scripts.value().submit_event(std::move(failing)).has_value(), "SCK-01: bad call queues");
            const auto bad_report = scripts.value().service(executor);
            expect(bad_report && bad_report.value().diagnostics.size() == 1 && bad_report.value().commands.empty()
                && bad_report.value().diagnostics.front().message.find("Set_Cannot_Be_Killed") != std::string::npos,
                "SCK-01: a wrong argument count or type is a script error naming Set_Cannot_Be_Killed and queues no command");
        }
    }
    // SMS-01: Override_Max_Speed(number | false) queues one replay command for a number and one for false; true and a string
    // change nothing; no argument and a negative number are script errors; a dead object queues none.
    {
        expect(scripts.value().create_instance(9040, "CALLS.LUA").has_value(), "SMS-01: valid-call instance");
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 9040, sequence++};
        event.target = 9040; event.kind = auth::ScriptEvent::Kind::call; event.name = "SpeedOk";
        event.arguments = {object_handle, auth::Value{auth::Handle{foc::handle_game_object, 9999}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "SMS-01: valid call queues");
        const auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.empty() && report.value().commands.size() == 2,
            "SMS-01: a number and false queue two commands; true, a string and the dead object queue none");
        if (report && report.value().commands.size() == 2)
            expect(report.value().commands.front().verb == foc::verb_override_max_speed
                && std::get_if<Real>(&report.value().commands.front().arguments[2].data)
                && std::get_if<bool>(&report.value().commands.back().arguments[2].data),
                "SMS-01: the commands carry the speed and the clear");
        const auto done = scripts.value().read_global(9040, "speed_done");
        expect(done && done.value() && std::get_if<bool>(&done.value()->data) && std::get<bool>(done.value()->data),
            "SMS-01: valid calls answer nothing and let the script continue");
        std::uint64_t bad_instance = 9050;
        for (const char* bad : {"SpeedNoArgs", "SpeedNegative"}) {
            expect(scripts.value().create_instance(bad_instance, "CALLS.LUA").has_value(), "SMS-01: each failing call has an instance");
            auth::ScriptEvent failing;
            failing.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, bad_instance, sequence++};
            failing.target = bad_instance++; failing.kind = auth::ScriptEvent::Kind::call; failing.name = bad;
            failing.arguments = {object_handle};
            expect(scripts.value().submit_event(std::move(failing)).has_value(), "SMS-01: bad call queues");
            const auto bad_report = scripts.value().service(executor);
            expect(bad_report && bad_report.value().diagnostics.size() == 1 && bad_report.value().commands.empty()
                && bad_report.value().diagnostics.front().message.find("Override_Max_Speed") != std::string::npos,
                "SMS-01: a missing or negative speed is a script error naming Override_Max_Speed and queues no command");
        }
    }
    // HD-30: Take_Damage(amount[, hardpoint name]) queues one scripted-damage command per valid call: the
    // hull without a name, a destroyable hardpoint by its mesh, and the hull for a known name the unit cannot
    // damage; a negative amount and a dead object queue nothing; every other shape is a script error.
    {
        expect(scripts.value().create_instance(300, "CALLS.LUA").has_value(), "HD-30: valid-call instance");
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 300, sequence++};
        event.target = 300; event.kind = auth::ScriptEvent::Kind::call; event.name = "DamageOk";
        event.arguments = {object_handle, auth::Value{auth::Handle{foc::handle_game_object, 9999}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "HD-30: valid call queues");
        const auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.empty() && report.value().commands.size() == 3,
            "HD-30: three damaging calls queue three commands; the negative amount and the dead object queue none");
        if (report && report.value().commands.size() == 3) {
            const bool names_part[] = {false, true, false};
            for (std::size_t i = 0; i < 3; ++i) {
                const auto& command = report.value().commands[i];
                expect(command.verb == foc::verb_take_damage && command.arguments.size() == (names_part[i] ? 4U : 3U),
                    "HD-30: the command carries issuer, object, amount and the hardpoint index only for a destroyable one");
                if (names_part[i] && command.arguments.size() == 4)
                    expect(std::get<Real>(command.arguments[3].data) == ai::real(0), "HD-30: the hardpoint is the one owning the named mesh");
            }
        }
        const auto done = scripts.value().read_global(300, "damage_done");
        expect(done && done.value() && std::get_if<bool>(&done.value()->data) && std::get<bool>(done.value()->data),
            "HD-30: valid calls answer nothing and let the script continue");
        // A squadron container: the command goes to each craft with the index from the craft's own type (1, not the container's 0).
        {
            // A squadron container (type 1, hardpoint MAIN_TURRET at index 0) with one craft of its own type 9000, whose list names
            // the same mesh at index 1: the retail team loop resolves the hardpoint per member. Added here and removed after.
            foc::AiType craft_type;
            craft_type.type_id = 9000; craft_type.name = "SQUAD_CRAFT"; // an id no earlier fixture uses
            craft_type.hardpoint_ids = {"SIDE_MOUNT", "MAIN_TURRET"};
            craft_type.hardpoint_meshes = {"MESH_B", "MESH_A"};
            craft_type.hardpoint_destroyable = {true, true};
            world.host->types.emplace(9000, &craft_type);
            ai::ViewUnit container; container.id = 20; container.type = 1; container.owner = 2; container.visible_to = 3;
            container.container = true; container.members = {21};
            ai::ViewUnit member; member.id = 21; member.type = 9000; member.owner = 2; member.visible_to = 3;
            member.craft = true; member.squadron = 20;
            world.view->units.push_back(container); world.view->units.push_back(member);
            expect(scripts.value().create_instance(305, "CALLS.LUA").has_value(), "HD-30: squadron instance");
            auth::ScriptEvent squad;
            squad.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 305, sequence++};
            squad.target = 305; squad.kind = auth::ScriptEvent::Kind::call; squad.name = "DamageSquadron";
            squad.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 20}}};
            expect(scripts.value().submit_event(std::move(squad)).has_value(), "HD-30: squadron call queues");
            const auto squad_report = scripts.value().service(executor);
            expect(squad_report && squad_report.value().diagnostics.empty() && squad_report.value().commands.size() == 1,
                "HD-30: a squadron container queues one command per craft");
            if (squad_report && squad_report.value().commands.size() == 1) {
                const auto& command = squad_report.value().commands.front();
                const auto* craft = command.arguments.size() > 1 ? std::get_if<auth::Handle>(&command.arguments[1].data) : nullptr;
                expect(command.verb == foc::verb_take_damage && command.arguments.size() == 4 && craft != nullptr && craft->id == 21
                    && std::get<Real>(command.arguments[3].data) == ai::real(1),
                    "HD-30: each craft resolves the named hardpoint from its own type");
            }
            world.view->units.pop_back(); world.view->units.pop_back();
            world.host->types.erase(9000);
        }
        std::uint64_t bad_instance = 310;
        for (const char* bad : {"DamageNoArgs", "DamageThreeArgs", "DamageString", "DamageBadName", "DamageUnknownPart", "DamageHuge"}) {
            expect(scripts.value().create_instance(bad_instance, "CALLS.LUA").has_value(), "HD-30: each failing call has an instance");
            auth::ScriptEvent failing;
            failing.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, bad_instance, sequence++};
            failing.target = bad_instance++; failing.kind = auth::ScriptEvent::Kind::call; failing.name = bad;
            failing.arguments = {object_handle};
            expect(scripts.value().submit_event(std::move(failing)).has_value(), "HD-30: bad call queues");
            const auto bad_report = scripts.value().service(executor);
            expect(bad_report && bad_report.value().diagnostics.size() == 1 && bad_report.value().commands.empty()
                && bad_report.value().diagnostics.front().message.find("Take_Damage") != std::string::npos,
                "HD-30: a wrong argument count, type or hardpoint name is a script error naming Take_Damage and queues no command");
        }
    }
    // Prevent_All_Fire(bool) queues one replay command per valid call (a dead object queues none); Teleport_And_Face
    // takes one live game object. Every other shape is a script error naming the call and queues nothing.
    {
        expect(scripts.value().create_instance(398, "CALLS.LUA").has_value(), "locomotor: valid-call instance");
        auth::ScriptEvent loco;
        loco.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 398, sequence++};
        loco.target = 398; loco.kind = auth::ScriptEvent::Kind::call; loco.name = "LocoOk";
        loco.arguments = {object_handle};
        expect(scripts.value().submit_event(std::move(loco)).has_value(), "locomotor: calls queue");
        const auto loco_report = scripts.value().service(executor);
        expect(loco_report && loco_report.value().diagnostics.empty() && loco_report.value().commands.size() == 2,
            "locomotor: hold and release stage commands");
        if (loco_report) for (const auto& request : loco_report.value().commands) {
            const auto translated = foc::tactical_ai_detail::translate_order(request);
            expect(request.verb == foc::verb_suspend_locomotor && translated
                && std::holds_alternative<eawr::sim::tactical::ScriptSuspendLocomotorPayload>(translated.value().payload),
                "locomotor: commands translate to replay payloads");
        }
        expect(scripts.value().create_instance(397, "CALLS.LUA").has_value(), "locomotor: bad-call instance");
        auth::ScriptEvent bad_loco;
        bad_loco.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 397, sequence++};
        bad_loco.target = 397; bad_loco.kind = auth::ScriptEvent::Kind::call; bad_loco.name = "LocoBad";
        bad_loco.arguments = {object_handle};
        expect(scripts.value().submit_event(std::move(bad_loco)).has_value(), "locomotor: invalid call queues");
        const auto bad_loco_report = scripts.value().service(executor);
        expect(bad_loco_report && bad_loco_report.value().diagnostics.size() == 1 && bad_loco_report.value().commands.empty(),
            "locomotor: a non-boolean raises an error");
        expect(scripts.value().create_instance(399, "CALLS.LUA").has_value(), "MV-20: face instance");
        auto face_target = world.view->units.front();
        face_target.id = 42;
        face_target.position.x = eawr::sim::math::Fixed::from_integer(27).value();
        face_target.position.y = eawr::sim::math::Fixed::from_integer(44).value();
        world.view->units.push_back(face_target);
        auth::ScriptEvent face;
        face.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 399, sequence++};
        face.target = 399; face.kind = auth::ScriptEvent::Kind::call; face.name = "FaceOk";
        face.arguments = {object_handle, auth::Value{auth::Handle{foc::handle_game_object, 42}}};
        expect(scripts.value().submit_event(std::move(face)).has_value(), "MV-20: face calls queue");
        const auto face_report = scripts.value().service(executor);
        std::vector<std::uint64_t> face_new_orders;
        const auto face_commands = face_report ? without_new_orders(face_report.value().commands, &face_new_orders)
            : std::vector<auth::ScriptCommand>{};
        expect(face_report && face_report.value().diagnostics.empty() && face_commands.size() == 3
            && face_new_orders == std::vector<std::uint64_t>{10, 10, 10},
            "MV-20: object, position and point targets each stage a command (EX-31: and new orders)");
        if (face_report) for (const auto& request : face_commands) {
            const auto translated = foc::tactical_ai_detail::translate_order(request);
            expect(request.verb == foc::verb_face && translated
                && std::holds_alternative<eawr::sim::tactical::FacePayload>(translated.value().payload),
                "MV-20: the staged command translates to the replayed face order");
        }
        if (face_report && face_commands.size() == 3) {
            for (std::size_t index = 0; index < 2; ++index) {
                const auto translated = foc::tactical_ai_detail::translate_order(face_commands[index]);
                const auto* payload = translated ? std::get_if<eawr::sim::tactical::FacePayload>(&translated.value().payload) : nullptr;
                expect(payload && payload->target.x == face_target.position.x && payload->target.y == face_target.position.y,
                    "MV-20: object and position targets preserve the target's coordinates");
            }
        }
        if (face_report && face_commands.size() == 3) {
            const auto translated = foc::tactical_ai_detail::translate_order(face_commands.back());
            const auto* payload = translated ? std::get_if<eawr::sim::tactical::FacePayload>(&translated.value().payload) : nullptr;
            expect(payload && payload->target.y == eawr::sim::math::Fixed::from_integer(100).value(),
                "MV-20: point coordinates survive command translation");
        }
        world.view->units.pop_back();
        expect(scripts.value().create_instance(396, "CALLS.LUA").has_value(), "MV-20: missing-target instance");
        auth::ScriptEvent missing_face;
        missing_face.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 396, sequence++};
        missing_face.target = 396; missing_face.kind = auth::ScriptEvent::Kind::call; missing_face.name = "FaceMissing";
        missing_face.arguments = {object_handle};
        expect(scripts.value().submit_event(std::move(missing_face)).has_value(), "MV-20: missing-target call queues");
        const auto missing_face_report = scripts.value().service(executor);
        expect(missing_face_report && missing_face_report.value().diagnostics.size() == 1
            && missing_face_report.value().commands.empty(), "MV-20: missing target raises an error and stages nothing");
        expect(scripts.value().create_instance(400, "CALLS.LUA").has_value(), "TL-11: valid-call instance");
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 400, sequence++};
        event.target = 400; event.kind = auth::ScriptEvent::Kind::call; event.name = "HoldOk";
        event.arguments = {object_handle, auth::Value{auth::Handle{foc::handle_game_object, 9999}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "TL-11: valid call queues");
        const auto report = scripts.value().service(executor);
        if (report) {
            std::size_t holds = 0;
            for (const auto& command : report.value().commands)
                if (command.verb == foc::verb_prevent_all_fire) ++holds;
            expect(holds == 2, "TL-11: two valid calls queue two hold-fire commands and the dead object queues none");
        }
        std::uint64_t bad_instance = 410;
        const std::pair<const char*, const char*> failing[] = {{"HoldNoArgs", "Prevent_All_Fire"}, {"HoldNumber", "Prevent_All_Fire"},
            {"HoldTwoArgs", "Prevent_All_Fire"}, {"TeleportNoArgs", "Teleport_And_Face"}, {"TeleportNumber", "Teleport_And_Face"}};
        for (const auto& [bad, call] : failing) {
            expect(scripts.value().create_instance(bad_instance, "CALLS.LUA").has_value(), "TL-11: each failing call has an instance");
            auth::ScriptEvent failing_event;
            failing_event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, bad_instance, sequence++};
            failing_event.target = bad_instance++; failing_event.kind = auth::ScriptEvent::Kind::call; failing_event.name = bad;
            failing_event.arguments = {object_handle};
            expect(scripts.value().submit_event(std::move(failing_event)).has_value(), "TL-11: bad call queues");
            const auto bad_report = scripts.value().service(executor);
            expect(bad_report && bad_report.value().diagnostics.size() == 1 && bad_report.value().commands.empty()
                && bad_report.value().diagnostics.front().message.find(call) != std::string::npos,
                "TL-11: a wrong argument count or type is a script error naming the call and queues no command");
        }
        // A dead teleport target is a script error; a live one queues one command.
        for (const bool live_target : {false, true}) {
            const std::uint64_t instance = bad_instance++;
            expect(scripts.value().create_instance(instance, "CALLS.LUA").has_value(), "TL-10: teleport instance");
            auth::ScriptEvent teleport_event;
            teleport_event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, instance, sequence++};
            teleport_event.target = instance; teleport_event.kind = auth::ScriptEvent::Kind::call;
            teleport_event.name = live_target ? "TeleportTwoArgs" : "TeleportDead";
            teleport_event.arguments = {object_handle, live_target ? object_handle : auth::Value{auth::Handle{foc::handle_game_object, 9999}}};
            expect(scripts.value().submit_event(std::move(teleport_event)).has_value(), "TL-10: teleport call queues");
            const auto teleport_report = scripts.value().service(executor);
            if (live_target)
                expect(teleport_report && teleport_report.value().diagnostics.size() == 1,
                    "TL-10: two arguments are a script error");
            else
                expect(teleport_report && teleport_report.value().diagnostics.size() == 1 && teleport_report.value().commands.empty(),
                    "TL-10: a dead teleport target is a script error and queues nothing");
        }
        // Change_Owner(player): one valid call queues one command, a dead object queues none; a wrong count or a
        // non-player argument is a script error naming the call and queues nothing.
        {
            const auto player_handle = auth::Value{auth::Handle{foc::handle_player, 2}};
            const std::uint64_t instance = bad_instance++;
            expect(scripts.value().create_instance(instance, "CALLS.LUA").has_value(), "TL-07: owner instance");
            auth::ScriptEvent owner_event;
            owner_event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, instance, sequence++};
            owner_event.target = instance; owner_event.kind = auth::ScriptEvent::Kind::call; owner_event.name = "OwnerOk";
            owner_event.arguments = {object_handle, auth::Value{auth::Handle{foc::handle_game_object, 9999}}, player_handle};
            expect(scripts.value().submit_event(std::move(owner_event)).has_value(), "TL-07: valid owner call queues");
            const auto owner_report = scripts.value().service(executor);
            std::size_t changes = 0;
            if (owner_report) for (const auto& command : owner_report.value().commands)
                if (command.verb == foc::verb_change_owner) ++changes;
            expect(owner_report && changes == 1 && owner_report.value().diagnostics.empty(),
                "TL-07: a valid Change_Owner queues one command and the dead object queues none");
            const std::pair<const char*, bool> failing_owner[] = {{"OwnerNoArgs", false}, {"OwnerTwoArgs", true},
                {"OwnerNumber", false}, {"OwnerObject", false}};
            for (const auto& [bad, with_player] : failing_owner) {
                const std::uint64_t bad_id = bad_instance++;
                expect(scripts.value().create_instance(bad_id, "CALLS.LUA").has_value(), "TL-07: each failing owner call has an instance");
                auth::ScriptEvent failing_event;
                failing_event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, bad_id, sequence++};
                failing_event.target = bad_id; failing_event.kind = auth::ScriptEvent::Kind::call; failing_event.name = bad;
                failing_event.arguments = with_player ? std::vector<auth::Value>{object_handle, player_handle}
                                                       : std::vector<auth::Value>{object_handle};
                expect(scripts.value().submit_event(std::move(failing_event)).has_value(), "TL-07: bad owner call queues");
                const auto bad_report = scripts.value().service(executor);
                expect(bad_report && bad_report.value().diagnostics.size() == 1 && bad_report.value().commands.empty()
                    && bad_report.value().diagnostics.front().message.find("Change_Owner") != std::string::npos,
                    "TL-07: a wrong count or a non-player argument is a script error naming Change_Owner and queues nothing");
            }
        }
    }
    // #7886: Object.Despawn() takes no argument; a valid call on a live object queues one command (issuer, object) and
    // answers nothing, a dead object queues none, and an argument is a script error naming Despawn.
    {
        expect(scripts.value().create_instance(390, "CALLS.LUA").has_value(), "#7886: valid-call instance");
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 390, sequence++};
        event.target = 390; event.kind = auth::ScriptEvent::Kind::call; event.name = "DespawnOk";
        event.arguments = {object_handle, auth::Value{auth::Handle{foc::handle_game_object, 9999}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "#7886: valid call queues");
        const auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.empty() && report.value().commands.size() == 1
            && report.value().commands.front().verb == foc::verb_despawn && report.value().commands.front().arguments.size() == 2,
            "#7886: one valid call on a live object queues one despawn command and the dead object queues none");
        const auto done = scripts.value().read_global(390, "despawn_done");
        expect(done && done.value() && std::get_if<bool>(&done.value()->data) && std::get<bool>(done.value()->data),
            "#7886: a valid call answers nothing and lets the script continue");
        expect(scripts.value().create_instance(391, "CALLS.LUA").has_value(), "#7886: failing-call instance");
        auth::ScriptEvent failing;
        failing.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 391, sequence++};
        failing.target = 391; failing.kind = auth::ScriptEvent::Kind::call; failing.name = "DespawnOneArg";
        failing.arguments = {object_handle};
        expect(scripts.value().submit_event(std::move(failing)).has_value(), "#7886: bad call queues");
        const auto bad_report = scripts.value().service(executor);
        expect(bad_report && bad_report.value().diagnostics.size() == 1 && bad_report.value().commands.empty()
            && bad_report.value().diagnostics.front().message.find("Despawn") != std::string::npos,
            "#7886: an argument is a script error naming Despawn and queues no command");
    }

    // WTA-24, L-57 (legacy #732): Lock_Current_Orders queues the lock of an AI player's mobile object, warns on a second
    // lock and raises for an object of a player without an AI; the TaskForce form locks each member that takes a lock.
    {
        const auto call = [&](std::uint64_t instance, const char* name, auth::ValueList arguments) {
            expect(scripts.value().create_instance(instance, "CALLS.LUA").has_value(), "WTA-24: lock call instance");
            auth::ScriptEvent event;
            event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, instance, sequence++};
            event.target = instance; event.kind = auth::ScriptEvent::Kind::call; event.name = name;
            event.arguments = std::move(arguments);
            expect(scripts.value().submit_event(std::move(event)).has_value(), "WTA-24: lock call queues");
            return scripts.value().service(executor);
        };
        const auto not_ai = auth::Value{auth::Handle{foc::handle_game_object, 13}};
        auto refused = call(9010, "LockOne", {not_ai});
        expect(refused && refused.value().diagnostics.size() == 1 && refused.value().commands.empty()
            && refused.value().diagnostics.front().message.find("Lock_Current_Orders") != std::string::npos,
            "L-57: the lock of an object whose player has no AI is a script error naming Lock_Current_Orders");
        auto first = call(9011, "LockOne", {object_handle});
        expect(first && first.value().diagnostics.empty() && first.value().commands.size() == 1
            && first.value().commands.front().verb == std::string(ai::verb_ai),
            "WTA-24: a valid lock queues one ordered command and answers nothing");
        if (first) expect(engine.after_service(first.value()).has_value(), "WTA-24: the lock commits");
        expect(engine.order_locked(10), "WTA-24: the committed lock holds the object's movement");
        auto again = call(9012, "LockOne", {object_handle});
        expect(again && again.value().diagnostics.size() == 1 && again.value().commands.empty()
            && again.value().diagnostics.front().code == auth::codes::script_warning,
            "L-57: a second lock warns and queues nothing");
        auto members = call(9013, "LockForce", {force(1)});
        expect(members && members.value().diagnostics.empty() && members.value().commands.size() == 2,
            "WTA-24: the TaskForce lock queues one lock per member that takes it (the locked one is left alone)");
    }
}


void taskforce_definitions() {
    World world;
    foc::AiType frigate;
    frigate.type_id = 2;
    frigate.name = "FRIGATE_A";
    frigate.category_bits = 4;
    foc::AiType craft;
    craft.type_id = 3;
    craft.name = "CRAFT_A";
    craft.category_bits = 1;
    craft.craft = true;
    world.host->setup.content.types.push_back(frigate);
    world.host->setup.content.types.push_back(craft);
    world.host->setup.content.categories.emplace("FRIGATE", 4);
    world.host->types.clear();
    world.host->types_by_name.clear();
    for (const foc::AiType& entry : world.host->setup.content.types) {
        world.host->types.emplace(entry.type_id, &entry);
        world.host->types_by_name.emplace(entry.name, &entry);
    }
    auth::ValueList globals;
    globals.push_back(auth::Value::text("Destroy_Unit | Destroy_Unit_Minimal"));
    std::vector<auth::Value> taskforce{auth::Value::text("MainForce"), auth::Value::text("Corvette | Frigate = 2, 6"),
        auth::Value::text("Fighter = 1, 4"), auth::Value::text("Frigate_A = 1"), auth::Value::text("Craft_A = 1"),
        auth::Value::text("Frigate_Z = 2"), auth::Value::text("MinimumTotalSize = 3"), auth::Value::text("EscortForce")};
    std::vector<auth::Value> list{auth::Value{taskforce}};
    globals.push_back(auth::Value{list});
    for (int index = 0; index < 8; ++index) globals.push_back(auth::Value{});
    std::vector<std::string> notes;
    auto plan = ai::build_plan(*world.host, "test", "test.lua", globals, notes);
    expect(static_cast<bool>(plan), "PL-10: the plan builds");
    if (!plan) return;
    const ai::PlanDef& definition = plan.value();
    expect(definition.goals == std::vector<std::string>{"DESTROY_UNIT", "DESTROY_UNIT_MINIMAL"}, "PL-10: Category names the goals");
    expect(definition.taskforces.size() == 1, "PL-10: one TaskForce");
    const ai::TaskForceDef& tf = definition.taskforces.front();
    expect(tf.teams.size() == 4, "PL-11: a team naming only a squadron member is dropped");
    if (tf.teams.size() == 4) {
        expect(tf.teams[0].min_count == 2 && tf.teams[0].max_count == 6, "PL-11: a = min, b = max");
        expect(tf.teams[0].types == std::vector<eawr::sim::tactical::TypeId>{1, 2}, "PL-11: a category list takes every type of it");
        expect(tf.teams[1].min_count == 1 && tf.teams[1].max_count == 4 && tf.teams[1].types.empty(),
            "PL-11: a category team no loaded type has stays, and nothing fills it");
        expect(tf.teams[2].min_count == 1 && tf.teams[2].max_count == 1 && tf.teams[2].types.size() == 1,
            "PL-11: a type name with one count");
        expect(tf.teams[3].min_count == 2 && tf.teams[3].types.empty(), "PL-11: a team of an unloaded type stays, and nothing fills it");
    }
    expect(tf.minimum_size == 3 && tf.escort, "PL-11: keywords");
    expect(definition.allow_free_store && definition.allow_engaged && !definition.ignore_target, "PL-12: flag defaults");

    // PL-11/20: registration is independent of loaded battle metadata.
    using CatalogNames = std::vector<std::pair<std::string, eawr::sim::tactical::TypeId>>;
    world.host->setup.content.catalog_types = std::make_shared<const CatalogNames>(CatalogNames{
        {"CORVETTE", 90}, {"CRAFT_A", 3}, {"FRIGATE_A", 99}, {"REGISTERED_A", 80}, {"REGISTERED_B", 70}});
    const auto parse = [&](std::string row, bool drop) {
        globals[1] = auth::Value{std::vector<auth::Value>{auth::Value{std::vector<auth::Value>{
            auth::Value::text("MainForce"), auth::Value::text(std::move(row))}}}};
        notes.clear();
        return ai::build_plan(*world.host, "registered", "registered.lua", globals, notes, drop);
    };
    for (const bool drop : {false, true}) {
        const auto registered = parse("Registered_A | Frigate_A | Registered_B | registered_a | FRIGATE_A = 1", drop);
        expect(registered && notes.empty(), "PL-11: registered names outside the battle closure resolve without diagnostics");
        if (registered) {
            expect(registered.value().taskforces.front().teams.size() == 1
                && registered.value().taskforces.front().teams.front().types
                    == std::vector<eawr::sim::tactical::TypeId>{80, 2, 70},
                "PL-20: mixed loaded/catalog names retain authored order and dedup; loaded metadata wins");
        }
        const auto collision = parse("Corvette = 1", drop);
        expect(collision && collision.value().taskforces.front().teams.size() == 1
            && collision.value().taskforces.front().teams.front().types == std::vector<eawr::sim::tactical::TypeId>{1},
            "PL-11: a category wins over a registered type of the same name");
        const auto member = parse("Craft_A = 1", drop);
        expect(member && member.value().taskforces.front().teams.empty() && notes.empty(),
            "PL-11: catalog fallback cannot bypass the loaded craft exclusion");
        const auto undefined = parse("Undefined = 1", drop);
        expect(undefined && notes == std::vector<std::string>{"unknown type Undefined in MainForce"},
            "PL-11: truly undefined names retain their diagnostic");
        if (undefined) {
            const auto& teams = undefined.value().taskforces.front().teams;
            expect(drop ? teams.empty() : teams.size() == 1 && teams.front().types.empty(),
                "PL-11: undefined names retain the caller's unresolved-row policy");
        }
    }
    const auto absent = parse("Registered_A = 1", false);
    expect(absent && !world.host->type(80) && !world.host->types_by_name.contains("REGISTERED_A")
        && world.host->setup.content.types.size() == 3,
        "PL-11: resolving registration does not manufacture combat/craft metadata");
    if (!absent) return;
    // Even a live view row with the registered ID cannot bypass the metadata gate.
    ai::ViewUnit unavailable;
    unavailable.id = 90;
    unavailable.type = 80;
    unavailable.owner = 2;
    world.view->units.push_back(unavailable);
    for (const bool allow_store : {false, true}) {
        auto candidate = absent.value();
        candidate.allow_free_store = allow_store;
        ai::Engine engine(world.host, {}, {candidate});
        world.host->engine = &engine;
        ai::PlayerAi player;
        player.player = 2;
        ai::PotentialPlan potential;
        expect(!ai::EngineContractAccess::selection(engine, player, potential, 67) && potential.units.empty(),
            "PL-11: catalog-only metadata admits neither phantom production nor a live free-store row");
    }
}


// PL-20: a named type list proposes its types in the order the plan wrote them, so equal weights
// pick the first name written (the original's enumeration lists the satellite plan's laser first).
void named_team_authored_order() {
    World world;
    world.host->setup.content.types.clear();
    // Ids deliberately descend against the authored order: an id sort would reverse it.
    const std::vector<std::pair<eawr::sim::tactical::TypeId, const char*>> named{{9, "UC_SAT_LASER"}, {7, "UC_SAT_MISSILE"}, {5, "UC_SAT_REPAIR"}};
    for (const auto& [id, name] : named) {
        foc::AiType type;
        type.type_id = id;
        type.name = name;
        world.host->setup.content.types.push_back(type);
    }
    world.host->types.clear();
    world.host->types_by_name.clear();
    for (const foc::AiType& entry : world.host->setup.content.types) {
        world.host->types.emplace(entry.type_id, &entry);
        world.host->types_by_name.emplace(entry.name, &entry);
    }
    auth::ValueList globals;
    globals.push_back(auth::Value::text("Build_Structure_Space"));
    std::vector<auth::Value> taskforce{auth::Value::text("MainForce"),
        auth::Value::text("Uc_Sat_Laser | Uc_Sat_Missile | Uc_Sat_Repair = 0, 1")};
    std::vector<auth::Value> list{auth::Value{taskforce}};
    globals.push_back(auth::Value{list});
    for (int index = 0; index < 8; ++index) globals.push_back(auth::Value{});
    std::vector<std::string> notes;
    auto plan = ai::build_plan(*world.host, "structure", "structure.lua", globals, notes);
    expect(static_cast<bool>(plan), "PL-20: the named-type plan builds");
    if (!plan) return;
    const ai::TaskForceDef& tf = plan.value().taskforces.front();
    expect(tf.teams.size() == 1 && tf.teams.front().types == std::vector<eawr::sim::tactical::TypeId>{9, 7, 5},
        "PL-20: a named type list keeps the authored order, not the id order");
}


// PL-20 (#3717): a category team lists the type table in load order, filtered; ids (name hashes)
// decide nothing. The engine reads content.types as the table; ai_setup builds it from the tables'
// table_order, so a type-id sort of either reverses the list here.
void category_team_table_order() {
    {
        // The retail variety pass mutates candidates in order: when both are
        // exactly half, rejecting the first leaves the second eligible.
        World tied;
        auto second = tied.host->setup.content.types.front();
        second.type_id = 2;
        second.name = "BOMBER";
        tied.host->setup.content.types.push_back(second);
        tied.host->types.clear();
        tied.host->types_by_name.clear();
        for (const auto& type : tied.host->setup.content.types) {
            tied.host->types.emplace(type.type_id, &type);
            tied.host->types_by_name.emplace(type.name, &type);
        }
        const auto prototype = tied.view->units.front();
        tied.view->units.clear();
        for (std::uint64_t index = 0; index < 8; ++index) {
            auto unit = prototype;
            unit.id = 10 + index;
            unit.type = index < 4 ? 1 : 2;
            tied.view->units.push_back(unit);
        }
        ai::TeamDef fighter; fighter.types = {1}; fighter.min_count = 1; fighter.max_count = 4;
        ai::TeamDef bomber; bomber.types = {2}; bomber.min_count = 4; bomber.max_count = 4;
        ai::TaskForceDef force; force.teams = {fighter, bomber};
        ai::PlanDef plan; plan.ignore_target = true; plan.taskforces.push_back(std::move(force));
        ai::Engine engine(tied.host, {}, {plan});
        ai::PlayerAi player; player.player = 2;
        ai::PotentialPlan potential;
        expect(ai::EngineContractAccess::selection(engine, player, potential, 7)
                && std::count(potential.units.begin(), potential.units.end(), 2) == 4,
            "PL-20: tied variety candidates retain one proposal and satisfy the bomber minimum");
    }
    // PL-20: logical purchase types keep their authored tech in ai_setup, and
    // that metadata changes the existing selector's winner, not its proposal order.
    for (const auto later_level : {0U, 8U}) {
        World tech_world;
        eawr::units::UnitTables tech_tables;
        const auto low_id = skirmish::type_id("Tech_First");
        const auto high_id = skirmish::type_id("Tech_Later");
        for (const auto& [name, level] : std::array{
                std::pair{"Tech_First", 2U}, std::pair{"Tech_Later", later_level}}) {
            eawr::units::UnitType type;
            type.id = name;
            type.kind = eawr::units::UnitKind::squadron;
            type.unit_ai = true;
            type.tech_level = level;
            tech_tables.units.push_back(std::move(type));
        }
        tech_world.host->setup.content.types = skirmish::ai_setup({}, {}, tech_tables).content.types;
        tech_world.host->types.clear();
        tech_world.host->types_by_name.clear();
        for (const auto& type : tech_world.host->setup.content.types) {
            tech_world.host->types.emplace(type.type_id, &type);
            tech_world.host->types_by_name.emplace(type.name, &type);
        }
        const auto first = tech_world.view->units.front();
        tech_world.view->units.clear();
        auto unit = first;
        unit.type = low_id;
        tech_world.view->units.push_back(unit);
        unit.id = 11;
        unit.type = high_id;
        tech_world.view->units.push_back(unit);
        ai::TeamDef team;
        team.types = {low_id, high_id};
        team.min_count = 1;
        team.max_count = 1;
        ai::TaskForceDef force;
        force.teams.push_back(std::move(team));
        ai::PlanDef plan;
        plan.taskforces.push_back(std::move(force));
        ai::Engine engine(tech_world.host, {}, {plan});
        ai::PlayerAi player;
        player.player = 2;
        ai::PotentialPlan potential;
        expect(ai::EngineContractAccess::selection(engine, player, potential, 7)
            && potential.units == std::vector<eawr::sim::tactical::TypeId>{later_level > 2 ? high_id : low_id},
            "PL-20: authored logical-type tech reaches selection and outweighs earlier proposal order");
    }
    World world;
    world.host->setup.content.types.clear();
    world.host->setup.content.categories = {{"FIGHTER", 1}, {"CORVETTE", 2}};
    // Ids ascend against the table (the first listed type has the highest id).
    const std::vector<std::pair<eawr::sim::tactical::TypeId, const char*>> table{{90, "UC_FIRST"}, {70, "UC_SECOND"}, {50, "UC_OTHER"}, {30, "UC_THIRD"}};
    for (const auto& [id, name] : table) {
        foc::AiType type;
        type.type_id = id;
        type.name = name;
        type.category_bits = std::string_view(name) == "UC_OTHER" ? 2 : 1;
        world.host->setup.content.types.push_back(type);
    }
    world.host->types.clear();
    world.host->types_by_name.clear();
    for (const foc::AiType& entry : world.host->setup.content.types) {
        world.host->types.emplace(entry.type_id, &entry);
        world.host->types_by_name.emplace(entry.name, &entry);
    }
    auth::ValueList globals;
    globals.push_back(auth::Value::text("Hide"));
    std::vector<auth::Value> taskforce{auth::Value::text("MainForce"), auth::Value::text("Fighter = 1, 2")};
    std::vector<auth::Value> list{auth::Value{taskforce}};
    globals.push_back(auth::Value{list});
    for (int index = 0; index < 8; ++index) globals.push_back(auth::Value{});
    std::vector<std::string> notes;
    auto plan = ai::build_plan(*world.host, "category", "category.lua", globals, notes);
    expect(static_cast<bool>(plan), "PL-20: the category plan builds");
    if (!plan) return;
    expect(plan.value().taskforces.front().teams.front().types == std::vector<eawr::sim::tactical::TypeId>{90, 70, 30},
        "PL-20: a category team keeps the type-table order, not the id order");

    // ai_setup: the table order of the loaded tables decides content.types, whatever the ids are.
    const std::vector<std::string> names{"Uc_Alpha", "Uc_Bravo", "Uc_Charlie", "Uc_Delta", "Uc_Echo"};
    std::vector<std::string> by_id = names;
    std::sort(by_id.begin(), by_id.end(), [](const auto& a, const auto& b) { return skirmish::type_id(a) < skirmish::type_id(b); });
    eawr::units::UnitTables tables;
    std::uint64_t order = 100;
    for (auto name = by_id.rbegin(); name != by_id.rend(); ++name) { // table order = descending id
        eawr::units::UnitType unit;
        unit.id = *name;
        unit.table_order = order++;
        unit.build_cost_credits = 20;
        unit.tech_level = 4;
        unit.production.build_cost_multiplayer = eawr::sim::math::Fixed::from_integer(950).value();
        tables.units.push_back(std::move(unit));
    }
    std::reverse(tables.units.begin(), tables.units.end()); // roster order must not matter either
    const auto setup = skirmish::ai_setup(skirmish::SkirmishStart{}, skirmish::StartInputs{}, tables);
    std::vector<std::string> listed;
    for (const auto& type : setup.content.types) listed.push_back(type.name);
    std::vector<std::string> expected;
    for (auto name = by_id.rbegin(); name != by_id.rend(); ++name) {
        std::string upper = *name;
        for (char& character : upper) character = static_cast<char>(std::toupper(static_cast<unsigned char>(character)));
        expected.push_back(std::move(upper));
    }
    expect(listed == expected, "PL-20: ai_setup lists the types in table order, not type-id order");
    expect(std::all_of(setup.content.types.begin(), setup.content.types.end(), [](const auto& type) {
        return type.build_cost == 20 && type.tactical_cost == eawr::sim::math::Fixed::from_integer(950).value(); }),
        "#10144: ai_setup keeps Build_Cost_Credits for Lua and the tactical price for the AI");
    expect(std::all_of(setup.content.types.begin(), setup.content.types.end(), [](const auto& type) { return type.tech_level == 4; }),
        "GA-20: ai_setup keeps the authored Tech_Level that a battle script reads");
    {
        // PG-02: a destroyable weapon hardpoint carries its attachment point in the unit frame: scaled by Scale_Factor,
        // then (x, y, z) -> (-y, x, z) as the combat tables place it; a hardpoint that cannot be destroyed carries none.
        const auto q = [](int value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
        eawr::units::UnitTables hardpoint_tables;
        eawr::units::UnitType ship;
        ship.id = "Hardpoint_Ship";
        ship.scale_factor = q(2);
        for (const bool destroyable : {true, false}) {
            eawr::units::Hardpoint hardpoint;
            hardpoint.id = destroyable ? "HP_GUN" : "HP_FIXED_GUN";
            hardpoint.type = eawr::units::HardpointType::weapon_laser;
            hardpoint.targetable = true;
            hardpoint.destroyable = destroyable;
            hardpoint.weapon.emplace();
            hardpoint.attachment.position = eawr::sim::math::Vec3{q(10), q(20), q(5)};
            ship.hardpoints.push_back(std::move(hardpoint));
        }
        hardpoint_tables.units.push_back(std::move(ship));
        const auto placed = skirmish::ai_setup(skirmish::SkirmishStart{}, skirmish::StartInputs{}, hardpoint_tables);
        const auto& weapons = placed.content.types.front().weapons;
        expect(weapons.size() == 2 && weapons[0].offset == eawr::sim::math::Vec3{q(-40), q(20), q(10)} && !weapons[1].offset,
            "PG-02: ai_setup places a destroyable hardpoint's attachment point in the unit frame");
    }
    {
        // WTA-47 (#735): a lobby AI carries its slot's level into the AI setup; a human carries none.
        skirmish::SkirmishStart start;
        for (std::uint32_t id = 1; id <= 4; ++id) {
            skirmish::StartPlayer player;
            player.player.player_id = id;
            player.faction = "Empire";
            player.lobby = true;
            player.human = id == 1;
            player.difficulty = id == 2 ? sim::tactical::AiLevel::easy : id == 3 ? sim::tactical::AiLevel::hard
                : id == 1 ? sim::tactical::AiLevel::hard : sim::tactical::AiLevel::normal;
            start.players.push_back(std::move(player));
        }
        skirmish::StartInputs inputs;
        skirmish::StartFaction faction;
        faction.name = "Empire";
        faction.basic_ai = "BasicEmpire";
        inputs.factions.push_back(faction);
        const auto levelled = skirmish::ai_setup(start, inputs, tables);
        expect(levelled.players.size() == 4 && levelled.players[0].difficulty == sim::tactical::AiLevel::normal
                && levelled.players[1].difficulty == sim::tactical::AiLevel::easy
                && levelled.players[2].difficulty == sim::tactical::AiLevel::hard
                && levelled.players[3].difficulty == sim::tactical::AiLevel::normal,
            "WTA-47: ai_setup gives each lobby AI its slot's level, and a human stays Normal");
    }
    {
        // BHR-01: the setup lists the hint-bearing placements (HINT behaviour or a stored hint string) in record order.
        skirmish::StartInputs inputs;
        const auto placed = [](const std::uint32_t record, const char* type, const bool hint_behavior, const char* hint, const bool at) {
            eawr::battle::MapPlacement placement;
            placement.record = record;
            placement.type = type;
            placement.hint_behavior = hint_behavior;
            placement.hint = hint;
            if (at) placement.position = eawr::sim::math::Vec3{eawr::sim::math::Fixed::from_integer(5).value(), {}, {}};
            return placement;
        };
        inputs.placements = {placed(0, "Generic_Marker_Space", true, "Gate", true), placed(1, "Some_Prop", false, "", true),
            placed(2, "Generic_Marker_Space", true, "", true), placed(3, "Generic_Marker_Space", true, "NoPosition", false),
            placed(4, "Patrol_Marker", true, "Gate", true), placed(5, "Story_Zone", false, "Zone", true),
            placed(6, "Placed_Walker", false, "Guard", true), placed(7, "Left_Out_Frigate", false, "phase2", true)};
        for (const auto record : {0U, 2U, 3U, 4U, 5U}) inputs.placements[record].marker = true;
        skirmish::SkirmishStart start;
        eawr::battle::StartUnit walker;
        walker.state.entity_id = 77;
        walker.type = "Placed_Walker";
        walker.role = eawr::battle::UnitRole::map_object;
        walker.record = 6;
        start.units.push_back(walker);
        const auto hinted = skirmish::ai_setup(start, inputs, tables);
        expect(hinted.hint_objects_hosted && hinted.hint_objects.size() == 5
                && hinted.hint_objects[0].hint == "Gate" && hinted.hint_objects[1].hint.empty()
                && hinted.hint_objects[2].hint == "Gate" && hinted.hint_objects[2].type == skirmish::type_id("Patrol_Marker")
                && hinted.hint_objects[3].hint == "Zone" && hinted.hint_objects[3].type == skirmish::type_id("Story_Zone")
                && hinted.hint_objects[0].type == skirmish::type_id("Generic_Marker_Space"),
            "BHR-01: ai_setup lists the hint-bearing placements that stand somewhere, in map order, and marks map hints hosted");
        expect(hinted.hint_objects[0].entity == (foc::hint_object_namespace | 1U)
                && hinted.hint_objects[2].entity == (foc::hint_object_namespace | 3U)
                && hinted.hint_objects[0].position && hinted.hint_objects[0].position->x == eawr::sim::math::Fixed::from_integer(5).value(),
            "BHR-01: a marker's reference follows its list position, and it stands where the map puts it");
        expect(hinted.hint_objects[4].entity == 77 && hinted.hint_objects[4].hint == "Guard" && !hinted.hint_objects[4].position
                && hinted.hint_objects[4].type == skirmish::type_id("Placed_Walker"),
            "BHR-01: a placement that became a simulation object is that object (no row, no position)");
        expect(std::none_of(hinted.hint_objects.begin(), hinted.hint_objects.end(), [](const auto& object) { return object.hint == "phase2"; }),
            "BHR-09: a hinted placement the start left out is no hint object");
    }
    {
        // Find_Nearest_Space_Field: the setup maps every type whose footprint is an asteroid field, ion storm or nebula (obstacle or
        // unit) to its kinds; a plain type and a type with several flags are classified from the same footprint table.
        eawr::units::UnitTables field_tables;
        for (const auto& [id, nebula, asteroid, storm] : {std::tuple{"Neb", true, false, false}, std::tuple{"Ast", false, true, false},
                 std::tuple{"Storm", false, false, true}, std::tuple{"Plain", false, false, false}, std::tuple{"NebStorm", true, false, true}}) {
            eawr::units::ObstacleType obstacle;
            obstacle.id = id;
            obstacle.footprint.space_obstacle = true;
            obstacle.space_layer = "StaticObject";
            obstacle.footprint.hazard.nebula = nebula;
            obstacle.footprint.hazard.asteroid_field = asteroid;
            obstacle.footprint.hazard.ion_storm = storm;
            field_tables.obstacles.push_back(obstacle);
        }
        eawr::units::UnitType hazard_unit;
        hazard_unit.id = "Unit_Field";
        hazard_unit.footprint.hazard.asteroid_field = true;
        hazard_unit.movement.space_layer = "StaticObject";
        field_tables.units.push_back(hazard_unit);
        // A field-flagged type that is not in the static layer (a moving unit or a hardpoint of another layer) is no candidate.
        eawr::units::UnitType moving_unit;
        moving_unit.id = "Moving_Field";
        moving_unit.footprint.hazard.asteroid_field = true;
        moving_unit.movement.space_layer = "Fighter";
        field_tables.units.push_back(moving_unit);
        eawr::units::ObstacleType layerless;
        layerless.id = "Layerless_Field";
        layerless.footprint.hazard.nebula = true;
        field_tables.obstacles.push_back(layerless);
        const auto kinds = skirmish::ai_setup(skirmish::SkirmishStart{}, skirmish::StartInputs{}, field_tables).space_field_kinds;
        expect(kinds.size() == 5 && kinds.at(skirmish::type_id("Neb")) == foc::ai_space_field_nebula
                && kinds.at(skirmish::type_id("Ast")) == foc::ai_space_field_asteroid
                && kinds.at(skirmish::type_id("Storm")) == foc::ai_space_field_ion_storm
                && kinds.at(skirmish::type_id("NebStorm")) == (foc::ai_space_field_nebula | foc::ai_space_field_ion_storm)
                && kinds.at(skirmish::type_id("Unit_Field")) == foc::ai_space_field_asteroid && !kinds.contains(skirmish::type_id("Plain"))
                && !kinds.contains(skirmish::type_id("Moving_Field")) && !kinds.contains(skirmish::type_id("Layerless_Field")),
            "Find_Nearest_Space_Field: ai_setup classifies the field types from the unit tables' footprints");
    }
}

// GS-10, GS-10a: the space region targets cover the map's camera box, the map box less 400 on each side without one.
void region_targets_camera_box() {
    const auto box = [](std::int64_t left, std::int64_t top, std::int64_t right, std::int64_t bottom) {
        return foc::AiBounds{ai::real(left), ai::real(top), ai::real(right), ai::real(bottom)};
    };
    const auto same = [](const foc::AiBounds& a, const foc::AiBounds& b) {
        return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
    };
    {
        skirmish::StartInputs inputs;
        inputs.map_extents = std::pair<std::uint32_t, std::uint32_t>{0x461c4000U, 0x461c4000U}; // 10000 x 10000
        inputs.map_bounds.map_box = std::array<std::uint32_t, 4>{0xc59c4000U, 0xc59c4000U, 0x459c4000U, 0x459c4000U};
        inputs.map_bounds.camera_box = std::array<std::uint32_t, 4>{0xc58fc000U, 0xc58fc000U, 0x458fc000U, 0x458fc000U};
        const auto given = skirmish::ai_setup(skirmish::SkirmishStart{}, inputs, eawr::units::UnitTables{});
        expect(given.bounds && same(*given.bounds, box(-5000, 5000, 5000, -5000)), "PG-01: the AI map box stays the declared extents");
        expect(given.cell_bounds && same(*given.cell_bounds, box(-4600, 4600, 4600, -4600)), "GS-10a: the map's camera box covers the regions");
        inputs.map_bounds.camera_box.reset();
        inputs.map_bounds.map_box = std::array<std::uint32_t, 4>{0xc5bb8000U, 0xc5bb8000U, 0x45bb8000U, 0x45bb8000U}; // +-6000
        const auto fallback = skirmish::ai_setup(skirmish::SkirmishStart{}, inputs, eawr::units::UnitTables{});
        expect(fallback.cell_bounds && same(*fallback.cell_bounds, box(-5600, 5600, 5600, -5600)),
            "GS-10a: without a camera box the regions cover the bounds record's map box less 400");
        inputs.map_bounds = {};
        inputs.map_extents = std::pair<std::uint32_t, std::uint32_t>{0x464b2000U, 0x464b2000U}; // 13000 x 13000
        const auto declared = skirmish::ai_setup(skirmish::SkirmishStart{}, inputs, eawr::units::UnitTables{});
        expect(declared.cell_bounds && same(*declared.cell_bounds, box(-4600, 4600, 4600, -4600)),
            "GS-10a: without a bounds record the regions cover the cube of 5000 less 400, not the declared extents");
        inputs.map_extents.reset();
        expect(!skirmish::ai_setup(skirmish::SkirmishStart{}, inputs, eawr::units::UnitTables{}).cell_bounds,
            "GS-10a: no map box, no region box");
    }
    const auto host = ai::make_tactical_host();
    host->view = std::make_shared<ai::WorldView>();
    host->setup.bounds = box(-5000, 5000, 5000, -5000);
    ai::Engine engine(host, {}, {});
    auto& player = ai::EngineContractAccess::add_player(engine, 1);
    const auto region = [&](const std::string& name) -> std::optional<ai::Target> {
        for (const auto& target : host->ai_world->targets(engine, player)) if (target.name == name) return target;
        return std::nullopt;
    };
    const auto count = [&] { return host->ai_world->targets(engine, player).size(); };
    const auto plain = region("CELL_4_1");
    expect(count() == 25U && plain && plain->x == ai::real(4000) && plain->y == ai::real(-2000),
        "GS-10: without a region box the regions cover the map box");
    host->setup.cell_bounds = box(-4600, 4600, 4600, -4600);
    const auto yavin = region("CELL_4_0");
    expect(count() == 25U && yavin && yavin->x == ai::real(4400) && yavin->y == ai::real(-3600),
        "GS-10a: region (4,0) of a +-4600 camera box is centred at (4400,-3600), the retail Yavin move point");
    expect(yavin && yavin->region.x == ai::real(3400) && yavin->region.width == ai::real(1200)
        && yavin->region.y == ai::real(-4600) && yavin->region.height == ai::real(2000),
        "GS-10: the last column is clipped to the box's edge");
}


void required_category_unions() {
    World world;
    world.host->setup.content.categories = {{"FIGHTER", 1}, {"CORVETTE", 2}, {"BOMBER", 4},
        {"HIGH", std::uint64_t{1} << 63}, {"NONE", 0}};
    world.host->setup.content.types.front().category_bits = 1;
    const std::vector<auth::Value> main{auth::Value::text("MainForce"), auth::Value::text("Bomber | Corvette = 0, 2")};
    const std::vector<auth::Value> escort{auth::Value::text("EscortForce"), auth::Value::text("Fighter = 1, 2")};
    auth::ValueList globals{auth::Value::text("Hide"), auth::Value{std::vector<auth::Value>{auth::Value{main}, auth::Value{escort}}}};
    globals.resize(10);
    globals[2] = auth::Value{true};
    const std::vector<std::pair<std::string, std::uint64_t>> rows{
        {"Bomber | Corvette", 6}, {"Bomber,Corvette", 6}, {"Bomber Corvette", 6},
        {"Bomber\tCorvette\nBomber", 6}, {"High | Bomber", (std::uint64_t{1} << 63) | 4},
        {"None", 0}, {"", 0}, {" || , \t\n", 0},
    };
    for (const auto& [text, expected] : rows) {
        globals[9] = auth::Value{std::vector<auth::Value>{auth::Value::text(text)}};
        std::vector<std::string> notes;
        auto plan = ai::build_plan(*world.host, "hide", "hide.lua", globals, notes);
        expect(plan && plan.value().required_categories == std::vector<std::uint64_t>{expected} && notes.empty(),
            "PL-14: category union delimiters preserve full unsigned masks");
    }
    globals[9] = auth::Value{std::vector<auth::Value>{auth::Value::text("Fighter"),
        auth::Value::text("Bomber | Corvette"), auth::Value::text("Bomber | Unknown"),
        auth::Value::text("Bomber & Corvette"), auth::Value{true}}};
    std::vector<std::string> notes;
    auto plan = ai::build_plan(*world.host, "hide", "hide.lua", globals, notes);
    expect(plan && plan.value().required_categories == std::vector<std::uint64_t>{1, 6} && notes.size() == 2,
        "PL-14: separate rows stay separate; malformed unions are reported and omitted in full");
    // A mod row that carries a TaskForce-style count suffix after the union is not a category list: the
    // conversion reads "=", "1" and "30" as category names, so the whole row is reported and omitted while the
    // plan itself still loads (#8622).
    globals[9] = auth::Value{std::vector<auth::Value>{
        auth::Value::text("Corvette | Fighter | Bomber = 1, 30")}};
    std::vector<std::string> suffix_notes;
    const auto suffixed = ai::build_plan(*world.host, "destroyunit", "destroyunit.lua", globals, suffix_notes);
    expect(suffixed && suffixed.value().required_categories.empty() && suffix_notes.size() == 1
            && suffix_notes.front().find("unknown required category") != std::string::npos,
        "PL-14: a union row with a count suffix is reported and omitted in full, the plan still loads");
    if (!plan) return;
    ai::Engine engine(world.host, {}, {plan.value()});
    world.host->engine = &engine;
    ai::PlayerAi player;
    player.player = 2;
    ai::PotentialPlan potential;
    expect(!ai::EngineContractAccess::selection(engine, player, potential, 67),
        "PL-14/PL-25: hide admission rejects fighter-only escorts before an absent MainForce can be guarded");
    globals[9] = auth::Value{};
    notes.clear();
    auto unguarded = ai::build_plan(*world.host, "hide", "hide.lua", globals, notes);
    if (!unguarded) { expect(false, "PL-14: unrestricted control parses"); return; }
    ai::Engine control(world.host, {}, {unguarded.value()});
    ai::PotentialPlan without_requirement;
    expect(ai::EngineContractAccess::selection(control, player, without_requirement, 67),
        "PL-14: same fighter-only force is otherwise admissible, reproducing the dropped-union defect");
}


void scheduler_reads() {
    auth::ModuleManifest manifest;
    const bool added = static_cast<bool>(manifest.add("TEST.LUA",
        "function Worker() while true do coroutine.yield(true) end end\nfunction Once() end\n"));
    expect(added, "the test module is added");
    auth::SessionConfig config;
    config.seed = 1;
    config.tick_duration = auth::TickDuration{1, 30};
    auto scripts = auth::ScriptScheduler::create(std::move(config), std::move(manifest));
    expect(static_cast<bool>(scripts), "the scheduler starts");
    if (!scripts) return;
    std::vector<std::uint64_t> sequences;
    static_cast<void>(scripts.value().register_binding("Probe", [&sequences](auth::BindingContext& context, const auth::ValueList&) {
        sequences.push_back(context.command_sequence());
        context.issue_command("probe", {});
        sequences.push_back(context.command_sequence());
        return eawr::core::Result<auth::ValueList>::success(auth::ValueList{});
    }));
    expect(static_cast<bool>(scripts.value().create_instance(5, "TEST.LUA")), "the instance is created");
    auto submit = [&](auth::ScriptEvent::Kind kind, std::string name, std::uint64_t sequence) {
        auth::ScriptEvent event;
        event.key = auth::EventKey{scripts.value().completed_tick() + 1, auth::first_simulation_producer, 5, sequence};
        event.target = 5;
        event.kind = kind;
        event.name = std::move(name);
        return static_cast<bool>(scripts.value().submit_event(std::move(event)));
    };
    expect(submit(auth::ScriptEvent::Kind::start_thread, "Worker", 0) && submit(auth::ScriptEvent::Kind::start_thread, "Once", 1) &&
            submit(auth::ScriptEvent::Kind::call, "Probe", 2),
        "the events are accepted");
    const eawr::sim::InlineExecutor executor;
    auto report = scripts.value().service(executor);
    expect(static_cast<bool>(report), "the service runs");
    const auto slots = scripts.value().thread_slots(5);
    expect(slots && slots.value() == std::vector<bool>{true, false}, "PL-42: thread slots report which threads live");
    expect(sequences.size() == 2 && sequences[1] == sequences[0] + 1, "EX-20: the command sequence names the next command");
    auto read = scripts.value().read_global(5, "Worker");
    expect(read && !read.value().has_value(), "EX-40: a function global has no value form");
    expect(static_cast<bool>(scripts.value().remove_instance(5)), "PL-43: the instance is removed");
    expect(scripts.value().instances().empty(), "PL-43: no instance remains");
    expect(ai::block_id(5, 7) == ((std::uint64_t{5} << 32) | 7U), "EX-20: a block is named by instance and sequence");
}


void taskforce_team_order() {
    World world;
    ai::PlanDef definition;
    definition.name = "Ordered";
    definition.module = "ORDERED.LUA";
    ai::TaskForceDef force;
    force.name = "MainForce";
    force.teams.resize(2);
    definition.taskforces = {force};
    ai::Engine engine(world.host, {}, {definition});
    auth::ModuleManifest manifest;
    expect(manifest.add(definition.module,
        "function Base_Definitions() end\nfunction MainForce_Thread() coroutine.yield(true) end\n").has_value(),
        "PL-40: team ordering module loads");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
    expect(scripts.has_value(), "PL-40: team ordering scheduler starts");
    if (!scripts) return;
    auto& player = ai::EngineContractAccess::add_player(engine, 1);
    ai::Goal goal; goal.id = 1; goal.potential.emplace();
    goal.potential->units = {50, 99, 51, 52};
    goal.potential->freestore = {0, 0, 0, 10};
    goal.potential->sources = {2, 2, 1, 0};
    goal.potential->producers = {101, 202, 303, 404};
    goal.potential->pool_tokens = {0, 0, 55, 0};
    goal.potential->taskforce_of_unit = {0, 0, 0, 0};
    goal.potential->team_of_unit = {1, 0, 1, 1};
    std::uint64_t sequence = 0;
    expect(ai::EngineContractAccess::attach(engine, player, goal, scripts.value(), sequence).has_value(),
        "PL-40: out-of-order selected units attach through the plan path");
    const auto* attached = engine.plan(goal.plan);
    expect(attached != nullptr && attached->taskforces.size() == 1, "PL-40: ordered force attaches once");
    if (attached == nullptr || attached->taskforces.size() != 1) return;
    const auto* actual = engine.taskforce(attached->taskforces.front());
    expect(actual != nullptr && actual->types == std::vector<eawr::sim::tactical::TypeId>{99, 50, 51, 52},
        "PL-40: authored teams precede selection order, with stable order within a team");
    if (actual != nullptr) expect(actual->sources == std::vector<std::uint8_t>{2, 2, 1, 0}
        && actual->producers == std::vector<eawr::sim::EntityId>{202, 101, 303, 404}
        && actual->pool_tokens == std::vector<std::uint64_t>{0, 0, 55, 0},
        "PL-40: production and pool identity metadata stay paired with their selected types");
}


// SAE-04: a plan answers Are_All_Units_On_Free_Store with "no unit slot is still empty". A slot filled by an
// existing pool entry is empty until that entry is reinforced in, as a slot waiting for a purchase is.
void plan_requires_production_sources() {
    struct Case { std::vector<std::uint8_t> sources; bool requires_production; const char* name; };
    const std::vector<Case> cases = {
        {{0}, false, "a live free-store object"},
        {{0, 0}, false, "two live free-store objects"},
        {{1}, true, "a pool entry"},
        {{2}, true, "a purchase"},
        {{0, 1}, true, "an object and a pool entry"},
    };
    for (const auto& item : cases) {
        World world;
        ai::PlanDef definition;
        definition.name = "Sourced";
        definition.module = "SOURCED.LUA";
        ai::TaskForceDef force;
        force.name = "MainForce";
        force.teams.resize(1);
        definition.taskforces = {force};
        ai::Engine engine(world.host, {}, {definition});
        auth::ModuleManifest manifest;
        expect(manifest.add(definition.module,
            "function Base_Definitions() end\nfunction MainForce_Thread() coroutine.yield(true) end\n").has_value(),
            "SAE-04: source module loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        expect(scripts.has_value(), "SAE-04: source scheduler starts");
        if (!scripts) return;
        auto& player = ai::EngineContractAccess::add_player(engine, 1);
        ai::Goal goal; goal.id = 1; goal.potential.emplace();
        for (std::size_t index = 0; index < item.sources.size(); ++index) {
            const auto source = item.sources[index];
            goal.potential->units.push_back(50);
            goal.potential->freestore.push_back(source == 0 ? 10 + index : 0);
            goal.potential->sources.push_back(source);
            goal.potential->producers.push_back(source == 2 ? 101 : 0);
            goal.potential->pool_tokens.push_back(source == 1 ? index + 1 : 0);
            goal.potential->taskforce_of_unit.push_back(0);
            goal.potential->team_of_unit.push_back(0);
        }
        std::uint64_t sequence = 0;
        expect(ai::EngineContractAccess::attach(engine, player, goal, scripts.value(), sequence).has_value(),
            std::string("SAE-04: ") + item.name + " attaches");
        const auto* attached = engine.plan(goal.plan);
        expect(attached != nullptr && attached->requires_production == item.requires_production,
            std::string("SAE-04: a plan with ") + item.name + (item.requires_production
                ? " still requires production (units not yet on the free store)" : " requires no production"));
    }
}


void optional_taskforce_startup() {
    // An empty escort's authored exit must not end a selected main force's live plan.
    // Required forces still start when empty, so their authored failure is preserved.
    // Scenario 3 (L-61): a script error in the escort's thread lets the thread run on to its yield, then ends the plan.
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        for (const int scenario : {0, 1, 2, 3}) {
            for (const auto source : std::array<std::uint8_t, 3>{0, 1, 2}) {
                World world;
                ai::PlanDef definition;
                definition.name = "Startup";
                definition.module = "STARTUP.LUA";
                definition.taskforces = {ai::TaskForceDef{}, ai::TaskForceDef{}};
                definition.taskforces[0].name = "MainForce";
                definition.taskforces[1].name = "EscortForce";
                definition.taskforces[1].required = scenario == 2;
                ai::Engine engine(world.host, {}, {definition});
                auth::ModuleManifest manifest;
                const std::string script = "function Base_Definitions() end\n"
                    "function MainForce_Thread() while true do Probe('main') coroutine.yield(true) end end\n"
                    "function EscortForce_Thread() Probe('escort') "
                    + std::string(scenario == 0 ? "" : scenario == 3 ? "Find_Player() Probe('after') coroutine.yield(true) "
                        : "_ScriptExit() coroutine.yield(false) ")
                    + "while true do coroutine.yield(true) end end\n";
                expect(manifest.add(definition.module, script).has_value(), "PL-40: startup fixture module loads");
                auth::SessionConfig config;
                config.tick_duration = {1, 30};
                auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
                expect(scripts.has_value(), "PL-40: startup scheduler starts");
                if (!scripts) continue;
                expect(scripts.value().register_binding("Probe", [](auth::BindingContext& context, const auth::ValueList& args) {
                    context.issue_command("probe", args);
                    return eawr::core::Result<auth::ValueList>::success({});
                }).has_value(), "PL-40: startup observer registers");
                if (scenario == 3) {
                    std::vector<eawr::core::Diagnostic> errors;
                    foc::tactical_ai_detail::register_globals(scripts.value(), world.host, errors);
                    expect(errors.empty(), "L-61: the plan bindings register");
                }
                auto& player = ai::EngineContractAccess::add_player(engine, 1);
                ai::Goal goal;
                goal.id = 1;
                goal.potential.emplace();
                const std::size_t selected = scenario == 0 || scenario == 3 ? 2U : 1U;
                for (std::size_t index = 0; index < selected; ++index) {
                    goal.potential->units.push_back(1);
                    goal.potential->freestore.push_back(10 + index);
                    goal.potential->sources.push_back(source);
                    goal.potential->producers.push_back(0);
                    goal.potential->pool_tokens.push_back(source == 1 ? index + 1 : 0);
                    goal.potential->taskforce_of_unit.push_back(index);
                    goal.potential->team_of_unit.push_back(0);
                }
                std::uint64_t sequence = 0;
                expect(ai::EngineContractAccess::attach(engine, player, goal, scripts.value(), sequence).has_value(),
                    "PL-40: selected plan attaches through the production path");
                const auto& records = engine.records();
                expect(std::count_if(records.begin(), records.end(), [](const auto& row) {
                    return row.event == "empty_taskforce" && row.plan == "Startup" && row.detail == "EscortForce";
                }) == (scenario == 0 || scenario == 3 ? 0 : 1), "PL-40: an empty attached taskforce is reported once");
                for (const auto& event : ai::EngineContractAccess::attachment_events(engine)) {
                    expect(scripts.value().submit_event(event).has_value(), "PL-40: ordinary attachment event submits");
                }
                eawr::platform::ThreadWorkerAdapter executor(workers);
                std::vector<std::string> observed;
                std::vector<std::uint64_t> removed;
                for (int tick = 0; tick < 3; ++tick) {
                    auto report = scripts.value().service(executor);
                    expect(report.has_value(), "PL-40: selected plan's coroutine service succeeds");
                    if (!report) break;
                    for (const auto& command : report.value().commands) {
                        if (command.verb == "probe" && command.arguments.size() == 1) {
                            const auto* text = std::get_if<std::string>(&command.arguments.front().data);
                            if (text != nullptr) observed.push_back(*text);
                        }
                    }
                    removed.insert(removed.end(), report.value().removed_instances.begin(), report.value().removed_instances.end());
                    expect(engine.after_service(report.value()).has_value(), "PL-40: completion reaches the plan engine");
                }
                const auto* plan = engine.plan(goal.plan);
                const auto escort = scripts.value().read_global(ai::first_plan_instance, "EscortForce");
                if (scenario == 1) {
                    expect(observed == std::vector<std::string>{"main", "main", "main"} && removed.empty()
                        && plan != nullptr && !plan->exited && escort && escort.value() && std::holds_alternative<std::monostate>(escort.value()->data),
                        "PL-40: empty optional escort has no global or thread and the main plan keeps running");
                } else if (scenario == 3) {
                    expect(observed == std::vector<std::string>{"main", "escort", "after"}
                        && removed == std::vector<std::uint64_t>{ai::first_plan_instance} && plan != nullptr && plan->exited,
                        "L-61: the escort's thread runs on past its script error, then the plan's script ends and the plan finishes");
                } else if (scenario == 0) {
                    expect(observed == std::vector<std::string>{"main", "escort", "main", "main"} && removed.empty()
                        && plan != nullptr && !plan->exited,
                        "PL-40: selected escort starts in definition order and both forces keep their plan");
                } else {
                    expect(observed == std::vector<std::string>{"main", "escort"}
                        && removed == std::vector<std::uint64_t>{ai::first_plan_instance} && plan != nullptr && plan->exited,
                        "PL-40: empty required escort starts and its authored failure ends the plan");
                }
            }
        }
    }
}


void hazard_plan_events() {
    namespace tactical = eawr::sim::tactical;
    World world;
    ai::ViewUnit unit;
    unit.id = 7;
    unit.type = 1;
    unit.owner = 1;
    world.view->units.insert(world.view->units.begin(), unit);
    world.host->snapshot = std::make_shared<const tactical::TacticalSnapshot>(1,
        std::vector<tactical::SnapshotPlayer>{}, std::vector<tactical::TacticalInstance>{},
        std::vector<tactical::Event>{
            {0, tactical::EventKind::ability_cancelled, 1, static_cast<std::uint64_t>(tactical::AbilityKind::turbo), 7},
            {0, tactical::EventKind::ability_ready, 1, static_cast<std::uint64_t>(tactical::AbilityKind::turbo), 7},
            {0, tactical::EventKind::ability_ready, 1, static_cast<std::uint64_t>(tactical::AbilityKind::turbo), 99},
            {0, tactical::EventKind::ability_finished, 1, static_cast<std::uint64_t>(tactical::AbilityKind::turbo), 7},
            {0, tactical::EventKind::ability_finished, 1, static_cast<std::uint64_t>(tactical::AbilityKind::turbo), 99}});
    auth::ModuleManifest manifest;
    expect(manifest.add("HAZARDS.LUA", "function MainForce_Unit_Ability_Ready(tf, unit, ability) end\n"
        "function Default_Unit_Ability_Cancelled(tf, unit, ability) end\n"
        "function Default_Unit_Ability_Finished(tf, unit) end\n").has_value(), "WAB-34: handler fixture loads");
    auth::SessionConfig config;
    config.tick_duration = auth::TickDuration{1, 30};
    auto scripts = auth::ScriptScheduler::create(std::move(config), std::move(manifest));
    expect(scripts.has_value(), "WAB-34: handler scheduler starts");
    if (!scripts) return;
    expect(scripts.value().create_instance(1, "HAZARDS.LUA").has_value(), "WAB-34: plan instance loads");
    ai::Engine engine(world.host, {}, {ai::PlanDef{}});
    std::uint64_t sequence = 0;
    const auto events = ai::EngineContractAccess::hazard_events(engine, scripts.value(), sequence);
    expect(events.size() == 3, "WHZ-23/24: only the TaskForce member's signals reach its plan");
    if (events.size() != 3) return;
    expect(events[2].name == "Default_Unit_Ability_Finished" && events[2].arguments.size() == 2,
        "WAB-34: the finished handler receives TaskForce and unit only");
    expect(events[0].name == "Default_Unit_Ability_Cancelled" && events[1].name == "MainForce_Unit_Ability_Ready",
        "WAB-34: cancellation and ready use the ordinary fallback/direct plan handlers");
    expect(events[0].arguments.size() == 3 && events[1].arguments.size() == 3,
        "WAB-34: handlers receive TaskForce, unit and ability");
    if (events[1].arguments.size() == 3) {
        const auto* name = std::get_if<std::string>(&events[1].arguments[2].data);
        expect(name && *name == "Turbo", "WAB-34: the stock Turbo recovery comparison receives its expected spelling");
    }
}


// WAB-34: TaskForce.Activate_Ability reports each member whose switch fails as finished at once.
void refused_ability_plan_events() {
    namespace tactical = eawr::sim::tactical;
    World world;
    ai::ViewUnit unit;
    unit.type = 1;
    unit.owner = 1;
    tactical::AbilityStatus status;
    status.kind = tactical::AbilityKind::turbo;
    std::vector<ai::ViewUnit> units;
    for (const sim::EntityId id : {7U, 8U}) {
        unit.id = id;
        status.ready = id == 7;
        unit.abilities = {status};
        units.push_back(unit);
    }
    world.view->units.insert(world.view->units.begin(), units.begin(), units.end());
    ai::Engine engine(world.host, {}, {ai::PlanDef{}});
    world.host->engine = &engine;
    auth::ModuleManifest manifest;
    expect(manifest.add("REFUSED.LUA", "function Go(tf, name) tf.Activate_Ability(name, true) end\n"
        "function Default_Unit_Ability_Finished(tf, unit) end\n").has_value(), "WAB-34: switch fixture loads");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
    expect(scripts.has_value(), "WAB-34: switch scheduler starts");
    if (!scripts) return;
    std::vector<eawr::core::Diagnostic> errors;
    foc::detail::register_plan_bindings(scripts.value(), world.host, errors);
    expect(errors.empty() && scripts.value().create_instance(1, "REFUSED.LUA").has_value(), "WAB-34: switch bindings register");
    ai::EngineContractAccess::event_force(engine, scripts.value(), {7, 8});
    const eawr::platform::ThreadWorkerAdapter executor(1);
    const auto finished = [&](const std::string& ability) {
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, 1, 0};
        event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call;
        event.name = "Go";
        event.arguments = {auth::Value{auth::Handle{ai::handle_taskforce, 1}}, auth::Value::text(ability)};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "WAB-34: the switch queues");
        auto report = scripts.value().service(executor);
        expect(report.has_value() && report.value().diagnostics.empty(), "WAB-34: the switch runs");
        std::vector<std::uint64_t> members;
        if (!report) return members;
        const auto before = ai::EngineContractAccess::pending_events(engine).size();
        expect(engine.after_service(report.value()).has_value(), "WAB-34: the engine takes the switch");
        const auto queued = ai::EngineContractAccess::pending_events(engine);
        for (std::size_t index = before; index < queued.size(); ++index) {
            if (queued[index].name != "Default_Unit_Ability_Finished" || queued[index].arguments.size() != 2) continue;
            const auto* member = std::get_if<auth::Handle>(&queued[index].arguments[1].data);
            if (member != nullptr) members.push_back(member->id);
        }
        return members;
    };
    expect(finished("Turbo") == std::vector<std::uint64_t>{8}, "WAB-34: only the member that is still recharging fails");
    expect(finished("Defend") == std::vector<std::uint64_t>{7, 8}, "WAB-34: a member without the ability fails too");
}


class FindTargetFixture final : public ai::FindTargetQueries {
public:
    const ai::Engine* engine{};
    bool galactic_available{true};
    bool current_available{true};
    bool map_source{true};
    std::optional<ai::FindTargetPath> path;
    const ai::Engine* manager(ai::FindTargetManager mode) const override {
        return (mode == ai::FindTargetManager::galactic ? galactic_available : current_available) ? engine : nullptr;
    }
    const ai::Target* source_target(const ai::Engine& selected, sim::EntityId object) const override {
        // FT-05: fixture planet/direct-parent/fleet-parent lookup. Production
        // campaign containment and execution routes are supplied by S4.
        if (!map_source) return nullptr;
        if (object == 10 || object == 12 || object == 13) return selected.target(4);
        return selected.target_of_object(object);
    }
    std::optional<ai::FindTargetPath> execution_path(const ai::Engine&, tactical::PlayerId,
        const ai::Target&, const ai::Target& candidate) const override {
        if (candidate.id == 5 && path) { auto other = *path; other.distance = ai::real(1); return other; }
        return path;
    }
};


void find_target_reach_contract() {
    struct Case {
        std::string name, call;
        bool error{}, answer{true};
        std::optional<ai::FindTargetPath> path{};
        bool galactic{true}, current{true}, map_source{true}, enemy{}, competing{};
        int tolerance{1000};
        std::uint64_t picked_id{1};
        bool queries{true};
        bool created{}; // the source is a unit a script created, named by its creation reference
    };
    const auto route = [](ai::FindTargetService service, int threat = 0) {
        ai::FindTargetPath value; value.service = service; value.distance = ai::real(900000);
        value.threat = ai::real(threat); return value;
    };
    const auto query = [](std::string policy, std::string tail = ", 1, object", std::string flags = "Friendly_Unit") {
        return "FindTarget.Reachable_Target(player, 'Positive', '" + flags + "', '" + policy + "'" + tail + ")";
    };
    std::vector<Case> cases;
    cases.push_back({"FT-04 omitted probability/source", query("Any", "")});
    cases.push_back({"FT-04 explicit best", query("Any", ", 1")});
    cases.push_back({"FT-04 optional probability", query("Any", ", 0.5")});
    for (const auto* value : {"0", "-0.1", "1.1", "'bad'"})
        cases.push_back({"FT-04 invalid probability", query("Any", std::string(", ") + value), true});
    for (const auto* call : {
        "FindTarget.Reachable_Target(player, 'Positive', 'Friendly_Unit')",
        "FindTarget.Reachable_Target(player, 'Positive', 'Friendly_Unit', 'Any', 1, object, 0, 0)",
        "FindTarget.Reachable_Target(object, 'Positive', 'Friendly_Unit', 'Any')",
        "FindTarget.Reachable_Target(human, 'Positive', 'Friendly_Unit', 'Any')",
        "FindTarget.Reachable_Target(player, 'Unknown', 'Friendly_Unit', 'Any')",
        "FindTarget.Reachable_Target(player, 'Positive', 'Global', 'Any')",
        "FindTarget.Reachable_Target(player, 'Positive', 'Unknown', 'Any')",
        "FindTarget.Reachable_Target(player, 'Positive', '', 'Any')",
        "FindTarget.Reachable_Target(player, 'Positive', 'Friendly_Unit', 'Unknown')",
        "FindTarget.Reachable_Target(player, 'Positive', 'Friendly_Unit', 'Any|No_Threat')"})
        cases.push_back({"FT-04/13 invalid arguments", call, true});
    for (const auto* policy : {"Friendly_only", "Friendly_Only", "Friendly_Ignore_Threat", "Enemy_destination",
        "Enemy_undefended", "Enemy_Undefended", "Single_Hop_Disconnected", "Any", "No_Threat", "Low_Threat",
        "Medium_Threat", "High_Threat", "Any_Threat", "  aNy_ThReAt  "})
        cases.push_back({"FT-07/13 accepted policy", query(policy), false, true, route(ai::FindTargetService::galactic)});
    auto absent_galactic = Case{"FT-07 Any requires galactic manager", query("Any", ""), true};
    absent_galactic.galactic = false; cases.push_back(absent_galactic);
    absent_galactic.name = "FT-07 Any_Threat selects current manager"; absent_galactic.call = query("Any_Threat", "");
    absent_galactic.error = false; cases.push_back(absent_galactic);
    auto absent_current = Case{"FT-07 current manager absent", query("Any_Threat", ""), true};
    absent_current.current = false; cases.push_back(absent_current);
    for (const auto* source : {"object", "planet_parent", "fleet_parent", "origin"})
        cases.push_back({"FT-05/14 resolved source", query("Friendly_Only", std::string(", 1, ") + source), false, true,
            route(ai::FindTargetService::galactic)});
    cases.push_back({"FT-05 candidate remains equation target",
        "FindTarget.Reachable_Target(player, 'Candidate', 'Friendly_Unit', 'Any', 1, object)", false, true,
        route(ai::FindTargetService::galactic)});
    for (const auto* source : {"nil", "false", "42", "dead_object", "dead_target", "stale_target"})
        cases.push_back({"FT-05 invalid source", query("Any", std::string(", 1, ") + source), true});
    auto blocked = route(ai::FindTargetService::galactic, 1);
    cases.push_back({"FT-05 no source skips cost", query("Friendly_Only", ", 1"), false, true, blocked});
    auto unmapped = Case{"FT-05 live unmapped source skips cost", query("Friendly_Only"), false, true, blocked};
    unmapped.map_source = false; cases.push_back(unmapped);
    cases.push_back({"FT-06 omitted radius", query("Any"), false, true, route(ai::FindTargetService::galactic)});
    cases.push_back({"FT-06 zero radius", query("Any", ", 1, object, 0")});
    cases.push_back({"FT-06 boundary equality in 3D", query("Any", ", 1, object, 13")});
    cases.push_back({"FT-06 negative radius", query("Any", ", 1, object, -13")});
    cases.push_back({"FT-06 just outside radius", query("Any", ", 1, object, 12.999"), false, false});
    cases.push_back({"FT-06 numeric radius required", query("Any", ", 1, object, 'bad'"), true});
    unmapped.name = "FT-06 nonzero radius needs source"; unmapped.call = query("Any", ", 1, object, 1");
    unmapped.error = true; cases.push_back(unmapped);
    unmapped.name = "FT-06 missing source is not read without a matching candidate";
    unmapped.call = query("Any", ", 1, object, 1", "Enemy_Unit");
    unmapped.error = false; unmapped.answer = false; cases.push_back(unmapped);
    for (const auto* policy : {"Friendly_Only", "Enemy_destination", "Enemy_undefended", "No_Threat"}) {
        cases.push_back({"FT-08 strict threat rejects", query(policy), false, false, blocked});
        auto boundary = route(ai::FindTargetService::galactic);
        boundary.threat = ai::to_single(ai::real(1) / ai::real(10000));
        cases.push_back({"FT-08 strict equality passes", query(policy), false, true, boundary});
    }
    for (const auto* policy : {"Any", "Friendly_Ignore_Threat", "Any_Threat"})
        cases.push_back({"FT-08 permissive threat", query(policy), false, true, blocked});
    auto same = blocked; same.same_target = true;
    cases.push_back({"FT-08 same planet cost zero", query("Friendly_Only"), false, true, same});
    auto prefix = route(ai::FindTargetService::galactic, 100);
    cases.push_back({"FT-08 final hop omitted", query("Single_Hop_Disconnected"), false, true, prefix});
    prefix.prefix_threat = ai::real(1);
    cases.push_back({"FT-08 unsafe prefix rejected", query("Single_Hop_Disconnected"), false, false, prefix});
    auto enemy = Case{"FT-08 policy does not add owner filter", query("Friendly_Only", ", 1, object", "Enemy_Unit"),
        false, true, route(ai::FindTargetService::galactic)};
    enemy.enemy = true; cases.push_back(enemy);
    for (const auto* policy : {"Low_Threat", "Medium_Threat", "High_Threat"}) {
        cases.push_back({"FT-09 authored tolerance boundary", query(policy), false, true, route(ai::FindTargetService::land, 1000)});
        cases.push_back({"FT-09 above tolerance", query(policy), false, false, route(ai::FindTargetService::land, 1001)});
    }
    cases.push_back({"FT-09 land zero safety", query("No_Threat"), false, true, route(ai::FindTargetService::land)});
    cases.push_back({"FT-09 land threat rejected", query("No_Threat"), false, false, route(ai::FindTargetService::land, 1)});
    cases.push_back({"FT-09 galactic policy invalid in land", query("Any"), false, false, route(ai::FindTargetService::land)});
    auto invalid = route(ai::FindTargetService::land); invalid.source_valid = false;
    cases.push_back({"FT-09 source zone/mode required", query("Any_Threat"), false, false, invalid});
    for (const auto* policy : {"No_Threat", "Low_Threat", "Medium_Threat", "High_Threat", "Any_Threat"})
        cases.push_back({"FT-12 space bypass", query(policy)});
    auto empty = route(ai::FindTargetService::galactic); empty.empty = true;
    for (const auto* policy : {"Any", "Any_Threat", "Friendly_Ignore_Threat"})
        cases.push_back({"FT-15 permissive empty path", query(policy), false, true, empty});
    for (const auto* policy : {"Friendly_Only", "Enemy_destination", "Enemy_Undefended", "Single_Hop_Disconnected",
        "No_Threat", "Low_Threat", "Medium_Threat", "High_Threat"})
        cases.push_back({"FT-15 strict empty path", query(policy), false, false, empty});
    auto authored = Case{"FT-15 authored tolerance admits empty path", query("Low_Threat"), false, true, empty};
    authored.tolerance = 6553500; cases.push_back(authored);
    auto sentinel = route(ai::FindTargetService::galactic);
    sentinel.distance = ai::to_single(ai::real(1000000000000000000LL));
    cases.push_back({"FT-05 unreachable cost sentinel", query("Any"), false, false, sentinel});
    auto scored = Case{"FT-08 execution distance does not change score", query("Any"), false, true, route(ai::FindTargetService::galactic)};
    scored.competing = true; cases.push_back(scored);
    for (auto& test : cases) if (test.path && test.path->service == ai::FindTargetService::land) {
        const auto flag = test.call.find("Friendly_Unit");
        if (flag != std::string::npos) test.call.replace(flag, 13, "Tactical_Location");
        test.picked_id = 2;
    }
    auto space_default = Case{"FT-12 default space manager has no cost service", query("Any_Threat")};
    space_default.queries = false; cases.push_back(space_default);
    space_default.name = "FT-07 absent default galactic manager"; space_default.call = query("Any");
    space_default.error = true; cases.push_back(space_default);
    auto created = Case{"FT-05 created unit is its own source", query("Any_Threat", ", 1, object, 13")};
    created.queries = false; created.created = true; cases.push_back(created);
    created.name = "FT-06 created unit's radius"; created.call = query("Any_Threat", ", 1, object, 12.999");
    created.answer = false; cases.push_back(created);
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const auto& test : cases) {
        World world;
        world.view->units.front().health = ai::real(0);
        auto destination = world.view->units.front(); destination.id = 11; destination.health = ai::real(1);
        destination.position = {sim::math::Fixed::from_integer(3).value(), sim::math::Fixed::from_integer(4).value(),
            sim::math::Fixed::from_integer(12).value()};
        if (test.enemy) { destination.owner = 1; destination.team = 1; }
        world.view->units.push_back(destination);
        for (const auto id : {12U, 13U}) { auto parent = world.view->units.front(); parent.id = id; world.view->units.push_back(parent); }
        if (test.competing) { auto other = destination; other.id = 14; world.view->units.push_back(other); }
        const std::uint64_t source_handle = test.created ? tactical::script_creation_namespace | 7U : 10U;
        if (test.created) {
            world.view->script_references = {{source_handle, 10}};
            world.view->physical_references = {{10, source_handle}};
        }
        std::map<std::string, std::string, std::less<>> xml;
        for (const auto& file : ai::ai_xml_files()) xml.emplace(file, "<Root></Root>");
        const auto value = std::to_string(test.tolerance);
        xml["data/xml/gameconstants.xml"] = "<Root><Low_Threat_Reachability_Tolerance>" + value
            + "</Low_Threat_Reachability_Tolerance><Medium_Threat_Reachability_Tolerance>" + value
            + "</Medium_Threat_Reachability_Tolerance><High_Threat_Reachability_Tolerance>" + value
            + "</High_Threat_Reachability_Tolerance></Root>";
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
        auto loaded = ai::load_ai_data(xml, converters);
        expect(loaded.has_value(), test.name + ": data loads"); if (!loaded) return;
        auto equations = ai::EquationSet::parse({{"test.xml", "<Root><Positive>1</Positive><Candidate>Variable_Target.Health > 0.5</Candidate></Root>"}}, converters);
        if (!equations) { expect(false, test.name + ": equations load"); return; }
        loaded.value().equations = std::move(equations).value();
        ai::Engine engine(world.host, std::move(loaded).value(), {}); world.host->engine = &engine;
        ai::EngineContractAccess::find_target_fixture(engine);
        ai::EngineContractAccess::target_fixture(engine, 4, 10);
        if (test.competing) ai::EngineContractAccess::add_find_target(engine, 5, 14);
        auto provider = std::make_shared<FindTargetFixture>(); provider->engine = &engine;
        provider->path = test.path; provider->galactic_available = test.galactic;
        provider->current_available = test.current; provider->map_source = test.map_source;
        if (test.queries) world.host->find_target_queries = provider;
        auth::ModuleManifest modules;
        expect(modules.add("REACH.LUA", "function Check(player, human, object, planet_parent, fleet_parent, origin, dead_object, dead_target, stale_target)\n result = "
            + test.call + "\nend\n").has_value(), test.name + ": module loads");
        auto scripts = auth::ScriptScheduler::create({}, std::move(modules));
        if (!scripts) { expect(false, test.name + ": scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::detail::register_plan_bindings(scripts.value(), world.host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "REACH.LUA").has_value(), test.name + ": bindings register");
        auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, 1, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
        event.arguments = {auth::Value{auth::Handle{foc::handle_player, 2}}, auth::Value{auth::Handle{foc::handle_player, 1}},
            auth::Value{auth::Handle{foc::handle_game_object, source_handle}}, auth::Value{auth::Handle{foc::handle_game_object, 12}},
            auth::Value{auth::Handle{foc::handle_game_object, 13}}, auth::Value{auth::Handle{ai::handle_ai_target, 4}},
            auth::Value{auth::Handle{foc::handle_game_object, 999}}, auth::Value{auth::Handle{ai::handle_ai_target, 999}},
            auth::Value{auth::Handle{ai::handle_ai_target, 3}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), test.name + ": event queues");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.empty() != test.error, test.name + ": error contract");
        if (report && !test.error && !report.value().diagnostics.empty())
            for (const auto& diagnostic : report.value().diagnostics) std::cerr << test.name << ": " << diagnostic.message << '\n';
        if (!test.error) {
            const auto result = scripts.value().read_global(1, "result");
            const auto* picked = result && result.value() ? std::get_if<auth::Handle>(&result.value()->data) : nullptr;
            expect(test.answer ? picked && picked->kind == ai::handle_ai_target && picked->id == test.picked_id
                : result && result.value() && std::holds_alternative<std::monostate>(result.value()->data), test.name + ": answer contract");
        }
    }
}


void distance_includes_height() {
    World world;
    const auto fixed = [](int value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    auto& ship = world.view->units.front();
    ship.position.z = fixed(-80);
    auto upper = ship;
    upper.id = 11;
    upper.position.z = fixed(20);
    auto outer = ship;
    outer.id = 12;
    outer.position.x = fixed(408);
    world.view->units.push_back(upper);
    world.view->units.push_back(outer);
    ai::Engine engine(world.host, {}, {});
    world.host->engine = &engine;
    ai::EngineContractAccess::order_fixture(engine, {10, 11}); // Mean z = -30, target 1 wraps the upper ship.

    auth::ModuleManifest modules;
    expect(modules.add("DISTANCE.LUA", R"LUA(
function Check(ship, upper, outer, force, target)
    local point = {0, 0, 0}
    vertical = ship.Get_Distance(point)
    diagonal = outer.Get_Distance(point)
    between = ship.Get_Distance(upper)
    position = ship.Get_Distance(upper.Get_Position())
    from_force = force.Get_Distance(point)
    to_force = ship.Get_Distance(force)
    from_target = target.Get_Distance(ship)
    to_target = ship.Get_Distance(target)
end
)LUA").has_value(), "EX-51: distance module loads");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
    if (!scripts) { expect(false, "EX-51: distance scheduler starts"); return; }
    std::vector<eawr::core::Diagnostic> errors;
    foc::detail::register_plan_bindings(scripts.value(), world.host, errors);
    foc::tactical_ai_detail::register_methods(scripts.value(), world.host, errors);
    expect(errors.empty() && scripts.value().create_instance(1, "DISTANCE.LUA").has_value(), "EX-51: distance bindings register");
    auth::ScriptEvent event;
    event.key = {1, auth::first_simulation_producer, 1, 0};
    event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
    event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 10}}, auth::Value{auth::Handle{foc::handle_game_object, 11}},
        auth::Value{auth::Handle{foc::handle_game_object, 12}}, auth::Value{auth::Handle{ai::handle_taskforce, 1}},
        auth::Value{auth::Handle{ai::handle_ai_target, 1}}};
    expect(scripts.value().submit_event(std::move(event)).has_value(), "EX-51: distance call queues");
    const eawr::platform::ThreadWorkerAdapter executor(1);
    const auto report = scripts.value().service(executor);
    expect(report && report.value().diagnostics.empty(), "EX-51: distance call has no Lua errors");
    const auto check = [&](const char* name, Real expected, Real tolerance = {}) {
        const auto value = scripts.value().read_global(1, name);
        const auto* got = value && value.value() ? std::get_if<Real>(&value.value()->data) : nullptr;
        expect(got && *got >= expected - tolerance && *got <= expected + tolerance,
            std::string("EX-51: ") + name + " distance was " + (got ? std::to_string(std::bit_cast<double>(got->repr)) : "nil"));
    };
    check("vertical", 80);
    // sqrt(408^2 + 80^2) is about 415.769, reported as 416 to the nearest unit.
    check("diagonal", Real(415769) / 1000, Real(1) / 1000);
    check("between", 100);
    check("position", 100);
    check("from_force", 30);
    check("to_force", 50);
    check("from_target", 100);
    check("to_target", 100);
}

// FT-01/02/03, GA-01: query the real Lua bindings, then pass the reachable
// answer straight to the stock callers' consumer APIs without converting it.
void reachable_target_contract() {
    distance_includes_height();
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        World world;
        auto destination = world.view->units.front();
        destination.id = 11;
        destination.position.x = eawr::sim::math::Fixed::from_integer(25).value();
        world.view->units.push_back(destination);
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> {
            return std::nullopt;
        };
        auto equations = ai::EquationSet::parse({{"query.xml", "<Root><Positive>1</Positive><Zero>0</Zero>"
            "<Unavailable>Variable_Target.Unavailable_Query</Unavailable></Root>"}}, converters);
        expect(equations.has_value(), "FT-02: query equations parse");
        if (!equations) return;
        ai::AiData data;
        data.equations = std::move(equations).value();
        ai::Engine engine(world.host, std::move(data), {});
        world.host->engine = &engine;
        auto query_provider = std::make_shared<FindTargetFixture>();
        query_provider->engine = &engine;
        world.host->find_target_queries = query_provider;
        ai::EngineContractAccess::find_target_fixture(engine);
        auth::ModuleManifest modules;
        expect(modules.add("QUERY.LUA",
            "function PassTarget(value) return value end\n"
            "function Check(player, tf, object)\n"
            " target = FindTarget.Reachable_Target(player, 'Positive', 'Friendly_Unit', 'Any', 1)\n"
            " valid = target.Is_Valid()\n"
            " converted = target.Get_Game_Object()\n"
            " returned = PassTarget(target)\n"
            " object_move = object.Move_To(returned)\n"
            " force_move = tf.Move_To(returned)\n"
            " produced = tf.Produce_Force(returned)\n"
            " fired = object.Fire_Special_Weapon(returned, player)\n"
            " force_fired = tf.Fire_Special_Weapon('SHIP', returned)\n"
            " plain = FindTarget(tf, 'Positive', 'Friendly_Unit', 1)\n"
            " region = FindTarget.Reachable_Target(player, 'Positive', 'Tactical_Location', 'Any', 1)\n"
            " region_valid = region.Is_Valid()\n"
            " region_object = region.Get_Game_Object()\n"
            " plain_region = FindTarget(tf, 'Positive', 'Tactical_Location', 1)\n"
            " distance_object = object.Get_Distance(converted)\n"
            " distance_wrapped = object.Get_Distance(returned)\n"
            " distance_region = converted.Get_Distance(region)\n"
            " distance_force = converted.Get_Distance(tf)\n"
            " distance_position = object.Get_Distance(converted.Get_Position())\n"
            " empty = FindTarget.Reachable_Target(player, 'Positive', 'Enemy_Unit', 'Any', 1)\n"
            " zero = FindTarget.Reachable_Target(player, 'Zero', 'Friendly_Unit', 'Any', 1)\n"
            " unavailable = FindTarget.Reachable_Target(player, 'Unavailable', 'Friendly_Unit', 'Any', 1)\n"
            " continued = true\n"
            "end\n").has_value(), "FT-02: query module loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
        if (!scripts) { expect(false, "FT-02: query scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::detail::register_plan_bindings(scripts.value(), world.host, errors);
        foc::tactical_ai_detail::register_methods(scripts.value(), world.host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "QUERY.LUA").has_value(), "FT-02: query bindings register");
        auth::ScriptEvent event;
        event.key = {1, auth::first_simulation_producer, 1, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
        event.arguments = {auth::Value{auth::Handle{foc::handle_player, 2}},
            auth::Value{auth::Handle{ai::handle_taskforce, 1}}, auth::Value{auth::Handle{foc::handle_game_object, 10}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "FT-02: query queues");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.size() == 1
            && report.value().diagnostics.front().code == auth::codes::unsupported_api
            && report.value().diagnostics.front().message.find("skipped 1 candidates") != std::string::npos,
            "FT-02/PE-28: an unavailable selected perception emits one counted diagnostic without aborting consumers");
        const auto check_handle = [&](const char* name, std::uint32_t kind, std::uint64_t id) {
            const auto value = scripts.value().read_global(1, name);
            const auto* handle = value && value.value() ? std::get_if<auth::Handle>(&value.value()->data) : nullptr;
            expect(handle && handle->kind == kind && handle->id == id, std::string("FT-01/02: ") + name);
        };
        check_handle("target", ai::handle_ai_target, 1);
        check_handle("returned", ai::handle_ai_target, 1);
        check_handle("converted", foc::handle_game_object, 11);
        check_handle("plain", foc::handle_game_object, 11);
        check_handle("region", ai::handle_ai_target, 2);
        check_handle("plain_region", ai::handle_ai_target, 2);
        for (const char* name : {"distance_object", "distance_wrapped", "distance_region", "distance_force", "distance_position"}) {
            const auto value = scripts.value().read_global(1, name);
            expect(value && value.value() && std::get_if<Real>(&value.value()->data)
                && std::get<Real>(value.value()->data) == ai::real(25),
                "EX-51: unit distance extracts live objects, wrapped objects, region centres, TaskForces and positions");
        }
        for (const char* name : {"valid", "region_valid"}) {
            const auto value = scripts.value().read_global(1, name);
            expect(value && value.value() && std::get_if<bool>(&value.value()->data)
                && std::get<bool>(value.value()->data), "FT-02: reachable targets support validity tests");
        }
        for (const char* name : {"empty", "zero", "region_object", "unavailable"}) {
            const auto value = scripts.value().read_global(1, name);
            expect(value && value.value() && std::holds_alternative<std::monostate>(value.value()->data),
                "FT-02/03: empty, zero-score and region conversion answer nil");
        }
        const auto continued = scripts.value().read_global(1, "continued");
        expect(continued && continued.value() && std::get<bool>(continued.value()->data), "PE-28: unavailable query leaves the caller running");
        std::vector<std::uint64_t> move_new_orders;
        const auto staged = report ? without_new_orders(report.value().commands, &move_new_orders) : std::vector<auth::ScriptCommand>{};
        const auto* moved = staged.empty() || staged[0].arguments.size() < 2 ? nullptr
            : std::get_if<auth::Handle>(&staged[0].arguments[1].data);
        expect(staged.size() == 3 && moved != nullptr && move_new_orders == std::vector<std::uint64_t>{moved->id},
            "FT-02: object move, force move and force production stage (EX-31: the object move with new orders)");
        if (staged.size() == 3) {
            const auto& move = staged[0];
            expect(move.verb == foc::verb_move && move.arguments.size() == 5
                && std::get<Real>(move.arguments[2].data) == ai::real(25), "FT-02: object move resolves wrapped position");
            const auto& force = staged[1].arguments;
            expect(force.size() == 4 && std::get<std::string>(force[0].data) == "move"
                && std::get<Real>(std::get<std::vector<auth::Value>>(force[3].data)[0].data) == ai::real(25),
                "FT-02: force move resolves wrapped position");
            const auto& produce = staged[2].arguments;
            expect(produce.size() == 2 && std::get<std::string>(produce[0].data) == "produce",
                "FT-02: force production accepts the unconverted staging target");
        }
    }
}


// RS-01, L-61: argument and lookup errors the original logs and answers nil from. The binding reports the original's
// text, answers nil and the Lua function runs on to its end (the RaW BurnUnits sequence: FindTarget with an undefined
// name, Find_Nearest with "SpaceStructure | Capital", then the plain Find_Nearest that gives the plan its target); the
// script then ends with the service.
void retail_soft_error_contract() {
    const auto count_warning = [](const auth::ServiceReport& report, const std::string& text) {
        return std::count_if(report.diagnostics.begin(), report.diagnostics.end(), [&](const auto& diagnostic) {
            return diagnostic.code == auth::codes::invalid_request && diagnostic.message == text;
        });
    };
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) for (const bool lists_factions : {false, true}) {
        World world;
        if (lists_factions) world.host->setup.faction_names = {"EMPIRE", "HUTTS", "REBEL"};
        auto destination = world.view->units.front();
        destination.id = 11;
        destination.position.x = eawr::sim::math::Fixed::from_integer(25).value();
        world.view->units.push_back(destination);
        auto enemy = world.view->units.front();
        enemy.id = 12; enemy.owner = 1;
        enemy.position.x = eawr::sim::math::Fixed::from_integer(40).value();
        world.view->units.push_back(enemy);
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> {
            return std::nullopt;
        };
        auto equations = ai::EquationSet::parse({{"query.xml", "<Root><Positive>1</Positive></Root>"}}, converters);
        expect(equations.has_value(), "RS-01: equations parse");
        if (!equations) return;
        ai::AiData data;
        data.equations = std::move(equations).value();
        ai::Engine engine(world.host, std::move(data), {});
        world.host->engine = &engine;
        auto query_provider = std::make_shared<FindTargetFixture>();
        query_provider->engine = &engine;
        world.host->find_target_queries = query_provider;
        ai::EngineContractAccess::find_target_fixture(engine);
        auth::ModuleManifest modules;
        expect(modules.add("SOFT.LUA",
            "function Check(player, tf, object, requester)\n"
            " first = FindTarget(tf, 'Prevent_Retreat_On_Priority_Target', 'Enemy_Unit | Enemy_Structure', 1.0)\n"
            " second = Find_Nearest(object, 'SpaceStructure | Capital', player, false)\n"
            " third = Find_Nearest(object, requester, false)\n"
            " bogus = Find_Nearest(object, 'Zzz_Bogus | Capital', player, false)\n"
            " accepted = Find_Nearest(object, 'Corvette | Fighter', requester, false)\n"
            " wrong_kind = Find_Nearest(5, 'Corvette', player, false)\n"
            " no_first = Find_Nearest(missing_value, player, false)\n"
            " no_force = FindTarget(missing_value, 'Positive', 'Friendly_Unit', 1)\n"
            " wrong_force = FindTarget(7, 'Positive', 'Friendly_Unit', 1)\n"
            " known = FindTarget(tf, 'Positive', 'Friendly_Unit', 1)\n"
            " no_name = Find_Player()\n"
            " wrong_name = Find_Player(5)\n"
            " unknown_faction = Find_Player('Zzz_Faction')\n"
            " absent_faction = Find_Player('hutts')\n"
            " bad_filter = Find_All_Objects_Of_Type('Zzz_Filter')\n"
            " no_filter = Find_All_Objects_Of_Type()\n"
            " Probe(first == nil and second == nil and bogus == nil and wrong_kind == nil and no_first == nil and no_force == nil\n"
            "  and wrong_force == nil and no_name == nil and wrong_name == nil and unknown_faction == nil\n"
            "  and absent_faction == nil and bad_filter == nil\n"
            "  and no_filter == nil, third, known ~= nil, accepted)\n"
            "end\n").has_value(), "RS-01: module loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
        if (!scripts) { expect(false, "RS-01: scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        // register_globals installs the plan bindings (FindTarget, Find_Player, ...) as well.
        foc::tactical_ai_detail::register_globals(scripts.value(), world.host, errors);
        expect(scripts.value().register_binding("Probe", [](auth::BindingContext& context, const auth::ValueList& args) {
            context.issue_command("probe", args);
            return eawr::core::Result<auth::ValueList>::success({});
        }).has_value(), "RS-01: observer registers");
        expect(errors.empty() && scripts.value().create_instance(1, "SOFT.LUA").has_value(), "RS-01: bindings register");
        auth::ScriptEvent event;
        event.key = {1, auth::first_simulation_producer, 1, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
        event.arguments = {auth::Value{auth::Handle{foc::handle_player, 2}},
            auth::Value{auth::Handle{ai::handle_taskforce, 1}}, auth::Value{auth::Handle{foc::handle_game_object, 10}}, auth::Value{auth::Handle{foc::handle_player, 1}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "RS-01: call queues");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto report = scripts.value().service(executor);
        expect(static_cast<bool>(report), "RS-01: the service completes");
        if (!report) return;
        const auto& answered = report.value();
        expect(count_warning(answered, "FindTarget -- unrecognized perception function Prevent_Retreat_On_Priority_Target.") == 1,
            "RS-01: FindTarget with an undefined perception name logs the original's text");
        expect(count_warning(answered, "Find_Nearest - unknown game object type, properties mask or catefory SpaceStructure | Capital.") == 1,
            "RS-01: Find_Nearest with SpaceStructure logs the original's text");
        expect(count_warning(answered, "Find_Nearest - unknown game object type, properties mask or catefory Zzz_Bogus | Capital.") == 1,
            "RS-01: Find_Nearest with a made-up mask logs the same text");
        expect(count_warning(answered, "Find_Nearest - invalid type for parameter 1; expected game object, ai target or taskforce.") == 2,
            "RS-01: Find_Nearest with a first argument of no object kind logs the original's text (number, nil)");
        expect(count_warning(answered, "FindTarget -- Parameter 1 is not a valid taskforce.") == 2,
            "RS-01: FindTarget with no task force logs the original's text (nil, number)");
        expect(count_warning(answered, "Find_Player -- invalid number of parameters.  Expected 1, got 0.") == 1,
            "RS-01: Find_Player without an argument logs the original's text");
        expect(count_warning(answered, "Find_Player -- invalid type for parameter 1.  Expected string.") == 1,
            "RS-01: Find_Player with a number logs the original's text");
        expect(count_warning(answered, "FindAllObjectsOfType -- unknown filter parameter 1.") == 1,
            "RS-01: Find_All_Objects_Of_Type with an unknown filter logs the original's text");
        expect(count_warning(answered, "FindAllObjectsOfType -- Expected a filter parameter.") == 1,
            "RS-01: Find_All_Objects_Of_Type without a filter logs the original's text");
        expect(count_warning(answered, "Find_Player -- unknown faction Zzz_Faction.") == (lists_factions ? 1 : 0),
            "WST-92: Find_Player reports a faction the content does not define, when the host lists the defined ones");
        expect(answered.diagnostics.size() == (lists_factions ? 12U : 11U),
            "RS-01: the accepted mask, the valid FindTarget and a defined faction without a player log nothing else");
        expect(answered.removed_instances == std::vector<std::uint64_t>{1}, "L-61: the script ends with the service of its errors");
        const auto probe = std::find_if(answered.commands.begin(), answered.commands.end(), [](const auto& command) {
            return command.verb == "probe";
        });
        expect(probe != answered.commands.end() && probe->arguments.size() == 4, "RS-01: the Lua function runs on past every failed call");
        if (probe == answered.commands.end() || probe->arguments.size() != 4) return;
        const auto* all_nil = std::get_if<bool>(&probe->arguments[0].data);
        expect(all_nil != nullptr && *all_nil, "RS-01: every failing call answers nil");
        const auto* fallback = std::get_if<auth::Handle>(&probe->arguments[1].data);
        expect(fallback != nullptr && fallback->id == 11,
            "RS-01: the plain Find_Nearest after the failed ones still answers the target (BurnUnits third fallback)");
        const auto* known = std::get_if<bool>(&probe->arguments[2].data);
        expect(known != nullptr && *known, "RS-01: a defined perception still answers");
        const auto* kept = std::get_if<auth::Handle>(&probe->arguments[3].data);
        expect(kept != nullptr && kept->id == 11, "RS-01: a stock category mask is accepted");
    }
}


// FH-41, L-61: an object's Move_To, Attack_Move or Guard_Target without a usable destination is the original's script
// error: the call reports its text, answers nil and gives no order; the function runs on (a later order still goes out),
// and the script ends with the service. The stock kite's Move_To(Project_By_Unit_Range(...)) that answered nil is the first.
void unit_order_no_destination_contract() {
    for (const std::size_t workers : {1U, 4U}) {
        World world;
        auth::ModuleManifest modules;
        expect(modules.add("ORDER.LUA",
            "function Check(object, gone)\n"
            " kite = object.Move_To(nil)\n"
            " none = object.Move_To()\n"
            " dead = object.Move_To(gone)\n"
            " attack = object.Attack_Move(7)\n"
            " guard = object.Guard_Target(nil)\n"
            " object.Move_To({5, 0, 0})\n"
            " Probe(kite == nil and none == nil and dead == nil and attack == nil and guard == nil)\n"
            "end\n").has_value(), "FH-41: module loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
        if (!scripts) { expect(false, "FH-41: scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::detail::register_plan_bindings(scripts.value(), world.host, errors);
        foc::tactical_ai_detail::register_methods(scripts.value(), world.host, errors);
        expect(scripts.value().register_binding("Probe", [](auth::BindingContext& context, const auth::ValueList& args) {
            context.issue_command("probe", args);
            return eawr::core::Result<auth::ValueList>::success({});
        }).has_value(), "FH-41: observer registers");
        expect(errors.empty() && scripts.value().create_instance(1, "ORDER.LUA").has_value(), "FH-41: bindings register");
        auth::ScriptEvent event;
        event.key = {1, auth::first_simulation_producer, 1, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
        event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 10}}, auth::Value{auth::Handle{foc::handle_game_object, 99}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "FH-41: call queues");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto report = scripts.value().service(executor);
        expect(static_cast<bool>(report), "FH-41: the service completes");
        if (!report) return;
        const auto& answered = report.value();
        std::vector<std::string> texts;
        for (const auto& diagnostic : answered.diagnostics)
            if (diagnostic.code == auth::codes::invalid_request) texts.push_back(diagnostic.message);
        expect(texts == std::vector<std::string>{
                "Move_To -- Parameter 1 is not a valid destination for unit SHIP",
                "Move_To -- invalid number of parameters.  Expected 1 or 2, got 0.",
                "Move_To -- Target is already dead.",
                "Attack_Move -- Parameter 1 is not a valid destination for unit SHIP",
                "Guard_Target -- Parameter 1 is not a valid destination for unit SHIP"}
            && answered.diagnostics.size() == texts.size(),
            "FH-41: nil, no argument, a dead object and another kind each report the original's script error and nothing else");
        expect(answered.removed_instances == std::vector<std::uint64_t>{1}, "L-61: the script ends with the service of its errors");
        const auto staged = without_new_orders(answered.commands);
        const auto moves = std::count_if(staged.begin(), staged.end(), [](const auto& command) { return command.verb == foc::verb_move; });
        const auto others = std::count_if(staged.begin(), staged.end(), [](const auto& command) {
            return command.verb == foc::verb_attack_move || command.verb == foc::verb_guard;
        });
        expect(moves == 1 && others == 0, "FH-41: the failed calls give no order; the valid Move_To after them still does");
        const auto probe = std::find_if(staged.begin(), staged.end(), [](const auto& command) { return command.verb == "probe"; });
        const auto* all_nil = probe == staged.end() || probe->arguments.size() != 1 ? nullptr : std::get_if<bool>(&probe->arguments[0].data);
        expect(all_nil != nullptr && *all_nil, "FH-41: every failed call answers nil and the function runs on to its end");
    }
}

// L-61: a script error lets the calling thread run on to its yield, pumps no other thread of the script after it and ends
// the script. A report of something the project does not host (EAWR-SCRIPT-0216: Lock_Current_Orders where no AI player
// runs) and a Lua runtime error (only the failing thread ends) leave the script running. Set_Importance's count and type
// errors are script errors (MAT-23); on a dead object it checks only the count.
void script_error_thread_contract() {
    struct Case {
        const char* name;
        const char* failing;
        std::vector<std::string> probes;
        bool removed;
        std::size_t unhosted = 0;
    };
    const std::vector<std::string> ran_on{"a1", "a2", "b1", "a3", "b1", "b1"};
    const std::vector<Case> cases{
        {"a script error", "Find_Player()", {"a1", "a2"}, true},
        {"an unhosted call", "unit.Lock_Current_Orders()", ran_on, false, 1},
        {"a Lua runtime error", "missing_function()", {"b1", "b1", "b1"}, false},
        {"Set_Importance with no argument", "unit.Set_Importance()", {"a1", "a2"}, true},
        {"Set_Importance with two arguments", "unit.Set_Importance(1, 2)", {"a1", "a2"}, true},
        {"Set_Importance with a string", "unit.Set_Importance('high')", {"a1", "a2"}, true},
        {"Set_Importance with a number", "unit.Set_Importance(2)", ran_on, false},
        {"Set_Importance with a string on a dead object", "gone.Set_Importance('high')", ran_on, false},
        {"Set_Importance with no argument on a dead object", "gone.Set_Importance()", {"a1", "a2"}, true},
    };
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        for (const Case& item : cases) {
            World world;
            auth::ModuleManifest modules;
            expect(modules.add("ERR.LUA",
                "function Setup(object, dead) unit = object gone = dead Create_Thread('A') Create_Thread('B') end\n"
                "function A() Probe('a1') " + std::string(item.failing) + " Probe('a2') coroutine.yield(true) Probe('a3') end\n"
                "function B() while true do Probe('b1') coroutine.yield(true) end end\n").has_value(), "L-61: module loads");
            auth::SessionConfig config;
            config.tick_duration = {1, 30};
            auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
            if (!scripts) { expect(false, "L-61: scheduler starts"); return; }
            std::vector<eawr::core::Diagnostic> errors;
            foc::tactical_ai_detail::register_globals(scripts.value(), world.host, errors);
            foc::tactical_ai_detail::register_methods(scripts.value(), world.host, errors);
            expect(scripts.value().register_binding("Probe", [](auth::BindingContext& context, const auth::ValueList& args) {
                context.issue_command("probe", args);
                return eawr::core::Result<auth::ValueList>::success({});
            }).has_value(), "L-61: observer registers");
            expect(errors.empty() && scripts.value().create_instance(1, "ERR.LUA").has_value(), "L-61: bindings register");
            auth::ScriptEvent event;
            event.key = {1, auth::first_simulation_producer, 1, 0};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Setup";
            event.arguments = {auth::Value{auth::Handle{foc::handle_game_object, 10}}, auth::Value{auth::Handle{foc::handle_game_object, 999}}};
            expect(scripts.value().submit_event(std::move(event)).has_value(), "L-61: setup queues");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> probes;
            std::vector<std::uint64_t> removed;
            std::vector<std::string> codes;
            for (int tick = 0; tick < 3; ++tick) {
                const auto report = scripts.value().service(executor);
                expect(static_cast<bool>(report), "L-61: the service completes");
                if (!report) return;
                for (const auto& command : report.value().commands) {
                    const auto* text = command.verb == "probe" && command.arguments.size() == 1
                        ? std::get_if<std::string>(&command.arguments.front().data) : nullptr;
                    if (text != nullptr) probes.push_back(*text);
                }
                for (const auto& diagnostic : report.value().diagnostics) codes.push_back(diagnostic.code);
                removed.insert(removed.end(), report.value().removed_instances.begin(), report.value().removed_instances.end());
            }
            const std::string label = std::string("L-61: ") + item.name;
            expect(probes == item.probes, label + ": the threads' output\n" + [&] {
                std::string joined; for (const auto& probe : probes) joined += probe + " "; return joined; }());
            expect((removed == std::vector<std::uint64_t>{1}) == item.removed, label + (item.removed ? " ends the script" : " keeps the script"));
            expect(std::count(codes.begin(), codes.end(), std::string(auth::codes::invalid_request)) == (item.removed ? 1 : 0)
                && static_cast<std::size_t>(std::count(codes.begin(), codes.end(), std::string(auth::codes::unsupported_api))) == item.unhosted,
                label + ": its report");
        }
    }
}


// GOL-20 on the tactical AI host: a plan script that ends itself with the stock library's ScriptError sequence gets text back
// from DumpCallStack (the concatenation would fault on nil) and its message is reported once, by its own instance only.
void script_error_message_contract() {
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        World world;
        auth::ModuleManifest modules;
        expect(modules.add("MESSAGE.LUA",
            "function Setup(name) Create_Thread('Fail', name) end\n"
            "function Fail(name)\n"
            "    _OuputDebug(name .. ' failed') _ScriptMessage(name .. ' failed')\n"
            "    local stack = DumpCallStack()\n"
            "    joined = stack .. '\\n'\n"
            "    _OuputDebug(stack) _ScriptMessage(stack)\n"
            "    again = DumpCallStack()\n"
            "    _ScriptExit() coroutine.yield(false)\n"
            "    missing_function()\n"
            "end\n").has_value(), "GOL-20: module loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
        if (!scripts) { expect(false, "GOL-20: scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(), world.host, errors);
        expect(errors.empty(), "GOL-20: bindings register");
        std::vector<std::string> expected;
        for (std::uint64_t id = 1; id <= 6; ++id) {
            const std::string name = "Plan" + std::to_string(id);
            expected.push_back(std::to_string(id) + " " + std::string(auth::codes::script_error) + " ScriptError: " + name + " failed");
            expect(scripts.value().create_instance(id, "MESSAGE.LUA").has_value(), "GOL-20: instance starts");
            auth::ScriptEvent event;
            event.key = {1, auth::first_simulation_producer, id, 0};
            event.target = id; event.kind = auth::ScriptEvent::Kind::call; event.name = "Setup";
            event.arguments = {auth::Value::text(name)};
            expect(scripts.value().submit_event(std::move(event)).has_value(), "GOL-20: call queues");
        }
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> seen;
        for (int tick = 0; tick < 2; ++tick) {
            const auto report = scripts.value().service(executor);
            expect(static_cast<bool>(report), "GOL-20: the service completes");
            if (!report) return;
            for (const auto& row : report.value().diagnostics)
                seen.push_back(std::to_string(row.instance) + " " + row.code + " " + row.message);
        }
        std::string joined;
        for (const auto& line : seen) joined += "\n  " + line;
        expect(seen == expected, "GOL-20: each script's ScriptError message is reported once and nothing faults:" + joined);
    }
}


// WGA-34/35: run installed, unmodified stock redistribution Lua. The fixture
// supplies planet/freestore/perception services; target search and handle
// conversion use the production bindings. This is not a full campaign host.
void installed_galactic_freestore() {
    std::string game_root;
    game_root = eawr::testing::game_root().value_or("");
    if (game_root.empty()) { std::cout << "SKIPPED: EAWR_EAW_GAME_ROOT is not set\n"; return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [layer, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}}) {
        auto mounted = eawr::vfs::resolve_manifest_mount(layer, std::filesystem::path(game_root) / folder / "Data");
        expect(mounted.has_value(), "WGA-34: installed data layer resolves");
        if (!mounted) return;
        mounts.push_back(std::move(mounted).value().mount);
    }
    auto filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(filesystem.has_value(), "WGA-34: installed data mounts");
    if (!filesystem) return;
    auto libraries = filesystem.value().enumerate("data/scripts/library", ".lua");
    expect(libraries.has_value(), "WGA-34: installed libraries enumerate");
    if (!libraries) return;
    eawr::script::ScriptModules stock;
    const auto load = [&](const std::string& path) {
        auto script = eawr::script::read_script(filesystem.value(), path);
        expect(script.has_value(), "WGA-34: installed Lua opens: " + path);
        if (script) stock.emplace(std::filesystem::path(path).filename().string(), std::move(script).value());
    };
    for (const auto& library : libraries.value()) load(library.canonical_path);
    load("data/scripts/freestore/galacticfreestore.lua");
    load("data/scripts/freestore/galacticherofreestore.lua");
    if (failures != 0) return;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        World world;
        auto planet = world.view->units.front();
        planet.id = 700;
        world.view->units.push_back(planet);
        planet.id = 12; // a transport for the land redistribution path
        world.view->units.insert(world.view->units.begin() + 1, planet);
        auto mode = std::make_shared<ModeWorld>();
        mode->friendly_planet_fixture = true;
        mode->world_view = world.view;
        world.host->ai_world = mode;
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> {
            return std::nullopt;
        };
        auto equations = ai::EquationSet::parse({{"fixture.xml", "<Root><Space_Priority_Defense_Score>1</Space_Priority_Defense_Score>"
            "<Ground_Priority_Defense_Score>1</Ground_Priority_Defense_Score></Root>"}}, converters);
        if (!equations) { expect(false, "WGA-34: fixture equations parse"); return; }
        ai::AiData data;
        data.equations = std::move(equations).value();
        ai::Engine engine(world.host, std::move(data), {});
        world.host->engine = &engine;
        auto query_provider = std::make_shared<FindTargetFixture>();
        query_provider->engine = &engine;
        world.host->find_target_queries = query_provider;
        auto& player = ai::EngineContractAccess::collect_fixture(engine);
        ai::EngineContractAccess::build_targets(engine, player);
        auth::ModuleManifest modules;
        for (const auto& [path, script] : stock) expect(modules.add(path, script).has_value(), "WGA-34: installed module registers");
        expect(modules.add("REDISTRIBUTE.LUA", "require('galacticfreestore')\n"
            "function Check(player, store, ship, transport)\n"
            " PlayerObject = player\n FreeStore = store\n"
            " ship_moved = MoveUnit(ship)\n transport_moved = MoveUnit(transport)\n"
            " target_valid = TestValid(FindTarget.Reachable_Target(player, 'Space_Priority_Defense_Score', 'Friendly', 'Friendly_Only', 1))\n"
            "end\n").has_value(), "WGA-34: stock redistribution driver loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(modules));
        if (!scripts) { expect(false, "WGA-34: scheduler starts"); return; }
        auto& scheduler = scripts.value();
        std::vector<eawr::core::Diagnostic> errors;
        foc::detail::register_plan_bindings(scheduler, world.host, errors);
        foc::tactical_ai_detail::register_methods(scheduler, world.host, errors);
        const auto fixed_result = [](auth::Value value) {
            return [value](auth::BindingContext&, const auth::ValueList&) -> eawr::core::Result<auth::ValueList> {
                return eawr::core::Result<auth::ValueList>::success({value});
            };
        };
        expect(scheduler.register_binding("_ScriptMessage", [](auth::BindingContext&, const auth::ValueList&)
            -> eawr::core::Result<auth::ValueList> { return eawr::core::Result<auth::ValueList>::success({}); }).has_value(), "WGA-34: fixture debug sink registers");
        expect(scheduler.register_binding("EvaluatePerception", [](auth::BindingContext&, const auth::ValueList& args)
            -> eawr::core::Result<auth::ValueList> {
                const auto* name = args.empty() ? nullptr : std::get_if<std::string>(&args[0].data);
                const bool global = name && name->find("Global") != std::string::npos;
                return eawr::core::Result<auth::ValueList>::success({auth::Value{ai::real(global ? 1600 : 0)}});
            }).has_value(), "WGA-34: fixture force provider registers");
        // WGA-436/437/439: the production pool-fed callbacks answer the stock destination helpers. Only the
        // native planetary predicate owner (WGA-438) stays a fixture: this contract has no native action owner.
        {
            namespace ga = eawr::script::foc::galactic_ai;
            auto input = std::make_shared<ga::FreestoreInput>();
            auto pool = std::make_shared<ga::FreestorePool>();
            pool->qualified = true;
            ga::FreestoreObject ship; ship.id = 10; ship.type = 1; ship.owner = 2; ship.planet = 500;
            auto transport = ship; transport.id = 12; transport.type = 2; transport.transport = true;
            pool->objects = {ship, transport};
            pool->surfaces = {{700, 0, 10, true}};
            input->pool = pool;
            input->planet_restrictions[700] = {};
            input->type_categories[2] = 0;
            expect(ga::register_freestore_object_methods(scheduler, input).has_value(),
                "WGA-34/35: production object callbacks register");
        }
        expect(scheduler.register_method(foc::handle_game_object, "Get_Is_Planet_AI_Usable",
            fixed_result(auth::Value{true})).has_value(), "WGA-34: fixture planet registers");
        constexpr std::uint32_t fixture_store = 900;
        expect(scheduler.register_method(fixture_store, "Is_Unit_Safe",
            fixed_result(auth::Value{true})).has_value(), "WGA-35: fixture safety provider registers");
        expect(scheduler.register_method(fixture_store, "Move_Object", [](auth::BindingContext& context, const auth::ValueList& args)
            -> eawr::core::Result<auth::ValueList> {
                context.issue_command("fixture.redistribute", {args[1], args[2]});
                return eawr::core::Result<auth::ValueList>::success({});
            }).has_value(), "WGA-34: fixture movement sink registers");
        expect(errors.empty() && scheduler.create_instance(1, "REDISTRIBUTE.LUA").has_value(), "WGA-34: stock instance starts");
        auth::ScriptEvent event;
        event.key = {1, auth::first_simulation_producer, 1, 0};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
        event.arguments = {auth::Value{auth::Handle{foc::handle_player, 2}}, auth::Value{auth::Handle{fixture_store, 1}},
            auth::Value{auth::Handle{foc::handle_game_object, 10}}, auth::Value{auth::Handle{foc::handle_game_object, 12}}};
        expect(scheduler.submit_event(std::move(event)).has_value(), "WGA-34: stock service queues");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto report = scheduler.service(executor);
        expect(report && report.value().diagnostics.empty(), "WGA-34/35: stock first planet picks have no Lua fault");
        if (report) for (const auto& diagnostic : report.value().diagnostics) std::cerr << diagnostic.message << '\n';
        expect(report && report.value().commands.size() == 2, "WGA-34/35: stock ship and transport both redistribute");
        if (report) for (const auto& command : report.value().commands) {
            const auto* target = command.arguments.size() == 2 ? std::get_if<auth::Handle>(&command.arguments[1].data) : nullptr;
            expect(command.verb == "fixture.redistribute" && target && target->kind == foc::handle_game_object && target->id == 700,
                "WGA-34/35: stock conversion sends the picked planet to the freestore");
        }
        for (const char* name : {"ship_moved", "transport_moved", "target_valid"}) {
            const auto value = scheduler.read_global(1, name);
            const auto* result = value && value.value() ? std::get_if<bool>(&value.value()->data) : nullptr;
            expect(result && *result, "WGA-34/35: stock movement and TestValid succeed");
        }
    }
}


// WTA-45 to WTA-47 (#735): a lobby AI's level picks its player type's adjustment entry; Normal is the default.
void ai_difficulty_levels() {
    namespace foc = eawr::script::foc;
    using Level = sim::tactical::AiLevel;
    std::map<std::string, std::string, std::less<>> xml;
    xml["data/xml/difficultyadjustments.xml"] = R"(<Difficulty_Adjustments>
<Difficulty_Adjustment Name="Easy_Default"><Credit_Multiplier>0.5</Credit_Multiplier><Space_AI_Contrast_Multiplier>0.75</Space_AI_Contrast_Multiplier>
<Space_Build_Time_Multiplier>1.5</Space_Build_Time_Multiplier><Damage_Multiplier>0.6</Damage_Multiplier><Health_Multiplier>0.4</Health_Multiplier>
<Shield_Multiplier>0.3</Shield_Multiplier><Space_AI_Goal_Cycle_Sleep_Duration>15.0</Space_AI_Goal_Cycle_Sleep_Duration></Difficulty_Adjustment>
<Difficulty_Adjustment Name="Normal_Default"><Credit_Multiplier>1.0</Credit_Multiplier><Space_AI_Goal_Cycle_Sleep_Duration>0.0</Space_AI_Goal_Cycle_Sleep_Duration></Difficulty_Adjustment>
<Difficulty_Adjustment Name="Hard_Default"><Credit_Multiplier>1.2</Credit_Multiplier><Space_AI_Contrast_Multiplier>1.15</Space_AI_Contrast_Multiplier>
<Space_Build_Time_Multiplier>0.9</Space_Build_Time_Multiplier><Damage_Multiplier>1.8</Damage_Multiplier><Health_Multiplier>0.75</Health_Multiplier>
<Shield_Multiplier>0.5</Shield_Multiplier><Space_AI_Goal_Cycle_Sleep_Duration>0.0</Space_AI_Goal_Cycle_Sleep_Duration></Difficulty_Adjustment>
<Difficulty_Adjustment Name="Mod_Only"><Damage_Multiplier>3.0</Damage_Multiplier></Difficulty_Adjustment>
</Difficulty_Adjustments>)";
    xml["data/xml/ai/players/full.xml"] = R"(<AIPlayerType><Name>FullType</Name><Difficulty_Adjustments>
<Easy>Easy_Default</Easy><Normal>Normal_Default</Normal><Hard>Hard_Default</Hard></Difficulty_Adjustments></AIPlayerType>)";
    xml["data/xml/ai/players/modded.xml"] = R"(<AIPlayerType><Name>ModdedType</Name><Difficulty_Adjustments>
<Normal>Mod_Only</Normal><Hard>Missing_Entry</Hard></Difficulty_Adjustments></AIPlayerType>)";
    const auto table = foc::AiDifficultyTable::load(xml);
    expect(table.has_value(), "WTA-46: the difficulty table loads from the AI XML");
    if (!table) return;
    const auto is = [](ai::Real value, std::int64_t numerator, std::int64_t denominator = 1) {
        return ai::to_single(value) == ai::to_single(ai::real(numerator) / ai::real(denominator));
    };
    const auto easy = table.value().resolve("fulltype", Level::easy);
    expect(is(easy.health, 4, 10) && is(easy.shield, 3, 10)
            && is(easy.damage, 6, 10) && is(easy.space_build_time, 15, 10)
            && is(easy.credit, 5, 10) && is(easy.space_contrast, 75, 100)
            && is(easy.space_goal_cycle_sleep, 15),
        "WTA-46: Easy resolves to the Easy entry's health, shield, damage, build time, credit, contrast and sleep");
    const auto hard = table.value().resolve("FullType", Level::hard);
    expect(is(hard.damage, 18, 10) && is(hard.health, 75, 100)
            && is(hard.shield, 5, 10) && is(hard.space_goal_cycle_sleep, 0),
        "WTA-46: Hard keeps health 0.75, shield 0.5 and damage 1.8 as authored");
    const auto normal = table.value().resolve("FullType", Level::normal);
    expect(is(normal.health, 1) && is(normal.shield, 1) && is(normal.damage, 1)
            && is(normal.space_build_time, 1) && is(normal.space_goal_cycle_sleep, 0),
        "WTA-46: Normal leaves every multiplier at 1 and the sleep at 0, also for tags the entry omits");
    {
        // WTA-46 (#735): a start player's adjustment is its AI type's entry for the slot's level; humans get none.
        eawr::skirmish::StartInputs inputs;
        eawr::skirmish::StartFaction faction;
        faction.name = "Empire";
        faction.basic_ai = "FullType";
        inputs.factions.push_back(faction);
        inputs.difficulty = std::make_shared<const foc::AiDifficultyTable>(table.value());
        eawr::skirmish::StartPlayer ai;
        ai.faction = "Empire";
        ai.lobby = true;
        ai.difficulty = Level::easy;
        const auto resolved = eawr::skirmish::player_difficulty(inputs, ai);
        expect(is(resolved.health, 4, 10) && is(resolved.credit, 5, 10) && is(resolved.space_build_time, 15, 10),
            "WTA-46: skirmish::player_difficulty resolves an Easy lobby AI through its faction's Basic_AI type");
        eawr::skirmish::StartPlayer human = ai;
        human.human = true;
        const auto neutral = eawr::skirmish::player_difficulty(inputs, human);
        expect(is(neutral.health, 1) && is(neutral.credit, 1) && is(neutral.damage, 1),
            "WTA-47: a human player gets no adjustment, whatever its level field says");
    }
    const auto modded = table.value().resolve("ModdedType", Level::normal);
    expect(is(modded.damage, 3) && is(modded.health, 1) && is(modded.shield, 1),
        "WTA-46: an entry that omits tags keeps 1 for each multiplier");
    const auto dummy = table.value().resolve("ModdedType", Level::hard);
    expect(is(dummy.damage, 1) && is(dummy.health, 1) && is(dummy.credit, 1),
        "WTA-46: a level with no entry gets the dummy adjustment, not the Normal entry");
    const auto unknown = table.value().resolve("NoSuchType", Level::easy);
    expect(is(unknown.health, 1) && is(unknown.credit, 1),
        "WTA-46: a player type without data gets the dummy adjustment");
}

// TL-04..TL-08: the battle-only object methods validate like the original; the effects the battle has no state for are
// accepted with an unsupported_api note, and a galactic scheduler gets none of them.
void battle_object_bindings() {
    namespace math = eawr::sim::math;
    World world;
    world.host->setup.sfx_event_names = std::make_shared<const std::set<std::string>>(std::set<std::string>{"GUI_TEXT_HINT_SFX"});
    foc::AiType capture; capture.type_id = 2; capture.name = "CAPTURE"; capture.capture_point = true;
    foc::AiType spawner; spawner.type_id = 3; spawner.name = "SPAWNER"; spawner.spawns_squadrons = true;
    world.host->setup.content.types.push_back(capture);
    world.host->setup.content.types.push_back(spawner);
    foc::AiType boned; boned.type_id = 4; boned.name = "BONED";
    boned.bones = {{"Root", {}}, {"MuzzleA_00", {math::Fixed::from_integer(100).value(), {}, {}}}};
    world.host->setup.content.types.push_back(boned);
    world.host->types.clear(); world.host->types_by_name.clear();
    for (const auto& type : world.host->setup.content.types) {
        world.host->types.emplace(type.type_id, &type); world.host->types_by_name.emplace(type.name, &type);
    }
    auto extra = world.view->units.front(); extra.id = 11; extra.type = 2; world.view->units.push_back(extra);
    extra.id = 12; extra.type = 3; world.view->units.push_back(extra);
    // Unit 13 has a skeleton: a quarter turn about Z puts the unit-frame +X bone on the world +Y side of its position.
    extra.id = 13; extra.type = 4;
    extra.position = {math::Fixed::from_integer(10).value(), math::Fixed::from_integer(20).value(), math::Fixed::from_integer(30).value()};
    extra.rotation = {{}, {}, math::Fixed::from_raw(math::Fixed::scale * 70710678 / 100000000), math::Fixed::from_raw(math::Fixed::scale * 70710678 / 100000000)};
    world.view->units.push_back(extra);
    auth::ModuleManifest manifest;
    expect(manifest.add("BATTLE.LUA", R"LUA(
        function Bone(boned)
            bone_a = boned.Get_Bone_Position('muzzlea_00')
            bone_root = boned.Get_Bone_Position('ROOT')
            done = true
        end
        function BoneMissing(boned) boned.Get_Bone_Position('nope') end
        function BoneNoModel(ship) ship.Get_Bone_Position('root') end
        function BoneNone(boned) boned.Get_Bone_Position() end
        function BoneType(boned) boned.Get_Bone_Position(3) end
        function BoneTwo(boned) boned.Get_Bone_Position('root', 'x') end
        function BoneDead(dead) bone_dead = dead.Get_Bone_Position('root') == nil end
        function Valid(ship, cap, spawn)
            sfx_one = ship.Play_SFX_Event('GUI_Text_Hint_SFX') == nil
            sfx_two = ship.Play_SFX_Event('GUI_Text_Hint_SFX', 2.5) == nil
            done = true
        end
        function Dead(dead)
            dead_all = dead.Get_Planet_Location() == nil and dead.Play_SFX_Event('X') == nil
                and dead.Stop_SFX_Event('X') == nil and dead.Disable_Capture(true) == nil and dead.Set_Garrison_Spawn(true) == nil
                and dead.Prevent_AI_Usage(true) == nil
            done = true
        end
        function StopValid(ship)
            stop_one = ship.Stop_SFX_Event('GUI_Text_Hint_SFX') == nil
            stop_two = ship.Stop_SFX_Event('GUI_Text_Hint_SFX', 2.5) == nil
            done = true
        end
        function StopMissing(ship) ship.Stop_SFX_Event('Revised_Only') end
        function StopNone(ship) ship.Stop_SFX_Event() end
        function StopThree(ship) ship.Stop_SFX_Event('A', 1, 2) end
        function StopName(ship) ship.Stop_SFX_Event(7) end
        function StopTime(ship) ship.Stop_SFX_Event('A', 'x') end
        function Planet(ship) ship.Get_Planet_Location() end
        function SfxMissing(ship) ship.Play_SFX_Event('Revised_Only') end
        function SfxNone(ship) ship.Play_SFX_Event() end
        function SfxThree(ship) ship.Play_SFX_Event('A', 1, 2) end
        function SfxName(ship) ship.Play_SFX_Event(7) end
        function SfxTime(ship) ship.Play_SFX_Event('A', 'x') end
        function CaptureOk(cap) disable_nil = cap.Disable_Capture(true) == nil and cap.Disable_Capture(false) == nil end
        function CaptureNone(ship) ship.Disable_Capture(true) end
        function CaptureCount(cap) cap.Disable_Capture() end
        function CaptureType(cap) cap.Disable_Capture(1) end
        function GarrisonOk(spawn) garrison_nil = spawn.Set_Garrison_Spawn(false) == nil end
        function GarrisonNone(ship) ship.Set_Garrison_Spawn(true) end
        function GarrisonCount(spawn) spawn.Set_Garrison_Spawn(true, true) end
        function GarrisonType(spawn) spawn.Set_Garrison_Spawn('yes') end
        function PreventOk(ship) prevent_nil = ship.Prevent_AI_Usage(true) == nil end
        function BehaviorOk(ship)
            behavior_nil = ship.Enable_Behavior(24, false) == nil and ship.Enable_Behavior(24.9, true) == nil
            done = true
        end
        function BehaviorOther(ship)
            behavior_nil = ship.Enable_Behavior(78, false) == nil
            done = true
        end
        function BehaviorEdges(ship) ship.Enable_Behavior(0, true) ship.Enable_Behavior(105, true) done = true end
        function BehaviorDead(dead) behavior_nil = dead.Enable_Behavior('x') == nil done = true end
        function BehaviorNone(ship) ship.Enable_Behavior(24) done = true end
        function BehaviorThree(ship) ship.Enable_Behavior(24, true, true) done = true end
        function BehaviorName(ship) ship.Enable_Behavior('24', true) done = true end
        function BehaviorLow(ship) ship.Enable_Behavior(-1, true) done = true end
        function BehaviorHigh(ship) ship.Enable_Behavior(106, true) done = true end
        function BehaviorState(ship) ship.Enable_Behavior(24, 1) done = true end
        function PreventNone(ship) ship.Prevent_AI_Usage() end
        function PreventType(ship) ship.Prevent_AI_Usage(1) end
    )LUA").has_value(), "TL-04: battle fixture loads");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
    if (!scripts) { expect(false, "TL-04: scheduler starts"); return; }
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_methods(scripts.value(), world.host, errors);
    foc::tactical_ai_detail::register_battle_object_bindings(scripts.value(), world.host, errors);
    expect(errors.empty(), "TL-04: the battle bindings register next to the shared ones");
    const eawr::platform::ThreadWorkerAdapter executor(1);
    std::uint64_t next_instance = 1, sequence = 0;
    const auto ship = auth::Value{auth::Handle{foc::handle_game_object, 10}};
    const auto cap = auth::Value{auth::Handle{foc::handle_game_object, 11}};
    const auto spawn = auth::Value{auth::Handle{foc::handle_game_object, 12}};
    const auto dead = auth::Value{auth::Handle{foc::handle_game_object, 9999}};
    struct Outcome { std::uint64_t instance{}; std::vector<auth::ScriptDiagnostic> diagnostics; std::vector<std::string> verbs; std::vector<auth::ScriptCommand> presentation; };
    const auto call = [&](const char* name, auth::ValueList arguments) {
        Outcome outcome; outcome.instance = next_instance++;
        expect(scripts.value().create_instance(outcome.instance, "BATTLE.LUA").has_value(), "TL-04: call instance");
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, outcome.instance, sequence++};
        event.target = outcome.instance; event.kind = auth::ScriptEvent::Kind::call; event.name = name;
        event.arguments = std::move(arguments);
        expect(scripts.value().submit_event(std::move(event)).has_value(), "TL-04: call queues");
        if (auto report = scripts.value().service(executor)) {
            outcome.diagnostics = report.value().diagnostics;
            for (const auto& command : report.value().commands) outcome.verbs.push_back(command.verb);
            for (const auto& command : report.value().presentation) outcome.verbs.push_back(command.verb);
            outcome.presentation = report.value().presentation;
        } else expect(false, "TL-04: the call is serviced");
        return outcome;
    };
    const auto flag = [&](const Outcome& outcome, std::string_view name) {
        const auto value = scripts.value().read_global(outcome.instance, name);
        return value && value.value() && std::get_if<bool>(&value.value()->data) && std::get<bool>(value.value()->data);
    };
    const auto names = [](const Outcome& outcome, std::string_view method, std::string_view code) {
        return outcome.diagnostics.size() == 1 && outcome.diagnostics.front().code == code
            && outcome.diagnostics.front().message.find(method) != std::string::npos;
    };
    const auto bad = [&](const char* function, const auth::Value& receiver, std::string_view method, const char* what) {
        const auto outcome = call(function, {receiver});
        expect(outcome.diagnostics.size() == 1 && outcome.diagnostics.front().message.find(method) != std::string::npos, what);
    };
    const auto valid = call("Valid", {ship, cap, spawn});
    expect(valid.diagnostics.empty() && flag(valid, "sfx_one") && flag(valid, "sfx_two") && flag(valid, "done"),
        "TL-05: Play_SFX_Event takes a name and an optional number, answers nothing and notes nothing");
    expect(valid.verbs == std::vector<std::string>{std::string(foc::verb_presentation_call), std::string(foc::verb_presentation_call)},
        "TL-05: valid calls stage presentation requests");
    if (valid.presentation.size() == 2) {
        const auto& first = valid.presentation[0].arguments;
        const auto& second = valid.presentation[1].arguments;
        expect(first.size() == 6 && second.size() == 7
            && std::get<std::string>(first[1].data) == "GUI_Text_Hint_SFX"
            && std::get<std::string>(first[5].data) == "10"
            && std::get<std::string>(second[6].data) == std::to_string(std::uint64_t{0x4004000000000000ULL}),
            "TL-05: presentation request retains event, source and optional volume");
    }
    const auto missing1 = call("SfxMissing", {ship});
    const auto missing2 = call("SfxMissing", {ship});
    expect(missing1.diagnostics.size() == 1 && missing2.diagnostics.size() == 1
        && missing1.diagnostics.front().message == missing2.diagnostics.front().message
        && missing1.diagnostics.front().message.find("unknown sound event") != std::string::npos
        && missing1.verbs.empty() && missing2.verbs.empty(), "TL-05: an event excluded from identity raises the same error twice");
    const auto dead_call = call("Dead", {dead});
    expect(dead_call.verbs.empty() && flag(dead_call, "dead_all") && flag(dead_call, "done"),
        "TL-04..08: a dead object answers nothing for every battle method");
    // OPC-19: Stop_SFX_Event takes what Play_SFX_Event takes (a name and an optional number: the fade-out seconds) and checks the same way.
    const auto stop_valid = call("StopValid", {ship});
    expect(stop_valid.diagnostics.empty() && flag(stop_valid, "stop_one") && flag(stop_valid, "stop_two") && flag(stop_valid, "done"),
        "OPC-19: Stop_SFX_Event takes a name and an optional fade-out number, answers nothing and notes nothing");
    expect(stop_valid.verbs == std::vector<std::string>{std::string(foc::verb_presentation_call), std::string(foc::verb_presentation_call)},
        "OPC-19: valid Stop_SFX_Event calls stage presentation requests");
    if (stop_valid.presentation.size() == 2) {
        const auto& first = stop_valid.presentation[0].arguments;
        const auto& second = stop_valid.presentation[1].arguments;
        expect(first.size() == 3 && second.size() == 4
            && std::get<std::string>(first[0].data) == "Stop_SFX_Event"
            && std::get<std::string>(first[1].data) == "GUI_Text_Hint_SFX"
            && std::get<std::string>(first[2].data) == "10"
            && std::get<std::string>(second[3].data) == std::to_string(std::uint64_t{0x4004000000000000ULL}),
            "OPC-19: the stop request retains the event, the object and the optional fade-out");
    }
    const auto stop_missing = call("StopMissing", {ship});
    expect(stop_missing.diagnostics.size() == 1 && stop_missing.diagnostics.front().message.find("unknown SFX event") != std::string::npos
        && stop_missing.verbs.empty(), "OPC-19: an event the sound table lacks is a script error that stages nothing");
    bad("StopNone", ship, "Stop_SFX_Event", "OPC-19: no argument is a script error");
    bad("StopThree", ship, "Stop_SFX_Event", "OPC-19: three arguments are a script error");
    bad("StopName", ship, "Stop_SFX_Event", "OPC-19: a non-string name is a script error");
    bad("StopTime", ship, "Stop_SFX_Event", "OPC-19: a non-number second argument is a script error");
    bad("Planet", ship, "Get_Planet_Location", "TL-04: Get_Planet_Location is a script error in a battle");
    bad("SfxNone", ship, "Play_SFX_Event", "TL-05: no argument is a script error");
    bad("SfxThree", ship, "Play_SFX_Event", "TL-05: three arguments are a script error");
    bad("SfxName", ship, "Play_SFX_Event", "TL-05: a non-string name is a script error");
    bad("SfxTime", ship, "Play_SFX_Event", "TL-05: a non-number second argument is a script error");
    const auto capture_ok = call("CaptureOk", {cap});
    expect(capture_ok.diagnostics.empty() && flag(capture_ok, "disable_nil")
            && capture_ok.verbs == std::vector<std::string>{std::string(foc::verb_disable_capture), std::string(foc::verb_disable_capture)},
        "SCP-01: a capture point queues one replay command per valid Disable_Capture call and notes nothing");
    bad("CaptureNone", ship, "Disable_Capture", "TL-06: a type without the capture-point behaviour is a script error");
    bad("CaptureCount", cap, "Disable_Capture", "TL-06: a missing flag is a script error");
    bad("CaptureType", cap, "Disable_Capture", "TL-06: a non-Boolean flag is a script error");
    const auto garrison_ok = call("GarrisonOk", {spawn});
    expect(garrison_ok.diagnostics.empty() && flag(garrison_ok, "garrison_nil")
            && garrison_ok.verbs == std::vector<std::string>{std::string(foc::verb_garrison_spawn)},
        "TL-07: a squadron spawner queues one replayed garrison-spawn command, answers nothing and notes nothing");
    expect(call("Dead", {dead}).verbs.empty(), "TL-07: a dead object queues no garrison-spawn command");
    for (const char* name : {"GarrisonNone", "GarrisonCount", "GarrisonType"})
        expect(call(name, {name == std::string("GarrisonNone") ? ship : spawn}).verbs.empty(), "TL-07: a refused call queues nothing");
    bad("GarrisonNone", ship, "Set_Garrison_Spawn", "TL-07: a type without the spawner behaviour is a script error");
    bad("GarrisonCount", spawn, "Set_Garrison_Spawn", "TL-07: two arguments are a script error");
    bad("GarrisonType", spawn, "Set_Garrison_Spawn", "TL-07: a non-Boolean flag is a script error");
    // TL-29: Enable_Behavior(number, state). 24 is the reveal behaviour; the number is truncated like a C cast.
    const auto behavior_ok = call("BehaviorOk", {ship});
    expect(behavior_ok.diagnostics.empty() && flag(behavior_ok, "behavior_nil") && flag(behavior_ok, "done")
            && behavior_ok.verbs == std::vector<std::string>{"foc.enable_behavior", "foc.enable_behavior"},
        "TL-29: each valid switch of the reveal behaviour queues one replayed command, answers nothing and notes nothing");
    const auto behavior_other = call("BehaviorOther", {ship});
    expect(behavior_other.verbs.empty() && flag(behavior_other, "behavior_nil") && flag(behavior_other, "done")
            && names(behavior_other, "Enable_Behavior(78", auth::codes::unsupported_api),
        "TL-29: a behaviour without a switch here is accepted, noted, and the script goes on");
    const auto behavior_edges = call("BehaviorEdges", {ship});
    expect(behavior_edges.verbs.empty() && flag(behavior_edges, "done") && behavior_edges.diagnostics.size() == 2,
        "TL-29: 0 and 105 are the first and last behaviour numbers");
    const auto behavior_dead = call("BehaviorDead", {dead});
    expect(behavior_dead.verbs.empty() && behavior_dead.diagnostics.empty() && flag(behavior_dead, "behavior_nil") && flag(behavior_dead, "done"),
        "TL-29: a dead object answers nothing before its arguments are read");
    for (const char* name : {"BehaviorNone", "BehaviorThree", "BehaviorName", "BehaviorLow", "BehaviorHigh", "BehaviorState"}) {
        expect(call(name, {ship}).verbs.empty(), std::string("TL-29: a refused call queues nothing: ") + name);
        bad(name, ship, "Enable_Behavior", "TL-29: a wrong count, number or state is a script error");
    }
    {
        const auto boned = auth::Value{auth::Handle{foc::handle_game_object, 13}};
        const auto found = call("Bone", {boned});
        expect(found.diagnostics.empty(), "TL-19: a found bone raises no diagnostic");
        const auto read = [&](std::string_view name) -> std::optional<math::Vec3> {
            const auto value = scripts.value().read_global(found.instance, name);
            const auto* wrapper = value && value.value() ? std::get_if<auth::Handle>(&value.value()->data) : nullptr;
            return wrapper ? foc::detail::position_of_handle(*wrapper) : std::nullopt;
        };
        const auto close_to = [](math::Fixed value, std::int64_t expected) {
            const auto delta = value.raw() - math::Fixed::from_integer(expected).value().raw();
            return delta > -math::Fixed::scale / 10 && delta < math::Fixed::scale / 10;
        };
        const auto muzzle = read("bone_a"), root = read("bone_root");
        expect(muzzle && close_to(muzzle->x, 10) && close_to(muzzle->y, 120) && close_to(muzzle->z, 30),
            "TL-19: the bone's rest point turns with the object's facing and moves with its position; the name matches without case");
        expect(root && close_to(root->x, 10) && close_to(root->y, 20) && close_to(root->z, 30), "TL-19: the root bone is the object's origin");
        for (const char* name : {"BoneMissing", "BoneNoModel", "BoneNone", "BoneType", "BoneTwo"})
            bad(name, name == std::string("BoneNoModel") ? ship : boned, "Get_Bone_Position", "TL-19: a bad name, no model or wrong arguments is a script error");
        expect(flag(call("BoneDead", {dead}), "bone_dead"), "TL-19: a dead object answers nothing");
    }
    const auto prevent_ok = call("PreventOk", {ship});
    expect(names(prevent_ok, "Prevent_AI_Usage", auth::codes::script_warning) && flag(prevent_ok, "prevent_nil"),
        "TL-08: an owner without an AI player gets the original's warning and the call continues");
    bad("PreventNone", ship, "Prevent_AI_Usage", "TL-08: a missing flag is a script error");
    bad("PreventType", ship, "Prevent_AI_Usage", "TL-08: a non-Boolean flag is a script error");
    ai::Engine engine(world.host, {}, {});
    ai::EngineContractAccess::proposal_fixture(engine);
    world.host->engine = &engine;
    if (engine.runs_player(world.view->units.front().owner)) {
        const auto accepted = call("PreventOk", {ship});
        expect(accepted.diagnostics.empty() && accepted.verbs == std::vector<std::string>{std::string(foc::verb_prevent_ai_usage)},
            "TL-08: an owner with an AI player queues one replayed exclusion command and no diagnostic");
        expect(call("Dead", {dead}).verbs.empty(), "TL-08: a dead object queues nothing");
    }
    // A galactic scheduler gets none of them: registering twice stays quiet only because nothing registers.
    World galactic;
    galactic.host->ai_world = std::make_shared<ModeWorld>();
    auto galactic_scripts = auth::ScriptScheduler::create(config, auth::ModuleManifest{});
    if (!galactic_scripts) { expect(false, "TL-04: galactic scheduler starts"); return; }
    std::vector<eawr::core::Diagnostic> galactic_errors;
    foc::tactical_ai_detail::register_battle_object_bindings(galactic_scripts.value(), galactic.host, galactic_errors);
    foc::tactical_ai_detail::register_battle_object_bindings(galactic_scripts.value(), galactic.host, galactic_errors);
    expect(galactic_errors.empty(), "TL-04: a galactic-mode host registers no battle object methods");
    std::vector<eawr::core::Diagnostic> twice;
    foc::tactical_ai_detail::register_battle_object_bindings(galactic_scripts.value(), world.host, twice);
    foc::tactical_ai_detail::register_battle_object_bindings(galactic_scripts.value(), world.host, twice);
    expect(!twice.empty(), "TL-04: a battle host does register them (a second registration is refused)");
}

// Positions as the retail wrapper (Get_Position, Create_Position, Get_XYZ with z), and the object calls a layering script
// makes: Teleport(position), Hide, Cancel_Hyperspace, Cinematic_Hyperspace_In, Set_Selectable. The script below is the
// shape of a layering library's update (read the position, add a random z offset, teleport, hide, hyperspace in), written
// for this test; it copies no library code.
void layering_object_bindings() {
    namespace t = eawr::sim::tactical;
    World world;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    world.host->setup.content.types.front().selectable = true; // the SELECTABLE behaviour Set_Selectable needs
    world.host->setup.content.types.front().cancels_hyperspace = true;
    world.host->setup.content.types.front().abilities = {"TURBO", "WEAKEN_ENEMY", "SHIELD_FLARE"};
    world.view->units.front().position = {q(100), q(-200), q(30)};
    world.view->units.front().abilities = {{t::AbilityKind::turbo, false, true, false},
        {t::AbilityKind::weaken_enemy, false, false, false}};
    const std::string source = R"LUA(
        function Read(ship)
            local p = ship.Get_Position()
            px, py, pz = p.Get_XYZ()
            local c = Create_Position(1.5, -2.25, 3.5)
            cx, cy, cz = c.Get_XYZ()
            kept = c
            same = ship.Get_Position() == ship.Get_Position()
            valid = p.Is_Valid() and c.Is_Valid()
        end
        function Layer(ship)
            local x, y, z = ship.Get_Position().Get_XYZ()
            local at = Create_Position(x, y, z + 40)
            ship.Teleport(at)
            ship.Hide(true)
            ship.Hide(true)
            ship.Cancel_Hyperspace()
            ship.Cinematic_Hyperspace_In(1)
            ship.Set_Selectable(true)
            done = true
        end
        function Cancelled(ship)
            before_x = ship.Get_Position().Get_XYZ()
            ship.Cancel_Hyperspace()
            after_x, after_y, after_z = ship.Get_Position().Get_XYZ()
            ship.Teleport(Create_Position(after_x, after_y, after_z + 40))
            ship.Cinematic_Hyperspace_In(1)
            late_x = ship.Get_Position().Get_XYZ()
        end
        function Objects(ship, other) ship.Teleport(other) object_teleport = true end
        function FacePoint(ship) ship.Face_Immediate(Create_Position(9, 8, 7), 'ignored') faced = true end
        function FaceObject(ship, other) ship.Face_Immediate(other) end
        function FaceNone(ship) ship.Face_Immediate() end
        function FaceBad(ship) ship.Face_Immediate('nowhere') end
        function CancelAbility(ship, name) ship.Cancel_Ability(name) end
        function CancelAbilityNone(ship) ship.Cancel_Ability() end
        function CancelAbilityTwo(ship) ship.Cancel_Ability('TURBO', 1) end
        function ResetCounters(ship) ship.Reset_Ability_Counter('ignored') end
        function ForceRecharge(ship) ship.Force_Ability_Recharge('TURBO', 2.1) end
        function ActivateThenCancel(ship) ship.Activate_Ability('TURBO', true) ship.Cancel_Ability('TURBO') end
        function TeleportNone(ship) ship.Teleport() end
        function TeleportTwo(ship) ship.Teleport(Create_Position(1, 2, 3), 4) end
        function TeleportBad(ship) ship.Teleport('nowhere') end
        function HideNone(ship) ship.Hide() end
        function HideBad(ship) ship.Hide(1) end
        function GlobalHide(ship) Hide_Object(ship, 1) Hide_Object(ship, -1) end
        function GlobalHideNone(ship) Hide_Object(ship) end
        function GlobalHideBad(ship) Hide_Object(ship, 'bad') end
        function GlobalHideTarget() Hide_Object('ship', true) end
        function SubHide(ship) Hide_Sub_Object(ship, 1, 'Hull') Hide_Sub_Object(ship, 0, 'Hull') end
        function SubHideMissing(ship) Hide_Sub_Object(ship, 1) end
        function SubHideName(ship) Hide_Sub_Object(ship, 1, 2) end
        function SubHideBadFlag(ship) Hide_Sub_Object(ship, 'bad', 'Hull') end
        function SubHideBool(ship) Hide_Sub_Object(ship, false, 'Hull', 'ignored') end
        function MemberHide(ship) ship.Hide(true) ship.Hide(false) end
        function SelectBad(ship) ship.Set_Selectable('yes') end
        function SelectNone(ship) ship.Set_Selectable() end
        function SelectTwo(ship) ship.Set_Selectable(true, false) end
        function SelectStatic(ship) ship.Set_Selectable(true) end
        function Cancel(ship) ship.Cancel_Hyperspace() end
        function InNone(ship) ship.Cinematic_Hyperspace_In() end
        function InBad(ship) ship.Cinematic_Hyperspace_In(true) end
        function InStatic(ship) ship.Cinematic_Hyperspace_In(5) end
        function PosNone() Create_Position(1, 2) end
        function PosBad() Create_Position(1, 'two', 3) end
        function PosExtra() extra_x, extra_y, extra_z = Create_Position(1, 2, 3, 4).Get_XYZ() end
    )LUA";
    auth::ModuleManifest manifest;
    expect(manifest.add("LAYER.LUA", source).has_value(), "layering: fixture loads");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
    if (!scripts) { expect(false, "layering: scheduler starts"); return; }
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_globals(scripts.value(), world.host, errors);
    foc::tactical_ai_detail::register_methods(scripts.value(), world.host, errors);
    foc::tactical_ai_detail::register_battle_object_bindings(scripts.value(), world.host, errors);
    foc::tactical_ai_detail::register_tactical_presentation(scripts.value(), world.host, errors);
    expect(errors.empty(), "layering: production bindings register");
    // A second object that cannot move.
    foc::AiType rock; rock.type_id = 4; rock.name = "ROCK";
    world.host->setup.content.types.push_back(rock);
    foc::AiType base; base.type_id = 5; base.name = "BASE"; base.locomotor = true; base.moves = true;
    world.host->setup.content.types.push_back(base);
    // A ship authored with the fighter locomotor (a corvette or a carrier of a mod library): a locomotor behaviour (it can move
    // and hyperspace) that the freestore does not move (no `locomotor` flag), the way a craft is.
    foc::AiType raider; raider.type_id = 6; raider.name = "RAIDER"; raider.moves = true; raider.cancels_hyperspace = true;
    world.host->setup.content.types.push_back(raider);
    world.host->types.clear(); world.host->types_by_name.clear();
    for (const auto& type : world.host->setup.content.types) {
        world.host->types.emplace(type.type_id, &type); world.host->types_by_name.emplace(type.name, &type);
    }
    auto still = world.view->units.front(); still.id = 11; still.type = 4; still.position = {q(5), q(6), q(7)};
    world.view->units.push_back(still);
    auto base_unit = still; base_unit.id = 12; base_unit.type = 5;
    world.view->units.push_back(base_unit);
    auto raider_unit = still; raider_unit.id = 13; raider_unit.type = 6;
    world.view->units.push_back(raider_unit);
    const eawr::platform::ThreadWorkerAdapter executor(1);
    std::uint64_t next_instance = 1, sequence = 0;
    const auto ship = auth::Value{auth::Handle{foc::handle_game_object, 10}};
    const auto fixed = auth::Value{auth::Handle{foc::handle_game_object, 11}};
    struct Outcome {
        std::uint64_t instance{};
        std::vector<auth::ScriptDiagnostic> diagnostics;
        std::vector<auth::ScriptCommand> commands;
        std::vector<auth::ScriptCommand> sounds;
        std::vector<std::uint64_t> new_orders; // EX-31: the units Teleport gave new orders
    };
    const auto call = [&](const char* name, auth::ValueList arguments) {
        Outcome outcome; outcome.instance = next_instance++;
        expect(scripts.value().create_instance(outcome.instance, "LAYER.LUA").has_value(), "layering: call instance");
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, outcome.instance, sequence++};
        event.target = outcome.instance; event.kind = auth::ScriptEvent::Kind::call; event.name = name;
        event.arguments = std::move(arguments);
        expect(scripts.value().submit_event(std::move(event)).has_value(), "layering: call queues");
        if (auto report = scripts.value().service(executor)) {
            outcome.diagnostics = report.value().diagnostics;
            for (const auto& command : report.value().commands) {
                if (command.verb == foc::verb_hide_sound) outcome.sounds.push_back(command);
                else if (is_new_orders(command)) outcome.new_orders.push_back(new_orders_unit(command));
                else outcome.commands.push_back(command);
            }
        } else expect(false, "layering: the call is serviced");
        return outcome;
    };
    const auto number = [&](const Outcome& outcome, std::string_view name) -> std::optional<Real> {
        const auto value = scripts.value().read_global(outcome.instance, name);
        if (!value || !value.value()) return std::nullopt;
        if (const auto* real = std::get_if<Real>(&value.value()->data)) return *real;
        return std::nullopt;
    };
    const auto flag = [&](const Outcome& outcome, std::string_view name) {
        const auto value = scripts.value().read_global(outcome.instance, name);
        return value && value.value() && std::get_if<bool>(&value.value()->data) && std::get<bool>(value.value()->data);
    };
    const auto base_cancel = call("Cancel", {auth::Value{auth::Handle{foc::handle_game_object, 12}}});
    expect(base_cancel.diagnostics.empty() && base_cancel.commands.empty(),
        "TL-17: base locomotor queues no cancellation");
    const auto read = call("Read", {ship});
    expect(read.diagnostics.empty() && number(read, "px") == ai::real(100) && number(read, "py") == ai::real(-200)
        && number(read, "pz") == ai::real(30), "layering: Get_Position answers a wrapper whose Get_XYZ carries z");
    expect(number(read, "cx") == ai::real(3) / ai::real(2) && number(read, "cy") == ai::real(-9) / ai::real(4) && number(read, "cz") == ai::real(7) / ai::real(2),
        "layering: Create_Position holds its three numbers");
    expect(flag(read, "same") && flag(read, "valid"), "layering: positions compare equal by value and are valid");
    // The wrapper survives a save and a restore with its z.
    {
        const auto kept = scripts.value().read_global(read.instance, "kept");
        const auto* before = kept && kept.value() ? std::get_if<auth::Handle>(&kept.value()->data) : nullptr;
        expect(before != nullptr && before->kind == foc::handle_position && before->aux != 0U,
            "layering: a position wrapper keeps z in the handle's third word");
        const auto bytes = scripts.value().save(executor);
        expect(bool(bytes), "layering: the scheduler saves");
        auth::ModuleManifest again;
        expect(again.add("LAYER.LUA", source).has_value(), "layering: restore fixture");
        auto fresh = auth::ScriptScheduler::create(config, std::move(again));
        if (fresh && bytes && before != nullptr) {
            std::vector<eawr::core::Diagnostic> restore_errors;
            foc::tactical_ai_detail::register_globals(fresh.value(), world.host, restore_errors);
            foc::tactical_ai_detail::register_methods(fresh.value(), world.host, restore_errors);
            foc::tactical_ai_detail::register_battle_object_bindings(fresh.value(), world.host, restore_errors);
            foc::tactical_ai_detail::register_tactical_presentation(fresh.value(), world.host, restore_errors);
            expect(fresh.value().load(bytes.value()).has_value(), "layering: the scheduler restores");
            const auto back = fresh.value().read_global(read.instance, "kept");
            const auto* after = back && back.value() ? std::get_if<auth::Handle>(&back.value()->data) : nullptr;
            expect(after != nullptr && *after == *before, "layering: the wrapper's z survives a save and a restore");
            auto resaved = fresh.value().save();
            expect(resaved && resaved.value() == bytes.value(), "layering: canonical restore bytes");
        } else expect(false, "layering: restore scheduler");
    }
    const auto layer = call("Layer", {ship});
    expect(layer.diagnostics.empty() && flag(layer, "done") && layer.commands.size() == 6
        && layer.new_orders == std::vector<std::uint64_t>{10},
        "layering: a layering update queues teleport, two hides, cancel, hyperspace in and selectable");
    expect(layer.sounds.size() == 2, "layering: each member Hide updates attached sound");
    if (layer.commands.size() == 6) {
        std::vector<t::PlayerCommand> decoded;
        for (const auto& request : layer.commands) {
            const auto translated = foc::tactical_ai_detail::translate_order(request);
            expect(translated.has_value(), "layering: each command translates"); if (!translated) return;
            decoded.push_back(t::PlayerCommand{{0, translated.value().issuer, 0}, translated.value().units, translated.value().payload});
        }
        const auto* teleport = std::get_if<t::ScriptTeleportPositionPayload>(&decoded[0].payload);
        expect(teleport != nullptr && teleport->position.x == q(100) && teleport->position.y == q(-200) && teleport->position.z == q(70),
            "layering: Teleport lands at the read position plus the z offset");
        expect(decoded[0].units == std::vector<eawr::sim::EntityId>{10}, "layering: the teleport names the caller");
        const auto* hide = std::get_if<t::ScriptHidePayload>(&decoded[1].payload);
        expect(hide != nullptr && hide->hidden && std::holds_alternative<t::ScriptHidePayload>(decoded[2].payload),
            "layering: Hide(true) twice queues two hides");
        expect(std::holds_alternative<t::ScriptCancelHyperspacePayload>(decoded[3].payload),
            "layering: Cancel_Hyperspace queues the cancel command");
        const auto* hyperspace = std::get_if<t::ScriptHyperspaceInPayload>(&decoded[4].payload);
        expect(hyperspace != nullptr && hyperspace->frames == 1U, "layering: Cinematic_Hyperspace_In carries its delay frames");
        // TL-16: the delay is rounded and carried whole past the arrival's 150 frames (Rebel M07 waits up to 210); a negative
        // delay is none and the longest is 2^31 - 1.
        using Real = eawr::script::numeric::LuaNumber;
        for (const auto& [delay, frames] : std::array<std::pair<Real, std::uint32_t>, 5>{{{Real(210), 210U},
                 {Real(1795) / Real(10), 180U}, {Real(-3), 0U}, {Real(2147483647), 2147483647U}, {Real(std::int64_t{1} << 40), 2147483647U}}}) {
            auto request = layer.commands[4];
            request.arguments[2] = auth::Value::number(delay);
            const auto translated = foc::tactical_ai_detail::translate_order(request);
            const auto* carried = translated ? std::get_if<t::ScriptHyperspaceInPayload>(&translated.value().payload) : nullptr;
            expect(carried != nullptr && carried->frames == frames, "TL-16: Cinematic_Hyperspace_In carries a long delay whole");
        }
        const auto* selectable = std::get_if<t::ScriptSelectablePayload>(&decoded[5].payload);
        expect(selectable != nullptr && selectable->selectable, "layering: Set_Selectable carries its flag");
        t::TacticalSetup layered;
        layered.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 2, t::player_flag_commandable}};
        layered.units = {{10, 1, 2}, {11, 4, 2}};
        for (const auto& command : decoded) {
            expect(!t::human_wire_payload(command.payload), "layering: scripted view and teleport commands are engine-only");
            const auto encoded = t::encode_command_body(command, layered);
            const auto round = encoded ? t::decode_command_body(encoded.value(), layered) : eawr::core::Result<t::PlayerCommand>::failure(encoded.error());
            expect(encoded && round && round.value() == command, "layering: opcodes 44, 45, 47 and 48 round-trip");
        }
    }
    // TL-17 (legacy #8799): the original cancel acts at once, so an arriving ship that cancels and then reads its position
    // reads its arrival's exit (and the layering teleport lands there), not the lane point the completed view still holds.
    // A ship that is not arriving, and a read after a later staged move, answer the view's position.
    for (const bool arriving : {true, false}) {
        if (arriving) world.view->units.front().arrival_exit = eawr::sim::math::Vec3{q(900), q(800), q(0)};
        const auto cancelled = call("Cancelled", {ship});
        world.view->units.front().arrival_exit.reset();
        const auto x = arriving ? 900 : 100, y = arriving ? 800 : -200, z = arriving ? 0 : 30;
        expect(cancelled.diagnostics.empty() && number(cancelled, "before_x") == ai::real(100) && number(cancelled, "after_x") == ai::real(x)
            && number(cancelled, "after_y") == ai::real(y) && number(cancelled, "after_z") == ai::real(z),
            arriving ? "TL-17: Get_Position after a staged Cancel_Hyperspace answers the arrival exit"
                     : "TL-17: a ship that is not arriving keeps its position after Cancel_Hyperspace");
        expect(number(cancelled, "late_x") == ai::real(100), "TL-17: a later staged hyperspace-in ends the exit answer");
        const auto teleport = std::find_if(cancelled.commands.begin(), cancelled.commands.end(),
            [](const auth::ScriptCommand& command) { return command.verb == foc::verb_teleport_position; });
        std::optional<t::ScriptTeleportPositionPayload> point;
        if (teleport != cancelled.commands.end()) {
            if (const auto translated = foc::tactical_ai_detail::translate_order(*teleport))
                if (const auto* payload = std::get_if<t::ScriptTeleportPositionPayload>(&translated.value().payload)) point = *payload;
        }
        expect(point && point->position.x == q(x) && point->position.y == q(y) && point->position.z == q(z + 40),
            "TL-17: the layering teleport after a cancel lands on the exit plus its height");
    }
    const auto to_object = call("Objects", {ship, fixed});
    expect(to_object.diagnostics.empty() && flag(to_object, "object_teleport") && to_object.commands.size() == 1
        && to_object.new_orders == std::vector<std::uint64_t>{10},
        "layering: Teleport also takes an object as its position");
    if (to_object.commands.size() == 1) {
        const auto translated = foc::tactical_ai_detail::translate_order(to_object.commands.front());
        const auto* teleport = translated ? std::get_if<t::ScriptTeleportPositionPayload>(&translated.value().payload) : nullptr;
        expect(teleport != nullptr && teleport->position.x == q(5) && teleport->position.z == q(7), "layering: the object's z is kept");
    }
    const auto bad = [&](const char* function, auth::ValueList arguments, std::string_view method, const char* what) {
        const auto outcome = call(function, std::move(arguments));
        expect(outcome.diagnostics.size() == 1 && outcome.diagnostics.front().message.find(method) != std::string::npos
            && outcome.commands.empty(), what);
    };
    bad("TeleportNone", {ship}, "Teleport", "layering: Teleport needs one argument");
    bad("TeleportTwo", {ship}, "Teleport", "layering: Teleport takes exactly one argument");
    bad("TeleportBad", {ship}, "Teleport", "layering: Teleport needs something it can read a position from");
    bad("FaceNone", {ship}, "Face_Immediate", "immediate facing needs a position");
    bad("FaceBad", {ship}, "Face_Immediate", "immediate facing rejects a non-position");
    {
        const auto outcome = call("ResetCounters", {ship});
        expect(outcome.diagnostics.empty() && outcome.commands.size() == 1, "reset counters ignores extra arguments and queues one command");
        if (outcome.commands.size() == 1) {
            const auto translated = foc::tactical_ai_detail::translate_order(outcome.commands.front());
            expect(translated && std::holds_alternative<t::ScriptResetAbilityCounterPayload>(translated.value().payload),
                "reset counters translates to the script-only command");
        }
    }
    {
        const auto outcome = call("ForceRecharge", {ship});
        expect(outcome.diagnostics.empty() && outcome.commands.size() == 1, "TL-23: scripted recharge queues one order");
        if (outcome.commands.size() == 1) {
            const auto translated = foc::tactical_ai_detail::translate_order(outcome.commands.front());
            const auto* timer = translated ? std::get_if<t::ScriptRechargePayload>(&translated.value().payload) : nullptr;
            expect(timer && !timer->authored && timer->frames == 62, "TC-05: scripted recharge truncates the binary32 product");
        }
    }
    bad("CancelAbilityNone", {ship}, "Cancel_Ability", "ability cancel requires one name");
    bad("CancelAbilityTwo", {ship}, "Cancel_Ability", "ability cancel rejects extra arguments");
    bad("CancelAbility", {ship, auth::Value{true}}, "Cancel_Ability", "ability cancel requires a string");
    bad("CancelAbility", {ship, auth::Value::text("NO_SUCH_ABILITY")}, "Cancel_Ability", "ability cancel rejects an unknown name");
    {
        const auto missing = call("CancelAbility", {ship, auth::Value::text("DEFEND")});
        expect(missing.diagnostics.size() == 1 && missing.commands.empty(), "ability cancel warns when a known ability is absent");
        const auto unmodelled = call("CancelAbility", {ship, auth::Value::text("SHIELD_FLARE")});
        expect(unmodelled.diagnostics.size() == 1 && unmodelled.commands.empty(), "ability cancel reports an authored unmodelled ability");
        const auto outcome = call("ActivateThenCancel", {ship});
        expect(outcome.diagnostics.empty() && outcome.commands.size() == 2, "ability cancel follows an activation in the same turn");
        if (outcome.commands.size() == 2) {
            const auto first = foc::tactical_ai_detail::translate_order(outcome.commands[0]);
            const auto second = foc::tactical_ai_detail::translate_order(outcome.commands[1]);
            const auto* on = first ? std::get_if<t::AbilityPayload>(&first.value().payload) : nullptr;
            const auto* off = second ? std::get_if<t::AbilityPayload>(&second.value().payload) : nullptr;
            expect(on && off && on->ability == t::AbilityKind::turbo && off->ability == t::AbilityKind::turbo
                && on->action == t::AbilityAction::activate && off->action == t::AbilityAction::deactivate,
                "ability cancel preserves the activation and deactivation order");
        }
    }
    for (const auto& [name, args, expected] : std::vector<std::tuple<const char*, auth::ValueList, eawr::sim::math::Vec3>>{
            {"FacePoint", {ship}, {q(9), q(8), q(7)}}, {"FaceObject", {ship, fixed}, {q(5), q(6), q(7)}}}) {
        const auto outcome = call(name, args);
        expect(outcome.diagnostics.empty() && outcome.commands.size() == 1, "immediate facing queues one command");
        if (outcome.commands.size() != 1) continue;
        const auto translated = foc::tactical_ai_detail::translate_order(outcome.commands.front());
        const auto* payload = translated ? std::get_if<t::ScriptFaceImmediatePayload>(&translated.value().payload) : nullptr;
        expect(payload && payload->position == expected, "immediate facing preserves all target coordinates");
    }
    bad("HideNone", {ship}, "Hide", "layering: Hide needs its flag");
    bad("HideBad", {ship}, "Hide", "layering: Hide needs a boolean");
    {
        const auto outcome = call("GlobalHide", {ship});
        expect(outcome.diagnostics.empty() && outcome.commands.size() == 2, "global hide: hide and show queue commands");
        expect(outcome.sounds.size() == 2, "global hide: hide and show update attached sound");
        if (outcome.commands.size() == 2) {
            const auto first = foc::tactical_ai_detail::translate_order(outcome.commands[0]);
            const auto second = foc::tactical_ai_detail::translate_order(outcome.commands[1]);
            const auto* hidden = first ? std::get_if<t::ScriptHidePayload>(&first.value().payload) : nullptr;
            const auto* shown = second ? std::get_if<t::ScriptHidePayload>(&second.value().payload) : nullptr;
            expect(hidden && hidden->hidden && shown && !shown->hidden && first.value().units == std::vector<eawr::sim::EntityId>{10}
                && second.value().units == std::vector<eawr::sim::EntityId>{10}, "global hide: both flags target the object through the member Hide path");
        }
    }
    bad("GlobalHideNone", {ship}, "Hide_Object", "global hide: flag is required");
    {
        const auto outcome = call("GlobalHideBad", {ship});
        expect(outcome.diagnostics.size() == 1 && outcome.commands.size() == 1, "global hide: invalid flag reports an error and defaults to hidden");
    }
    bad("GlobalHideTarget", {}, "Hide_Object", "global hide: target must be an object");
    {
        const auto outcome = call("SubHide", {ship});
        expect(outcome.diagnostics.empty() && outcome.commands.size() == 2, "sub-object hide: hide and show queue presentation commands");
        if (outcome.commands.size() == 2) {
            const auto& first = outcome.commands[0];
            const auto& second = outcome.commands[1];
            expect(first.verb == foc::verb_hide_sub_object && second.verb == foc::verb_hide_sub_object
                && first.arguments.size() == 3 && second.arguments.size() == 3
                && std::get<bool>(first.arguments[1].data) && !std::get<bool>(second.arguments[1].data)
                && std::get<std::string>(first.arguments[2].data) == "Hull", "sub-object hide: preserves the name and hide flag");
        }
    }
    {
        // SSU-12: a script holds a unit it created by its creation reference; the viewer and the sounds know the battle's own ID.
        const auto reference = t::script_creation_namespace | 7U;
        const auto created = auth::Value{auth::Handle{foc::handle_game_object, reference}};
        world.view->script_references = {{reference, 10}};
        world.view->physical_references = {{10, reference}};
        const auto names_battle_unit = [](const std::vector<auth::ScriptCommand>& commands, std::string_view verb) {
            return commands.size() == 2 && std::all_of(commands.begin(), commands.end(), [&](const auth::ScriptCommand& command) {
                const auto* object = command.arguments.empty() ? nullptr : std::get_if<auth::Handle>(&command.arguments[0].data);
                return command.verb == verb && object != nullptr && object->kind == foc::handle_game_object && object->id == 10;
            });
        };
        const auto mesh = call("SubHide", {created});
        expect(mesh.diagnostics.empty() && names_battle_unit(mesh.commands, foc::verb_hide_sub_object),
            "sub-object hide: a created unit is named by its battle ID");
        const auto global = call("GlobalHide", {created});
        expect(global.diagnostics.empty() && global.commands.size() == 2 && names_battle_unit(global.sounds, foc::verb_hide_sound),
            "global hide: a created unit's sound is named by its battle ID");
        const auto member = call("MemberHide", {created});
        expect(member.diagnostics.empty() && member.commands.size() == 2 && names_battle_unit(member.sounds, foc::verb_hide_sound),
            "member hide: a created unit's sound is named by its battle ID");
        world.view->script_references.clear();
        world.view->physical_references.clear();
    }
    bad("SubHideMissing", {ship}, "Hide_Sub_Object", "sub-object hide: name is required");
    bad("SubHideName", {ship}, "Hide_Sub_Object", "sub-object hide: name must be a string");
    {
        const auto bad_flag = call("SubHideBadFlag", {ship});
        expect(bad_flag.diagnostics.size() == 1 && bad_flag.commands.size() == 1
            && std::get<bool>(bad_flag.commands[0].arguments[1].data), "sub-object hide: invalid flag reports and defaults to hidden");
        const auto boolean_flag = call("SubHideBool", {ship});
        expect(boolean_flag.diagnostics.empty() && boolean_flag.commands.size() == 1
            && !std::get<bool>(boolean_flag.commands[0].arguments[1].data), "sub-object hide: boolean superset and ignored extra arguments");
    }
    bad("SelectBad", {ship}, "Set_Selectable", "layering: Set_Selectable needs a boolean");
    bad("SelectNone", {ship}, "Set_Selectable", "layering: Set_Selectable needs its flag");
    bad("SelectTwo", {ship}, "Set_Selectable", "layering: Set_Selectable takes exactly one argument");
    {
        const auto outcome = call("SelectStatic", {fixed});
        expect(outcome.diagnostics.size() == 1 && outcome.diagnostics.front().code == auth::codes::script_warning
            && outcome.diagnostics.front().message.find("not selectable") != std::string::npos && outcome.commands.empty(),
            "layering: an object without the SELECTABLE behaviour warns and changes nothing");
    }
    bad("InNone", {ship}, "Cinematic_Hyperspace_In", "layering: Cinematic_Hyperspace_In needs its delay");
    bad("InBad", {ship}, "Cinematic_Hyperspace_In", "layering: Cinematic_Hyperspace_In needs a number");
    bad("InStatic", {fixed}, "Cinematic_Hyperspace_In", "layering: an object that cannot move cannot hyperspace");
    {
        // TL-16 / TL-17: the fighter locomotor is a locomotor. A layering script switches the ship off, calls this, and switches
        // it back on after the call; a refused call ended the script first and left the ship unselectable, invulnerable and silent
        // (owner report 12-07, a mod library's corvettes and carrier).
        const auto outcome = call("InStatic", {auth::Value{auth::Handle{foc::handle_game_object, 13}}});
        expect(outcome.diagnostics.empty() && outcome.commands.size() == 1,
            "layering: a ship with the fighter locomotor can hyperspace in (no script error, the arrival is queued)");
    }
    bad("PosNone", {}, "Create_Position", "layering: Create_Position needs three numbers");
    bad("PosBad", {}, "Create_Position", "layering: Create_Position needs numbers");
    {
        // A position wrapper waiting in an event argument keeps its z through the scheduler's value codec.
        const auto save_with = [&](std::uint32_t aux) -> std::optional<std::string> {
            auth::ModuleManifest pending;
            if (!pending.add("PENDING.LUA", "function Read(position) end").has_value()) return std::nullopt;
            auto scheduler = auth::ScriptScheduler::create(config, std::move(pending));
            if (!scheduler || !scheduler.value().create_instance(1, "PENDING.LUA").has_value()) return std::nullopt;
            auth::ScriptEvent event;
            event.key = {scheduler.value().completed_tick() + 1, foc::producer_foc_engine, 1, 0};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Read";
            auth::Handle position{foc::handle_position, 0x3f80000040000000ULL, aux};
            event.arguments.push_back(auth::Value{position});
            if (!scheduler.value().submit_event(std::move(event)).has_value()) return std::nullopt;
            auto bytes = scheduler.value().save();
            if (!bytes) return std::nullopt;
            auth::ModuleManifest again;
            if (!again.add("PENDING.LUA", "function Read(position) end").has_value()) return std::nullopt;
            auto fresh = auth::ScriptScheduler::create(config, std::move(again));
            if (!fresh || !fresh.value().load(bytes.value()).has_value()) return std::nullopt;
            auto resaved = fresh.value().save();
            if (!resaved || resaved.value() != bytes.value()) return std::nullopt;
            return bytes.value();
        };
        const auto low = save_with(0x40490fdbU), high = save_with(0x40000000U);
        expect(low && high, "layering: an event carrying a position wrapper saves and restores to the same bytes");
        expect(low && high && *low != *high, "layering: the wrapper's z word is part of a saved event argument");
    }
    {
        // Teleport and Cinematic_Hyperspace_In are script errors in a galactic host.
        World galactic;
        galactic.host->ai_world = std::make_shared<ModeWorld>();
        auth::ModuleManifest modes;
        expect(modes.add("MODE.LUA", "function Go(ship) ship.Teleport(Create_Position(1, 2, 3)) end function Spin(ship) ship.Cinematic_Hyperspace_In(5) end").has_value(), "layering: mode fixture loads");
        auto mode_scripts = auth::ScriptScheduler::create(config, std::move(modes));
        if (mode_scripts) {
            std::vector<eawr::core::Diagnostic> mode_errors;
            foc::tactical_ai_detail::register_globals(mode_scripts.value(), galactic.host, mode_errors);
            foc::tactical_ai_detail::register_methods(mode_scripts.value(), galactic.host, mode_errors);
            std::uint64_t mode_instance = 1, mode_sequence = 0;
            for (const char* name : {"Go", "Spin"}) {
                expect(mode_scripts.value().create_instance(mode_instance, "MODE.LUA").has_value(), "layering: mode instance");
                auth::ScriptEvent event;
                event.key = {mode_scripts.value().completed_tick() + 1, foc::producer_foc_engine, mode_instance, mode_sequence++};
                event.target = mode_instance++; event.kind = auth::ScriptEvent::Kind::call; event.name = name;
                event.arguments.push_back(ship);
                expect(mode_scripts.value().submit_event(std::move(event)).has_value(), "layering: mode call queues");
                const auto report = mode_scripts.value().service(executor);
                expect(report && report.value().diagnostics.size() == 1 && report.value().commands.empty()
                    && report.value().diagnostics.front().message.find("may only be used in") != std::string::npos,
                    "layering: Teleport (tactical modes) and Cinematic_Hyperspace_In (space) are gated by mode");
            }
        } else expect(false, "layering: mode scheduler starts");
    }
    const auto extra = call("PosExtra", {});
    expect(extra.diagnostics.empty() && number(extra, "extra_x") == Real(1) && number(extra, "extra_z") == Real(3),
        "layering: Create_Position ignores extra arguments");
}

// The layering library itself (the MIT fixture under tests/fixtures/lua/eaw-layerz) run against the production bindings:
// several ships of one type are layered in one script instance and their teleports land at heights that vary inside the
// configured range, with no per-library case in the host.
void layering_library_run() {
    namespace t = eawr::sim::tactical;
    const std::string manager = layerz_fixture::layermanager, configuration = layerz_fixture::configuration;
    expect(!manager.empty() && !configuration.empty(), "layering library: the fixture files are present");
    World world;
    const auto q = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    auto ship = world.view->units.front();
    world.view->units.clear();
    constexpr std::uint64_t ship_count = 8;
    for (std::uint64_t index = 0; index < ship_count; ++index) {
        ship.id = 10 + index; ship.position = {q(static_cast<std::int64_t>(index) * 100), q(50), q(0)};
        world.view->units.push_back(ship);
    }
    auth::ModuleManifest manifest;
    expect(manifest.add("LAYER.LUA", R"LUA(
        function LayerAll(a, b, c, d, e, f, g, h)
            local manager = require("eaw-layerz/layermanager")
            for _, ship in ipairs({a, b, c, d, e, f, g, h}) do manager:update_unit_layer(ship) end
            done = true
        end
    )LUA").has_value() && manifest.add("eaw-layerz/layermanager.lua", manager).has_value()
        && manifest.add("eaw-layerz/configuration.lua", configuration).has_value(), "layering library: modules load");
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
    if (!scripts) { expect(false, "layering library: scheduler starts"); return; }
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_globals(scripts.value(), world.host, errors);
    foc::tactical_ai_detail::register_methods(scripts.value(), world.host, errors);
    foc::tactical_ai_detail::register_battle_object_bindings(scripts.value(), world.host, errors);
    expect(errors.empty(), "layering library: production bindings register");
    const eawr::platform::ThreadWorkerAdapter executor(1);
    expect(scripts.value().create_instance(1, "LAYER.LUA").has_value(), "layering library: instance");
    auth::ScriptEvent event;
    event.key = {scripts.value().completed_tick() + 1, foc::producer_foc_engine, 1, 0};
    event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "LayerAll";
    for (std::uint64_t index = 0; index < ship_count; ++index)
        event.arguments.push_back(auth::Value{auth::Handle{foc::handle_game_object, 10 + index}});
    expect(scripts.value().submit_event(std::move(event)).has_value(), "layering library: call queues");
    auto report = scripts.value().service(executor);
    if (!report) { expect(false, "layering library: the call is serviced"); return; }
    for (const auto& diagnostic : report.value().diagnostics)
        expect(diagnostic.code == auth::codes::script_warning || diagnostic.code == auth::codes::unsupported_api,
            "layering library: only the AI-usage notes are raised: " + diagnostic.code + " " + diagnostic.message);
    const auto done = scripts.value().read_global(1, "done");
    expect(done && done.value() && std::get_if<bool>(&done.value()->data) && std::get<bool>(done.value()->data),
        "layering library: every ship is layered without a script error");
    std::set<std::int64_t> heights;
    std::size_t teleports = 0, hyperspace = 0;
    for (const auto& request : report.value().commands) {
        if (request.verb == foc::verb_hide_sound) continue; // presentation requests do not become tactical orders
        if (is_new_orders(request)) continue; // EX-31: the AI engine's operation for Teleport, no tactical order
        const auto translated = foc::tactical_ai_detail::translate_order(request);
        expect(translated.has_value(), "layering library: each command translates"); if (!translated) return;
        if (const auto* teleport = std::get_if<t::ScriptTeleportPositionPayload>(&translated.value().payload)) {
            ++teleports;
            const auto height = teleport->position.z.raw() / eawr::sim::math::Fixed::scale;
            expect(height >= -40 && height <= 40, "layering library: the height stays in the configured range");
            heights.insert(height);
        }
        if (std::holds_alternative<t::ScriptHyperspaceInPayload>(translated.value().payload)) ++hyperspace;
    }
    expect(teleports == ship_count && hyperspace == ship_count, "layering library: one teleport and one hyperspace-in per ship");
    expect(heights.size() >= 3, "layering library: the heights vary between ships of one type");
}

} // namespace foc_contract
