// #7977 family 5 (story flags and events) in the battle script hosts: argument validation like the galactic bindings, an
// unsupported_api note for the effect a battle has no state for, and a script fault (never missing_api) for a bad call.

#include "foc_ai_contract_fixtures.hpp"
#include "story_plot_bindings.hpp"
#include "tactical_ai_internal.hpp"

#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace foc_contract {

namespace {

struct StoryRun {
    bool loaded{};
    std::vector<std::string> codes;
    std::vector<std::string> messages;
    std::vector<int> marks;   // Mark(n) calls, in order
    std::vector<bool> flags;  // the Boolean arguments of Flag(b)
    std::size_t commands{};
    std::vector<auth::ScriptCommand> issued;
    std::vector<auth::ScriptCommand> presented;
    bool ended{};
};

StoryRun story_run(const std::string& body, std::shared_ptr<const foc::StoryPlotLink> plots = {}) {
    StoryRun out;
    auto host = std::make_shared<foc::detail::Host>();
    auto view = std::make_shared<foc::detail::WorldView>();
    foc::detail::ViewUnit unit;
    unit.id = 10; unit.owner = 1; unit.type = 100;
    view->units.push_back(unit);
    view->players = {{1, 1, 0}};
    host->view = view;
    host->story_plots = std::move(plots);
    auth::ModuleManifest manifest;
    if (!manifest.add("STORY.LUA", "function Run()\n" + body + "\nend\n").has_value()) return out;
    auth::SessionConfig config;
    config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
    if (!scripts) return out;
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
    foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
    using Handle = auth::Handle;
    const auto test_binding = [&](const char* name, auth::Binding binding) {
        if (!scripts.value().register_binding(name, std::move(binding)).has_value()) errors.push_back({});
    };
    test_binding("Unit", [](auth::BindingContext&, const auth::ValueList&) -> eawr::core::Result<auth::ValueList> {
        return eawr::core::Result<auth::ValueList>::success({auth::Value{Handle{foc::handle_game_object, 10}}});
    });
    test_binding("Dead", [](auth::BindingContext&, const auth::ValueList&) -> eawr::core::Result<auth::ValueList> {
        return eawr::core::Result<auth::ValueList>::success({auth::Value{Handle{foc::handle_game_object, 99}}});
    });
    test_binding("Me", [](auth::BindingContext&, const auth::ValueList&) -> eawr::core::Result<auth::ValueList> {
        return eawr::core::Result<auth::ValueList>::success({auth::Value{Handle{foc::handle_player, 1}}});
    });
    test_binding("Mark", [&out](auth::BindingContext&, const auth::ValueList& args) -> eawr::core::Result<auth::ValueList> {
        const auto* number = args.size() == 1 ? std::get_if<eawr::script::numeric::LuaNumber>(&args[0].data) : nullptr;
        if (number != nullptr) out.marks.push_back(static_cast<int>(*number));
        return eawr::core::Result<auth::ValueList>::success({});
    });
    test_binding("Flag", [&out](auth::BindingContext&, const auth::ValueList& args) -> eawr::core::Result<auth::ValueList> {
        const auto* value = args.size() == 1 ? std::get_if<bool>(&args[0].data) : nullptr;
        if (value != nullptr) out.flags.push_back(*value);
        return eawr::core::Result<auth::ValueList>::success({});
    });
    if (!errors.empty() || !scripts.value().create_instance(1, "STORY.LUA").has_value()) return out;
    auth::ScriptEvent event;
    event.key = {1, auth::first_simulation_producer, 1, 0};
    event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Run";
    if (!scripts.value().submit_event(std::move(event)).has_value()) return out;
    const auto report = scripts.value().service(eawr::sim::InlineExecutor{});
    if (!report) return out;
    out.loaded = true;
    out.commands = report.value().commands.size();
    out.issued = report.value().commands;
    out.presented = report.value().presentation;
    out.ended = report.value().removed_instances == std::vector<std::uint64_t>{1};
    for (const auto& diagnostic : report.value().diagnostics) {
        out.codes.push_back(diagnostic.code);
        out.messages.push_back(diagnostic.message);
    }
    return out;
}

bool only_code(const StoryRun& run, const std::string_view code) {
    if (run.codes.empty()) return false;
    for (const auto& found : run.codes) if (found != code) return false;
    return true;
}

void valid_call(const std::string& name, const std::string& call) {
    const auto run = story_run(call + " Mark(1)");
    expect(run.loaded, "#7977 f5: " + name + " script runs");
    expect(run.marks == std::vector<int>{1}, "#7977 f5: " + name + " valid call lets the script go on");
    expect(only_code(run, std::string(auth::codes::unsupported_api)),
        "#7977 f5: " + name + " valid call reports unsupported_api only");
    expect(run.commands == 0, "#7977 f5: " + name + " issues no simulation command");
}

void bad_call(const std::string& name, const std::string& call) {
    const auto run = story_run(call + " Mark(1)");
    expect(run.loaded, "#7977 f5: " + name + " bad call script runs");
    expect(run.marks.empty(), "#7977 f5: " + name + " bad call ends the thread");
    expect(!run.codes.empty(), "#7977 f5: " + name + " bad call reports a fault");
    for (const auto& code : run.codes)
        expect(code != std::string(auth::codes::missing_api), "#7977 f5: " + name + " bad call is not missing_api");
}

// L-61: a script error of the original: the thread runs on, then the script ends.
void script_error_call(const std::string& name, const std::string& call) {
    const auto run = story_run(call + " Mark(1)");
    expect(run.loaded, "#7977 f5: " + name + " bad call script runs");
    expect(run.marks == std::vector<int>{1} && run.ended, "L-61: " + name + " runs on to the thread's end, then the script ends");
    expect(only_code(run, std::string(auth::codes::invalid_request)), "L-61: " + name + " reports a script error");
}

} // namespace

