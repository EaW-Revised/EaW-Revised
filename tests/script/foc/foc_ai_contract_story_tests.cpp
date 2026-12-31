// #7977 family 5 (story flags and events) in the battle script hosts: argument validation like the galactic bindings, an
// unsupported_api note for the effect a battle has no state for, and a script fault (never missing_api) for a bad call.

#include "foc_ai_contract_fixtures.hpp"
#include "story_plot_bindings.hpp"
#include "tactical_ai_internal.hpp"

#include <cstdint>
#include <functional>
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

// `prepare` changes the host and its view (unit 10 of player 1 is there) before the script runs.
using Prepare = std::function<void(foc::detail::Host&, foc::detail::WorldView&)>;
StoryRun story_run(const std::string& body, std::shared_ptr<const foc::StoryPlotLink> plots = {}, const Prepare& prepare = {}) {
    StoryRun out;
    auto host = std::make_shared<foc::detail::Host>();
    auto view = std::make_shared<foc::detail::WorldView>();
    foc::detail::ViewUnit unit;
    unit.id = 10; unit.owner = 1; unit.type = 100;
    view->units.push_back(unit);
    view->players = {{1, 1, 0}};
    if (prepare) prepare(*host, *view);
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
    test_binding("Other", [](auth::BindingContext&, const auth::ValueList&) -> eawr::core::Result<auth::ValueList> {
        return eawr::core::Result<auth::ValueList>::success({auth::Value{Handle{foc::handle_game_object, 11}}});
    });
    test_binding("Place", [](auth::BindingContext&, const auth::ValueList&) -> eawr::core::Result<auth::ValueList> {
        return eawr::core::Result<auth::ValueList>::success({auth::Value{Handle{foc::ai::handle_ai_target, 5}}});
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

// One script error: the thread runs on to its end (Mark), then the script ends, and nothing but the error is reported.
void ends_the_script(const StoryRun& run, const std::string& name) {
    expect(run.loaded && run.marks == std::vector<int>{1} && run.ended && run.codes.size() == 1
        && only_code(run, std::string(auth::codes::invalid_request)), name + " is a script error that ends the script");
}

// FH-25 (#11917): unit 10 fires A and carries B; unit 11 is the target. The multipliers of the rule's own test case: X does
// half against the shield armour, everything else 1.
void weapon_switch_contracts() {
    const auto q = [](const std::int64_t half) { return eawr::sim::math::Fixed::from_ratio(half, 2).value(); };
    const foc::AiProjectile a{q(20), {}, "X", true, true}, b{q(12), {}, "Y", true, true};
    struct Case {
        const char* name;
        std::vector<foc::AiProjectile> projectiles;
        bool shield;
        bool expected;
    };
    const auto changed = [](foc::AiProjectile projectile, const auto& change) { change(projectile); return projectile; };
    const auto five = changed(b, [&](auto& p) { p.damage = q(10); });
    const std::vector<Case> cases{
        {"the shield up, 5 against 6", {a, b}, true, true},
        {"the shield at 0, 10 against 6", {a, b}, false, false},
        {"a tie of 5 and 5", {a, five}, true, false},
        {"the other projectile does no shield damage", {a, changed(b, [](auto& p) { p.shield_damage = false; })}, true, false},
        {"the other projectile does no hull damage, shield up", {a, changed(b, [](auto& p) { p.hitpoint_damage = false; })}, true, true},
        {"the current projectile does no shield damage", {changed(a, [](auto& p) { p.shield_damage = false; }), b}, true, true},
        {"the current projectile does no hull damage", {changed(a, [](auto& p) { p.hitpoint_damage = false; }), b}, false, true},
        {"neither does shield damage", {changed(a, [](auto& p) { p.shield_damage = false; }),
            changed(b, [](auto& p) { p.shield_damage = false; })}, true, false},
        {"the other projectile's larger blast counts", {a, changed(b, [&](auto& p) { p.blast_damage = q(22); })}, false, true},
        {"the other projectile's smaller blast does not lower it", {a, changed(b, [&](auto& p) { p.blast_damage = q(2); })}, true, true},
        {"the current projectile's own blast is not counted", {changed(a, [&](auto& p) { p.blast_damage = q(200); }), b}, true, true},
        {"an unknown damage type multiplies by 1", {changed(a, [](auto& p) { p.damage_type = "UNLISTED"; }), b}, true, false},
        {"one projectile type", {}, true, false},
    };
    const auto scene = [](const Case& row) -> Prepare {
        return [&row](foc::detail::Host& host, foc::detail::WorldView& view) {
            foc::AiType shooter, target;
            shooter.type_id = 100; shooter.name = "SHOOTER"; shooter.switch_projectiles = row.projectiles;
            target.type_id = 101; target.name = "TARGET"; target.armor_type = "HULL"; target.shield_armor_type = "SHIELD";
            host.setup.content.types = {shooter, target};
            for (const auto& type : host.setup.content.types) host.types.emplace(type.type_id, &type);
            host.setup.content.armor_multipliers = {{{"X", "SHIELD"}, eawr::sim::math::Fixed::from_ratio(1, 2).value()},
                {{"X", "HULL"}, eawr::sim::math::Fixed::from_integer(1).value()}};
            auto unit = view.units.front();
            unit.id = 11; unit.owner = 2; unit.type = 101;
            unit.shield = eawr::script::numeric::LuaNumber(row.shield ? 1 : 0);
            view.units.push_back(unit);
        };
    };
    for (const auto& row : cases) {
        const auto run = story_run("Flag(Unit().Should_Switch_Weapons(Other())) Mark(1)", {}, scene(row));
        expect(run.loaded && run.marks == std::vector<int>{1} && run.flags == std::vector<bool>{row.expected} && run.codes.empty()
            && run.commands == 0, std::string("FH-25: Should_Switch_Weapons, ") + row.name);
    }
    for (const char* argument : {"", "Other(), 1", "nil", "'TARGET'", "3", "Me()", "Dead()", "Place()"}) {
        const std::string call = std::string("Unit().Should_Switch_Weapons(") + argument + ")";
        ends_the_script(story_run("local answer = " + call + " if answer == nil then Mark(1) end", {}, scene(cases.front())), "FH-25: " + call);
        // A type with fewer than two projectile types answers before the argument is looked at.
        const auto single = story_run("Flag(" + call + ") Mark(1)", {}, scene(cases.back()));
        expect(single.flags == std::vector<bool>{false} && single.codes.empty() && !single.ended,
            "FH-25: " + call + " is false for one projectile type");
    }
}

// FH-24a (#11903): the two effects are read from the object itself, in any letter case; every other name is a script error.
void ability_effect_contracts() {
    const auto scene = [](const bool tractor, const bool stunned) -> Prepare {
        return [=](foc::detail::Host&, foc::detail::WorldView& view) {
            view.units.front().in_tractor_beam = tractor;
            view.units.front().ion_stunned = stunned;
            view.units.front().abilities.push_back({});
            view.units.front().abilities.back().kind = tactical::AbilityKind::turbo;
            view.units.front().abilities.back().active = true;
        };
    };
    const std::string both = "Flag(Unit().Is_Under_Effects_Of_Ability('TRACTOR_BEAM')) Flag(Unit().Is_Under_Effects_Of_Ability('Tractor_Beam')) "
        "Flag(Unit().Is_Under_Effects_Of_Ability('ION_CANNON_SHOT')) Flag(Unit().Is_Under_Effects_Of_Ability('ion_cannon_shot')) Mark(1)";
    for (const auto& [tractor, stunned] : {std::pair{false, false}, std::pair{true, false}, std::pair{false, true}, std::pair{true, true}}) {
        const auto run = story_run(both, {}, scene(tractor, stunned));
        expect(run.loaded && run.marks == std::vector<int>{1} && run.codes.empty()
            && run.flags == std::vector<bool>{tractor, tractor, stunned, stunned}, "FH-24a: each effect answers for itself, in any letter case");
    }
    for (const char* argument : {"'TURBO'", "'NO_SUCH_ABILITY'", "''", "", "5", "nil", "Unit()", "'TRACTOR_BEAM', 1"}) {
        const std::string call = std::string("Unit().Is_Under_Effects_Of_Ability(") + argument + ")";
        ends_the_script(story_run("if " + call + " == nil then Mark(1) end", {}, scene(true, true)), "FH-24a: " + call);
    }
}

// TL-27 (#11908): the player must hold an AI player type, whoever plays it and with a side in the battle or without one. A side
// of the computer is accepted in silence. The others are accepted with a note that no battle AI is created, once per player.
void script_actor_contracts() {
    enum class Side { computer, human, human_standby, taken_over, none };
    const auto scene = [](const Side side, const bool type) -> Prepare {
        return [=](foc::detail::Host& host, foc::detail::WorldView&) {
            host.setup.faction_names = {"REBEL", "EMPIRE", "UNDERWORLD", "HOSTILE"};
            host.setup.campaign_players = {{"UNDERWORLD", 7, true}, {"EMPIRE", 8, false}, {"HOSTILE", 9, false}};
            if (side == Side::none) { host.setup.campaign_players.push_back({"REBEL", 1, type}); return; }
            foc::AiPlayer player;
            player.player = 1; player.faction = "REBEL"; player.profile = type;
            player.human = side == Side::human;
            player.ai = side != Side::human;
            // A side prepared as AI that a human still holds: a lobby human's stand-in, or a computer's side a human took over.
            if (side == Side::human_standby || side == Side::taken_over) host.setup.departure_players = {1};
            host.setup.players = {player};
            host.players.emplace(1, &host.setup.players.front());
        };
    };
    const std::string twice = "Flag(Me().Enable_As_Actor() == nil) Flag(Me().Enable_As_Actor(1, 'x') == nil) Mark(1)";
    const auto accepted = [&](const StoryRun& run, const std::size_t notes, const std::string& name) {
        expect(run.loaded && run.marks == std::vector<int>{1} && run.flags == std::vector<bool>{true, true} && run.commands == 0 && !run.ended,
            "TL-27: accepted, also a second time and with arguments: " + name);
        expect(run.codes == std::vector<std::string>(notes, std::string(auth::codes::unsupported_api)), "TL-27: the notes of " + name);
    };
    for (const bool type : {true, false}) accepted(story_run(twice, {}, scene(Side::computer, type)), 0, "a side of the computer player");
    accepted(story_run(twice, {}, scene(Side::human, true)), 1, "a human's side with an AI player type");
    accepted(story_run(twice, {}, scene(Side::taken_over, true)), 1, "a computer's side that a human took over");
    accepted(story_run(twice, {}, scene(Side::none, true)), 1, "a campaign player without a side, with an AI player type");
    const auto both = story_run("local other = Find_Player('UNDERWORLD') Me().Enable_As_Actor() other.Enable_As_Actor() "
        "Me().Enable_As_Actor() other.Enable_As_Actor() Mark(1)", {}, scene(Side::human, true));
    expect(both.marks == std::vector<int>{1} && both.messages.size() == 2 && both.messages[0].find("REBEL") != std::string::npos
        && both.messages[1].find("UNDERWORLD") != std::string::npos, "TL-27: one note for each player, which names its faction");
    for (const auto& [side, name] : {std::pair{Side::human, "a human's side without a type, as every skirmish human"},
             std::pair{Side::human_standby, "a skirmish human whose side has a stand-in"},
             std::pair{Side::none, "a campaign player without a side and without a type"}})
        ends_the_script(story_run("Me().Enable_As_Actor() Mark(1)", {}, scene(side, false)), std::string("TL-27: Enable_As_Actor for ") + name);
    const auto raid = story_run("local hostile = Find_Player('HOSTILE') Flag(hostile.Is_Valid()) hostile.Enable_As_Actor() Mark(1)",
        {}, scene(Side::computer, true));
    ends_the_script(raid, "TL-27: the campaign player has no AI");
    expect(raid.flags == std::vector<bool>{true} && !raid.messages.empty()
        && raid.messages.front().find("Enable_As_Actor") != std::string::npos,
        "SSU-11: the raid finds a valid player and reaches the actor call");
}

} // namespace

void battle_story_contracts() {
    const Prepare lobby = [](foc::detail::Host& host, foc::detail::WorldView&) {
        host.setup.faction_names = {"REBEL", "EMPIRE", "HOSTILE"};
        host.setup.players = {{5, "REBEL", false, true, ""}, {2, "REBEL", false, false, ""}, {6, "HOSTILE", false, false, ""}};
        for (const auto& player : host.setup.players) host.players.emplace(player.player, &player);
    };
    const auto lookup = story_run("Flag(Find_Player('rebel').Get_ID() == 2) Flag(Find_Player('Hostile').Is_Valid()) "
        "Flag(Find_Player('Empire') == nil) Mark(1)", {}, lobby);
    expect(lookup.loaded && !lookup.ended && lookup.codes.empty() && lookup.flags == std::vector<bool>{true, true, true},
        "SSU-11: lowest lobby ID, extra faction and an unchosen playable faction");
    ends_the_script(story_run("Find_Player('Unknown_Faction') Mark(1)", {}, lobby), "SSU-11: unknown skirmish faction");
    ends_the_script(story_run("Find_Player('Hostile').Enable_As_Actor() Mark(1)", {}, lobby), "TL-27: extra skirmish player");
    weapon_switch_contracts();
    ability_effect_contracts();
    script_actor_contracts();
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

    // OPC-26: a skirmish has no objective list, so the call is noted there and the script goes on.
    const Prepare skirmish = [](foc::detail::Host& host, foc::detail::WorldView&) { host.setup.perception.campaign_game = false; };
    for (const std::string call : {"Add_Objective('TEXT_OBJ')", "Add_Objective('TEXT_OBJ', 1, 2)"}) {
        const auto run = story_run(call + " Mark(1)", {}, skirmish);
        expect(run.loaded && run.marks == std::vector<int>{1} && run.commands == 0
            && only_code(run, std::string(auth::codes::unsupported_api)), "OPC-26: " + call + " is noted in a skirmish");
    }
    bad_call("Add_Objective()", "Add_Objective()");
    bad_call("Add_Objective(number)", "Add_Objective(1)");
    // In a campaign battle it stages its name, the key and whether the text is battle information, with no note.
    const Prepare campaign = [](foc::detail::Host& host, foc::detail::WorldView&) { host.setup.perception.campaign_game = true; };
    for (const auto& [call, information] : std::vector<std::pair<std::string, std::string>>{{"Add_Objective('TEXT_OBJ')", "0"},
            {"Add_Objective('TEXT_OBJ', false)", "0"}, {"Add_Objective('TEXT_OBJ', true)", "1"}}) {
        const auto run = story_run(call + " Mark(1)", {}, campaign);
        std::vector<std::string> words;
        if (run.issued.size() == 1 && run.issued[0].verb == foc::verb_presentation_call)
            for (const auto& argument : run.issued[0].arguments)
                if (const auto* word = std::get_if<std::string>(&argument.data)) words.push_back(*word);
        expect(run.loaded && run.marks == std::vector<int>{1} && run.codes.empty()
            && words == std::vector<std::string>{"Add_Objective", "TEXT_OBJ", information}, "OPC-26: " + call + " stages its words");
    }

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
