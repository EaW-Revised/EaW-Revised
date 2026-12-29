#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "galactic/story_hud_state.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/story_gui_request.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// legacy #6634: a story script's Letter_Box_In(seconds) / Letter_Box_Out(seconds) reach the plot owner's seat as local
// presentation requests, in script order, and change nothing the simulation hashes. A call without one finite,
// non-negative number is a named fault of that script thread, never a match abort. Synthetic names only.
namespace {
namespace st = eawr::sim::galactic::story;
namespace gc = eawr::sim::galactic;
namespace auth = eawr::script::authoritative;
namespace cpn = eawr::campaign;
using eawr::testing::take;
using galactic_test::expect;

struct ExampleGuiLookup final : cpn::StoryGuiLookup {
    bool component(std::string_view name) const override { return name == "ExampleButton"; }
};

void gui_call_contract() {
    const cpn::StoryGuiRegistry peer_one({"ExampleButton", "ExampleShell", "examplebutton"});
    const cpn::StoryGuiRegistry peer_two({"exampleshell", "EXAMPLEBUTTON"});
    expect(peer_one.digest() == peer_two.digest(), "peers seal the same registry independent of name order and case");
    expect(peer_one.component("EXAMPLEbutton") && !peer_one.component("Missing"),
        "sealed component lookup is case insensitive and rejects unknown names");
    const ExampleGuiLookup lookup;
    const auto text = [](std::string value) { return auth::Value::text(std::move(value)); };
    const auto number = [](int value) { return auth::Value::number(eawr::script::numeric::LuaNumber{value}); };
    const auth::ValueList enabled{text("ExampleButton"), auth::Value{true}};
    const auto visible = cpn::parse_story_gui_request("GUI_Component_Visibility", enabled, lookup);
    expect(visible && visible.value().flag && visible.value().component == "ExampleButton", "GUI visibility accepts a component and Boolean");
    expect(!cpn::parse_story_gui_request("GUI_Component_Enable", {text("ExampleButton"), number(1)}, lookup),
        "GUI enable rejects a numeric flag");
    expect(!cpn::parse_story_gui_request("GUI_Component_Visibility", {text("Missing"), auth::Value{true}}, lookup),
        "GUI call rejects an unknown component");
    expect(cpn::parse_story_gui_request("GUI_Component_Text", {text("ExampleButton"), text("TEXT_EXAMPLE")}, lookup).has_value(),
        "GUI text resolves the supplied text ID");
    expect(cpn::parse_story_gui_request("GUI_Component_Text", {text("ExampleButton"), text("runtime text")}, lookup).has_value(),
        "GUI text accepts a literal when no text entry matches");
    expect(cpn::parse_story_gui_request("GUI_Component_Text", {text("ExampleButton"), text("")}, lookup).has_value(),
        "GUI text accepts an empty string through the same fallback");
    expect(cpn::parse_story_gui_request("GUI_Button_Icon", {text("ExampleButton"), text("icon.tga"),
        number(0), number(1), number(0), number(1)}, lookup).has_value(), "GUI icon accepts channel endpoints");
    expect(!cpn::parse_story_gui_request("GUI_Button_Icon", {text("ExampleButton"), text("icon.tga"),
        number(0), number(2), number(0), number(1)}, lookup), "GUI icon rejects an out-of-range channel");
    expect(!cpn::parse_story_gui_request("GUI_Button_Icon", enabled, lookup), "GUI icon requires six arguments");
    // Bad arguments of every binding take the same refusal as an unknown name (SGC-03).
    const auto refused = [&](std::string_view call, const auth::ValueList& arguments) {
        return !cpn::parse_story_gui_request(call, arguments, lookup);
    };
    expect(refused("GUI_Component_Visibility", {}) && refused("GUI_Component_Visibility", {text("ExampleButton")})
        && refused("GUI_Component_Visibility", {text("ExampleButton"), auth::Value{true}, auth::Value{true}}),
        "GUI visibility needs exactly two arguments");
    expect(refused("GUI_Component_Visibility", {number(1), auth::Value{true}}) && refused("GUI_Component_Visibility", {text("ExampleButton"), text("true")}),
        "GUI visibility needs a string name and a Boolean");
    expect(refused("GUI_Component_Enable", {text("ExampleButton")}) && refused("GUI_Component_Enable", {auth::Value{true}, auth::Value{true}}),
        "GUI enable needs a string name and a Boolean");
    expect(refused("GUI_Component_Text", {text("ExampleButton")}) && refused("GUI_Component_Text", {text("ExampleButton"), number(5)})
        && refused("GUI_Component_Text", {text("ExampleButton"), auth::Value{true}}) && refused("GUI_Component_Text", {text("Missing"), text("x")}),
        "GUI text needs a string name and a string value");
    expect(refused("GUI_Button_Icon", {text("ExampleButton"), text("icon.tga"), number(0), number(0), number(0)})
        && refused("GUI_Button_Icon", {text("ExampleButton"), number(1), number(0), number(0), number(0), number(1)})
        && refused("GUI_Button_Icon", {text("ExampleButton"), text("icon.tga"), text("1"), number(0), number(0), number(1)})
        && refused("GUI_Button_Icon", {text("ExampleButton"), text("icon.tga"), number(-1), number(0), number(0), number(1)})
        && refused("GUI_Button_Icon", {text("Missing"), text("icon.tga"), number(0), number(0), number(0), number(1)}),
        "GUI icon refuses a short list, a non-string texture, a non-number channel, a channel below 0 and an unknown name");
    expect(refused("GUI_Component_Flash", {text("ExampleButton"), auth::Value{true}}), "starting a flash is a separate call");
    expect(refused("GUI_Component_Stop_Flash", {}) && refused("GUI_Component_Stop_Flash", enabled)
        && refused("GUI_Component_Stop_Flash", {number(1)}) && refused("GUI_Component_Stop_Flash", {text("Missing")}),
        "stopping a flash requires exactly one linked component name");
    expect(cpn::parse_story_gui_request("GUI_Component_Visibility", {text("EXAMPLEBUTTON"), auth::Value{false}}, peer_one)
        && !cpn::parse_story_gui_request("GUI_Component_Visibility", {text("ExampleButton"), auth::Value{false}}, cpn::StoryGuiRegistry(std::vector<std::string>{})),
        "an empty registry (a host with no command-bar data) finds no component");
}

void write(const std::filesystem::path& path, const std::string& body) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << body;
}

