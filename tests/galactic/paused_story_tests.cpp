#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "galactic/clock_input.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/presentation/galactic_pause.hpp"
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

// WST-109 (#10705): every combination of who holds the galaxy. A speech and the command-bar movie wait for the player, a menu
// and a battle, not for a story's pause or an open mission page. The viewer asks this one function for both.
void speech_hold_combinations() {
    for (const std::uint32_t player : {0U, 1U, 2U}) for (const std::uint32_t story : {0U, 1U, 2U})
        for (const bool page : {false, true}) for (const bool menu : {false, true}) for (const bool battle : {false, true}) {
            const std::uint32_t depth = player + story + page + menu + battle;
            expect(eawr::presentation::galactic_speech_held({depth, story, page, menu}) == (player != 0 || menu || battle),
                "speech hold with player " + std::to_string(player) + ", story " + std::to_string(story) + ", page " + std::to_string(page)
                    + ", menu " + std::to_string(menu) + ", battle " + std::to_string(battle));
        }
    // In a match a menu over a story's pause takes no level of its own. A window whose level has not arrived yet holds nothing.
    expect(eawr::presentation::galactic_speech_held({1, 1, false, true}), "a menu over a story's pause in a match");
    expect(!eawr::presentation::galactic_speech_held({0, 0, true, true}) && !eawr::presentation::galactic_speech_held({0, 2, false, false}),
        "a running galaxy holds no speech");
}

// #10705: which levels of the counter are the story's, from the counter and the rewards of each step.
void story_pause_levels() {
    const auto reward = [](std::string type, std::string outcome = "applied") {
        st::Triggered row; row.reward_type = std::move(type); row.outcome = std::move(outcome); return row;
    };
    const std::vector<st::Triggered> none, pause{reward("PAUSE_GALACTIC")}, unpause{reward("UNPAUSE_GALACTIC")};
    struct Step { std::uint32_t depth; bool battle; std::vector<st::Triggered> rewards; std::uint32_t levels; const char* what; };
    const auto play = [](const std::vector<Step>& steps) {
        eawr::platform::LiveStoryPause story;
        for (const auto& step : steps) { story.step(step.depth, step.battle, step.rewards); expect(story.levels() == step.levels, step.what); }
    };
    play({{1, false, none, 0, "the player's pause"}, {2, false, pause, 1, "a story pauses too"}, {1, false, none, 1, "the player lets go first"},
        {0, false, none, 0, "the next resume ends the story's pause"}, {1, false, none, 0, "a new pause is the player's"}});
    play({{1, false, pause, 1, "a story pauses"}, {2, false, none, 1, "a menu opens"}, {1, false, unpause, 0, "the story lets go under the menu"},
        {0, false, none, 0, "the menu closes"}});
    play({{1, false, none, 0, "the player pauses"}, {0, false, unpause, 0, "a story takes the player's level"}});
    play({{2, false, {reward("PAUSE_GALACTIC"), reward("PAUSE_GALACTIC", "applied (replay)")}, 2, "two story pauses nest"},
        {3, true, none, 2, "a battle waits"}, {1, true, none, 0, "a resume to the battle's own level"}, {0, false, none, 0, "the battle is over"}});
    play({{1, false, {reward("PAUSE_GALACTIC", "refused: no"), reward("CREDITS")}, 0, "a refused reward takes no level"}});
    play({{1, false, none, 0, "the player pauses"}, {1, false, pause, 1, "the player lets go in the step a story pauses"}});
    play({{0, false, {reward("PAUSE_GALACTIC"), reward("UNPAUSE_GALACTIC")}, 0, "both in one step"}});
}

std::vector<st::EventDef> waiting_plot(const bool with_movie = false) {
    const auto event = [](std::string name, std::string type, std::string prereq, std::string reward) {
        st::EventDef def;
        def.name = std::move(name); def.type = std::move(type); def.reward_type = std::move(reward);
        if (!prereq.empty()) def.prereqs = {{std::move(prereq)}};
        return def;
    };
    auto hold = event("HOLD", "STORY_ELAPSED", "", "PAUSE_GALACTIC"); hold.params[0] = {"0"};
    auto line = event("LINE", "STORY_TRIGGER", "HOLD", "SPEECH"); line.reward_params[0] = {"Probe_Line"};
    if (with_movie) { // WST-48: the speech is parameter 8, the looping command-bar movie 9 and 10
        line.reward_type = "MULTIMEDIA";
        line.reward_params[0].clear();
        line.reward_params[7] = {"Probe_Line"}; line.reward_params[8] = {"Probe_Loop"}; line.reward_params[9] = {"1"};
    }
    auto go = event("GO", "STORY_SPEECH_DONE", "", "UNPAUSE_GALACTIC"); go.params[0] = {"Probe_Line"};
    return {hold, line, go};
}