void battle_story_contracts() {
    valid_call("Story_Event(name)", "Story_Event('Foo')");
    valid_call("Story_Event(name, nil)", "Story_Event('Foo', nil)");
    valid_call("Story_Event(name, object)", "Story_Event('Foo', Unit())");
    bad_call("Story_Event()", "Story_Event()");
    bad_call("Story_Event(number)", "Story_Event(3)");
    bad_call("Story_Event(name, string)", "Story_Event('Foo', 'Bar')");
    bad_call("Story_Event(name, object, extra)", "Story_Event('Foo', Unit(), 1)");

    // TL-S3: exactly four arguments; a battle without a plot has no flags, so the answer is false WITH an unsupported_api note.
    for (const char* call : {"Check_Story_Flag(Me(), 'F', nil, true)", "Check_Story_Flag(Me(), 'F', Unit(), false)"}) {
        const auto run = story_run(std::string("Flag(") + call + ") Mark(1)");
        expect(run.loaded && run.marks == std::vector<int>{1} && run.flags == std::vector<bool>{false} && only_code(run, std::string(auth::codes::unsupported_api)) && run.commands == 0,
            std::string("#7977 f5: ") + call + " answers false with a note");
    }
    // #8016: in a battle with its own plot the call reads that plot's flags, and only a reset check of a set flag stages its
    // clear, which the commit applies. The flag belongs to one player, and a check that names an object finds none.
    {
        std::set<std::pair<std::uint32_t, std::string>> kept{{1, "SET"}, {2, "OTHER"}};
        auto link = std::make_shared<foc::StoryPlotLink>();
        link->apply = [](const eawr::sim::galactic::story::PlotCommand&) { return eawr::core::Result<void>::success(); };
        link->flag = [&](auto player, std::string_view name) { return kept.contains({player, std::string(name)}); };
        link->clear_flag = [&](auto player, std::string_view name) { kept.erase({player, std::string(name)}); };
        const auto read = story_run("Flag(Check_Story_Flag(Me(), 'SET', nil, false)) Flag(Check_Story_Flag(Me(), 'OTHER', nil, true)) "
            "Flag(Check_Story_Flag(Me(), 'SET', Unit(), true)) Mark(1)", link);
        expect(read.loaded && read.marks == std::vector<int>{1} && read.flags == std::vector<bool>{true, false, false} && read.codes.empty()
            && read.commands == 0, "TL-S3: a story battle's flag is read for its player, without a note or a clear");
        const auto reset = story_run("Flag(Check_Story_Flag(Me(), 'SET', nil, true)) Mark(1)", link);
        expect(reset.flags == std::vector<bool>{true} && reset.codes.empty() && reset.issued.size() == 1
            && reset.issued.front().verb == foc::verb_story_plot, "TL-S3: a reset check of a set flag stages its clear");
        for (const auto& command : reset.issued)
            expect(foc::detail::commit_story_plot(link.get(), command).empty(), "the clear commits");
        expect(kept == std::set<std::pair<std::uint32_t, std::string>>{{2, "OTHER"}}, "TL-S3: only the flag that was read is cleared");
    }
    script_error_call("Check_Story_Flag(2 args)", "Check_Story_Flag(Me(), 'F')");
    script_error_call("Check_Story_Flag(3 args)", "Check_Story_Flag(Me(), 'F', Unit())");
    script_error_call("Check_Story_Flag(non-player)", "Check_Story_Flag(5, 'F', nil, true)");
    script_error_call("Check_Story_Flag(non-string)", "Check_Story_Flag(Me(), 7, nil, true)");
    script_error_call("Check_Story_Flag(bad object)", "Check_Story_Flag(Me(), 'F', 'X', true)");
    script_error_call("Check_Story_Flag(bad reset)", "Check_Story_Flag(Me(), 'F', nil, 'yes')");
    script_error_call("Check_Story_Flag(5 args)", "Check_Story_Flag(Me(), 'F', nil, true, 1)");

    // WGUI-115: Game_Message stages its key as one presentation request for the battle's advisor popup, with no note.
    {
        const auto run = story_run("Game_Message('TEXT_KEY') Mark(1)");
        const auto* key = run.presented.size() == 1 && run.presented[0].arguments.size() == 2
            ? std::get_if<std::string>(&run.presented[0].arguments[1].data) : nullptr;
        expect(run.loaded && run.marks == std::vector<int>{1} && run.codes.empty() && run.commands == 0 && key != nullptr
            && *key == "TEXT_KEY" && run.presented[0].verb == foc::verb_presentation_call, "Game_Message stages its key");
    }
    bad_call("Game_Message()", "Game_Message()");
    bad_call("Game_Message(number)", "Game_Message(4)");
    bad_call("Game_Message(2 args)", "Game_Message('A', 'B')");

    valid_call("Add_Objective", "Add_Objective('TEXT_OBJ')");
    valid_call("Add_Objective(extra)", "Add_Objective('TEXT_OBJ', 1, 2)");
    bad_call("Add_Objective()", "Add_Objective()");
    bad_call("Add_Objective(number)", "Add_Objective(1)");

    for (const char* name : {"Add_Planet_Highlight", "Remove_Planet_Highlight"}) {
        valid_call(name, std::string(name) + "(Unit())");
        bad_call(std::string(name) + "()", std::string(name) + "()");
        bad_call(std::string(name) + "(string)", std::string(name) + "('Kuat')");
    }
    // OPC-17: Remove_All_Text reads no argument and stages its name as one presentation request, with no note.
    for (const char* call : {"Remove_All_Text()", "Remove_All_Text('x')"}) {
        const auto run = story_run(std::string(call) + " Mark(1)");
        const auto* name = run.issued.size() == 1 && run.issued[0].arguments.size() == 1
            ? std::get_if<std::string>(&run.issued[0].arguments[0].data) : nullptr;
        expect(run.loaded && run.marks == std::vector<int>{1} && run.codes.empty() && name != nullptr && *name == "Remove_All_Text"
            && run.issued[0].verb == foc::verb_presentation_call, std::string("OPC-17: ") + call + " stages the call name");
    }

    // OPC-18: Highlight / Highlight_Small take a Boolean and an optional number height (one or two parameters) and stage the call
    // name, the object, the switch and the height as raw fixed point, with no note. Any other shape is a script error.
    for (const char* name : {"Highlight", "Highlight_Small"}) {
        const auto words = [](const StoryRun& run) {
            std::vector<std::string> out;
            if (run.issued.size() != 1 || run.issued[0].verb != foc::verb_presentation_call) return out;
            for (const auto& argument : run.issued[0].arguments)
                if (const auto* text = std::get_if<std::string>(&argument.data)) out.push_back(*text);
            return out;
        };
        const auto on = story_run(std::string("Unit().") + name + "(true) Mark(1)");
        expect(on.loaded && on.marks == std::vector<int>{1} && on.codes.empty()
            && words(on) == std::vector<std::string>{name, "10", "1", "0"}, std::string("OPC-18: ") + name + "(true) stages the call");
        const auto raised = story_run(std::string("Unit().") + name + "(true, -50) Mark(1)");
        expect(raised.loaded && raised.marks == std::vector<int>{1} && raised.codes.empty()
            && words(raised) == std::vector<std::string>{name, "10", "1", std::to_string(-50LL * eawr::sim::math::Fixed::scale)},
            std::string("OPC-18: ") + name + "(true, -50) stages the height");
        const auto off = story_run(std::string("Unit().") + name + "(false) Mark(1)");
        expect(off.loaded && off.marks == std::vector<int>{1} && off.codes.empty()
            && words(off) == std::vector<std::string>{name, "10", "0", "0"}, std::string("OPC-18: ") + name + "(false) stages the call");
        bad_call(std::string(name) + "()", std::string("Unit().") + name + "()");
        bad_call(std::string(name) + "(number)", std::string("Unit().") + name + "(1)");
        bad_call(std::string(name) + "(on, string)", std::string("Unit().") + name + "(true, 'big')");
        bad_call(std::string(name) + "(on, height, extra)", std::string("Unit().") + name + "(true, 1, 2)");
        const auto dead = story_run(std::string("Dead().") + name + "(true) Mark(1)");
        expect(dead.loaded && dead.marks == std::vector<int>{1} && dead.codes.empty(),
            std::string("#7977 f5: ") + name + " on a dead object answers nothing, silently");
    }
}

} // namespace foc_contract