// Owner 1: the good scene (in over 2 s, a pause of frames, out at once). Owner 2: seven faulty calls, one per thread (missing, text, negative, extra, NaN, +inf, -inf).
constexpr std::string_view good_script = R"LUA(
function Base_Definitions() end
function main()
    GUI_Component_Visibility("ExampleButton", true)
    GUI_Component_Enable("ExampleButton", false)
    GUI_Component_Text("ExampleButton", "TEXT_EXAMPLE")
    GUI_Button_Icon("ExampleButton", "icon.tga", 0, 1, 0, 1)
    GUI_Component_Stop_Flash("EXAMPLEbutton")
    Letter_Box_In(2)
    for i = 1, 20 do coroutine.yield(true) end
    Letter_Box_Out(0)
    for i = 1, 20 do coroutine.yield(true) end
    Letter_Box_In(0.5)
end
)LUA";
constexpr std::string_view bad_script = R"LUA(
function Base_Definitions() end
function Fault_One() Letter_Box_In() end
function Fault_Two() Letter_Box_In("soon") end
function Fault_Three() Letter_Box_Out(-1) end
function Fault_Four() Letter_Box_Out(1, 2) end
function Fault_Five() Letter_Box_In(0 / 0) end
function Fault_Six() Letter_Box_Out(1 / 0) end
function Fault_Seven() Letter_Box_Out(-1 / 0) end
function Fault_Gui()
    GUI_Component_Enable("Missing", true)
    Letter_Box_In(9)
end
function main()
    Create_Thread("Fault_One")
    Create_Thread("Fault_Two")
    Create_Thread("Fault_Three")
    Create_Thread("Fault_Four")
    Create_Thread("Fault_Five")
    Create_Thread("Fault_Six")
    Create_Thread("Fault_Seven")
    Create_Thread("Fault_Gui")
    for i = 1, 5 do coroutine.yield(true) end
    Letter_Box_In(3)
