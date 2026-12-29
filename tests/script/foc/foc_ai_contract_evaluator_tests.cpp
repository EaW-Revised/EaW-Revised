// Generic Script_* perception evaluators (#1702, WGA-453, RDP-E09/E10): the synthetic evaluator
// modules below are written for this test; the host knows no module name. They cover a numeric
// result, a non-numeric result, an error, state kept across calls, the cleanup after success and
// failure, the bound player/target, the helper calls a distance evaluator reaches, a module that
// does not load, and the goal pass: a numeric evaluator proposes, a failing one is rejected.

#include "foc_ai_contract_fixtures.hpp"
#include "ai_script_evaluators.hpp"
#include "tactical_ai_internal.hpp"
#include "../../galactic/workshop_mod_folder.hpp"
#include "../../support/env.hpp"
#include "../../support/result.hpp"
#include "eawr/core/text.hpp"
#include "eawr/script/script_text.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/tactical_bridge.hpp"
#include "eawr/script/numeric/binary64.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace foc_contract {

namespace {

using eawr::script::foc::tactical_ai_detail::ScriptEvaluators;

std::map<std::string, std::string> corpus() {
    const std::string base = "require(\"PGBaseDefinitions\")\n";
    return {
        // The library chain the evaluators require: the cleanup entry point the engine calls.
        {"Data/Scripts/Library/PGBaseDefinitions.lua",
            "function Evaluator_Clean_Up()\n  Target = nil\n  PlayerObject = nil\n  if Clean_Up then Clean_Up() end\nend\n"},
        {"Data/Scripts/Evaluators/Sum.lua", base + "function Evaluate(a, b) return a + b end\n"},
        {"Data/Scripts/Evaluators/Words.lua", base + "function Evaluate(word) return word end\n"},
        {"Data/Scripts/Evaluators/Boom.lua", base + "function Evaluate() error('boom') end\n"},
        {"Data/Scripts/Evaluators/Echo.lua", base +
            "function Evaluate(v)\n  if type(v) == 'number' then return 1 end\n  return 2\nend\n"},
        {"Data/Scripts/Evaluators/Zero.lua", base + "function Evaluate() return 0 end\n"},
        {"Data/Scripts/Evaluators/Counter.lua", base +
            "calls = 0\ncleaned = 0\n"
            "function Evaluate(tag)\n  if tag == 'FAIL' or tag == 'fail' then error('counter failure') end\n  calls = calls + 1\n  return calls * 100 + cleaned\nend\n"
            "function Clean_Up() cleaned = cleaned + 1 end\n"},
        {"Data/Scripts/Evaluators/Bound.lua", base +
            "function Evaluate() local flag = 0\n  if Target then flag = 1 end\n  return PlayerObject.Get_ID() * 1000 + flag\nend\n"},
        {"Data/Scripts/Evaluators/Reach.lua", base +
            "function Evaluate()\n  local station = PlayerObject.Get_Space_Station()\n  return Target.Get_Distance(station.Get_Position())\nend\n"},
        {"Data/Scripts/Evaluators/Broken.lua", "this is not lua (\n"},
        // A cache write of a table, as the mounted Remake team helper makes: refused everywhere (L-55), not a failure.
        {"Data/Scripts/Evaluators/TableCache.lua", base +
            "function Evaluate()\n  GlobalValue.Set('Teams', {1, 2})\n  return 7\nend\n"},
        // The shape of the mounted Remake team count: the distinct teams of the players, read through Get_Team and
        // cached with a table write. Written for this test.
        {"Data/Scripts/Evaluators/TeamCount.lua", base +
            "function Evaluate()\n  local seen = {}\n  local teams = {}\n  local count = 0\n"
            "  for _, name in pairs({'REBEL', 'EMPIRE', 'NO_SUCH_FACTION'}) do\n"
            "    local player = Find_Player(name)\n"
            "    if player then\n      local team = player.Get_Team()\n"
            "      if not seen[team] then\n        seen[team] = true\n        count = count + 1\n        table.insert(teams, team)\n      end\n    end\n  end\n"
            "  GlobalValue.Set('Teams', teams)\n  return count\nend\n"},
        // Asks for a faction no content defines when told to (WST-92: a script error that ends the script).
        {"Data/Scripts/Evaluators/Lost.lua", base +
            "calls = 0\nfunction Evaluate(tag)\n  calls = calls + 1\n"
            "  if string.lower(tag) == 'lost' then Find_Player('NO_SUCH_FACTION') end\n  return calls\nend\n"},
        // A scalar write is still a command an evaluator may not issue.
        {"Data/Scripts/Evaluators/ScalarWrite.lua", base +
            "function Evaluate()\n  GlobalValue.Set('Count', 5)\n  return 7\nend\n"},
        // Not directly under the evaluator directory, and not Lua: never evaluators.
        {"Data/Scripts/Evaluators/Sub/Deep.lua", "function Evaluate() return 1 end\n"},
        {"Data/Scripts/Evaluators/Notes.txt", "not a module\n"},
    };
}

constexpr char equations_xml[] =
    "<Root>"
    "<SumEq>Script_Sum.Evaluate{Parameter_Script_Number = 2, Parameter_Script_Number = 3}</SumEq>"
    "<WordsEq>Script_Words.Evaluate{Parameter_Script_String = \"hello\"}</WordsEq>"
    "<BoomEq>Script_Boom.Evaluate</BoomEq>"
    "<EchoNum>Script_Echo.Evaluate{Parameter_Script_Number = 1}</EchoNum>"
    "<EchoStr>Script_Echo.Evaluate{Parameter_Script_String = \"1\"}</EchoStr>"
    "<ZeroEq>Script_Zero.Evaluate</ZeroEq>"
    "<CountA>Script_Counter.Evaluate{Parameter_Script_String = \"a\"}</CountA>"
    "<CountB>Script_Counter.Evaluate{Parameter_Script_String = \"b\"}</CountB>"
    "<CountC>Script_Counter.Evaluate{Parameter_Script_String = \"c\"}</CountC>"
    "<CountFail>Script_Counter.Evaluate{Parameter_Script_String = \"fail\"}</CountFail>"
    "<BoundEq>Script_Bound.Evaluate</BoundEq>"
    "<ReachEq>Script_Reach.Evaluate</ReachEq>"
    "<BrokenEq>Script_Broken.Evaluate</BrokenEq>"
    "<TableCacheEq>Script_TableCache.Evaluate</TableCacheEq>"
    "<ScalarWriteEq>Script_ScalarWrite.Evaluate</ScalarWriteEq>"
    "<TeamCountEq>Script_TeamCount.Evaluate</TeamCountEq>"
    "<LostEq>Script_Lost.Evaluate{Parameter_Script_String = \"lost\"}</LostEq>"
    "<LostA>Script_Lost.Evaluate{Parameter_Script_String = \"a\"}</LostA>"
    "<LostB>Script_Lost.Evaluate{Parameter_Script_String = \"b\"}</LostB>"
    "<LostC>Script_Lost.Evaluate{Parameter_Script_String = \"c\"}</LostC>"
    "<MissingEq>Script_Nope.Evaluate</MissingEq>"
    "<DeepEq>Script_Deep.Evaluate</DeepEq>"
    "</Root>";

struct EvaluatorRig {
    World world;
    std::unique_ptr<ai::Engine> engine;
    std::shared_ptr<ScriptEvaluators> evaluators;

