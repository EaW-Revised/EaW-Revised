#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "galactic/clock_input.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/vfs/vfs.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <utility>
#include <string>
#include <thread>
#include <vector>

// #10150, GFSC-14: the original serves story scripts on every frame of a paused galaxy, whatever the player does. So
// each step of a paused galaxy pumps a sub-plot script once, with any input or none, and a real-time session keeps
// stepping a paused galaxy by itself. The script below asks for money on each pump. All names are made up.
namespace {
namespace st = eawr::sim::galactic::story;
namespace gc = eawr::sim::galactic;
namespace auth = eawr::script::authoritative;
namespace cpn = eawr::campaign;
namespace core = eawr::core;
using eawr::testing::take;
using galactic_test::expect;

constexpr std::string_view library = R"LUA(
function Base_Definitions() end
)LUA";

constexpr std::string_view script = R"LUA(
require("StoryProbe")
Pumps = 0
function Story_Event_Trigger(name) end
function main()
    while true do
        Pumps = Pumps + 1
        Story_Event("Pay_Note")
        coroutine.yield(true)
    end
end
)LUA";

void write(const std::filesystem::path& path, const std::string_view body) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << body;
}

eawr::sim::math::Fixed whole(const std::int64_t value) { return take(eawr::sim::math::Fixed::from_integer(value)); }

struct World {
    gc::GalacticSetup setup;
    std::vector<st::SubPlotDef> subs;
    std::shared_ptr<const cpn::GalacticStoryScripts> content;
    st::Config config;
    cpn::GalacticStoryPlayers players;
    auth::SessionConfig scheduler;

    // The plot answers each notification with a CREDITS reward, applied by the test's own writer.
    explicit World(const std::filesystem::path& folder) {
        gc::SyntheticGalaxyOptions shape;
        shape.players = 2; shape.planets = 4;
        setup = gc::synthetic_galaxy(shape);
        setup.player_economy = gc::PlayerEconomySetup{{{1, whole(100), whole(100000), 0, 0}, {2, whole(100), whole(100000), 0, 0}}};
        st::EventDef pay;
        pay.name = "PAY"; pay.type = "STORY_AI_NOTIFICATION"; pay.perpetual = true; pay.params[1] = {"Pay_Note"};
        pay.reward_type = "CREDITS"; pay.reward_params[0] = {"10"};
        st::SubPlotDef plot;
        plot.name = "Paused.xml"; plot.script = "Paused_Script"; plot.owner = 1; plot.events = {pay};
        subs = {plot};
        std::filesystem::remove_all(folder);
        write(folder / "loose" / "scripts" / "library" / "storyprobe.lua", library);
        write(folder / "loose" / "scripts" / "story" / "Paused_Script.lua", script);
        eawr::vfs::MountSpec mount;
        mount.layer_id = "paused-story";
        mount.data_root = folder / "loose";
        const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
        content = take(cpn::GalacticStoryScripts::load(files, subs));
        expect(content->notes().empty(), "the probe script is a Story module of the mounted data");
        config.factions = {{"ALPHA", 1}, {"BETA", 2}};
        players.factions = {"Alpha", "Beta"};
        players.players = {{1, "Alpha"}, {2, "Beta"}};
        scheduler.seed = setup.seed;
        scheduler.galactic_clock = true;
        scheduler.tick_duration = {1, 30};
    }
    [[nodiscard]] std::vector<st::PlotRecord> records() const { return {{1, "plot.xml"}}; }
};

void pay_rewards(cpn::GameSession& game) {
    game.set_story_rewards([](gc::GalacticSession& world, const st::Triggered& record, const eawr::sim::PartitionExecutor&)
        -> eawr::core::Result<cpn::GameSession::StoryRewardOutcome> {
        using Outcome = cpn::GameSession::StoryRewardOutcome;
        auto added = world.add_credits(record.owner, whole(10), whole(1));
        if (!added) return eawr::core::Result<Outcome>::failure(added.error());
        return eawr::core::Result<Outcome>::success(Outcome{true, {}});
    });
}

core::Result<void> install(const World& world, cpn::GameSession& game, const std::shared_ptr<cpn::GalacticStoryLink>& link) {
    auto ai = take(auth::ScriptScheduler::create(world.scheduler, {}));
    auto story = take(cpn::create_galactic_story_scheduler(*world.content, world.scheduler, false, world.players, {}, {}, link));
    std::vector<std::string> notes;
    take(cpn::start_galactic_story_scripts(story, *world.content, notes));
    expect(notes.empty(), "the probe script starts");
    take(game.install_story(world.config, world.records(), world.subs));
    take(game.install_galactic_scripts(std::move(ai), std::move(story)));
    game.bind_story_scripts(world.content);
    pay_rewards(game);
    return game.connect_story_link(link);
}