end
)LUA";

std::vector<st::SubPlotDef> plots() {
    st::SubPlotDef good;
    good.name = "Good.xml"; good.script = "Letterbox_Good"; good.owner = 1;
    st::SubPlotDef bad;
    bad.name = "Bad.xml"; bad.script = "Letterbox_Bad"; bad.owner = 2;
    return {good, bad};
}

struct Outcome {
    std::string digest, trail;
    std::uint64_t first_gui_tick{}; // the completed tick of the first GUI request
};

// `recording_end`: the replayed recording ends with this tick, and so does the run.
Outcome run(const std::size_t workers, const std::filesystem::path& root, const bool replaying, const std::uint64_t recording_end = 1000) {
    gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 4;
    const auto setup = gc::synthetic_galaxy(shape);
    const bool to_the_end = recording_end != 1000;
    const std::string tag = to_the_end ? "e" : replaying ? "r" : "w";
    const auto folder = root / (tag + std::to_string(workers));
    std::filesystem::remove_all(folder);
    write(folder / "loose" / "scripts" / "story" / "Letterbox_Good.lua", std::string(good_script));
    write(folder / "loose" / "scripts" / "story" / "Letterbox_Bad.lua", std::string(bad_script));
    eawr::vfs::MountSpec mount; mount.layer_id = "letterbox-" + tag + "-" + std::to_string(workers); mount.data_root = folder / "loose";
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const auto subs = plots();
    const auto content = take(cpn::GalacticStoryScripts::load(files, subs));
    expect(content->notes().empty(), "both scripts are Story modules of the mounted data");

    st::Config config;
    config.factions = {{"ALPHA", 1}, {"BETA", 2}};
    cpn::GalacticStoryPlayers players;
    players.factions = {"Alpha", "Beta"};
    players.players = {{1, "Alpha"}, {2, "Beta"}};
    players.gui_lookup = std::make_shared<const cpn::StoryGuiRegistry>(std::vector<std::string>{"ExampleButton"});
    auth::SessionConfig scheduler_config;
    scheduler_config.seed = setup.seed; scheduler_config.galactic_clock = true; scheduler_config.tick_duration = {1, 30};
    const auto link = std::make_shared<cpn::GalacticStoryLink>();
    auto ai = take(auth::ScriptScheduler::create(scheduler_config, {}));
    auto story = take(cpn::create_galactic_story_scheduler(*content, scheduler_config, false, players, {}, {}, link));
    std::vector<std::string> notes;
    take(cpn::start_galactic_story_scripts(story, *content, notes));
    expect(notes.empty(), "the scripts start");

    const eawr::platform::ThreadWorkerAdapter executor(workers);
    auto game = take(cpn::GameSession::create(setup));
    take(game.install_story(config, {{1, "plot.xml"}}, subs));
    take(game.install_galactic_scripts(std::move(ai), std::move(story)));
    game.bind_story_scripts(content);
    take(game.connect_story_link(link));
    if (replaying) {
        // A session reconstructing a recording makes no local presentation request. One native effect that falls due long
        // after this run's last tick keeps the world in native replay for every step below; one that falls due in the last tick
        // ends the world's replay inside that step, before the scripts run.
        gc::NativeEffect pending;
        pending.frontier = recording_end; pending.sequence = 1; pending.phase = gc::NativeEffectPhase::barrier; pending.kind = gc::NativeEffectKind::cash;
        pending.payload = {0};
        take(game.configure_native_replay_owners([&](gc::GalacticSession& world) {
            world.set_native_effect_replayer(gc::NativeEffectKind::cash,
                [](auto&, const auto&, const auto&) { return eawr::core::Result<void>::success(); });
            const std::array<gc::NativeEffect, 1> effects{pending};
            return world.stage_native_replay(effects, recording_end);
        }));
    }

    eawr::viewer::galactic::StoryHudState hud;
    hud.flash_until_pressed("ExampleButton");
    hud.flash_until_pressed("OtherButton");
    Outcome out;
    std::vector<std::string> requests_one, requests_two, gui_requests;
    std::size_t faults{}, gui_faults{};
    for (int i = 0; i < 90 && game.completed_tick() < recording_end; ++i) {
        const auto tick = take(game.step(executor));
        for (const auto& row : tick.story_presentation) {
            const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
            if (request && request->consumer == st::Consumer::gui) {
                hud.apply(*request);
                if (!out.first_gui_tick) out.first_gui_tick = tick.completed_tick;
                std::string line = std::to_string(row.owner) + ":" + request->reward_name;
                for (const auto& parameter : request->parameters) line += ":" + parameter;
                gui_requests.push_back(std::move(line));
            }
            if (!request || request->consumer != st::Consumer::camera) continue;
            (row.owner == 1 ? requests_one : requests_two).push_back(request->reward_name + ":" + request->parameters.front());
        }
        for (const auto& diagnostic : tick.diagnostics) {
            if (diagnostic.message.find("Letter_Box_") != std::string::npos) ++faults;
            if (diagnostic.message.find("GUI_Component_Enable") != std::string::npos) ++gui_faults;
        }
    }
    if (replaying) {
        expect(requests_one.empty() && requests_two.empty(), "a session in native replay makes no letterbox request");
        expect(gui_requests.empty(), "native replay makes no GUI presentation requests");
        if (to_the_end) {
            expect(game.completed_tick() == recording_end && !game.galaxy().replaying_native_effects(), "the recording's last step ends the replay");
            return out;
        }
    } else {
        expect(gui_requests == (std::vector<std::string>{"1:GUI_Component_Visibility:ExampleButton:1",
            "1:GUI_Component_Enable:ExampleButton:0", "1:GUI_Component_Text:ExampleButton:TEXT_EXAMPLE",
            "1:GUI_Button_Icon:ExampleButton:icon.tga:0:1:0:1", "1:GUI_Component_Stop_Flash:EXAMPLEbutton"}),
            "GUI calls reach only the plot owner in script order");
        expect(hud.take_finished() == std::vector<std::string>{"ExampleButton"} && hud.flashes().size() == 1
            && hud.flashes().front().component == "OtherButton", "the script stops just the named perpetual flash");
        expect(requests_one == (std::vector<std::string>{"LETTER_BOX_IN:2", "LETTER_BOX_OUT:0", "LETTER_BOX_IN:0.5"}),
            "the owner's seat gets the calls in script order, with the seconds as written");
        expect(requests_two == std::vector<std::string>{"LETTER_BOX_IN:9"},
            "the seven faulty calls publish nothing; the invalid GUI component's thread runs on to its own good call, and the script "
            "then ends before main's later call (SGC-02, L-61)");
    }
    expect(faults >= 7, "each faulty call is a named script fault, the match runs on");
    expect(gui_faults == 1, "an invalid GUI component is one script error, and its script ends");
    out.digest = game.state_sha256();
    for (const auto& line : requests_one) out.trail += "1:" + line + ";";
    for (const auto& line : requests_two) out.trail += "2:" + line + ";";
    for (const auto& line : gui_requests) out.trail += line + ";";
    out.trail += std::to_string(faults);
    return out;
}
// The GUI rows of one tick as "owner:call:component:value..." lines (the same shape the viewer-side consumer reads).
template <class Tick>
std::vector<std::string> gui_lines(const Tick& tick) {
    std::vector<std::string> lines;
    for (const auto& row : tick.story_presentation) {
        const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
        if (!request || request->consumer != st::Consumer::gui) continue;
        std::string line = std::to_string(row.owner) + ":" + request->reward_name;
        for (const auto& parameter : request->parameters) line += ":" + parameter;
        lines.push_back(std::move(line));
    }
    return lines;
}

