#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/campaign/story_plots.hpp"
#include "eawr/checkpoint/game.hpp"
#include "story_plot_bindings.hpp"
#include "tactical_ai_internal.hpp"
#include "host.hpp"
#include "eawr/platform/sim_workers.hpp"

#include <algorithm>
#include <iostream>
#include <string>
#include <vector>

// #5495: Get_Story_Plot and the plot and event objects, from an AI-plan style script, down to the plot engine.
namespace {
namespace st = eawr::sim::galactic::story;
namespace auth = eawr::script::authoritative;
namespace foc = eawr::script::foc;
namespace gc = eawr::sim::galactic;
namespace cp = eawr::checkpoint;
using eawr::testing::take;
using galactic_test::expect;

st::SubPlotDef sub(std::string name, std::vector<std::string> events) {
    st::SubPlotDef out;
    out.name = std::move(name); out.owner = 1; out.active = false;
    for (auto& event : events) { st::EventDef e; e.name = st::upper(event); e.authored_name = event; e.type = "STORY_ELAPSED"; e.params[0] = {"0"}; out.events.push_back(e); }
    return out;
}

constexpr const char* plan = R"LUA(
function main()
    plot = Get_Story_Plot("Intervention_Test.xml")
    event = plot.Get_Event("Test_00")
    event.Set_Reward_Parameter(0, 3000)
    event.Set_Event_Parameter(0.6, "ABC", 7)
    event.Clear_Dialog_Text()
    event.Add_Dialog_Text("TEXT_REWARD", "TEXT_CREDITS", 3000)
    event.Set_Dialog("DIALOG_X")
    event.Set_Reward_Type("CREDITS")
    plot.Activate()
    plot.Suspend(true, 2)
    plot.Reset()
    Valid = event.Is_Valid()
    Missing = Get_Story_Plot("Nope.xml")
end
function Bad()
    Get_Story_Plot("Intervention_Test.xml").Get_Event("Missing_Event")
end
function Huge()
    Get_Story_Plot("Intervention_Test.xml").Get_Event("Test_00").Set_Reward_Parameter(0, 1e300)
end
function Infinite()
    Get_Story_Plot("Intervention_Test.xml").Get_Event("Test_00").Set_Event_Parameter(1e300 * 1e300, "A")
end
function NilParameter()
    local plot = Get_Story_Plot("Intervention_Test.xml")
    plot.Get_Event("Test_00").Set_Event_Parameter(2, nil)
    plot.Activate()
end
function Fractions()
    local event = Get_Story_Plot("Intervention_Test.xml").Get_Event("Test_01")
    event.Set_Reward_Parameter(0, 1.154893)
    event.Set_Reward_Parameter(1, 1.541125)
    event.Set_Reward_Parameter(2, 2.5)
    event.Set_Reward_Parameter(3, -0.4)
    event.Set_Reward_Parameter(4, -1.7)
    event.Set_Event_Parameter(1, 1.49, 4.75)
    event.Clear_Dialog_Text()
    event.Add_Dialog_Text("TEXT_REWARD", 1.154893, 1.541125)
end
function HugeDialog()
    Get_Story_Plot("Intervention_Test.xml").Get_Event("Test_00").Add_Dialog_Text("TEXT_X", 1e300)
end
)LUA";

auth::ServiceReport run(const std::shared_ptr<foc::detail::Host>& host, std::string_view script, std::string_view function,
    const eawr::sim::PartitionExecutor& executor = eawr::sim::InlineExecutor{}) {
    auth::ModuleManifest manifest;
    take(manifest.add("test/plan.lua", std::string(script)));
    auth::SessionConfig config;
    config.seed = 5; config.galactic_clock = true; config.tick_duration = {1, 30}; config.script_directories = {"test/"};
    auto scheduler = take(auth::ScriptScheduler::create(config, std::move(manifest)));
    std::vector<eawr::core::Diagnostic> errors;
    foc::detail::register_story_plot_bindings(scheduler, host, errors);
    expect(errors.empty(), "the bindings register");
    take(scheduler.create_instance(1, "test/plan.lua"));
    auth::ScriptEvent event;
    event.key = {1, auth::first_simulation_producer, 1, 0};
    event.target = 1; event.kind = auth::ScriptEvent::Kind::start_thread; event.name = std::string(function);
    take(scheduler.submit_event(std::move(event)));
    auth::ServiceOptions options; options.time_tick = 1;
    return take(scheduler.service(executor, options));
}