    EvaluatorRig() {
        namespace m = eawr::sim::math;
        foc::AiType station;
        station.type_id = 2; station.name = "STATION"; station.unit_ai = true; station.star_base = true;
        world.host->setup.content.types.push_back(station);
        world.host->types.clear();
        world.host->types_by_name.clear();
        for (const foc::AiType& entry : world.host->setup.content.types) {
            world.host->types.emplace(entry.type_id, &entry);
            world.host->types_by_name.emplace(entry.name, &entry);
        }
        const auto fixed = [](int value) { return m::Fixed::from_integer(value).value(); };
        ai::ViewUnit home;
        home.id = 20; home.type = 2; home.owner = 2; home.visible_to = 3;
        home.position = {fixed(30), fixed(40), fixed(0)};
        world.view->units.push_back(home);
        ai::AiData data;
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
        auto equations = ai::EquationSet::parse({{"evaluators.xml", equations_xml}}, converters);
        expect(equations.has_value(), "WGA-453: the evaluator equations parse");
        if (equations) data.equations = std::move(equations).value();
        engine = std::make_unique<ai::Engine>(world.host, std::move(data), std::vector<ai::PlanDef>{});
        world.host->engine = engine.get();
        auto made = ScriptEvaluators::create(world.host, corpus());
        expect(made.has_value(), "WGA-453: the evaluator host starts");
        if (made) evaluators = std::move(made).value();
        engine->attach_script_evaluators(evaluators);
        ai::EngineContractAccess::target_fixture(*engine, 1, 10);
    }
    std::optional<Real> eval(const char* equation, const tactical::PlayerId player = 2, const bool with_target = true) {
        return engine->evaluate(equation, player, with_target ? engine->target(1) : nullptr);
    }
};

// One run of the whole scripted sequence; the results must not depend on anything but the inputs.
std::vector<std::optional<Real>> sequence() {
    EvaluatorRig rig;
    std::vector<std::optional<Real>> out;
    for (const char* name : {"SumEq", "WordsEq", "BoomEq", "ZeroEq", "CountA", "CountB", "CountFail", "CountC",
             "BoundEq", "ReachEq", "BrokenEq", "MissingEq", "DeepEq"}) {
        out.push_back(rig.eval(name));
    }
    out.push_back(rig.eval("ReachEq", 1));
    out.push_back(rig.eval("BoundEq", 1, false));
    return out;
}

void numeric_and_failures() {
    EvaluatorRig rig;
    if (!rig.evaluators) return;
    const auto names = rig.evaluators->names();
    expect(names == std::vector<std::string>({"BOOM", "BOUND", "BROKEN", "COUNTER", "ECHO", "LOST", "REACH", "SCALARWRITE", "SUM", "TABLECACHE", "TEAMCOUNT", "WORDS", "ZERO"}),
        "WGA-453: the catalogue is the Lua modules directly under the evaluator directory");
    expect(rig.evaluators->known("SUM") && rig.evaluators->known("BROKEN") && !rig.evaluators->known("DEEP")
        && !rig.evaluators->known("NOTES"), "WGA-453: nested files and non-Lua files are not evaluators");
    expect(rig.eval("SumEq") == ai::real(5), "WGA-453: a numeric result succeeds, with the script parameters as arguments");
    expect(!rig.eval("WordsEq").has_value(), "WGA-453: a non-numeric result is a failure, not a value");
    expect(!rig.eval("BoomEq").has_value(), "WGA-453: an error is a failure, not zero");
    expect(rig.eval("ZeroEq") == ai::real(0), "WGA-453: a numeric zero is a result");
    expect(!rig.eval("MissingEq").has_value(), "WGA-453: a module the corpus does not supply is a failure");
    expect(!rig.eval("DeepEq").has_value(), "WGA-453: a module outside the evaluator directory is a failure");
    expect(!rig.eval("BrokenEq").has_value() && !rig.eval("BrokenEq").has_value(),
        "WGA-453: a module that does not load fails every lookup");
    expect(rig.eval("SumEq") == ai::real(5), "WGA-453: one broken module leaves the others working");
    // RGC-211: the refused table write is dropped and the evaluation keeps its value; any other command still fails it.
    expect(rig.eval("TableCacheEq") == ai::real(7) && rig.eval("TableCacheEq", 1) == ai::real(7),
        "RGC-211: an evaluator's refused GlobalValue.Set of a table does not fail the evaluation");
    expect(rig.eval("TeamCountEq") == ai::real(2),
        "RGC-210/211: a team count built from Get_Team and cached with a table write evaluates (two teams in the fixture)");
    expect(!rig.eval("ScalarWriteEq").has_value(), "RGC-211: a scalar GlobalValue.Set from an evaluator is still a command and fails it");
}

void retained_state_and_cleanup() {
    EvaluatorRig rig;
    if (!rig.evaluators) return;
    expect(rig.eval("CountA") == ai::real(100), "WGA-453: the first call runs on the loaded script state");
    expect(rig.eval("CountB") == ai::real(201), "WGA-453: script state and the cleanup of the previous call persist");
    const auto before = rig.evaluators->stats().calls;
    expect(rig.eval("CountA") == ai::real(100) && rig.evaluators->stats().memo_hits == 1
        && rig.evaluators->stats().calls == before + 1,
        "perf: an identical lookup on one completed view is answered once (memo), not re-run");
    expect(!rig.eval("CountFail").has_value(), "WGA-453: the failing call has no value");
    expect(rig.eval("CountC") == ai::real(303),
        "WGA-453: the cleanup also runs after a failed Evaluate (Evaluate ran for a, b, c; Evaluator_Clean_Up ran after a, b and the failed call: 3*100+3)");
}

void script_error_fails_one_lookup() {
    // PE-29, WST-92: a host call's script error ends the evaluator's script, but only that lookup fails. The next lookup loads
    // the module again, with fresh globals, for the same and for another player.
    EvaluatorRig rig;
    if (!rig.evaluators) return;
    rig.world.host->setup.faction_names = {"REBEL", "EMPIRE"};
    expect(rig.eval("LostA") == ai::real(1) && rig.eval("LostB") == ai::real(2), "PE-29: the evaluator keeps its state while nothing fails");
    expect(!rig.eval("LostEq").has_value(), "PE-29: a lookup that asks for an unknown faction fails");
    expect(rig.eval("LostC") == ai::real(1), "PE-29: the next lookup of the module answers, from a fresh load");
    expect(rig.eval("LostC", 1) == ai::real(2), "PE-29: so does another player's");
    expect(rig.eval("SumEq") == ai::real(5), "PE-29: the other modules are untouched");
}

void evaluator_phase_rollback() {
    using eawr::testing::must;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        EvaluatorRig rig, oracle;
        for (auto* owner : {&rig, &oracle}) owner->world.host->setup.faction_names = {"REBEL", "EMPIRE"};
        expect(rig.eval("CountA") == ai::real(100) && oracle.eval("CountA") == ai::real(100), "evaluator phase begins with actual retained Lua globals");
        const auto original_view = rig.world.view; const auto before = rig.evaluators->stats();
        const auto work = [](EvaluatorRig& owner) {
            std::vector<std::optional<Real>> values{owner.eval("CountB"), owner.eval("BoundEq"), owner.eval("BrokenEq"),
                owner.eval("LostA"), owner.eval("LostEq"), owner.eval("LostB")};
            auto next = std::make_shared<ai::WorldView>(*owner.world.view); ++next->tick;
            owner.world.view = next; owner.world.host->view = next;
            values.push_back(owner.eval("CountC"));
            return values;
        };
        const auto expected = work(oracle);
        for (const bool throws : {false, true}) for (const bool mutate : {false, true}) {
            auto phase = must(rig.evaluators->begin_phase(executor));
            expect(phase->retained_modules() == 0 && !rig.evaluators->begin_phase(executor), "evaluator phase retains no modules until first write and refuses nesting");
            bool failed{};
            try {
                const auto injected = [&]() -> eawr::core::Result<void> {
                    if (mutate) {
                        expect(work(rig) == expected && phase->retained_modules() > 0, "speculative evaluator calls retain changed module headers and original counter globals");
                    }
                    if (throws) throw std::runtime_error("injected evaluator phase fault");
                    eawr::core::Diagnostic error; error.code = "INJECTED"; return eawr::core::Result<void>::failure(std::move(error));
                }();
                failed = !injected;
            } catch (const std::runtime_error&) { failed = true; }
            expect(failed, "evaluator Result/exception fault reached before/after mutation");
            rig.world.view = original_view; rig.world.host->view = original_view;
            must(phase->rollback());
            expect(rig.evaluators->stats() == before, "evaluator rollback restores exact report counters, module fault state and private clock");
        }
        auto phase = must(rig.evaluators->begin_phase(executor));
        expect(work(rig) == expected, "evaluator retry equals independent uninterrupted Lua state and cleanup sequence");
        must(phase->commit());
        expect(rig.evaluators->stats() == oracle.evaluators->stats(), "evaluator retry publishes each call and module load once");
        { auto abandoned = must(rig.evaluators->begin_phase(executor)); static_cast<void>(abandoned); }
        bool refused{};
        try { (void)rig.eval("CountA"); } catch (const eawr::script::foc::tactical_ai_detail::EvaluatorInfrastructureError&) { refused = true; }
        expect(refused, "abandoned evaluator phase fails closed as infrastructure");
    }
}

void memo_key_is_typed() {
    EvaluatorRig rig;
    if (!rig.evaluators) return;
    expect(rig.eval("EchoNum") == ai::real(1), "perf: a number parameter reaches Lua as a number");
    expect(rig.eval("EchoStr") == ai::real(2) && rig.evaluators->stats().memo_hits == 0,
        "perf: number 1 and string \"1\" are different memo keys; the second lookup runs Evaluate");
}