// One plot of owner 1 running `script` over `registry` for `ticks` steps; `observe` sees every tick result. Returns the session digest.
template <class Observe>
std::string run_single(const std::size_t workers, const std::filesystem::path& root, const std::string& tag, const std::string& script,
    std::vector<std::string> registry, const int ticks, Observe&& observe) {
    gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 4;
    const auto setup = gc::synthetic_galaxy(shape);
    const auto folder = root / (tag + std::to_string(workers));
    std::filesystem::remove_all(folder);
    write(folder / "loose" / "scripts" / "story" / "Letterbox_Single.lua", script);
    eawr::vfs::MountSpec mount; mount.layer_id = "letterbox-" + tag + std::to_string(workers); mount.data_root = folder / "loose";
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    st::SubPlotDef single;
    single.name = "Single.xml"; single.script = "Letterbox_Single"; single.owner = 1;
    const std::vector<st::SubPlotDef> subs{single};
    const auto content = take(cpn::GalacticStoryScripts::load(files, subs));
    expect(content->notes().empty(), "the script is a Story module of the mounted data");

    st::Config config;
    config.factions = {{"ALPHA", 1}, {"BETA", 2}};
    cpn::GalacticStoryPlayers players;
    players.factions = {"Alpha", "Beta"};
    players.players = {{1, "Alpha"}, {2, "Beta"}};
    players.gui_lookup = std::make_shared<const cpn::StoryGuiRegistry>(std::move(registry));
    auth::SessionConfig scheduler_config;
    scheduler_config.seed = setup.seed; scheduler_config.galactic_clock = true; scheduler_config.tick_duration = {1, 30};
    const auto link = std::make_shared<cpn::GalacticStoryLink>();
    auto ai = take(auth::ScriptScheduler::create(scheduler_config, {}));
    auto story = take(cpn::create_galactic_story_scheduler(*content, scheduler_config, false, players, {}, {}, link));
    std::vector<std::string> notes;
    take(cpn::start_galactic_story_scripts(story, *content, notes));
    expect(notes.empty(), "the script starts");

    const eawr::platform::ThreadWorkerAdapter executor(workers);
    auto game = take(cpn::GameSession::create(setup));
    take(game.install_story(config, {{1, "plot.xml"}}, subs));
    take(game.install_galactic_scripts(std::move(ai), std::move(story)));
    game.bind_story_scripts(content);
    take(game.connect_story_link(link));
    for (int i = 0; i < ticks; ++i) observe(take(game.step(executor)));
    return game.state_sha256();
}