void bindings() {
    std::vector<st::SubPlotDef> subs{sub("Intervention_Test.xml", {"Test_00", "Test_01"})};
    auto engine = take(st::Engine::create({}, {{1, "plot.xml"}}, subs));
    auto host = std::make_shared<foc::detail::Host>();
    host->story_plots = foc::StoryPlotLink::from(engine.definitions(), [&](const st::PlotCommand& c) { return engine.apply(c); });
    const auto pristine = engine.digest();
    auto report = run(host, plan, "main");
    std::size_t errors = 0;
    for (const auto& row : report.diagnostics) { if (row.code == auth::codes::script_error) ++errors; std::cerr << row.code << " " << row.message << "\n"; }
    expect(errors == 0, "the plan script runs without a script error");
    expect(report.commands.size() == 9, "nine ordered requests are staged");
    for (const auto& command : report.commands) {
        expect(command.verb == foc::verb_story_plot, "requests use the story plot verb");
        expect(foc::detail::commit_story_plot(*host, command).empty(), "each request commits");
    }
    const auto& state = engine.state();
    expect(state.edits.size() == 1 && state.edits[0].event == "TEST_00" && state.edits[0].reward_type == std::string("CREDITS")
        && state.edits[0].dialog == std::string("DIALOG_X"), "the event edit is recorded");
    expect(state.edits[0].reward_params.at(0) == std::vector<std::string>{"3000"}
        && state.edits[0].event_params.at(1) == (std::vector<std::string>{"ABC", "7"}), "numbers become tokens and a rounded 0-based index is used");
    expect(state.edits[0].dialog_text == (std::vector<std::string>{"line:TEXT_REWARD", "text:TEXT_CREDITS", "int:3000"}),
        "a line is told from its arguments, and the arguments keep their kind");
    expect(!state.subplots[0].active && engine.digest() != pristine, "Activate then Suspend leaves the plot off");
    // A missing event is a script error; a missing plot only warns.
    auto bad = run(host, std::string(plan) + "\nplot = Get_Story_Plot('Intervention_Test.xml')\n", "Bad");
    const auto script_errors = [](const auth::ServiceReport& r) {
        std::size_t n = 0;
        for (const auto& row : r.diagnostics) if (row.code == auth::codes::script_error) ++n;
        return n;
    };
    expect(bad.commands.empty(), "a refused call stages nothing");
    expect(script_errors(bad) == 1, "the refused call raises a script error");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto nil = run(host, plan, "NilParameter", executor);
        expect(script_errors(nil) == 0 && nil.commands.size() == 2, "nil contributes no token and the script continues");
        for (const auto& command : nil.commands) expect(foc::detail::commit_story_plot(*host, command).empty(), "nil edit commits");
        expect(engine.state().edits[0].event_params.at(2).empty(), "nil invokes the parameter setter with an empty token list");
    }
    // WST-56: a script's number becomes a whole-number token: half is added and the fraction is cut off. The dialog text
    // rounds the same way, so a mission names as many units as its reward gives (AotR's reward counts are a budget
    // divided by a price).
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto fractions = run(host, plan, "Fractions", executor);
        expect(script_errors(fractions) == 0 && fractions.commands.size() == 8, "fractional parameters are accepted");
        for (const auto& command : fractions.commands) expect(foc::detail::commit_story_plot(*host, command).empty(), "a fractional edit commits");
        const auto& edits = engine.state().edits;
        const auto edit = std::find_if(edits.begin(), edits.end(), [](const auto& row) { return row.event == "TEST_01"; });
        expect(edit != edits.end(), "the fractional edit is recorded"); if (edit == edits.end()) break;
        const std::vector<std::string> expected{"1", "2", "3", "0", "-1"};
        for (std::uint32_t slot = 0; slot < expected.size(); ++slot) {
            const auto& tokens = edit->reward_params.at(slot);
            if (tokens != std::vector<std::string>{expected[slot]})
                std::cerr << "slot " << slot << ": " << (tokens.empty() ? std::string("none") : tokens.front()) << ", expected " << expected[slot] << '\n';
            expect(tokens == std::vector<std::string>{expected[slot]}, "a reward parameter is the rounded number");
        }
        expect(edit->event_params.at(1) == (std::vector<std::string>{"1", "5"}), "an event parameter is the rounded number");
        expect(edit->dialog_text == (std::vector<std::string>{"line:TEXT_REWARD", "int:1", "int:2"}), "the mission text names the same counts");
    }
    // Out-of-range numbers are script errors, never an undefined narrowing cast.
    for (const char* name : {"Huge", "Infinite", "HugeDialog"}) {
        auto wild = run(host, plan, name);
        expect(wild.commands.empty() && script_errors(wild) == 1, std::string(name) + " is refused with a script error");
    }
    // No plot engine hosted: the plot is absent with a warning.
    auto bare = std::make_shared<foc::detail::Host>();
    auto none = run(bare, "function main() Result = Get_Story_Plot('x.xml') end", "main");
    bool warned = false;
    for (const auto& row : none.diagnostics) warned = warned || row.code == auth::codes::script_warning;
    expect(warned && none.commands.empty(), "without hosted plots Get_Story_Plot warns and returns nothing");
}

