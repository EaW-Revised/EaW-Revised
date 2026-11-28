#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/vfs/vfs.hpp"

#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

// #7132: a story script's Player.Set_Tech_Level / Lock_Tech / Unlock_Tech reach the session's story reward provider as the reward of that
// name (SET_TECH_LEVEL, LOCK_UNIT, BUILDABLE_UNIT), in script order, applied in the step's ordered commit, never written by the script.
// A session in native replay applies nothing (the journal carries the effects). A reward the provider declines is a named note, once.
// Synthetic names only.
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

// Owner 1: all three effects, then one more after a pause; the level comes from a read. Owner 2: one lock the provider declines (twice, to see one note).
constexpr std::string_view good_script = R"LUA(
function Base_Definitions() end
function main()
    local player = Find_Player("Alpha")
    player.Set_Tech_Level(player.Get_Tech_Level() + 1)
    player.Lock_Tech(Find_Object_Type("Probe_Type"))
    player.Unlock_Tech(Find_Object_Type("Probe_Type"))
    for i = 1, 5 do coroutine.yield(true) end
    player.Set_Tech_Level(player.Get_Credits() / 100)
end
)LUA";
constexpr std::string_view declined_script = R"LUA(
function Base_Definitions() end
function main()
    local player = Find_Player("Beta")
    player.Lock_Tech(Find_Object_Type("Probe_Type"))
    for i = 1, 5 do coroutine.yield(true) end
    player.Lock_Tech(Find_Object_Type("Probe_Type"))
end
)LUA";

std::vector<st::SubPlotDef> plots() {
    st::SubPlotDef good;
    good.name = "Good.xml"; good.script = "Effects_Good"; good.owner = 1;
    st::SubPlotDef bad;
    bad.name = "Declined.xml"; bad.script = "Effects_Declined"; bad.owner = 2;
    return {good, bad};
}

struct Outcome {
    std::string digest, trail;
};