void bound_context_and_helpers() {
    EvaluatorRig rig;
    if (!rig.evaluators) return;
    expect(rig.eval("BoundEq", 2) == ai::real(2001), "WGA-453: PlayerObject is the context player and Target the context target");
    expect(rig.eval("BoundEq", 1, false) == ai::real(1000), "WGA-453: without a context target Target is nil");
    expect(rig.eval("ReachEq", 2) == ai::real(50),
        "helpers: Get_Space_Station, Get_Position and Target.Get_Distance(position) measure the station distance");
    expect(!rig.eval("ReachEq", 1).has_value(),
        "WGA-453: a player without a station fails the distance lookup instead of answering zero");
}

void serial_only() {
    EvaluatorRig rig;
    if (!rig.evaluators) return;
    rig.world.host->script_service_active.store(true);
    expect(!rig.eval("SumEq").has_value(), "perf: evaluators refuse inside the partitioned script service");
    rig.world.host->script_service_active.store(false);
    expect(rig.eval("SumEq") == ai::real(5), "perf: evaluators answer again in the serial AI turn");
}

// FH-14 / FSC-94 (FD-86): a freestore's perception that reaches a Script_ module answers the module's value in the
// same call (the original evaluates it synchronously), because the freestores run alone before the partitioned script
// service. Before FH-14 the call was refused there and the freestore read 0. Two players; a plain perception beside the
// script one; player 2's freestore stops being due after its first pass. Values, retained evaluator state (outside the
// state hash) and hashes agree on 1/2/4/8 workers.
void freestore_script_perception() {
    std::vector<std::string> golden;
    std::vector<std::optional<Real>> golden_values;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        foc::AiSetup ai_setup;
        ai_setup.players = {{1, "SYNTHETIC", false, true, ""}, {2, "SYNTHETIC", false, true, ""}};
        ai_setup.freestore_module = "Data/Scripts/FreeStore/EvalFree.lua";
        ai_setup.bounds = foc::AiBounds{eawr::script::numeric::LuaNumber(-1000), eawr::script::numeric::LuaNumber(1000),
            eawr::script::numeric::LuaNumber(1000), eawr::script::numeric::LuaNumber(-1000)};
        ai_setup.xml = {{"data/xml/gameconstants.xml", "<Root/>"},
            {"data/xml/ai/perceptualequations/freestoreprobe.xml",
                "<Root><SumEq>Script_Sum.Evaluate{Parameter_Script_Number = 2, Parameter_Script_Number = 3}</SumEq>"
                "<CountEq>Script_Counter.Evaluate{Parameter_Script_String = \"x\"}</CountEq><PlainEq>7</PlainEq></Root>"}};
        std::map<std::string, std::string> modules = corpus();
        modules["Data/Scripts/FreeStore/EvalFree.lua"] =
            "function Base_Definitions() ServiceRate=0; UnitServiceRate=0; seen=-1; counted=-1; plain=-1; passes=0 end\n"
            "function main() while true do passes=passes+1\n"
            "  seen=EvaluatePerception(\"SumEq\", PlayerObject); counted=EvaluatePerception(\"CountEq\", PlayerObject)\n"
            "  plain=EvaluatePerception(\"PlainEq\", PlayerObject)\n"
            "  if PlayerObject.Get_ID() == 2 then ServiceRate=1000 end\n"
            "  coroutine.yield(true) end end\n";
        modules["Data/Scripts/Library/PGAICommands.lua"] = "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end";
        for (const auto name : {"PGCommands", "PGBase", "PGDebug", "PGEvents", "PGTaskForce"})
            modules.emplace(std::string("Data/Scripts/Library/") + name + ".lua", "");
        tactical::TacticalSetup setup;
        setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
        auto world = tactical::TacticalSession::create(setup);
        expect(world.has_value(), "FH-14: synthetic world creates");
        if (!world) return;
        auto session = foc::create_session(std::move(world).value(), ai_setup, modules);
        expect(session.has_value(), "FH-14: freestore evaluator session starts");
        if (!session) return;
        std::vector<std::string> hashes;
        bool refused = false;
        for (unsigned frame = 1; frame <= 4; ++frame) {
            auto tick = session.value().step(executor);
            expect(tick.has_value(), "FH-14: freestore evaluator turn completes");
            if (!tick) return;
            hashes.push_back(tick.value().state_sha256);
            for (const auto& diagnostic : tick.value().scripts.diagnostics)
                refused = refused || diagnostic.message.find("EvaluatePerception(") != std::string::npos;
        }
        expect(!refused, "FH-14: no freestore perception reports a failure");
        auto saved = session.value().save_scripts();
        auto inspector = foc::prepare_session(ai_setup, modules);
        expect(saved && inspector && inspector.value().scripts.load(saved.value().scheduler), "FH-14: freestore state saves");
        if (!saved || !inspector) return;
        std::vector<std::optional<Real>> values;
        for (const tactical::PlayerId id : {tactical::PlayerId{1}, tactical::PlayerId{2}}) {
            const auto read = [&](const char* name) -> std::optional<Real> {
                auto value = inspector.value().scripts.read_global(foc::freestore_instance(id), name);
                if (!value || !value.value()) return std::nullopt;
                const auto* real = std::get_if<Real>(&value.value()->data);
                return real ? std::optional<Real>(*real) : std::nullopt;
            };
            const auto passes = read("passes");
            expect(passes && *passes > ai::real(0), "FH-14: the freestore ran");
            expect(read("seen") == ai::real(5), "FH-14: a freestore Script_ perception answers the module's value");
            const auto counted = read("counted");
            expect(counted && *counted > ai::real(0), "FH-14: the module keeps its retained state across freestore calls");
            expect(read("plain") == ai::real(7), "FSC-94: a plain perception beside it is unchanged");
            for (const char* name : {"passes", "seen", "counted", "plain"}) values.push_back(read(name));
        }
        expect(values[0] && values[4] && *values[4] < *values[0],
            "FSC-94: player 2's freestore, no longer due, makes fewer passes than player 1's");
        if (golden.empty()) { golden = hashes; golden_values = values; }
        else {
            expect(golden == hashes, "FH-14: freestore evaluator hashes equal on 1/2/4/8 workers");
            expect(golden_values == values, "FSC-94: freestore values and retained evaluator results equal on 1/2/4/8 workers");
        }
    }
}