// A script's plot edits reach the game's own plot engine through the session's applier, are part of the state hash, come back
// from a save, and give one trail of hashes on every worker count, also when the game was restored on the way.
void edits_in_the_game() {
    const auto plots = [] {
        return std::vector<st::SubPlotDef>{sub("Intervention_Test.xml", {"Test_00", "Test_01"})};
    };
    const auto records = std::vector<st::PlotRecord>{{1, "plot.xml"}};
    gc::SyntheticGalaxyOptions galaxy; galaxy.players = 2; galaxy.planets = 4; galaxy.fleets_per_player = 1; galaxy.members_per_fleet = 1;
    const auto setup = gc::synthetic_galaxy(galaxy);
    const auto ids = cp::game_identities(setup);
    cp::GameLoadOptions load;
    load.configure_session = [&](eawr::campaign::GameSession& fresh) { return fresh.install_story({}, records, plots()); };
    std::vector<std::string> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto label = " on " + std::to_string(workers) + " workers";
        auto game = take(eawr::campaign::GameSession::create(setup));
        take(game.install_story({}, records, plots()));
        auto untouched = take(eawr::campaign::GameSession::create(setup));
        take(untouched.install_story({}, records, plots()));
        const auto step_both = [&] { static_cast<void>(take(game.step(executor))); static_cast<void>(take(untouched.step(executor))); };
        for (int i = 0; i < 3; ++i) step_both();
        expect(game.state_sha256() == untouched.state_sha256(), "the two games start alike" + label);
        auto host = std::make_shared<foc::detail::Host>();
        host->story_plots = foc::StoryPlotLink::from(game.story_engine()->definitions(), game.story_plot_applier());
        const auto report = run(host, plan, "main", executor);
        expect(report.commands.size() == 9, "the plan stages its nine requests" + label);
        for (const auto& command : report.commands)
            expect(foc::detail::commit_story_plot(*host, command).empty(), "each request commits into the game" + label);
        const auto edits = game.story_engine()->state().edits;
        expect(edits.size() == 1 && edits[0].event == "TEST_00" && edits[0].dialog == std::string("DIALOG_X"), "the game's plot carries the edit" + label);
        step_both();
        expect(game.state_sha256() != untouched.state_sha256(), "the edit is part of the state hash" + label);
        const auto saved = take(cp::save_game_checkpoint(game, ids));
        auto restored = take(cp::load_game_checkpoint(saved, ids, load, executor));
        expect(restored.session.story_engine()->state().edits == edits
            && restored.session.story_engine()->digest() == game.story_engine()->digest(), "a save brings the edit back" + label);
        expect(take(cp::save_game_checkpoint(restored.session, ids)) == saved, "the restored game saves the same bytes" + label);
        std::vector<std::string> trail{game.state_sha256()};
        for (int i = 0; i < 5; ++i) {
            static_cast<void>(take(game.step(executor))); static_cast<void>(take(restored.session.step(executor)));
            expect(restored.session.state_sha256() == game.state_sha256(), "the restored game continues alike" + label);
            trail.push_back(game.state_sha256());
        }
        if (reference.empty()) reference = trail;
        expect(trail == reference, "one trail of hashes" + label);
    }
}
} // namespace

int case_galactic_story_plot_binding_tests(int, char**) {
    try { bindings(); edits_in_the_game(); }
    catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