// #10705: a plot pauses, speaks with a speaker's hologram and waits for its line. Voice and movie go on while the galaxy stands
// still; the player's pause or a menu on top holds both until it goes; the reported end of the line lets the galaxy run on. The
// digests do not depend on the worker count. `held` is the decision the viewer gives to the voice and to the movie.
std::vector<std::string> speech_in_story_pause(World world, const std::size_t workers) {
    world.subs.front().events = waiting_plot(true);
    world.config.speech = {{"PROBE_LINE", "Probe_Line"}};
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    auto game = take(cpn::GameSession::create(world.setup));
    const auto link = std::make_shared<cpn::GalacticStoryLink>();
    take(install(world, game, link));
    eawr::platform::LiveStoryPause story;
    std::vector<std::string> trail;
    std::uint64_t sequence{};
    std::vector<std::vector<std::string>> movies; // the command-bar movies asked for, by name and loop flag
    std::uint32_t held_at_movie{99}; // the pause depth of the step that asked for one
    const auto step = [&](std::optional<gc::CommandPayload> order = std::nullopt) {
        if (order) take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, std::move(*order)}));
        const auto done = take(game.step(executor));
        story.step(game.galaxy().clock().pause_depth, false, done.story_triggers);
        for (const auto& event : done.story_presentation)
            if (const auto* request = std::get_if<st::ConsumerRequest>(&event.payload); request && request->reward_name == "COMMANDBAR_MOVIE") {
                movies.push_back(request->parameters);
                held_at_movie = game.galaxy().clock().pause_depth;
            }
        trail.push_back(game.state_sha256());
    };
    const auto depth = [&] { return game.galaxy().clock().pause_depth; };
    const auto frame = [&] { return game.galaxy().clock().galactic_frame; };
    const auto held = [&](const bool menu = false) { return eawr::presentation::galactic_speech_held({depth(), story.levels(), false, menu}); };
    for (int i = 0; i < 10 && movies.empty(); ++i) step();
    const auto lines = game.story_engine()->speech().lines;
    const auto still = frame();
    expect(movies == std::vector<std::vector<std::string>>{{"Probe_Loop", "1"}} && held_at_movie == 1 && lines.size() == 1,
        "one step asks for the line and its looping movie, under the plot's pause");
    expect(depth() == 1 && story.levels() == 1 && !held(), "that pause holds neither the voice nor the movie");
    if (lines.empty()) return trail;
    for (int i = 0; i < 5; ++i) step();
    expect(frame() == still && !held() && game.story_engine()->speech().lines.size() == 1, "they go on while the galaxy stands still");
    for (const bool menu : {false, true}) { // the player's pause, then an open menu, which takes a level in the same way
        step(gc::PauseGalaxy{});
        expect(depth() == 2 && story.levels() == 1 && held(menu), "a pause on top holds both");
        step(gc::ResumeGalaxy{});
        expect(depth() == 1 && story.levels() == 1 && !held(), "it goes: both go on under the story's pause");
    }
    expect(frame() == still && movies.size() == 1, "the galaxy stood still all along, and the movie was asked for once");
    step(gc::StorySpeechDone{lines.front().line});
    for (int i = 0; i < 5 && depth() != 0; ++i) step();
    expect(depth() == 0 && story.levels() == 0 && !held(), "the end of the line lets the galaxy run on without the player");
    return trail;
}

// The live session publishes the story's levels with the frame they belong to.
void live_story_pause(World world) {
    using namespace std::chrono_literals;
    world.subs.front().events = waiting_plot();
    world.config.speech = {{"PROBE_LINE", "Probe_Line"}};
    const auto services = std::make_shared<eawr::platform::CampaignServiceConfiguration>();
    const auto link = std::make_shared<cpn::GalacticStoryLink>();
    services->configure_native_ai = [&world, link](cpn::GameSession& game) { return install(world, game, link); };
    eawr::platform::LiveGameSession::Options options;
    options.workers = 1;
    options.services = services;
    const auto live = take(eawr::platform::LiveGameSession::start(world.setup, std::move(options)));
    const auto wait_for_depth = [&](const std::uint32_t depth) {
        for (int i = 0; i < 500; ++i) {
            const auto frame = live->frame();
            if (frame.latest && frame.latest->clock().pause_depth == depth) return frame;
            std::this_thread::sleep_for(10ms);
        }
        return live->frame();
    };
    const auto paused = wait_for_depth(1);
    expect(paused.latest && paused.latest->clock().pause_depth == 1 && paused.story_pause_levels == 1, "the frame names the story's pause");
    const auto speech = live->story_speech();
    expect(speech && speech->lines.size() == 1, "the line is published under the pause");
    if (speech && !speech->lines.empty()) {
        live->submit(eawr::platform::LiveGameOrder{{1}, gc::StorySpeechDone{speech->lines.front().line}, {}});
        const auto running = wait_for_depth(0);
        expect(running.latest && running.latest->clock().pause_depth == 0 && running.story_pause_levels == 0, "and the galaxy runs on after it");
    }
    live->stop();
    expect(!live->failure(), "the live game stops cleanly after the speech");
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
    speech_hold_combinations();
    story_pause_levels();
    std::vector<std::string> spoken;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const auto trail = speech_in_story_pause(world, workers);
        if (spoken.empty()) spoken = trail;
        else expect(trail == spoken, "the speech plot's digests are equal on " + std::to_string(workers) + " workers");
    }
    live_story_pause(world);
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