std::int64_t credits(const gc::GalacticSnapshot& snapshot) {
    return snapshot.player_economy()->players.front().credits.raw() / eawr::sim::math::Fixed::scale;
}

// Every input a paused galaxy takes steps the story once, exactly as a step with no input does.
std::vector<std::string> every_paused_input(const World& world, const std::size_t workers) {
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    const auto link = std::make_shared<cpn::GalacticStoryLink>();
    auto game = take(cpn::GameSession::create(world.setup));
    take(install(world, game, link));
    std::uint64_t sequence{};
    std::vector<std::string> trail;
    const auto step = [&](std::optional<gc::CommandPayload> input) {
        if (input) take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, std::move(*input)}));
        take(game.step(executor));
        trail.push_back(game.state_sha256());
    };
    for (int i = 0; i < 6; ++i) step(std::nullopt);
    step(gc::PauseGalaxy{});
    const auto frame = game.galaxy().clock().galactic_frame;
    const std::vector<std::pair<std::string, std::optional<gc::CommandPayload>>> inputs{
        {"no input", std::nullopt},
        {"the save menu's pause", gc::PauseGalaxy{}},
        {"a quick save", gc::SaveRequest{1, true, false, false}},
        {"a named save", gc::SaveRequest{2, false, false, false}},
        {"the save menu's resume", gc::ResumeGalaxy{}},
        {"a click on a story button", gc::GuiClick{"b_probe"}},
        {"a build tray refresh", gc::TrayRefresh{}},
        {"a speed change", gc::SetSpeed{false, whole(1)}},
    };
    for (const auto& [name, input] : inputs) {
        const auto shown = game.galaxy().snapshot();
        const auto before = credits(*shown);
        step(input);
        expect(!game.galaxy().snapshot()->display_change_since(*shown).empty(), name + ": the story's reward shows (#10260)");
        expect(credits(*game.galaxy().snapshot()) == before + 10, name + ": one story pump, as every paused step");
        expect(game.galaxy().clock().galactic_frame == frame && game.galaxy().clock().pause_depth >= 1,
            name + ": the galaxy clock stands still");
    }
    return trail;
}

// The real-time session steps a paused galaxy with no input, so pending story work finishes by itself.
void live_paused_story(const World& world) {
    const auto link = std::make_shared<cpn::GalacticStoryLink>();
    const auto services = std::make_shared<eawr::platform::CampaignServiceConfiguration>();
    services->configure_native_ai = [&world, link](cpn::GameSession& game) { return install(world, game, link); };
    eawr::platform::LiveGameSession::Options options;
    options.workers = 1;
    options.pacing = eawr::platform::LiveGameSession::Pacing::real_time;
    options.services = services;
    const auto live = take(eawr::platform::LiveGameSession::start(world.setup, std::move(options)));
    live->submit(eawr::platform::LiveGameOrder{{1}, gc::PauseGalaxy{}, {}});
    using namespace std::chrono_literals;
    for (int i = 0; i < 250 && (!live->frame().latest || live->frame().latest->clock().pause_depth == 0); ++i)
        std::this_thread::sleep_for(20ms);
    const auto paused = live->frame().latest;
    expect(paused && paused->clock().pause_depth == 1, "the pause takes effect");
    if (!paused) return;
    expect(live->wait_for(paused->completed_tick() + 5, 10s), "the paused galaxy steps with no input");
    const auto later = live->frame().latest;
    expect(later->clock().galactic_frame == paused->clock().galactic_frame, "with its clock frozen");
    expect(credits(*later) >= credits(*paused) + 50, "and its story script runs on each of those steps");
    live->stop();
    expect(!live->failure(), "the live game stops cleanly");
}

// In a lockstep match a paused galaxy publishes on every step, and the viewer redraws none of the ones that show nothing
// new. The pause button's latch still hears them, so after an unanswered request the next press is sent (#7973).
void pause_press_after_skipped_redraws(const World& world) {
    using Guard = eawr::viewer::galactic::PauseToggleGuard;
    const eawr::platform::ThreadWorkerAdapter executor(1);
    const eawr::sim::SeatId seat{1};
    auto game = take(cpn::GameSession::create(world.setup));
    take(game.submit(gc::GameCommand{{game.completed_tick(), seat, 1}, gc::PauseGalaxy{}}));
    take(game.step(executor));
    take(game.step(executor)); // past the pause's own events
    auto shown = game.galaxy().snapshot();
    expect(shown->clock().pause_depth == 1, "the match is paused");

    Guard guard;
    // The first press asks for the resume; its command never takes effect.
    expect(guard.begin(true, !guard.shown(true), shown->clock().session_tick), "the first press is sent");
    for (std::uint64_t i = 0; i <= Guard::release_ticks; ++i) {
        take(game.step(executor));
        const auto latest = game.galaxy().snapshot();
        const auto change = eawr::viewer::galactic::paused_publication_change(guard, *latest, *shown, seat, latest->clock().session_tick);
        expect(change.empty(), "a quiet paused step is not redrawn: " + std::string(change));
        shown = latest;
    }
    expect(!guard.target(), "the unanswered request ends inside the skipped redraws");
    const bool target = !guard.shown(true);
    expect(!target && guard.begin(true, target, shown->clock().session_tick), "the next press asks for the resume again");
}

