#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

// #7132: a story script's Player.Set_Tech_Level / Lock_Tech / Unlock_Tech reach the session's story reward provider under their own
// names (SET_TECH_LEVEL, LOCK_TECH, UNLOCK_TECH), in script order, applied in the step's ordered commit, never written by the script.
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

// `plotless`: a campaign with no story plot, so no story engine; the script effects still reach the world.
Outcome run(const std::size_t workers, const std::filesystem::path& root, const bool replaying, const bool plotless = false) {
    gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 4;
    auto setup = gc::synthetic_galaxy(shape);
    const auto whole = [](std::int64_t n) { return take(eawr::sim::math::Fixed::from_integer(n)); };
    setup.player_economy = gc::PlayerEconomySetup{{{1, whole(700), whole(10000), 2, 5}, {2, whole(900), whole(10000), 4, 5}}};
    const auto folder = root / ((plotless ? "p" : replaying ? "r" : "w") + std::to_string(workers));
    std::filesystem::remove_all(folder);
    write(folder / "loose" / "scripts" / "story" / "Effects_Good.lua", std::string(good_script));
    write(folder / "loose" / "scripts" / "story" / "Effects_Declined.lua", std::string(declined_script));
    eawr::vfs::MountSpec mount; mount.layer_id = std::string(plotless ? "effects-plotless-" : replaying ? "effects-replay-" : "effects-") + std::to_string(workers); mount.data_root = folder / "loose";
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
    if (!plotless) take(game.install_story(config, {{1, "plot.xml"}}, subs));
    take(game.install_galactic_scripts(std::move(ai), std::move(story)));
    game.bind_story_scripts(content);
    take(game.connect_story_link(link));
    expect((game.story_engine() == nullptr) == plotless, "only a campaign with plots has a story engine");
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
            if (diagnostic.message.find("LOCK_TECH from a script not applied: provider refuses this lock") != std::string::npos) ++declines;
    }
    if (replaying) {
        expect(applied.empty() && declines == 0, "a session in native replay applies no script effect and reports none");
    } else {
        const auto owner_one = std::vector<std::string>{"SET_TECH_LEVEL|1|Alpha|3", "LOCK_TECH|1|Probe_Type|", "UNLOCK_TECH|1|Probe_Type|", "SET_TECH_LEVEL|1|Alpha|7"};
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

// CS-04: the searches that change how a campaign runs read a script's code, not its comments, which are no part of its identity.
void comments_name_nothing(const std::filesystem::path& root) {
    const auto load = [&](const std::string& name, const std::string_view added) {
        const auto folder = root / name;
        std::filesystem::remove_all(folder);
        write(folder / "loose" / "scripts" / "story" / "Effects_Good.lua", std::string(good_script) + std::string(added));
        write(folder / "loose" / "scripts" / "story" / "Effects_Declined.lua", std::string(declined_script));
        eawr::vfs::MountSpec mount; mount.layer_id = name; mount.data_root = folder / "loose";
        const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
        return take(cpn::GalacticStoryScripts::load(files, plots()));
    };
    const auto plain = load("comment-none", "");
    const auto commented = load("comment-named", "\n-- Spawn_Unit\n");
    expect(!commented->uses_immediate_effects() && commented->fingerprint() == plain->fingerprint(), "a comment names nothing");
    expect(load("code-named", "\nSpawner = Spawn_Unit\n")->uses_immediate_effects(), "code that names it does");
}

// #9324 (review r3): the scoring script's reset reaches the session. A campaign with a scoring script and no plot Lua, one land
// auto-resolve: the reset runs once on the resident instance, and what it issues that is not a GlobalValue write (a story effect) is
// applied through the session's ordered commit, as the reward of its name.
void scoring_reset_applied(const std::filesystem::path& root) {
    using Layer = cpn::BattleLayer;
    auto setup = gc::synthetic_galaxy({7, 2, 2, 1, 1, false});
    setup.seats[1].kind = gc::SeatKind::ai;
    setup.seats[1].human_side_id = 0;
    const auto folder = root / "scoring-reset";
    std::filesystem::remove_all(folder);
    write(folder / "loose" / "xml" / "gameconstants.xml",
        "<GameConstants><Game_Scoring_Script_Name>MyScoring</Game_Scoring_Script_Name></GameConstants>");
    write(folder / "loose" / "scripts" / "miscellaneous" / "MyScoring.lua",
        "function Base_Definitions() ServiceRate = 0 end\n"
        "function main() while true do coroutine.yield(true) end end\n"
        "function Reset_Tactical_Stats() Find_Player(\"Alpha\").Set_Tech_Level(4) end\n");
    eawr::vfs::MountSpec mount; mount.layer_id = "scoring-reset"; mount.data_root = folder / "loose";
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    // One plot with no Lua (the story engine, and with it the commit path of story effects, needs a plot); no plot names a script.
    st::SubPlotDef plain; plain.name = "Plain.xml"; plain.owner = 1;
    const std::vector<st::SubPlotDef> subs{plain};
    const auto content = take(cpn::GalacticStoryScripts::load(files, subs));
    expect(content->entries().empty() && content->scoring_instance() != 0, "the campaign names a scoring script and no plot script");

    st::Config config;
    config.factions = {{"ALPHA", 1}, {"BETA", 2}};
    cpn::GalacticStoryPlayers players;
    players.factions = {"Alpha", "Beta"};
    players.players = {{1, "Alpha"}, {2, "Beta"}};
    players.campaign_name = "Test_Campaign";
    auth::SessionConfig scheduler_config;
    scheduler_config.seed = setup.seed; scheduler_config.galactic_clock = true; scheduler_config.tick_duration = {1, 30};
    const auto link = std::make_shared<cpn::GalacticStoryLink>();
    auto reference_world = take(gc::GalacticSession::create(setup));
    const auto published = reference_world.snapshot();
    auto ai = take(auth::ScriptScheduler::create(scheduler_config, {}));
    auto story = take(cpn::create_galactic_story_scheduler(*content, scheduler_config, false, players, [published] { return published; }, {}, link));
    std::vector<std::string> notes;
    take(cpn::start_galactic_story_scripts(story, *content, notes, players.campaign_name));
    expect(notes.empty(), "the scoring script starts");

    const eawr::sim::InlineExecutor executor;
    auto game = take(cpn::GameSession::create(setup));
    take(game.install_story(config, {{1, "plot.xml"}}, subs));
    take(game.install_galactic_scripts(std::move(ai), std::move(story)));
    game.galactic_scripts()->set_story_resident_instances({content->scoring_instance()});
    game.bind_story_scripts(content);
    take(game.connect_story_link(link));
    std::vector<std::string> applied;
    game.set_story_rewards([&applied](gc::GalacticSession&, const st::Triggered& record, const eawr::sim::PartitionExecutor&)
            -> eawr::core::Result<cpn::GameSession::StoryRewardOutcome> {
        applied.push_back(record.reward_type + "|" + std::to_string(record.owner) + "|"
            + (record.reward_params[0].empty() ? std::string{} : record.reward_params[0].front()));
        return eawr::core::Result<cpn::GameSession::StoryRewardOutcome>::success({true, {}});
    });
    game.set_vote_progress([](const auto&, const auto&) { return eawr::core::Result<std::optional<bool>>::success(true); });
    game.set_conflict_service([](const auto&, const auto&, auto) {
        return eawr::core::Result<std::optional<cpn::RecordedAdmission>>::success({});
    }, [](const auto&) { return eawr::core::Result<eawr::sim::tactical::TacticalContent>::success({}); }, {}, cpn::ScriptRequirement::none);
    cpn::GameSession::ConflictLayerServices land;
    land.tactical_refusal = "land tactical provider is unavailable";
    take(game.install_conflict_layer(Layer::land, std::move(land)));
    cpn::AutoResolveProgress progress;
    unsigned solves{};
    game.set_auto_resolve_progress_reader([&] { return progress.initiated ? std::optional(progress) : std::nullopt; });
    game.set_auto_resolver([&](const auto& record, const auto&, const auto&, const auto&) {
        if (++solves >= 2) { progress.conflict = record.id; progress.initiated = true; }
        return eawr::core::Result<std::optional<cpn::AutoResolveOutcomeApplication>>::success({});
    });
    cpn::ConflictRecord record;
    record.id = take(gc::GalacticSession::create(setup)).next_entity_id();
    record.planet = setup.planets.front().id; record.invader = 1; record.defender = 2; record.layer = Layer::land;
    record.tactical.content_identity = setup.content_identity;
    record.tactical.first_free_entity_id = record.id + 1;
    record.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
    for (const auto& fleet : setup.fleets) {
        const auto& member = fleet.members.front();
        record.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
        eawr::sim::tactical::UnitState unit; unit.entity_id = member.id; unit.type_id = member.type; unit.owner = fleet.owner;
        record.tactical.units.push_back(unit);
    }
    std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    std::sort(record.tactical.units.begin(), record.tactical.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
    for (const auto& seat : setup.seats) record.seats.push_back({seat.seat_id, seat.player});
    take(game.queue_conflict(record, {cpn::ConflictRoute::tactical, false}));
    for (int step = 0; step < 12; ++step) take(game.step(executor));
    expect(solves >= 3 && progress.initiated, "the auto-resolve was initiated");
    expect(applied == std::vector<std::string>{"SET_TECH_LEVEL|1|Alpha"},
        "the reset on the resident scoring instance runs once and its story effect is applied through the session's commit");
}
} // namespace

int case_galactic_story_player_effects_tests(int argc, char** argv) {
    try {
        const auto root = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path("story-player-effects");
        Outcome reference;
        bool first = true;
        scoring_reset_applied(root);
        comments_name_nothing(root);
        run(1, root, true);
        run(1, root, false, true);
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            const auto result = run(workers, root, false);
            if (first) { reference = result; first = false; continue; }
            expect(result.digest == reference.digest, "the session digest is equal on " + std::to_string(workers) + " workers");
            expect(result.trail == reference.trail, "the applied effects are equal on " + std::to_string(workers) + " workers");
        }
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