// #9731 (FD-86): a Script_ evaluator term reached from a PLAN thread (the partitioned script service) answers the module's
// value in the same service. The thread suspends at EvaluatePerception, the scheduler runs the call serially after the
// partition, in ascending instance order, with the evaluators admitted, and resumes the thread with the value: three plan
// instances reach three counter lookups and see 100, 201, 302 in that order; a repeated lookup is a memo hit; a failing module
// answers 0 with one counted failure (PE-30), as in the serial turn; a pcall'd call in the thread's tail runs in the same
// serial scope. Without the option the same threads get today's refusal. Results, diagnostics, evaluator state and hashes
// are equal on 1/2/4/8 workers.
void plan_thread_script_perception() {
    namespace auth = eawr::script::authoritative;
    struct Outcome {
        std::vector<std::string> values;
        std::string digest;
        ScriptEvaluators::Stats stats;
        std::size_t diagnostics{};
        std::size_t unavailable{};
        bool script_service_active{};
    };
    const auto run = [](const bool continuation, const std::size_t workers) -> std::optional<Outcome> {
        EvaluatorRig rig;
        if (!rig.evaluators) return std::nullopt;
        auth::ModuleManifest manifest;
        const std::map<std::uint64_t, std::string> equation{{1, "CountA"}, {2, "CountB"}, {3, "CountC"}};
        for (const auto& [id, name] : equation) {
            expect(manifest.add("P" + std::to_string(id) + ".LUA",
                "function Main()\n"
                "  V = EvaluatePerception('" + name + "', Find_Player('REBEL'))\n"
                "  Mid = 1\n"
                "  W = EvaluatePerception('" + name + "', Find_Player('REBEL'))\n"
                "  local ok, answer = pcall(EvaluatePerception, 'SumEq', Find_Player('REBEL'))\n"
                "  P = answer\n"
                "  Boom = EvaluatePerception('BoomEq', Find_Player('REBEL'))\n"
                "  Done = 1\n"
                "end\nCreate_Thread('Main')\n").has_value(), "FD-86: plan module loads");
        }
        auth::SessionConfig config;
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        expect(scripts.has_value(), "FD-86: plan scheduler starts");
        if (!scripts) return std::nullopt;
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(), rig.world.host, errors);
        expect(errors.empty(), "FD-86: plan bindings register");
        for (const auto& [id, name] : equation) {
            static_cast<void>(name);
            expect(scripts.value().create_instance(id, "P" + std::to_string(id) + ".LUA").has_value(), "FD-86: plan instance starts");
        }
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auth::ServiceOptions options;
        if (continuation) options.serial_continuation = [](std::uint64_t) { return true; };
        options.serial_scope = [host = rig.world.host](bool serial) { host->script_service_active.store(!serial); };
        rig.world.host->script_service_active.store(true);
        auto report = scripts.value().service(executor, options);
        expect(report.has_value(), "FD-86: the plan service completes");
        if (!report) return std::nullopt;
        Outcome outcome;
        outcome.script_service_active = rig.world.host->script_service_active.load();
        outcome.diagnostics = report.value().diagnostics.size();
        for (const auto& diagnostic : report.value().diagnostics) {
            if (diagnostic.message.find("perception unavailable") != std::string::npos) ++outcome.unavailable;
        }
        for (const auto& [id, name] : equation) {
            static_cast<void>(name);
            for (const char* global : {"V", "Mid", "W", "P", "Boom", "Done"}) {
                const auto value = scripts.value().read_global(id, global);
                std::string text = "-";
                if (value && value.value()) {
                    if (const auto* number = std::get_if<Real>(&value.value()->data)) text = std::to_string(static_cast<long long>(eawr::script::numeric::binary64::to_int64_truncate(number->repr)));
                }
                outcome.values.push_back(std::to_string(id) + "." + global + "=" + text);
            }
        }
        outcome.digest = scripts.value().state_digest();
        outcome.stats = rig.evaluators->stats();
        return outcome;
    };
    const auto refused = run(false, 1);
    expect(refused && refused->values[0] == "1.V=0" && refused->values[6] == "2.V=0" && refused->unavailable == 0 && refused->script_service_active,
        "FD-86: without the option a plan thread gets today's refusal (0 and a failure report)");
    std::optional<Outcome> golden;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const auto outcome = run(true, workers);
        expect(outcome.has_value(), "FD-86: the continuation run completes");
        if (!outcome) continue;
        const std::vector<std::string> expected{
            "1.V=100", "1.Mid=1", "1.W=100", "1.P=5", "1.Boom=0", "1.Done=1",
            "2.V=201", "2.Mid=1", "2.W=201", "2.P=5", "2.Boom=0", "2.Done=1",
            "3.V=302", "3.Mid=1", "3.W=302", "3.P=5", "3.Boom=0", "3.Done=1"};
        expect(outcome->values == expected, "FD-86: plan threads continue with the module's value in the same service, ascending by instance:\n"
            + [&] { std::string rows; for (const auto& row : outcome->values) rows += row + " "; return rows; }());
        expect(outcome->diagnostics == 3 && outcome->unavailable == 0, "FD-86: only the failing module reports (one counted failure per plan), no refusal");
        expect(outcome->stats.memo_hits >= 3, "FD-86: a repeated lookup in the round is a memo hit");
        expect(outcome->script_service_active, "FD-86: the host's partitioned-service flag is restored after the round");
        if (!golden) golden = outcome;
        else {
            expect(golden->values == outcome->values && golden->digest == outcome->digest && golden->stats == outcome->stats,
                "FD-86: values, hashes and evaluator state equal on 1/2/4/8 workers");
        }
    }
}

// #11904 (WBP-42, TL-29): a build pad's own script asks what stands on the pad and switches that object's fire and reveal, in
// its object turn. The pad is empty first (nil, one credit per question), then holds the structure that player 1 builds.
void object_turn_pad_contents() {
    namespace m = eawr::sim::math;
    const auto whole = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    constexpr tactical::TypeId pad_type = 20, building = 30, satellite = 40;
    struct Outcome { std::vector<std::string> hashes; std::vector<tactical::PlayerCommand> commands; std::size_t diagnostics{}; std::int64_t paid{}; eawr::sim::EntityId child{}; };
    const auto run = [&](const std::size_t workers) -> std::optional<Outcome> {
        tactical::TacticalSetup setup;
        setup.seed = 11904;
        setup.players = {{1, 1, 100, tactical::player_flag_commandable}, {3, 3, 300, 0}};
        setup.units = {{1, pad_type, 1}};
        tactical::TacticalContent content;
        auto& rules = content.economy;
        rules.players = {{1, whole(1000), 20, false}, {3, whole(1000), 20}};
        rules.menus = {{pad_type, 100, {{building, tactical::BuildKind::structure, tactical::BuildQueue::units, whole(100), 30, 30, 0, true}}, 0, false}};
        rules.pads.neutral = 3;
        rules.pads.capture = {{pad_type, whole(100), whole(1), {100}, false, true, true}};
        rules.pads.construction = {{building, satellite, whole(100), 1, 1}};
        rules.pads.influence = {{pad_type, false}, {building, false}, {satellite, false}};
        for (const auto type : {pad_type, building, satellite}) {
            tactical::DurabilityProfile profile;
            profile.type_id = type;
            profile.max_hull = whole(300);
            content.durability.profiles.push_back(profile);
            content.sensors.push_back({type, whole(500)});
        }
        foc::AiSetup ai_setup;
        ai_setup.seed = setup.seed;
        ai_setup.players = {{1, "EMPIRE", false, false, ""}, {3, "NEUTRAL", true, false, ""}};
        for (const auto& [id, name, script] : std::vector<std::tuple<tactical::TypeId, const char*, const char*>>{
                 {pad_type, "PAD", "OBJ_PAD"}, {building, "UC", ""}, {satellite, "SATELLITE", ""}}) {
            foc::AiType type;
            type.type_id = id;
            type.name = name;
            type.lua_script = script;
            ai_setup.content.types.push_back(type);
        }
        std::map<std::string, std::string> modules = corpus();
        for (const auto name : {"PGCommands", "PGBase", "PGDebug", "PGEvents", "PGTaskForce"})
            modules.emplace(std::string("Data/Scripts/Library/") + name + ".lua", "");
        modules["Data/Scripts/Library/PGAICommands.lua"] = "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end";
        modules["Data/Scripts/GameObject/OBJ_PAD.lua"] =
            "function Base_Definitions() ServiceRate=0; LastService=0; done=false end\n"
            "function main()\n  while true do\n    if not done then\n"
            "      local child = Object.Get_Build_Pad_Contents()\n      local owner = Object.Get_Owner()\n"
            "      if child == nil then\n        owner.Give_Money(-1)\n      else\n        done = true\n"
            "        child.Prevent_All_Fire(true)\n        child.Enable_Behavior(24, false)\n        owner.Give_Money(-500)\n      end\n"
            "    end\n    coroutine.yield(true)\n  end\nend\n";
        auto world = tactical::TacticalSession::create(setup, content);
        expect(world.has_value(), "WBP-42: the pad world creates");
        if (!world) return std::nullopt;
        auto session = foc::create_session(std::move(world).value(), ai_setup, modules);
        expect(session.has_value(), "WBP-42: the pad script session creates");
        if (!session) { std::cerr << session.error().message << '\n'; return std::nullopt; }
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        Outcome out;
        for (unsigned frame = 0; frame < 20; ++frame) {
            const std::array build{tactical::PlayerCommand{{frame, 1, 1}, {1}, tactical::PadBuildPayload{building}}};
            auto tick = frame == 5 ? session.value().step(executor, build) : session.value().step(executor);
            expect(tick.has_value(), "WBP-42: the pad's turn completes");
            if (!tick) { std::cerr << tick.error().message << '\n'; return std::nullopt; }
            out.hashes.push_back(tick.value().state_sha256);
            for (const auto& diagnostic : tick.value().scripts.diagnostics) {
                ++out.diagnostics;
                std::cerr << "WBP-42: unexpected diagnostic: " << diagnostic.code << ' ' << diagnostic.message << '\n';
            }
        }
        const auto& last = session.value().world();
        out.commands = last.record().commands;
        out.paid = 1000 - last.ledgers().front().credits.raw() / whole(1).raw();
        if (const auto pad = last.pads().find(1); pad != last.pads().end())
            out.child = pad->second.constructed != 0 ? pad->second.constructed : pad->second.under_construction;
        return out;
    };
    std::optional<Outcome> golden;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const auto outcome = run(workers);
        expect(outcome.has_value(), "WBP-42: the run completes");
        if (!outcome) continue;
        expect(outcome->diagnostics == 0, "WBP-42: the pad's questions raise no diagnostic");
        const auto sent = [&](const auto& matches) {
            return std::count_if(outcome->commands.begin(), outcome->commands.end(), [&](const tactical::PlayerCommand& command) {
                return command.units == std::vector<eawr::sim::EntityId>{outcome->child} && matches(command.payload);
            });
        };
        expect(outcome->child != 0 && sent([](const auto& payload) { return payload == tactical::CommandPayload{tactical::ScriptHoldFirePayload{true}}; }) == 1
                && sent([](const auto& payload) {
                    return payload == tactical::CommandPayload{tactical::ScriptEnableBehaviorPayload{tactical::script_behavior_reveal, false}};
                }) == 1,
            "TL-29: the pad's script holds the fire of the object on the pad and switches its reveal off, once each");
        // 100 for the structure, 500 for the answer and one for every question the empty pad answered nil.
        expect(outcome->paid > 600 && outcome->paid <= 610, "WBP-42: an empty pad answers nil and an occupied one its child (paid "
            + std::to_string(outcome->paid) + ")");
        if (!golden) golden = outcome;
        else expect(golden->hashes == outcome->hashes && golden->paid == outcome->paid && golden->commands == outcome->commands,
            "WBP-42: hashes and commands equal on 1/2/4/8 workers");
    }
}

} // namespace