std::string upper_ascii(std::string text) {
    for (auto& letter : text) letter = static_cast<char>(std::toupper(static_cast<unsigned char>(letter)));
    return text;
}

// A request kind for one component supersedes an earlier one: the viewer applies each kind as a state, so a script that repeats a call
// must end in the same state as without coalescing, while its rows stay one per call kind and component, in order of first appearance.
// The second service floods one component with a million requests: the staged rows, the bound and the digest do not depend on it.
void coalescing_keeps_final_state_and_bounds_a_flood(const std::filesystem::path& root) {
    // The script host is Lua 5.0: no % operator, so the cycles are counters.
    constexpr std::string_view script = R"LUA(
function Base_Definitions() end
function main()
    local names = {"ExampleButton", "ExampleShell", "examplebutton"}
    local slot = 1
    local even = true
    for i = 1, 6000 do
        slot = slot + 1
        if slot > 3 then slot = 1 end
        even = not even
        local name = names[slot]
        GUI_Component_Visibility(name, even)
        GUI_Component_Text(name, "T" .. i)
    end
    coroutine.yield(true)
    local enabled = true
    for i = 1, 1000000 do
        enabled = not enabled
        GUI_Component_Enable("ExampleShell", enabled)
    end
    coroutine.yield(true)
    GUI_Component_Visibility("ExampleShell", false)
end
)LUA";
    // What a viewer that applied every request in call order ends with.
    const std::array<std::string, 3> names{"ExampleButton", "ExampleShell", "examplebutton"};
    std::map<std::string, std::string> uncoalesced;
    for (int i = 1; i <= 6000; ++i) {
        const auto& name = names[static_cast<std::size_t>(i % 3)];
        uncoalesced["GUI_Component_Visibility:" + upper_ascii(name)] = i % 2 == 0 ? "1" : "0";
        uncoalesced["GUI_Component_Text:" + upper_ascii(name)] = "T" + std::to_string(i);
    }
    std::string reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        std::vector<std::vector<std::string>> batches;
        const auto digest = run_single(workers, root, "coalesce", std::string(script), {"ExampleButton", "ExampleShell"}, 8,
            [&](const auto& tick) { if (auto lines = gui_lines(tick); !lines.empty()) batches.push_back(std::move(lines)); });
        expect(batches.size() == 3, "the three services of the script each publish their requests (" + std::to_string(batches.size()) + ")");
        if (batches.size() != 3) continue;
        expect(batches[0].size() == 4, "6000 calls of two kinds over one case-insensitive pair of components stage four rows");
        std::map<std::string, std::string> folded;
        for (const auto& line : batches[0]) {
            const auto call = line.find(':') + 1, component = line.find(':', call) + 1, value = line.find(':', component) + 1;
            folded[line.substr(call, component - call) + upper_ascii(line.substr(component, value - component - 1))] = line.substr(value);
        }
        expect(folded == uncoalesced, "the final state of every kind and component equals the uncoalesced one");
        expect(batches[0].front() == "1:GUI_Component_Visibility:ExampleShell:" + std::string(5998 % 2 == 0 ? "1" : "0"),
            "the order of first appearance is kept and the last value wins");
        expect(batches[1] == std::vector<std::string>{"1:GUI_Component_Enable:ExampleShell:1"},
            "a million requests for one component stage one row, with the last value");
        expect(batches[2] == std::vector<std::string>{"1:GUI_Component_Visibility:ExampleShell:0"}, "the script goes on after the flood");
        if (reference.empty()) reference = digest;
        expect(digest == reference, "the digest is equal on " + std::to_string(workers) + " workers");
    }
    bool found = false;
    for (const auto& [label, peak] : auth::host_work_peaks()) {
        if (label != "story") continue;
        found = true;
        expect(peak.presentation_requests >= 1'000'000, "the flood service made a million requests");
        expect(peak.presentation == 4, "no service staged more than the four coalesced rows (" + std::to_string(peak.presentation) + ")");
    }
    expect(found, "the story scheduler reports its peaks");
}

