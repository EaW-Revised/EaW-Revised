#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/vfs/vfs.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// UB1: a story script's literal require that climbs with ".." (a Library or Story module requiring "../../Name") reaches the loose
// file Data/Name.lua, as the original's file layer folds the parent steps of the name it builds from each LUA_PATH directory.
// The manifest admits exactly the file such a literal names, nothing else: an unnamed neighbour stays out, a missing file is still
// the named manifest fault, and a climb above the data root finds nothing. Synthetic names only.
namespace {
namespace st = eawr::sim::galactic::story;
namespace gc = eawr::sim::galactic;
namespace auth = eawr::script::authoritative;
namespace cpn = eawr::campaign;
using eawr::testing::take;
using galactic_test::expect;

void write(const std::filesystem::path& path, const std::string& body) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << body;
}

struct Outcome {
    std::size_t manifest_faults{}, camera{};
    bool has_parent{}, has_neighbour{}, has_escape{};
};

// One plot of owner 1 running `script`; `loose` files are written under the data root first.
Outcome run(const std::filesystem::path& root, const std::string& tag, const std::string& script,
    const std::vector<std::pair<std::string, std::string>>& loose) {
    gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 4;
    const auto setup = gc::synthetic_galaxy(shape);
    const auto folder = root / tag;
    std::filesystem::remove_all(folder);
    write(folder / "loose" / "scripts" / "story" / "Parent_Probe.lua", script);
    for (const auto& [name, body] : loose) write(folder / "loose" / name, body);
    eawr::vfs::MountSpec mount; mount.layer_id = "require-parent-" + tag; mount.data_root = folder / "loose";
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    st::SubPlotDef single;
    single.name = "Single.xml"; single.script = "Parent_Probe"; single.owner = 1;
    const std::vector<st::SubPlotDef> subs{single};
    const auto content = take(cpn::GalacticStoryScripts::load(files, subs));
    Outcome out;
    out.has_parent = content->modules().contains("data/parent_name.lua");
    out.has_neighbour = content->modules().contains("data/neighbour_name.lua");
    out.has_escape = content->modules().contains("outside_name.lua");

    st::Config config;
    config.factions = {{"ALPHA", 1}, {"BETA", 2}};
    cpn::GalacticStoryPlayers players;
    players.factions = {"Alpha", "Beta"};
    players.players = {{1, "Alpha"}, {2, "Beta"}};
    auth::SessionConfig scheduler_config;
    scheduler_config.seed = setup.seed; scheduler_config.galactic_clock = true; scheduler_config.tick_duration = {1, 30};
    const auto link = std::make_shared<cpn::GalacticStoryLink>();
    auto ai = take(auth::ScriptScheduler::create(scheduler_config, {}));
    auto story = take(cpn::create_galactic_story_scheduler(*content, scheduler_config, false, players, {}, {}, link));
    std::vector<std::string> notes;
    take(cpn::start_galactic_story_scripts(story, *content, notes));
    const eawr::platform::ThreadWorkerAdapter executor(1);
    auto game = take(cpn::GameSession::create(setup));
    take(game.install_story(config, {{1, "plot.xml"}}, subs));
    take(game.install_galactic_scripts(std::move(ai), std::move(story)));
    game.bind_story_scripts(content);
    take(game.connect_story_link(link));
    for (int i = 0; i < 6; ++i) {
        const auto tick = take(game.step(executor));
        for (const auto& row : tick.story_presentation) {
            const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
            if (request && request->consumer == st::Consumer::camera) ++out.camera;
        }
        for (const auto& diagnostic : tick.diagnostics)
            if (diagnostic.message.find("not in the session manifest") != std::string::npos) ++out.manifest_faults;
    }
    return out;
}

constexpr std::string_view reaching = R"LUA(
function Base_Definitions() end
function main()
    local name = require("../../Parent_Name")
    Letter_Box_In(1)
end
)LUA";

constexpr std::string_view missing = R"LUA(
function Base_Definitions() end
function main()
    local name = require("../../Absent_Name")
    Letter_Box_In(1)
end
)LUA";

constexpr std::string_view escaping = R"LUA(
function Base_Definitions() end
function main()
    local name = require("../../../../Outside_Name")
    Letter_Box_In(1)
end
)LUA";

void parent_require_reaches_the_named_file(const std::filesystem::path& root) {
    const auto reached = run(root, "reach", std::string(reaching),
        {{"Parent_Name.lua", "return \"named\"\n"}, {"Neighbour_Name.lua", "return \"unnamed\"\n"}});
    expect(reached.has_parent, "the file a literal ../.. require names is in the module set");
    expect(!reached.has_neighbour, "a neighbour no require names stays out of the module set");
    expect(reached.manifest_faults == 0, "the require finds its module (" + std::to_string(reached.manifest_faults) + " manifest faults)");
    expect(reached.camera == 1, "the script goes on past the require");

    const auto absent = run(root, "absent", std::string(missing), {{"Neighbour_Name.lua", "return 1\n"}});
    expect(absent.manifest_faults >= 1, "a required file nobody mounts is still the named manifest fault");
    expect(absent.camera == 0, "the script stops at the missing module");

    const auto escaped = run(root, "escape", std::string(escaping), {{"Parent_Name.lua", "return 1\n"}});
    expect(!escaped.has_escape, "a climb above the data root admits nothing");
    expect(escaped.manifest_faults >= 1, "a climb above the data root is the manifest fault");
}
} // namespace

int case_galactic_story_require_parent_tests(int argc, char** argv) {
    try {
        const auto root = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path("story-require-parent");
        parent_require_reaches_the_named_file(root);
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