// #11904: the pad script of an installed mod (workshop 1397421866), unmodified, on a synthetic campaign battle. It switches the
// satellite on its pad off, asks who defends and how old the battle is, and then either switches it on again (its owner defends,
// or the battle is old) or replaces pad and satellite by a neutral pad. The satellite is built during the battle here (the mod
// expects one from an earlier battle), so the test lets the script wait for the finished one first.
int installed_mod_pad_script(const std::string& id) {
    namespace m = eawr::sim::math;
    const auto root = eawr::testing::game_root();
    if (!root) return eawr::testing::skip_installed("SKIPPED: set EAWR_EAW_GAME_ROOT\n", 77, std::cout);
    const std::filesystem::path game(*root);
    const auto folder = galactic_test::workshop_mod_folder(id, game);
    auto layers = folder.empty() ? std::vector<eawr::vfs::LayerRoot>{} : eawr::vfs::mod_chain_roots(folder);
    if (layers.empty()) return eawr::testing::skip_installed("SKIPPED: workshop mod " + id + " is not installed on this host\n", 77, std::cout);
    layers.emplace_back("expansion", game / "corruption" / "Data");
    layers.emplace_back("base", game / "GameData" / "Data");
    auto chain = eawr::vfs::resolve_manifest_chain(layers);
    expect(chain.has_value(), "TL-29: the mod's data layers resolve");
    if (!chain) return 1;
    std::vector<eawr::vfs::MountSpec> mounts;
    for (auto& layer : chain.value()) mounts.push_back(std::move(layer.mount));
    const auto files = eawr::vfs::Vfs::mount(mounts);
    expect(files.has_value(), "TL-29: the mod's data mounts");
    if (!files) return 1;
    std::map<std::string, std::string> installed;
    const auto load = [&](const std::string& path, const std::string& name) {
        auto script = eawr::script::read_script(files.value(), path);
        expect(script.has_value(), "TL-29: the installed Lua opens: " + path);
        if (script) installed.insert_or_assign(name, script.value().bytes());
    };
    const auto libraries = files.value().enumerate("data/scripts/library", ".lua");
    expect(libraries.has_value(), "TL-29: the installed libraries enumerate");
    if (!libraries) return 1;
    for (const auto& library : libraries.value())
        load(library.canonical_path, "Data/Scripts/Library/" + std::filesystem::path(library.canonical_path).filename().string());
    const std::string pad_module = "Data/Scripts/GameObject/ObjectScript_DefenseSatellite.lua";
    load("data/scripts/gameobject/objectscript_defensesatellite.lua", pad_module);
    if (failures != 0) return 1;
    installed[pad_module] += "\nlocal authored_init = State_Init\nfunction State_Init(message)\n"
        "  if message == OnEnter then while Object.Get_Build_Pad_Contents() == nil do Sleep(0.1) end Sleep(1.5) end\n"
        "  authored_init(message)\nend\n";
    const auto whole = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    constexpr tactical::TypeId pad_type = 20, neutral_pad = 22, building = 30, satellite = 40, marker = 50, ship = 51;
    struct Outcome { std::vector<std::string> hashes; std::vector<std::string> orders; std::size_t diagnostics{}, neutral_pads{}, pads{}, satellites{}; bool held{}, switched{}; };
    const auto run = [&](const std::size_t workers, const tactical::PlayerId defender, const int age) -> std::optional<Outcome> {
        tactical::TacticalSetup setup;
        setup.seed = 11904;
        setup.players = {{1, 1, 100, tactical::player_flag_commandable}, {2, 2, 200, tactical::player_flag_commandable}, {3, 3, 300, 0}};
        setup.units = {{1, pad_type, 1}, {2, marker, 3, {whole(3000), {}, {}}}, {3, ship, defender, {whole(3100), {}, {}}}};
        tactical::TacticalContent content;
        auto& rules = content.economy;
        rules.players = {{1, whole(1000), 20, true}, {2, whole(1000), 20, true}, {3, whole(1000), 20}};
        rules.menus = {{pad_type, 100, {{building, tactical::BuildKind::structure, tactical::BuildQueue::units, whole(100), 30, 30, 0, true}}, 0, false}};
        rules.pads.neutral = 3;
        rules.pads.capture = {{pad_type, whole(100), whole(1), {100, 200}, false, true, true}, {neutral_pad, whole(100), whole(1), {100, 200}, false, true, true}};
        rules.pads.construction = {{building, satellite, whole(100), 1, 1}};
        rules.pads.influence = {{pad_type, false}, {neutral_pad, false}, {building, false}, {satellite, false}};
        rules.footprints = {{neutral_pad, std::nullopt, {}}};
        for (const auto type : {pad_type, neutral_pad, building, satellite, ship}) {
            tactical::DurabilityProfile profile;
            profile.type_id = type;
            profile.max_hull = whole(300);
            content.durability.profiles.push_back(profile);
            content.sensors.push_back({type, whole(500)});
        }
        foc::AiSetup ai_setup;
        ai_setup.seed = setup.seed;
        ai_setup.perception.campaign_game = true;
        ai_setup.players = {{1, "EMPIRE", false, true, "Probe"}, {2, "REBEL", false, true, "Probe"}, {3, "NEUTRAL", true, false, ""}};
        ai_setup.freestore_module = "Data/Scripts/FreeStore/ObjFree.lua";
        ai_setup.bounds = foc::AiBounds{eawr::script::numeric::LuaNumber(-5000), eawr::script::numeric::LuaNumber(5000),
            eawr::script::numeric::LuaNumber(5000), eawr::script::numeric::LuaNumber(-5000)};
        ai_setup.xml = {{"data/xml/gameconstants.xml", "<Root/>"},
            {"data/xml/ai/players/probe.xml", "<AIPlayerType><Name>Probe</Name></AIPlayerType>"},
            {"data/xml/ai/perceptualequations/objectprobe.xml", "<Root><Game_Age>" + std::to_string(age) + "</Game_Age></Root>"}};
        ai_setup.content.categories = {{"SPACEUNIT", 1}, {"SPACESTRUCTURE", 2}};
        for (const auto& [type_id, name, script, category] : std::vector<std::tuple<tactical::TypeId, const char*, const char*, std::uint64_t>>{
                 {pad_type, "DEFENSE_SATELLITE_LASER_PAD", "ObjectScript_DefenseSatellite", 2}, {neutral_pad, "SECONDARY_DEFENSE_SATELLITE", "", 2},
                 {building, "UC_SATELLITE", "", 2}, {satellite, "SATELLITE", "", 2}, {marker, "DEFENDING FORCES POSITION", "", 0}, {ship, "FRIGATE", "", 1},
                 // The mod asks for these map markers by name too; every installed battle knows the types.
                 {60, "SPACE STATION POSITION", "", 0}, {61, "ORBITAL SPECIAL STRUCTURE POSITION", "", 0},
                 {62, "DEFENSIVE ORBITAL STRUCTURE POSITION", "", 0}}) {
            foc::AiType type;
            type.type_id = type_id;
            type.name = name;
            type.lua_script = script;
            type.category_bits = category;
            type.unit_ai = type_id == ship; // the mod looks for the defender with Find_Nearest
            ai_setup.content.types.push_back(type);
        }
        auto modules = installed;
        modules["Data/Scripts/FreeStore/ObjFree.lua"] =
            "function Base_Definitions() ServiceRate=0; UnitServiceRate=0 end\nfunction main() while true do coroutine.yield(true) end end\n";
        for (auto& [path, text] : modules)
            if (eawr::core::iequals(path, "Data/Scripts/Library/PGAICommands.lua"))
                text = "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end";
        auto world = tactical::TacticalSession::create(setup, content);
        expect(world.has_value(), "TL-29: the campaign pad world creates");
        if (!world) return std::nullopt;
        auto session = foc::create_session(std::move(world).value(), ai_setup, modules);
        expect(session.has_value(), "TL-29: the mod's pad script starts");
        if (!session) { std::cerr << session.error().message << '\n'; return std::nullopt; }
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        Outcome out;
        for (unsigned frame = 0; frame < 300; ++frame) {
            const std::array build{tactical::PlayerCommand{{frame, 1, 1}, {1}, tactical::PadBuildPayload{building}}};
            // Within the first second: a pad with nobody near it turns neutral after that (WBP-04).
            auto tick = frame == 5 ? session.value().step(executor, build) : session.value().step(executor);
            expect(tick.has_value(), "TL-29: the campaign battle steps");
            if (!tick) { std::cerr << tick.error().message << '\n'; return std::nullopt; }
            out.hashes.push_back(tick.value().state_sha256);
            for (const auto& refused : tick.value().refused_input) std::cerr << "TL-29: tick " << frame << ": refused " << refused.message << '\n';
            for (const auto& note : tick.value().world.diagnostics) std::cerr << "TL-29: tick " << frame << ": " << note.code << ' ' << note.message << '\n';
            for (const auto& diagnostic : tick.value().scripts.diagnostics) {
                ++out.diagnostics;
                std::cerr << "TL-29: tick " << frame << ": " << diagnostic.code << ' ' << diagnostic.message << '\n';
            }
        }
        const auto& last = session.value().world();
        for (const auto& command : last.record().commands) {
            if (const auto* hold = std::get_if<tactical::ScriptHoldFirePayload>(&command.payload)) { out.held = hold->enabled; out.orders.push_back(hold->enabled ? "hold" : "free"); }
            else if (const auto* reveal = std::get_if<tactical::ScriptEnableBehaviorPayload>(&command.payload)) { out.switched = !reveal->enabled; out.orders.push_back(reveal->enabled ? "on" : "off"); }
        }
        for (const auto& unit : last.units()) {
            out.pads += unit.type_id == pad_type;
            out.neutral_pads += unit.type_id == neutral_pad && unit.owner == 3;
            out.satellites += unit.type_id == satellite || unit.type_id == building;
        }
        return out;
    };
    const std::vector<std::string> both{"hold", "off", "free", "on"}, only_off{"hold", "off"};
    for (const auto& [defender, age, kept] : {std::tuple{tactical::PlayerId{1}, 10, true}, std::tuple{tactical::PlayerId{2}, 100, true},
             std::tuple{tactical::PlayerId{2}, 10, false}}) {
        std::optional<Outcome> golden;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            const auto outcome = run(workers, defender, age);
            if (!outcome) return 1;
            std::string which = " (defender " + std::to_string(defender) + ", age " + std::to_string(age) + ", workers " + std::to_string(workers) + "; pads "
                + std::to_string(outcome->pads) + ", neutral pads " + std::to_string(outcome->neutral_pads) + ", satellites " + std::to_string(outcome->satellites) + ", orders";
            for (const auto& order : outcome->orders) which += ' ' + order;
            which += ')';
            expect(outcome->diagnostics == 0, "TL-29: the mod's pad script runs without a script error" + which);
            if (kept) {
                expect(outcome->orders == both && !outcome->held && !outcome->switched, "TL-29: the satellite is switched off and on again" + which);
                expect(outcome->pads == 1 && outcome->satellites == 1 && outcome->neutral_pads == 0, "TL-29: the satellite stays" + which);
            } else {
                expect(outcome->orders == only_off, "TL-29: the satellite is switched off and not on again" + which);
                expect(outcome->pads == 0 && outcome->satellites == 0 && outcome->neutral_pads == 1, "TL-29: a neutral pad replaces the attacker's" + which);
            }
            if (!golden) golden = outcome;
            else expect(golden->hashes == outcome->hashes, "TL-29: the mod's pad script gives equal hashes on 1/2/4/8 workers" + which);
        }
    }
    return failures == 0 ? 0 : 1;
}