// Distinct requests past the staged bound are dropped with one warning per service and the script goes on (retail posts without a
// cap): never a fault, never an ended script.
void presentation_overflow_is_reported_and_dropped(const std::filesystem::path& root) {
    const auto components = cpn::story_staged_limit / 4 + 100;
    std::vector<std::string> registry;
    for (std::uint32_t i = 1; i <= components; ++i) registry.push_back("C" + std::to_string(i));
    const auto script = std::string(R"LUA(
function Base_Definitions() end
function main()
    for i = 1, )LUA") + std::to_string(components) + R"LUA( do
        local name = "C" .. i
        GUI_Component_Visibility(name, true)
        GUI_Component_Enable(name, true)
        GUI_Component_Text(name, "x")
        GUI_Button_Icon(name, "icon.tga", 0, 0, 0, 1)
    end
    Letter_Box_In(7)
end
)LUA";
    std::string reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        std::size_t rows{}, warnings{}, faults{}, camera{};
        const auto digest = run_single(workers, root, "overflow", script, registry, 6, [&](const auto& tick) {
            rows += gui_lines(tick).size();
            for (const auto& row : tick.story_presentation) {
                const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
                if (request && request->consumer == st::Consumer::camera) ++camera;
            }
            for (const auto& diagnostic : tick.diagnostics) {
                if (diagnostic.message.find("presentation requests beyond") != std::string::npos) ++warnings;
                else if (diagnostic.code == auth::codes::logical_quota) ++faults;
            }
        });
        expect(rows == cpn::story_staged_limit, "the bound keeps exactly its rows (" + std::to_string(rows) + ")");
        expect(warnings == 1, "the service reports the dropped requests once (" + std::to_string(warnings) + ")");
        expect(faults == 0, "the overflow is no quota fault");
        expect(camera == 1, "the script goes on past the overflow");
        if (reference.empty()) reference = digest;
        expect(digest == reference, "the overflow digest is equal on " + std::to_string(workers) + " workers");
    }
}

