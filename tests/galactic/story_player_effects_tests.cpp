#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/checkpoint/game.hpp"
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
namespace cp = eawr::checkpoint;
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
        for (const auto* file : {"Effects_Good.lua", "Effects_Declined.lua"})
            write(folder / "loose" / "scripts" / "story" / file, "function Base_Definitions() end\nfunction main() end\n" + std::string(added));
        eawr::vfs::MountSpec mount; mount.layer_id = name; mount.data_root = folder / "loose";
        const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
        return take(cpn::GalacticStoryScripts::load(files, plots()));
    };
    const auto plain = load("comment-none", "");
    const auto commented = load("comment-named", "\n-- Spawn_Unit\n");
    expect(!commented->uses_immediate_effects() && commented->fingerprint() == plain->fingerprint(), "a comment names nothing");
    expect(load("code-named", "\nSpawner = Spawn_Unit\n")->uses_immediate_effects(), "code that names it does");
    // #12996: a technology call reserves its journal entry in the script batch, so its campaign needs the ordered host.
    for (const std::string call : {"Set_Tech_Level(1)", "Lock_Tech(nil)", "Unlock_Tech(nil)"})
        expect(load("code-" + call.substr(0, call.find('(')), "\nfunction Later(player) player." + call + " end\n")->uses_immediate_effects(),
            call + " asks for the ordered world host");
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

