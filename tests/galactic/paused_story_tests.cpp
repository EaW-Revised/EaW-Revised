#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "galactic/clock_input.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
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
#include <variant>
#include <vector>

// #10150, GFSC-14: the original serves story scripts on every frame of a paused galaxy, whatever the player does. So
// each step of a paused galaxy pumps a sub-plot script once, with any input or none, and a real-time session keeps
// stepping a paused galaxy by itself. The script below asks for money on each pump. All names are made up.
namespace {
namespace st = eawr::sim::galactic::story;
namespace gc = eawr::sim::galactic;
namespace auth = eawr::script::authoritative;
namespace cpn = eawr::campaign;
namespace cp = eawr::checkpoint;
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
        if Pumps == 4 then Story_Event("Lesson_Note") end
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

// #7992: in a solo game pauses nest, so a pause sent twice would need two resumes. A player who presses the pause key before
// every step, for longer than the latch's answer window, never gets there: each command is answered by the step that runs it,
// well inside the window, and the next press asks for the opposite.
void solo_pause_presses_never_nest(const World& world) {
    using Guard = eawr::viewer::galactic::PauseToggleGuard;
    const eawr::platform::ThreadWorkerAdapter executor(1);
    const eawr::sim::SeatId seat{1};
    auto game = take(cpn::GameSession::create(world.setup));
    std::uint64_t sequence{};
    const auto submit = [&](const bool pause) {
        take(game.submit(gc::GameCommand{{game.completed_tick(), seat, ++sequence},
            pause ? gc::CommandPayload{gc::PauseGalaxy{}} : gc::CommandPayload{gc::ResumeGalaxy{}}}));
    };
    const auto depth = [&] { return game.galaxy().clock().pause_depth; };
    submit(true); submit(true);
    take(game.step(executor));
    expect(depth() == 2, "two solo pauses nest");
    submit(false); submit(false);
    take(game.step(executor));
    expect(depth() == 0, "and take two resumes");

    Guard guard;
    for (std::uint64_t i = 0; i < 2 * Guard::release_ticks + 2; ++i) {
        const auto before = game.galaxy().snapshot();
        const bool paused = before->clock().pause_depth != 0;
        const auto tick = before->clock().session_tick;
        const bool target = !guard.shown(paused);
        expect(guard.begin(paused, target, tick), "the press is sent");
        submit(target);
        expect(!guard.begin(paused, target, tick), "the same press again waits for the first one's answer");
        take(game.step(executor));
        const auto after = game.galaxy().snapshot();
        guard.observe(after->clock().pause_depth != 0, seat, after->events(), after->clock().session_tick);
        expect(!guard.target() && depth() == (target ? 1U : 0U), "one step answers the press and the pause never nests");
    }
    // A pause that stands for longer than the window: the latch is long gone, and one press resumes.
    expect(depth() == 0 && guard.begin(false, true, game.galaxy().clock().session_tick), "the player pauses");
    submit(true);
    for (std::uint64_t i = 0; i <= Guard::release_ticks; ++i) {
        take(game.step(executor));
        const auto now = game.galaxy().snapshot();
        guard.observe(now->clock().pause_depth != 0, seat, now->events(), now->clock().session_tick);
    }
    expect(depth() == 1 && guard.shown(true), "one pause level stands after the window");
    expect(guard.begin(true, !guard.shown(true), game.galaxy().clock().session_tick) && guard.target() == false,
        "the next press asks for the resume, not for a second pause");
    submit(false);
    take(game.step(executor));
    expect(depth() == 0, "and that one resume runs the galaxy again");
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

// The full-screen movies one step asked its presentation for, in order (WST-73): the name, and "+" when it holds the galaxy.
std::vector<std::string> requested_movies(const std::vector<st::PresentationEvent>& events) {
    std::vector<std::string> names;
    for (const auto& event : events)
        if (const auto* request = std::get_if<st::ConsumerRequest>(&event.payload); request && request->reward_name == "START_MOVIE")
            names.push_back(request->parameters.at(0) + (request->parameters.at(2) == "1" ? "+" : ""));
    return names;
}

// #10206, #11277, #11397, WST-39/73: a START_MOVIE chain as an authored intro writes it. The session asks the presentation for
// each movie and waits for its reported end; STORY_MOVIE_DONE then fires the next event. A timer between two movies has fired
// before the second one ends, and the chain reaches its last reward.
std::vector<st::EventDef> movie_chain_events() {
    const auto event = [](std::string name, std::string type, std::string prereq, std::string reward, std::string param) {
        st::EventDef def;
        def.name = std::move(name); def.type = std::move(type);
        if (!prereq.empty()) def.prereqs = {{std::move(prereq)}};
        if (def.type == "STORY_ELAPSED") def.params[0] = {"0"};
        def.reward_type = std::move(reward);
        if (!param.empty()) def.reward_params[0] = {std::move(param)};
        return def;
    };
    // #11397: the goal the sub-plot's script asks for on its fourth pump, and the goal that follows the last movie.
    const auto goal = [](st::EventDef def, std::string tag) {
        if (def.type == "STORY_AI_NOTIFICATION") def.params[1] = {"Lesson_Note"};
        def.dialog = "DIALOG_PROBE"; def.chapter = 1; def.tag = std::move(tag); def.popup = false;
        return def;
    };
    return {
        event("HOLD", "STORY_ELAPSED", "", "PAUSE_GALACTIC", ""),
        event("FIRST", "STORY_TRIGGER", "HOLD", "START_MOVIE", "Probe_One"),
        event("SECOND", "STORY_MOVIE_DONE", "FIRST", "START_MOVIE", "Probe_Two"),
        event("WAIT", "STORY_ELAPSED", "SECOND", "", ""),
        event("THIRD", "STORY_MOVIE_DONE", "WAIT", "START_MOVIE", " Probe_Three "),
        event("WAIT_AGAIN", "STORY_ELAPSED", "THIRD", "", ""),
        event("LAST", "STORY_MOVIE_DONE", "WAIT_AGAIN", "CREDITS", "10"),
        event("GO", "STORY_TRIGGER", "LAST", "UNPAUSE_GALACTIC", ""),
        event("EXTRA", "STORY_TRIGGER", "GO", "UNPAUSE_GALACTIC", ""),
        goal(event("LESSON", "STORY_AI_NOTIFICATION", "", "", ""), "Lesson_Tag"),
        goal(event("INTRO", "STORY_ELAPSED", "LAST", "", ""), "Intro_Tag")};
}

std::vector<std::string> movie_chain(World world, const std::size_t workers) {
    world.subs.front().events = movie_chain_events();
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    const auto link = std::make_shared<cpn::GalacticStoryLink>();
    auto game = take(cpn::GameSession::create(world.setup));
    take(install(world, game, link));
    const auto before = credits(*game.galaxy().snapshot());
    std::vector<std::string> trail, movies;
    std::uint64_t sequence{};
    const auto ids = cp::game_identities(world.setup);
    const auto play = [&](cpn::GameSession& session, const int steps, const std::optional<std::uint64_t> ended) {
        if (ended) take(session.submit(gc::GameCommand{{session.completed_tick(), {1}, ++sequence}, gc::StoryMovieDone{*ended}}));
        for (int i = 0; i < steps; ++i) {
            const auto stepped = take(session.step(executor));
            for (auto& name : requested_movies(stepped.story_presentation)) movies.push_back(std::move(name));
            trail.push_back(session.state_sha256());
        }
    };
    const auto playing = [](const cpn::GameSession& session) { return session.story_engine()->movie(); };
    play(game, 6, std::nullopt);
    const auto first = playing(game);
    expect(movies == std::vector<std::string>{"Probe_One+"} && first != 0, "WST-73: the story waits for the first movie's end; it holds the galaxy");
    play(game, 1, first + 1);
    expect(playing(game) == first && movies.size() == 1, "the end of a movie the story does not wait for changes nothing");
    play(game, 1, first);
    expect(movies == std::vector<std::string>{"Probe_One+", "Probe_Two"} && playing(game) > first,
        "STORY_MOVIE_DONE starts the second movie, which does not hold the galaxy");
    play(game, 1, first);
    expect(movies.size() == 2, "a movie ends once");

    // The movie the story waits for is saved with it.
    const auto saved = take(cp::save_game_checkpoint(game, ids));
    const auto again = std::make_shared<cpn::GalacticStoryLink>();
    cp::GameLoadOptions options;
    options.script_requirement = cpn::ScriptRequirement::none;
    options.configure_session = [&](cpn::GameSession& fresh) {
        fresh.bind_story_scripts(world.content);
        pay_rewards(fresh);
        return fresh.install_story(world.config, world.records(), world.subs);
    };
    options.galactic_scripts = [&] {
        using Schedulers = cp::GameLoadOptions::GalacticSchedulers;
        return core::Result<Schedulers>::success({take(auth::ScriptScheduler::create(world.scheduler, {})),
            take(cpn::create_galactic_story_scheduler(*world.content, world.scheduler, false, world.players, {}, {}, again))});
    };
    options.configure_native_ai = [again](cpn::GameSession& fresh) { return fresh.connect_story_link(again); };
    auto restored = take(cp::load_game_checkpoint(saved, ids, options, executor));
    expect(playing(restored.session) == playing(game) && take(cp::save_game_checkpoint(restored.session, ids)) == saved,
        "a loaded game waits for the same movie and saves the same bytes");

    play(game, 2, playing(game));
    expect(movies == std::vector<std::string>{"Probe_One+", "Probe_Two", "Probe_Three"} && credits(*game.galaxy().snapshot()) == before,
        "the third movie follows the second one's end");
    play(game, 2, playing(game));
    expect(playing(game) == 0 && credits(*game.galaxy().snapshot()) == before + 10, "the movie chain ends and pays once");
    expect(game.galaxy().clock().pause_depth == 0, "WST-49: the chain's unpause ends its pause; a second one changes nothing");
    const auto* goals = game.story_goals(1);
    expect(goals && goals->goals.size() == 2 && goals->goals[0].tag == "Intro_Tag" && goals->goals[1].tag == "Lesson_Tag",
        "#11397, WST-68: the goal after the movies is newer than the one the script set behind them, so it is listed above it");

    // A game without a human seat has nobody to report an end: the chain runs by itself, one movie per step.
    auto setup = world.setup;
    for (auto& seat : setup.seats) { seat.kind = gc::SeatKind::ai; seat.human_side_id = {}; }
    const auto unwatched_link = std::make_shared<cpn::GalacticStoryLink>();
    auto unwatched = take(cpn::GameSession::create(setup));
    take(install(world, unwatched, unwatched_link));
    movies.clear();
    play(unwatched, 8, std::nullopt);
    expect(movies == std::vector<std::string>{"Probe_One+", "Probe_Two", "Probe_Three"} && playing(unwatched) == 0
        && unwatched.galaxy().clock().pause_depth == 0, "a game without a human seat ends each movie by itself");
    return trail;
}

// The goals' tags in the order the story added them, as the host reads them.
std::vector<std::string> added_goals(const eawr::platform::LiveStoryPresentations& shown) {
    std::vector<std::string> tags;
    for (const auto& row : shown.events)
        if (const auto* goal = std::get_if<st::GoalChanged>(&row.event.payload); goal && goal->value) tags.push_back(goal->tag);
    return tags;
}

// #11277, #11397, WST-73: a host that plays the movies gets them one at a time, in order. The first one holds the galaxy,
// whatever it is sent meanwhile. One that another movie's end starts plays over a galaxy that runs on, so what the story's
// script does meanwhile comes before what follows the last movie. A host that plays none is never held.
void live_movies(World world) {
    using namespace std::chrono_literals;
    world.subs.front().events = movie_chain_events();
    const auto start = [&](const bool movies, const bool staged = false) {
        const auto link = std::make_shared<cpn::GalacticStoryLink>();
        const auto services = std::make_shared<eawr::platform::CampaignServiceConfiguration>();
        services->configure_native_ai = [&world, link](cpn::GameSession& game) { return install(world, game, link); };
        eawr::platform::LiveGameSession::Options options;
        options.workers = 1;
        options.services = services;
        options.story_movies = movies;
        options.await_presentation = staged;
        return take(eawr::platform::LiveGameSession::start(world.setup, std::move(options)));
    };
    for (const bool movie_first : {false, true}) {
        const auto opening = start(true, true);
        opening->begin_opening();
        expect(!opening->wait_for_opening(5s), "the opening yields to the first movie before tick eight");
        const auto movie = opening->story_movie();
        const auto tick = opening->completed_tick();
        expect(movie && movie->name == "Probe_One" && tick > 0 && tick < eawr::platform::LiveGameSession::opening_ticks,
            "a staged opening publishes its movie during the opening ticks");
        if (!movie) return;
        if (movie_first) opening->story_movie_finished(movie->cursor);
        else opening->presentation_ready();
        expect(!opening->wait_for(tick + 1, 200ms), "neither the movie end nor presentation alone releases the opening");
        if (movie_first) opening->presentation_ready();
        else opening->story_movie_finished(movie->cursor);
        expect(opening->wait_for(tick + 1, 5s), "the opening resumes after both the movie and presentation");
        opening->stop();
        expect(!opening->failure(), "the staged movie session stops cleanly");
    }
    const auto live = start(true);
    std::uint64_t held{}, cursor{};
    std::vector<std::string> goals;
    const auto read = [&] {
        const auto shown = live->story_presentation_after(cursor, {1});
        cursor = shown.through;
        for (auto& tag : added_goals(shown)) goals.push_back(std::move(tag));
        return shown.through;
    };
    for (const std::string wanted : {"Probe_One", "Probe_Two", "Probe_Three"}) {
        for (int i = 0; i < 500 && !live->story_movie(); ++i) std::this_thread::sleep_for(10ms);
        const auto movie = live->story_movie();
        expect(movie && movie->name == wanted, "the host is asked for " + wanted);
        if (!movie) return;
        expect(read() == movie->cursor, wanted + ": the story shows nothing past the movie");
        if (wanted == "Probe_One") {
            held = live->completed_tick();
            const auto from = std::chrono::steady_clock::now();
            const bool over = live->wait_for_opening(30s);
            expect(held < eawr::platform::LiveGameSession::opening_ticks && !over
                    && std::chrono::steady_clock::now() - from < 10s, "the opening wait leaves a movie to its host at once");
            live->submit(eawr::platform::LiveGameOrder{{1}, gc::GuiClick{"b_probe"}, {}});
            expect(!live->wait_for(held + 1, 200ms) && live->completed_tick() == held, "no step runs behind the first movie");
        } else {
            expect(live->wait_for(live->completed_tick() + 6, 5s) && live->story_movie() == movie,
                wanted + ": the galaxy runs on behind a movie that another movie's end started");
            expect(read() == movie->cursor, wanted + ": the story still shows nothing past the movie");
        }
        live->story_movie_finished(movie->cursor + 1); // not the movie that plays
        expect(live->story_movie() == movie, wanted + ": only its own end finishes it");
        live->story_movie_finished(movie->cursor);
    }
    expect(!live->story_movie() && live->wait_for(live->completed_tick() + 5, 10s), "the galaxy runs on after the last movie");
    read();
    expect(goals == std::vector<std::string>{"Lesson_Tag", "Intro_Tag"},
        "#11397: the script's goal, set behind the movies, comes before the one that follows them");
    live->stop();
    expect(!live->failure(), "the live game stops cleanly after the movies");

    const auto leaving = start(true);
    for (int i = 0; i < 500 && !leaving->story_movie(); ++i) std::this_thread::sleep_for(10ms);
    leaving->stop(); // must not wait for the movie
    expect(leaving->story_movie() && !leaving->failure(), "a game left during a movie stops at once");

    const auto silent = start(false);
    expect(silent->wait_for(20, 10s) && !silent->story_movie(), "a host that plays no movies is never held");
    const auto told = added_goals(silent->story_presentation_after(0, {1}));
    expect(std::find(told.begin(), told.end(), "Intro_Tag") != told.end(), "and its movie chain ends all the same");
    silent->stop();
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
    solo_pause_presses_never_nest(world);
    pause_press_after_skipped_redraws(world);
    live_movies(world);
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