// GOL-21: a story script's Attach_Particle_Effect on a planet reaches the step's output with that planet and the galaxy
// frame, and the simulation hashes nothing of it. The run without the type refuses the same call, so it publishes none.
void particle_attach_reaches_the_step(const std::filesystem::path& root) {
    constexpr std::string_view script = R"LUA(
function Base_Definitions() end
function main()
    coroutine.yield(true)
    FindPlanet("Probe_Planet").Attach_Particle_Effect("Probe_Marker")
end
)LUA";
    gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 4;
    const auto setup = gc::synthetic_galaxy(shape);
    const auto planet = setup.planets[1].id;
    const auto run_attach = [&](const bool known_type) {
        const std::string tag = known_type ? "particle" : "particle-refused";
        const auto folder = root / tag;
        std::filesystem::remove_all(folder);
        write(folder / "loose" / "scripts" / "story" / "Letterbox_Particle.lua", std::string(script));
        eawr::vfs::MountSpec mount; mount.layer_id = "letterbox-" + tag; mount.data_root = folder / "loose";
        const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
        st::SubPlotDef single;
        single.name = "Single.xml"; single.script = "Letterbox_Particle"; single.owner = 1;
        const std::vector<st::SubPlotDef> subs{single};
        const auto content = take(cpn::GalacticStoryScripts::load(files, subs));

        st::Config config;
        config.factions = {{"ALPHA", 1}, {"BETA", 2}};
        cpn::GalacticStoryPlayers players;
        players.factions = {"Alpha", "Beta"};
        players.players = {{1, "Alpha"}, {2, "Beta"}};
        players.planets = {{"Probe_Planet", planet}};
        if (known_type) players.types = {{"Probe_Marker", 70}};
        auth::SessionConfig scheduler_config;
        scheduler_config.seed = setup.seed; scheduler_config.galactic_clock = true; scheduler_config.tick_duration = {1, 30};
        const auto link = std::make_shared<cpn::GalacticStoryLink>();
        auto ai = take(auth::ScriptScheduler::create(scheduler_config, {}));
        auto story = take(cpn::create_galactic_story_scheduler(*content, scheduler_config, false, players, {}, {}, link));
        std::vector<std::string> notes;
        take(cpn::start_galactic_story_scripts(story, *content, notes));
        expect(notes.empty(), "the particle script starts");

        const eawr::platform::ThreadWorkerAdapter executor(2);
        auto game = take(cpn::GameSession::create(setup));
        take(game.install_story(config, {{1, "plot.xml"}}, subs));
        take(game.install_galactic_scripts(std::move(ai), std::move(story)));
        game.bind_story_scripts(content);
        take(game.connect_story_link(link));
        std::size_t attaches{};
        for (int i = 0; i < 6; ++i) {
            const auto tick = take(game.step(executor));
            for (const auto& attach : tick.particle_attaches) {
                ++attaches;
                expect(attach.object == planet && attach.type == "PROBE_MARKER" && tick.galaxy
                        && attach.galactic_frame == tick.galaxy->clock().galactic_frame,
                    "the step publishes the planet, the type and its galaxy frame (planet " + std::to_string(attach.object)
                        + ", frame " + std::to_string(attach.galactic_frame) + ")");
            }
        }
        expect(attaches == (known_type ? 1U : 0U), tag + ": one row for the accepted call, none for the refused one (" + std::to_string(attaches) + ")");
        return game.state_sha256();
    };
    expect(run_attach(true) == run_attach(false), "the published particle is no part of the state hash");
}
} // namespace

int case_galactic_story_letterbox_tests(int argc, char** argv) {
    try {
        gui_call_contract();
        const auto root = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path("story-letterbox");
        coalescing_keeps_final_state_and_bounds_a_flood(root);
        presentation_overflow_is_reported_and_dropped(root);
        particle_attach_reaches_the_step(root);
        Outcome reference;
        bool first = true;
        // The recorded-session run: the same scripts, every request dropped, the faults unchanged.
        run(1, root, true); // its own checks: no request, the seven faults still reported
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            const auto result = run(workers, root, false);
            if (first) {
                reference = result; first = false;
                // A recording that ends on the tick of the good script's first requests: that step repeats the recording too.
                expect(result.first_gui_tick != 0, "the live run has a tick with GUI requests");
                if (result.first_gui_tick) run(1, root, true, result.first_gui_tick);
                continue;
            }
            expect(result.digest == reference.digest, "the session digest is equal on " + std::to_string(workers) + " workers");
            expect(result.trail == reference.trail, "the requests and faults are equal on " + std::to_string(workers) + " workers");
        }
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