// #7075, #12096 (WGEP-132, WGP-104): the live scoring script hears of a begun, a cancelled and a finished production entry and of a
// planet's change of hands, once each, in the order the galaxy committed them, in the story service after the step. A save taken while calls wait
// brings them back once.
std::string scoring_galaxy_events(const std::size_t workers, const std::filesystem::path& root) {
    const auto whole = [](std::int64_t n) { return take(eawr::sim::math::Fixed::from_integer(n)); };
    gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 4;
    auto setup = gc::synthetic_galaxy(shape); // planets 1 and 3 are player 1's
    setup.player_economy = gc::PlayerEconomySetup{{{1, whole(1000), whole(10000), 2, 5}, {2, whole(1000), whole(10000), 2, 5}}};
    setup.rules.fiscal_cycle_frames = 100000; setup.rules.maximum_fleet_movement_distance = whole(10000);
    setup.fiscal = gc::FiscalSetup{whole(2500), {{1, true, whole(1)}, {2, true, whole(1)}}, {}};
    setup.fleet_control = gc::FleetControlSetup{{}, {{1000, false, true, false}, {1001, false, true, false}, {1002, false, true, false}}, {}};
    setup.production = gc::ProductionSetup{5, {{1, true, false, true, whole(50), whole(0), {}, {}, {}, {}},
        {2, true, false, true, whole(50), whole(0), {}, {}, {}, {}}}, {}};
    for (const auto& planet : setup.planets) {
        setup.fiscal->planets.push_back({planet.id, whole(10)});
        gc::PlanetProduction row;
        row.planet = planet.id; row.target_owner = row.starbase_owner = row.ground_occupier = planet.owner;
        row.space_level = 1; row.maximum_space_level = 5; row.ground_slots = row.space_slots = 3; row.maximum_ground_forces = 10;
        row.enabled = row.surface_accessible = true;
        gc::ProductionOffer offer;
        offer.type = 1000; offer.price = offer.authored_price = whole(100); offer.seconds = whole(1000); offer.tech = 2;
        offer.population = whole(1); offer.affiliated = offer.direct_build_allowed = true;
        row.offers.push_back(offer);
        offer.type = 1004; offer.seconds = whole(1);
        row.offers.push_back(offer);
        setup.production->planets.push_back(std::move(row));
    }

    const auto folder = root / ("scoring-events-" + std::to_string(workers));
    std::filesystem::remove_all(folder);
    write(folder / "loose" / "xml" / "gameconstants.xml",
        "<GameConstants><Game_Scoring_Script_Name>MyScoring</Game_Scoring_Script_Name></GameConstants>");
    write(folder / "loose" / "scripts" / "miscellaneous" / "MyScoring.lua",
        "Log = ''\n"
        "function Base_Definitions() ServiceRate = 0 end\n"
        "function main() while true do coroutine.yield(true) end end\n"
        "function Note(kind, planet, rest) Log = Log .. kind .. ' ' .. planet.Get_Type().Get_Name() .. ' ' .. rest .. ';' end\n"
        "function Galactic_Production_Begin_Event(planet, type) Note('begin', planet, type.Get_Name()) end\n"
        "function Galactic_Production_Canceled_Event(planet, type) Note('cancel', planet, type.Get_Name()) end\n"
        "function Galactic_Production_End_Event(planet, object) Note('end', planet, object.Get_Type().Get_Name() .. ' ' .. "
        "object.Get_Owner().Get_Faction_Name() .. ' ' .. planet.Get_Owner().Get_Faction_Name()) end\n"
        "function Galactic_Planet_Faction_Change(planet, new, old) Note('change', planet, old.Get_Faction_Name() .. '>' .. new.Get_Faction_Name()) end\n");
    eawr::vfs::MountSpec mount; mount.layer_id = "scoring-events-" + std::to_string(workers); mount.data_root = folder / "loose";
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    st::SubPlotDef plain; plain.name = "Plain.xml"; plain.owner = 1;
    const std::vector<st::SubPlotDef> subs{plain};
    const auto content = take(cpn::GalacticStoryScripts::load(files, subs));
    st::Config config;
    config.factions = {{"ALPHA", 1}, {"BETA", 2}};
    cpn::GalacticStoryPlayers players;
    players.factions = {"Alpha", "Beta"};
    players.players = {{1, "Alpha"}, {2, "Beta"}};
    players.types = {{"PROBE_UNIT", 1000}, {"PROBE_QUICK", 1004}, {"WORLD_ONE", 71}, {"WORLD_THREE", 73}};
    players.planet_types = {{1, {"WORLD_ONE", 71}}, {3, {"WORLD_THREE", 73}}};
    players.campaign_name = "Test_Campaign";
    auth::SessionConfig scheduler_config;
    scheduler_config.seed = setup.seed; scheduler_config.galactic_clock = true; scheduler_config.tick_duration = {1, 30};
    const auto published = take(gc::GalacticSession::create(setup)).snapshot();
    const auto schedulers = [&](const std::shared_ptr<cpn::GalacticStoryLink>& link) {
        return std::pair{take(auth::ScriptScheduler::create(scheduler_config, {})), take(cpn::create_galactic_story_scheduler(
            *content, scheduler_config, false, players, [published] { return published; }, {}, link))};
    };

    const eawr::platform::ThreadWorkerAdapter executor(workers);
    const auto link = std::make_shared<cpn::GalacticStoryLink>();
    auto [ai, story] = schedulers(link);
    std::vector<std::string> notes;
    take(cpn::start_galactic_story_scripts(story, *content, notes, players.campaign_name));
    expect(notes.empty(), "the scoring script starts");
    auto game = take(cpn::GameSession::create(setup));
    take(game.install_story(config, {{1, "plot.xml"}}, subs));
    take(game.install_galactic_scripts(std::move(ai), std::move(story)));
    game.galactic_scripts()->set_story_resident_instances({content->scoring_instance()});
    game.bind_story_scripts(content);
    take(game.connect_story_link(link));

    const auto log = [&](cpn::GameSession& from) {
        const auto value = take(from.galactic_scripts()->story_scheduler().read_global(content->scoring_instance(), "Log"));
        const auto* text = value ? std::get_if<std::string>(&value->data) : nullptr;
        return text ? *text : std::string("no log");
    };
    const auto step = [&](cpn::GameSession& on) { take(on.step(executor)); };
    std::uint64_t sequence{};
    const auto order = [&](const gc::PlanetId planet, const gc::ProductionAction action, const gc::TypeId type = 1000) {
        take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence},
            gc::ProductionCommand{planet, type, action, gc::ProductionDomain::ground, 0}}));
    };
    step(game);
    order(1, gc::ProductionAction::buy);
    order(3, gc::ProductionAction::buy);
    order(1, gc::ProductionAction::cancel_index);
    step(game);
    expect(log(game).empty(), "the calls wait for the next story service");

    const auto identities = cp::game_identities(setup);
    const auto saved = take(cp::save_game_checkpoint(game, identities));
    const auto fresh_link = std::make_shared<cpn::GalacticStoryLink>();
    cp::GameLoadOptions load;
    load.script_requirement = cpn::ScriptRequirement::none;
    load.configure_session = [&](cpn::GameSession& fresh) {
        auto installed = fresh.install_story(config, {{1, "plot.xml"}}, subs);
        if (installed) fresh.bind_story_scripts(content);
        return installed;
    };
    load.galactic_scripts = [&] { return eawr::core::Result<cp::GameLoadOptions::GalacticSchedulers>::success(schedulers(fresh_link)); };
    load.configure_native_ai = [&](cpn::GameSession& fresh) {
        fresh.galactic_scripts()->set_story_resident_instances({content->scoring_instance()});
        return fresh.connect_story_link(fresh_link);
    };
    auto loaded = take(cp::load_game_checkpoint(saved, identities, load, executor));

    const std::string built = "begin WORLD_ONE PROBE_UNIT;begin WORLD_THREE PROBE_UNIT;cancel WORLD_ONE PROBE_UNIT;";
    for (int i = 0; i < 3; ++i) { step(game); step(loaded.session); }
    expect(log(game) == built, "each begin and cancel is told once, in commit order, with its planet and type: " + log(game));
    expect(log(loaded.session) == built, "calls that waited in the save run once after the load: " + log(loaded.session));
    expect(loaded.session.state_sha256() == game.state_sha256(), "the loaded game equals the one that kept running");

    take(game.submit(gc::GameCommand{{game.completed_tick(), {1}, ++sequence}, gc::DebugSetPlanetOwner{3, 2}}));
    for (int i = 0; i < 3; ++i) step(game);
    expect(log(game) == built + "change WORLD_THREE ALPHA>BETA;", "a planet's change of hands names the new and the old owner: " + log(game));
    // The script reads the galaxy it started with here, which never held the built object: the call itself says what it is.
    order(1, gc::ProductionAction::buy, 1004);
    for (int i = 0; i < 40; ++i) step(game);
    expect(log(game) == built + "change WORLD_THREE ALPHA>BETA;begin WORLD_ONE PROBE_QUICK;end WORLD_ONE PROBE_QUICK ALPHA ALPHA;",
        "a finished entry passes the created object: " + log(game));
    return game.state_sha256() + log(game);
}
} // namespace

int case_galactic_story_player_effects_tests(int argc, char** argv) {
    try {
        const auto root = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path("story-player-effects");
        Outcome reference;
        bool first = true;
        scoring_reset_applied(root);
        std::string told;
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            const auto result = scoring_galaxy_events(workers, root);
            if (told.empty()) told = result;
            expect(result == told, "the scoring script hears the same on " + std::to_string(workers) + " workers");
        }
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