namespace {

// #10229 (SOS-48): an object script's EvaluatePerception in its turn evaluates the DEFINED equation for the passed player, as the
// original does, instead of killing the script at the dynamic-read tripwire. The thread suspends at the call, the turn runs the
// calls alone after the partitioned phase in ascending instance order on the completed view, and the thread resumes with the
// number in the same turn: object 10 (player 1) reaches the counter module before object 20 (player 2), so they read 100 and
// 201; a repeat on the same view is a memo hit. The original's other answers: an equation the data does not define and a player
// with no AI are script errors that end the script (it answers no value, and the script's later line never runs); an AI that is
// not initialized yet is a warning and nil, the script goes on and asks again; a call that cannot be suspended (a pcall) keeps
// the tripwire. Debits are the observable: every answer is paid in credits. Hashes equal on 1/2/4/8 workers.
void object_turn_script_perception() {
    namespace m = eawr::sim::math;
    const auto credits = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    struct Outcome {
        std::vector<std::int64_t> credits; // players 1..4, whole credits
        std::vector<std::string> hashes;
        std::size_t unrecognised{}, no_ai{}, uninitialized{}, other{};
        int retreat_phase{}; // the world's retreat phase after the last frame
    };
    // retreating: a second world where player 2's retreat starts on frame 3; the watchers (objects 80 of player 1 and 90 of
    // player 2) pay one credit for every answer of 0 and 700/300 when the stock Enemy_Retreating/Self_Retreating answer 1.
    const auto run = [&](const std::size_t workers, const bool retreating) -> std::optional<Outcome> {
        tactical::TacticalSetup setup;
        setup.seed = 10229;
        setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable},
            {3, 3, 3, tactical::player_flag_commandable}, {4, 4, 4, tactical::player_flag_commandable}};
        setup.units = {{10, 100, 1}, {20, 100, 2}, {30, 101, 1}, {40, 102, 3}, {50, 103, 4}, {60, 104, 1}, {70, 105, 1}};
        if (retreating) {
            setup.units.push_back({80, 106, 1});
            setup.units.push_back({90, 107, 2});
        }
        setup.units.push_back({110, 108, 3});
        setup.units.push_back({120, 109, 3});
        tactical::EconomyRules economy;
        for (const auto id : {1, 2, 3, 4}) {
            tactical::EconomyPlayer player;
            player.player = static_cast<tactical::PlayerId>(id);
            player.credits = credits(25000);
            player.ai = id != 3;
            player.start_tech = 1U;
            player.max_tech = 5U;
            economy.players.push_back(player);
        }
        economy.player_ai_start_ticks[4] = 3;
        foc::AiSetup ai_setup;
        ai_setup.seed = setup.seed;
        ai_setup.players = {{1, "EMPIRE", false, true, "Probe"}, {2, "REBEL", false, true, "Probe"},
            {3, "REBEL", false, false, ""}, {4, "EMPIRE", false, true, "Probe"}};
        ai_setup.players[2].human = true;
        ai_setup.perception.campaign_game = true;
        ai_setup.player_ai_start_ticks[4] = 3;
        ai_setup.freestore_module = "Data/Scripts/FreeStore/ObjFree.lua";
        ai_setup.bounds = foc::AiBounds{eawr::script::numeric::LuaNumber(-1000), eawr::script::numeric::LuaNumber(1000),
            eawr::script::numeric::LuaNumber(1000), eawr::script::numeric::LuaNumber(-1000)};
        ai_setup.xml = {{"data/xml/gameconstants.xml", "<Root/>"},
            {"data/xml/ai/players/probe.xml", "<AIPlayerType><Name>Probe</Name></AIPlayerType>"},
            {"data/xml/ai/perceptualequations/objectprobe.xml",
                "<Root><PlainEq>7</PlainEq><NestedEq>Function_PlainEq.Evaluate * 2</NestedEq>"
                "<CountEq>Script_Counter.Evaluate{Parameter_Script_String = \"x\"}</CountEq>"
                "<BayOnline>Variable_Target.HardPointHealth{Parameter_Hard_Point_Type = HardPointType[Fighter_Bay]} > 0</BayOnline>"
                "<Enemy_Retreating>Variable_Enemy.IsRetreating</Enemy_Retreating>"
                "<Self_Retreating>Variable_Self.IsRetreating</Self_Retreating></Root>"}};
        for (const auto& [id, script] : std::vector<std::pair<tactical::TypeId, const char*>>{
                 {100, "OBJ_PAYS"}, {101, "OBJ_UNDEFINED"}, {102, "OBJ_HUMAN"}, {103, "OBJ_LATE"}, {104, "OBJ_PCALL"},
                 {105, "OBJ_INTERDICT"}, {106, "OBJ_WATCH_ENEMY"}, {107, "OBJ_WATCH_SELF"},
                 {108, "OBJ_CARRIER"}, {109, "OBJ_NO_BAY"}}) {
            foc::AiType type;
            type.type_id = id;
            type.name = script;
            type.lua_script = script;
            if (id == 108) type.hardpoint_health_types = {3}; // Fighter_Bay
            ai_setup.content.types.push_back(type);
        }
        std::map<std::string, std::string> modules = corpus();
        modules["Data/Scripts/FreeStore/ObjFree.lua"] =
            "function Base_Definitions() ServiceRate=0; UnitServiceRate=0 end\n"
            "function main() while true do coroutine.yield(true) end end\n";
        modules["Data/Scripts/Library/PGAICommands.lua"] = "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end";
        for (const auto name : {"PGCommands", "PGBase", "PGDebug", "PGEvents", "PGTaskForce"})
            modules.emplace(std::string("Data/Scripts/Library/") + name + ".lua", "");
        const auto script = [](const std::string& body) {
            return "function Base_Definitions() ServiceRate=0; LastService=0; done=false; asked=0 end\n"
                "function main()\n  while true do\n    if not done then\n      done = true\n" + body +
                "    end\n    coroutine.yield(true)\n  end\nend\n";
        };
        modules["Data/Scripts/GameObject/OBJ_PAYS.lua"] = script(
            "      local owner = Object.Get_Owner()\n"
            "      owner.Give_Money(-EvaluatePerception('PlainEq', owner))\n"
            "      owner.Give_Money(-EvaluatePerception('CountEq', owner))\n"
            "      owner.Give_Money(-EvaluatePerception('NestedEq', owner, Object))\n"
            "      owner.Give_Money(-EvaluatePerception('CountEq', owner))\n");
        // A script error sets the exit flag and the invocation runs on to its next yield (the original's flag is read by the
        // pump), so the line after the call pays once; an unguarded loop that kept running would pay and report every frame.
        const auto looping = [](const std::string& body) {
            return "function Base_Definitions() ServiceRate=0; LastService=0 end\n"
                "function main()\n  while true do\n" + body + "    coroutine.yield(true)\n  end\nend\n";
        };
        modules["Data/Scripts/GameObject/OBJ_UNDEFINED.lua"] = looping(
            "    local owner = Object.Get_Owner()\n"
            "    local v = EvaluatePerception('NoSuchEq', owner)\n"
            "    owner.Give_Money(-1000)\n");
        modules["Data/Scripts/GameObject/OBJ_HUMAN.lua"] = looping(
            "    local owner = Object.Get_Owner()\n"
            "    local v = EvaluatePerception('PlainEq', owner)\n"
            "    owner.Give_Money(-1000)\n");
        // CSQ-03: the carrier can read its own bay. The other ship has no bay and cannot query the carrier's.
        modules["Data/Scripts/GameObject/OBJ_CARRIER.lua"] = script(
            "      local owner = Object.Get_Owner()\n"
            "      if EvaluatePerception('BayOnline', owner, Object) == 1 then owner.Give_Money(-11) end\n");
        modules["Data/Scripts/GameObject/OBJ_NO_BAY.lua"] = script(
            "      local owner = Object.Get_Owner()\n"
            "      if EvaluatePerception('BayOnline', owner, Object) == 0 then owner.Give_Money(-17) end\n"
            "      EvaluatePerception('BayOnline', owner, Find_First_Object('OBJ_CARRIER'))\n");
        // The retrying loop of the reporter's interdictor: nil means the AI is not up yet, ask again; a number ends the asking.
        modules["Data/Scripts/GameObject/OBJ_LATE.lua"] =
            "function Base_Definitions() ServiceRate=0; LastService=0; got=false end\n"
            "function main()\n  while true do\n    if not got then\n      local owner = Object.Get_Owner()\n"
            "      local v = EvaluatePerception('PlainEq', owner)\n"
            "      if v == nil then owner.Give_Money(-1) else got = true; owner.Give_Money(-1000) end\n"
            "    end\n    coroutine.yield(true)\n  end\nend\n";
        // The shape of the reporter's interdictor script: the stock Enemy_Retreating equation (a player token) asked for the
        // object's owner every frame until it answers a number; no retreat is underway, so it answers 0 and the script pays 500.
        modules["Data/Scripts/GameObject/OBJ_INTERDICT.lua"] =
            "function Base_Definitions() ServiceRate=0; LastService=0; got=false end\n"
            "function main()\n  while true do\n    if not got then\n"
            "      local owner = Object.Get_Owner()\n"
            "      local v = EvaluatePerception('Enemy_Retreating', owner)\n"
            "      if v ~= nil then got = true; owner.Give_Money(-(500 + v)) end\n"
            "    end\n    coroutine.yield(true)\n  end\nend\n";
        // The watchers: ask every frame; 0 costs one credit, the first 1 pays the watcher's mark and ends the asking.
        const auto watcher = [](const char* equation, const int mark) {
            return std::string("function Base_Definitions() ServiceRate=0; LastService=0; got=false end\n"
                "function main()\n  while true do\n    if not got then\n"
                "      local owner = Object.Get_Owner()\n      local v = EvaluatePerception('") + equation + "', owner)\n"
                "      if v == 1 then got = true; owner.Give_Money(-" + std::to_string(mark) + ")\n"
                "      elseif v ~= nil then owner.Give_Money(-1) end\n"
                "    end\n    coroutine.yield(true)\n  end\nend\n";
        };
        modules["Data/Scripts/GameObject/OBJ_WATCH_ENEMY.lua"] = watcher("Enemy_Retreating", 700);
        modules["Data/Scripts/GameObject/OBJ_WATCH_SELF.lua"] = watcher("Self_Retreating", 300);
        modules["Data/Scripts/GameObject/OBJ_PCALL.lua"] = script(
            "      local owner = Object.Get_Owner()\n"
            "      local ok = pcall(EvaluatePerception, 'PlainEq', owner)\n"
            "      owner.Give_Money(-1000)\n");
        tactical::TacticalContent content;
        content.economy = economy;
        if (retreating) {
            // A battle with a retreat controller (the pattern of the AI retreat completion test): player 2 may retreat.
            setup.cinematic_seats = {{1, true}, {2, false}};
            content.retreat.emplace();
            content.retreat->rules.campaign = true;
            content.retreat->rules.players = {{1, 2, true}, {2, 2, true}};
            content.retreat->actors = {{10, 1, true, true, true, true}, {20, 2, true, true, true, true},
                {90, 2, true, true, true, true}};
        }
        auto world = tactical::TacticalSession::create(setup, content);
        expect(world.has_value(), "SOS-48: the perception world creates");
        if (!world) return std::nullopt;
        auto session = foc::create_session(std::move(world).value(), ai_setup, modules);
        expect(session.has_value(), "SOS-48: the object perception session creates");
        if (!session) {
            std::cerr << session.error().message << '\n';
            return std::nullopt;
        }
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        Outcome out;
        for (unsigned frame = 0; frame < (retreating ? 12U : 8U); ++frame) {
            const std::array start{tactical::retreat_command({frame, 2, 1}, tactical::RetreatAction::start)};
            auto tick = retreating && frame == 3 ? session.value().step(executor, start) : session.value().step(executor);
            expect(tick.has_value(), "SOS-48: the object turn completes");
            if (!tick) {
                std::cerr << tick.error().message << '\n';
                return std::nullopt;
            }
            out.hashes.push_back(tick.value().state_sha256);
            out.retreat_phase = static_cast<int>(session.value().world().retreat_state().phase);
            for (const auto& diagnostic : tick.value().scripts.diagnostics) {
                const auto& text = diagnostic.message;
                if (text.find("unrecognised perception function NoSuchEq") != std::string::npos) ++out.unrecognised;
                else if (text.find("no AI") != std::string::npos) ++out.no_ai;
                else if (text.find("not initialized yet") != std::string::npos) ++out.uninitialized;
                else {
                    ++out.other;
                    std::cerr << "SOS-48: unexpected diagnostic: " << diagnostic.code << ' ' << text << '\n';
                }
            }
        }
        for (const auto& ledger : session.value().world().ledgers())
            out.credits.push_back(ledger.credits.raw() / credits(1).raw());
        return out;
    };
    std::optional<Outcome> golden;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const auto outcome = run(workers, false);
        expect(outcome.has_value(), "SOS-48: the run completes");
        if (!outcome) continue;
        expect(outcome->credits.size() == 4, "SOS-48: four ledgers");
        if (outcome->credits.size() != 4) continue;
        // Player 1: object 10 reads 7, 100 (counter), 14, 100 (memo hit) = 221; object 30's script error pays its one line
        // (1000) and ends; object 60's pcall faults its instance, which drops its output.
        // Object 70 asks the stock Enemy_Retreating (IsRetreating, PE-35) like the interdictor: 0, and it pays its 500.
        expect(outcome->credits[0] == 25000 - 221 - 1000 - 500,"SOS-48: a defined equation answers in the object turn (player 1 paid "
            + std::to_string(25000 - outcome->credits[0]) + ")");
        // Player 2: object 20 follows in ascending instance order: the counter's second call reads 201, repeated from the memo.
        expect(outcome->credits[1] == 25000 - (7 + 201 + 14 + 201), "SOS-48: the serial round runs the calls in ascending instance order (player 2 paid "
            + std::to_string(25000 - outcome->credits[1]) + ")");
        expect(outcome->credits[2] == 25000 - 1000 - 11 - 17, "SOS-48: own bay checks answer, unrelated no-AI query still ends its script (player 3 paid "
            + std::to_string(25000 - outcome->credits[2]) + ")");
        const auto late = 25000 - outcome->credits[3];
        expect(late >= 1001 && outcome->uninitialized == static_cast<std::size_t>(late - 1000),
            "SOS-48: an AI that is not initialized yet answers nil with a warning, then the number (paid " + std::to_string(late)
            + ", warnings " + std::to_string(outcome->uninitialized) + ")");
        expect(outcome->unrecognised == 1, "SOS-48: an undefined equation is one script error, and the script ends");
        expect(outcome->no_ai == 2, "SOS-48: the ordinary no-AI query and the other ship's bay query each error once");
        // The pcall'd call cannot be suspended: the tripwire faults object 60's instance (pcall swallows the error, so no
        // diagnostic) and drops its turn output, so its 1000 is never paid: player 1's total above has no second 1000.
        expect(outcome->other == 0, "SOS-48: no other diagnostic");
        if (!golden) golden = outcome;
        else {
            expect(golden->hashes == outcome->hashes && golden->credits == outcome->credits,
                "SOS-48: hashes and credits equal on 1/2/4/8 workers");
            expect(golden->uninitialized == outcome->uninitialized, "SOS-48: the warnings equal on 1/2/4/8 workers");
        }
    }
    // PE-35 with a retreat underway: before the start both watchers read 0 (a credit per answer), then the enemy of player 1
    // (player 2, the retreating one) reads 1 for Enemy_Retreating and player 2 reads 1 for its own Self_Retreating, and each
    // pays its mark once. The other objects pay what they paid above (player 1: 221 + 1000 + 500, player 2: 7 + 201 + 14 + 201).
    std::optional<Outcome> retreat_golden;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const auto outcome = run(workers, true);
        expect(outcome.has_value(), "SOS-48: the retreat run completes");
        if (!outcome || outcome->credits.size() != 4) continue;
        const auto enemy = 25000 - outcome->credits[0] - (221 + 1000 + 500);
        const auto self = 25000 - outcome->credits[1] - (7 + 201 + 14 + 201);
        expect(outcome->retreat_phase != 0, "SOS-48: player 2's retreat started in the world (phase " + std::to_string(outcome->retreat_phase) + ")");
        expect(enemy >= 700 + 3 && enemy < 700 + 12, "SOS-48: Enemy_Retreating reads 0 before player 2's retreat and 1 after (paid "
            + std::to_string(enemy) + ")");
        expect(self >= 300 + 3 && self < 300 + 12, "SOS-48: Self_Retreating reads 0 before the player's retreat and 1 after (paid "
            + std::to_string(self) + ")");
        expect(outcome->other == 0, "SOS-48: no other diagnostic in the retreat run");
        if (!retreat_golden) retreat_golden = outcome;
        else
            expect(retreat_golden->hashes == outcome->hashes && retreat_golden->credits == outcome->credits,
                "SOS-48: the retreat run's hashes and credits equal on 1/2/4/8 workers");
    }
}