// #10206, WST-39/73: a START_MOVIE chain as an authored intro writes it. No full-screen movie is shown, so each movie ends
// at once: STORY_MOVIE_DONE fires the next event, a timer between two movies has fired before the second one ends, and
// the chain reaches its last reward. A multiplayer game plays no movie and sends no end.
std::vector<std::string> movie_chain(World world, const std::size_t workers) {
    const auto event = [](std::string name, std::string type, std::string prereq, std::string reward, std::string param) {
        st::EventDef def;
        def.name = std::move(name); def.type = std::move(type);
        if (!prereq.empty()) def.prereqs = {{std::move(prereq)}};
        if (def.type == "STORY_ELAPSED") def.params[0] = {"0"};
        def.reward_type = std::move(reward);
        if (!param.empty()) def.reward_params[0] = {std::move(param)};
        return def;
    };
    world.subs.front().events = {
        event("HOLD", "STORY_ELAPSED", "", "PAUSE_GALACTIC", ""),
        event("FIRST", "STORY_TRIGGER", "HOLD", "START_MOVIE", "Probe_One"),
        event("SECOND", "STORY_MOVIE_DONE", "FIRST", "START_MOVIE", "Probe_Two"),
        event("WAIT", "STORY_ELAPSED", "SECOND", "", ""),
        event("LAST", "STORY_MOVIE_DONE", "WAIT", "CREDITS", "10"),
        event("GO", "STORY_TRIGGER", "LAST", "UNPAUSE_GALACTIC", ""),
        event("EXTRA", "STORY_TRIGGER", "GO", "UNPAUSE_GALACTIC", "")};
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    const auto link = std::make_shared<cpn::GalacticStoryLink>();
    auto game = take(cpn::GameSession::create(world.setup));
    take(install(world, game, link));
    const auto before = credits(*game.galaxy().snapshot());
    std::vector<std::string> trail;
    for (int i = 0; i < 4; ++i) {
        take(game.step(executor));
        trail.push_back(game.state_sha256());
    }
    expect(credits(*game.galaxy().snapshot()) == before + 10, "the movie chain ends and pays once");
    expect(game.galaxy().clock().pause_depth == 0, "WST-49: the chain's unpause ends its pause; a second one changes nothing");
    return trail;
}

// WST-49: story pauses nest, and an unpause never takes a pending conflict's own level.
void pause_levels(const World& world) {
    auto galaxy = take(gc::GalacticSession::create(world.setup));
    const auto depth = [&] { return galaxy.clock().pause_depth; };
    expect(take(galaxy.story_set_pause(true, false)) && take(galaxy.story_set_pause(true, false)) && depth() == 2,
        "two story pauses nest");
    expect(take(galaxy.story_set_pause(false, false)) && depth() == 1, "one unpause leaves the outer pause");
    expect(!take(galaxy.story_set_pause(false, true)) && depth() == 1, "a pending battle's level is not the story's to take");
    expect(take(galaxy.story_set_pause(false, false)) && depth() == 0 && !take(galaxy.story_set_pause(false, false)),
        "with no level left an unpause does nothing");
}

void run(const std::filesystem::path& root) {
    const World world(root / "paying");
    std::vector<std::string> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const auto trail = every_paused_input(world, workers);
        if (reference.empty()) reference = trail;
        else expect(trail == reference, "every step's digest is equal on " + std::to_string(workers) + " workers");
    }
    pause_levels(world);
    live_paused_story(world);
    pause_press_after_skipped_redraws(world);
    std::vector<std::string> movies;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const auto trail = movie_chain(world, workers);
        if (movies.empty()) movies = trail;
        else expect(trail == movies, "the movie chain's digests are equal on " + std::to_string(workers) + " workers");
    }
}
} // namespace

int case_galactic_paused_story_tests(int argc, char** argv) {
    try { run(argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path("paused-story")); }
    catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