Outcome run(const std::size_t workers, const std::filesystem::path& root, const bool replaying) {
    gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 4;
    auto setup = gc::synthetic_galaxy(shape);
    const auto whole = [](std::int64_t n) { return take(eawr::sim::math::Fixed::from_integer(n)); };
    setup.player_economy = gc::PlayerEconomySetup{{{1, whole(700), whole(10000), 2, 5}, {2, whole(900), whole(10000), 4, 5}}};
    const auto folder = root / ((replaying ? "r" : "w") + std::to_string(workers));
    std::filesystem::remove_all(folder);
    write(folder / "loose" / "scripts" / "story" / "Effects_Good.lua", std::string(good_script));
    write(folder / "loose" / "scripts" / "story" / "Effects_Declined.lua", std::string(declined_script));
    eawr::vfs::MountSpec mount; mount.layer_id = std::string(replaying ? "effects-replay-" : "effects-") + std::to_string(workers); mount.data_root = folder / "loose";
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const auto subs = plots();
    const auto content = take(cpn::GalacticStoryScripts::load(files, subs));
    expect(content->notes().empty(), "both scripts are Story modules of the mounted data");

    st::Config config;
    config.factions = {{"ALPHA", 1}, {"BETA", 2}};
    cpn::GalacticStoryPlayers players;
    players.factions = {"Alpha", "Beta"};
    players.players = {{1, "Alpha"}, {2, "Beta"}};
    players.types = {{"Probe_Type", 70}};
    auth::SessionConfig scheduler_config;
    scheduler_config.seed = setup.seed; scheduler_config.galactic_clock = true; scheduler_config.tick_duration = {1, 30};
    const auto link = std::make_shared<cpn::GalacticStoryLink>();
    // The reads answer the world the session starts from (a snapshot taken from an identical world, since the scripts only read).
    auto reference_world = take(gc::GalacticSession::create(setup));
    const auto published = reference_world.snapshot();
    auto ai = take(auth::ScriptScheduler::create(scheduler_config, {}));
    auto story = take(cpn::create_galactic_story_scheduler(*content, scheduler_config, false, players, [published] { return published; }, {}, link));
    std::vector<std::string> notes;
    take(cpn::start_galactic_story_scripts(story, *content, notes));
    expect(notes.empty(), "the scripts start");

    const eawr::platform::ThreadWorkerAdapter executor(workers);
    auto game = take(cpn::GameSession::create(setup));
    take(game.install_story(config, {{1, "plot.xml"}}, subs));
    take(game.install_galactic_scripts(std::move(ai), std::move(story)));
    game.bind_story_scripts(content);
    take(game.connect_story_link(link));
    std::vector<std::string> applied;
    game.set_story_rewards([&applied](gc::GalacticSession&, const st::Triggered& record, const eawr::sim::PartitionExecutor&)
            -> eawr::core::Result<cpn::GameSession::StoryRewardOutcome> {
        std::string line = record.reward_type + "|" + std::to_string(record.owner);
        for (std::size_t at = 0; at < 2; ++at) line += "|" + (record.reward_params[at].empty() ? std::string{} : record.reward_params[at].front());
        applied.push_back(line);
        if (record.owner == 2) return eawr::core::Result<cpn::GameSession::StoryRewardOutcome>::success({false, "provider refuses this lock"});
        return eawr::core::Result<cpn::GameSession::StoryRewardOutcome>::success({true, {}});
    });
    if (replaying) {
        // A session reconstructing a recording applies no script effect. One native effect that falls due long after this run's last
        // tick keeps the world in native replay for every step below.
        gc::NativeEffect pending;
        pending.frontier = 1000; pending.sequence = 1; pending.phase = gc::NativeEffectPhase::barrier; pending.kind = gc::NativeEffectKind::cash;
        pending.payload = {0};
        take(game.configure_native_replay_owners([&](gc::GalacticSession& world) {
            const std::array<gc::NativeEffect, 1> effects{pending};
            return world.stage_native_replay(effects, 1000);
        }));
    }

    Outcome out;
    std::size_t declines{};
    for (int i = 0; i < 40; ++i) {
        const auto tick = take(game.step(executor));
        for (const auto& diagnostic : tick.diagnostics)
            if (diagnostic.message.find("LOCK_UNIT from a script not applied: provider refuses this lock") != std::string::npos) ++declines;
    }
    if (replaying) {
        expect(applied.empty() && declines == 0, "a session in native replay applies no script effect and reports none");
    } else {
        const auto owner_one = std::vector<std::string>{"SET_TECH_LEVEL|1|Alpha|3", "LOCK_UNIT|1|Probe_Type|", "BUILDABLE_UNIT|1|Probe_Type|", "SET_TECH_LEVEL|1|Alpha|7"};
        std::vector<std::string> one, two;
        for (const auto& line : applied) (line.find("|2|") != std::string::npos ? two : one).push_back(line);
        expect(one == owner_one, "the effects reach the reward provider as the reward of their name, in script order, with the read values");
        expect(two.size() == 2, "the other owner's lock reaches the provider both times");
        expect(declines == 1, "a declined effect is one named note, not one per call");
    }
    out.digest = game.state_sha256();
    for (const auto& line : applied) out.trail += line + ";";
    out.trail += std::to_string(declines);
    return out;
}
} // namespace

int case_galactic_story_player_effects_tests(int argc, char** argv) {
    try {
        const auto root = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path("story-player-effects");
        Outcome reference;
        bool first = true;
        run(1, root, true);
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            const auto result = run(workers, root, false);
            if (first) { reference = result; first = false; continue; }
            expect(result.digest == reference.digest, "the session digest is equal on " + std::to_string(workers) + " workers");
            expect(result.trail == reference.trail, "the applied effects are equal on " + std::to_string(workers) + " workers");
        }
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