// The goal pass: a numeric evaluator proposes; a failing one is a rejection that names its lookup.
void goal_pass() {
    EvaluatorRig rig;
    if (!rig.evaluators) return;
    const int before = failures;
    auto journal = std::make_shared<foc::AiJournal>();
    rig.world.host->setup.journal = journal;
    rig.world.host->setup.trace_proposals = true;
    ai::GoalType goal;
    goal.application = {"FRIENDLY_UNIT"};
    auto& player = ai::EngineContractAccess::add_player(*rig.engine, 2);
    player.player = 2;
    player.per_frame = 8;
    player.targets = {1};
    for (const char* name : {"SumEq", "BoomEq", "ZeroEq", "WordsEq"}) {
        ai::GoalFunctionEntry function;
        function.goal = &goal;
        function.goal_name = "GOAL_";
        for (const char* letter = name; *letter != 0; ++letter)
            function.goal_name += static_cast<char>(std::toupper(static_cast<unsigned char>(*letter)));
        function.equation = rig.engine->data().equations.find(name);
        function.equation_name = name;
        player.functions.push_back(std::move(function));
    }
    for (int frame = 0; frame < 10 && !player.maintenance_due; ++frame) ai::EngineContractAccess::propose(*rig.engine, player);
    const auto find = [&](const std::string& goal_name, const std::string& event) -> const foc::AiProposalSummary* {
        for (const auto& [key, row] : journal->proposals) {
            static_cast<void>(key);
            if (row.goal == goal_name && row.event == event) return &row;
        }
        return nullptr;
    };
    expect(find("GOAL_SUMEQ", "proposed") != nullptr, "ai_goals: a numeric positive evaluator proposes the goal");
    const auto* boom = find("GOAL_BOOMEQ", "rejected");
    expect(boom != nullptr && boom->reason.starts_with("authored perception unavailable")
        && boom->reason.find("SCRIPT_BOOM.EVALUATE") != std::string::npos,
        "ai_goals: an erroring evaluator rejects the goal and the trace names the lookup");
    expect(find("GOAL_BOOMEQ", "proposed") == nullptr && find("GOAL_WORDSEQ", "proposed") == nullptr,
        "ai_goals: failure and a non-numeric result are never proposals (never zero desire)");
    const auto* words = find("GOAL_WORDSEQ", "rejected");
    expect(words != nullptr && words->reason.starts_with("authored perception unavailable"),
        "ai_goals: a non-numeric result is an unavailable perception");
    const auto* zero = find("GOAL_ZEROEQ", "rejected");
    expect(zero != nullptr && zero->reason == "nonpositive authored desire",
        "ai_goals: a numeric zero is a result, rejected as a nonpositive desire rather than as unavailable");
    if (failures != before) {
        std::cerr << "ai_goals journal rows: " << journal->proposals.size() << '\n';
        for (const auto& [key, row] : journal->proposals) std::cerr << "  " << row.goal << " | " << row.event << " | " << row.reason << '\n';
    }
}

} // namespace

void script_evaluator_contracts() {
    numeric_and_failures();
    retained_state_and_cleanup();
    script_error_fails_one_lookup();
    evaluator_phase_rollback();
    memo_key_is_typed();
    bound_context_and_helpers();
    serial_only();
    freestore_script_perception();
    plan_thread_script_perception();
    object_turn_script_perception();
    object_turn_pad_contents();
    goal_pass();
    // Equal inputs, equal results: two independent hosts agree call by call.
    const auto first = sequence();
    const auto second = sequence();
    expect(first == second, "WGA-453: independent evaluator hosts agree on every result");
    std::cout << "Script evaluator contracts: " << failures << " failures\n";
}

} // namespace foc_contract
