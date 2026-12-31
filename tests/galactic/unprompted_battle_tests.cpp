#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/galactic_bridge.hpp"
#include "eawr/sim/galactic/victory.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// GFS-37: a battle that starts without a Begin / Auto-Resolve prompt is set up one step after its pause begins. The AI still
// acts in the step the pause begins, after the conflict tail, and takes a block of identities larger than the one a story
// battle leaves the galaxy; a battle set up in that same step could not come back.
namespace {
using namespace galactic_test;
namespace auth = eawr::script::authoritative;
namespace campaign = eawr::campaign;
namespace ck = eawr::checkpoint;
namespace core = eawr::core;
namespace platform = eawr::platform;
namespace tt = eawr::sim::tactical;
using eawr::testing::take;
using eawr::sim::math::Fixed;
using Game = campaign::GameSession;
using Route = campaign::ConflictRoute;
using namespace std::chrono_literals;

constexpr eawr::sim::EntityId lane_block = 65'536 + 1'048'576;
static_assert(lane_block > galactic::galactic_stayout_entity_block);

// The AI's identity block, taken in every step the galaxy runs.
struct LaneEngine final : auth::GalacticScriptEngine {
    core::Result<auth::ServiceOptions> before_service(const eawr::sim::PartitionExecutor&, const galactic::GalacticSession&,
        const galactic::GalacticTick&, auth::ScriptScheduler&) override {
        return core::Result<auth::ServiceOptions>::success({});
    }
    core::Result<auth::ServiceReport> service_phase(const eawr::sim::PartitionExecutor&, galactic::GalacticSession& world,
        const galactic::GalacticTick&, auth::ScriptScheduler&,
        const std::function<core::Result<auth::ServiceReport>()>& run) override {
        const auto next = world.next_entity_id();
        if (auto taken = world.reserve_native_identity_frontier(next, next + lane_block); !taken)
            return core::Result<auth::ServiceReport>::failure(taken.error());
        return run();
    }
};

galactic::GalacticSetup setup() {
    galactic::SyntheticGalaxyOptions spec; spec.planets = 8; spec.players = 2; spec.fleets_per_player = 1;
    spec.members_per_fleet = 2; spec.debug_commands = true;
    auto out = galactic::synthetic_galaxy(spec);
    out.seats[1].kind = galactic::SeatKind::ai; out.seats[1].human_side_id = 0;
    for (auto& fleet : out.fleets) fleet.orbit = out.planets.front().id;
    galactic::VictoryContext context; // a campaign always has its victory monitor
    for (const auto& player : out.players)
        context.players.push_back({player.player_id, "Faction", false, true, player.player_id == 1, player.player_id != 1});
    for (const auto& planet : out.planets) context.planets.push_back({planet.id, 100 + planet.id, planet.owner, planet.owner, planet.owner, false});
    for (const auto& left : context.players) for (const auto& right : context.players)
        context.relations.push_back({left.player, right.player, left.player == right.player});
    galactic::VictoryAuthoring authored; authored.human = authored.ai = {galactic::VictoryKind::all_planets};
    out.victory = galactic::install_victory(authored, context, 1);
    return out;
}
campaign::ConflictRecord battle(const galactic::GalacticSetup& config, const eawr::sim::EntityId id, const bool linked) {
    campaign::ConflictRecord out; out.id = id; out.planet = config.planets.front().id; out.invader = 1; out.defender = 2;
    out.tactical.content_identity = config.content_identity; out.tactical.first_free_entity_id = id + 1;
    out.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
    for (const auto& fleet : config.fleets) {
        const auto& member = fleet.members.front();
        out.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
        tt::UnitState unit; unit.entity_id = member.id; unit.type_id = member.type; unit.owner = fleet.owner;
        out.tactical.units.push_back(unit);
    }
    std::sort(out.forces.begin(), out.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    std::sort(out.tactical.units.begin(), out.tactical.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
    for (const auto& seat : config.seats) out.seats.push_back({seat.seat_id, seat.player});
    if (linked) { out.tactical.story.emplace(); out.linked_mission_options = {1, 0, 0, 0, 0, 0, 1, 1}; }
    return out;
}
tt::TacticalContent content(const campaign::ConflictRecord& record) {
    tt::TacticalContent out;
    for (const auto& force : record.forces) {
        if (std::any_of(out.durability.profiles.begin(), out.durability.profiles.end(), [&](const auto& row) { return row.type_id == force.type; })) continue;
        tt::DurabilityProfile row; row.type_id = force.type; row.max_hull = Fixed::from_integer(100).value();
        out.durability.profiles.push_back(row);
    }
    std::sort(out.durability.profiles.begin(), out.durability.profiles.end(), [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
    out.victory.condition = tt::VictoryCondition::all_enemy_units_destroyed;
    out.victory.contenders = out.victory.controlled_players = {1, 2}; out.victory.humans = {1}; out.victory.countdown_frames = 2;
    for (const auto& row : out.durability.profiles) out.victory.relevant_types.push_back(row.type_id);
    return out;
}
galactic::TacticalLayerCommand destroy(const campaign::ConflictRecord& record) {
    tt::TacticalReplay replay; replay.setup.players = record.tactical.players; replay.final_tick_count = 1;
    const auto enemy = std::find_if(record.forces.begin(), record.forces.end(), [](const auto& row) { return row.owner == 2; });
    replay.commands.push_back({{0, 1, 1}, {enemy->id}, tt::DamagePayload{Fixed::from_integer(1000).value()}});
    const auto bytes = take(tt::write_replay(replay));
    const auto header = static_cast<std::size_t>(bytes[10]) | (static_cast<std::size_t>(bytes[11]) << 8U);
    const auto start = header + replay.setup.players.size() * 24 + 4;
    return {record.id, bytes[start + 20], {bytes.begin() + static_cast<std::ptrdiff_t>(start), bytes.end()}};
}
auth::ScriptScheduler scheduler(const std::uint64_t instance) {
    auth::SessionConfig config; config.seed = 913; config.galactic_clock = true;
    auth::ModuleManifest modules;
    take(modules.add("Idle.lua", "function main() while true do Sleep(1) end end\nCreate_Thread('main')\n"));
    auto out = take(auth::ScriptScheduler::create(config, std::move(modules)));
    take(out.create_instance(instance, "Idle.lua"));
    return out;
}
const Game::ContentResolver resolver = [](const auto& record) { return core::Result<tt::TacticalContent>::success(content(record)); };
core::Result<void> conflicts(Game& game) {
    game.set_conflict_service([](const auto&, const auto&, auto) {
        return core::Result<std::optional<campaign::RecordedAdmission>>::success({});
    }, resolver, {}, campaign::ScriptRequirement::none);
    return core::Result<void>::success();
}
core::Result<void> lane(auth::ScriptedGalacticSession& host) { return host.set_ai_engine(std::make_shared<LaneEngine>()); }
core::Result<void> install(Game& game, const Route route, const bool linked, const bool with_lane = true) {
    if (auto done = conflicts(game); !done) return done;
    if (auto done = game.install_galactic_scripts(scheduler(1), scheduler(2)); !done) return done;
    if (with_lane) if (auto done = lane(*game.galactic_scripts()); !done) return done;
    return game.queue_conflict(battle(game.galaxy().setup(), game.galaxy().next_entity_id(), linked), {route, linked});
}
ck::GameLoadOptions load_options(const bool with_lane = true) {
    ck::GameLoadOptions out; out.script_requirement = campaign::ScriptRequirement::none; out.content = resolver;
    out.configure_session = conflicts;
    out.galactic_scripts = [] { return core::Result<ck::GameLoadOptions::GalacticSchedulers>::success({scheduler(1), scheduler(2)}); };
    if (with_lane) out.configure_galactic = lane;
    return out;
}
bool waiting(const Game& game) { return game.pending_conflict() && game.galaxy().clock().pause_depth != 0 && !game.battle(); }
void to_waiting(Game& game, const eawr::sim::PartitionExecutor& executor) {
    for (int step = 0; step < 4 && !waiting(game); ++step) (void)take(game.step(executor));
    expect(waiting(game) && game.battle_entry_needs_service(), "the pause begins one step before the battle is set up");
}
// Runs the waiting session through its battle, which the human side wins.
void fight(Game& game, const eawr::sim::PartitionExecutor& executor, std::vector<std::string>* hashes = nullptr) {
    const auto step = [&] { auto hash = take(game.step(executor)).state_hash.get(); if (hashes) hashes->push_back(std::move(hash)); };
    for (int i = 0; i < 4 && !game.battle(); ++i) step();
    expect(game.battle() && game.conflict(), "the battle starts");
    if (!game.battle()) return;
    expect(*game.conflict()->tactical.first_free_entity_id >= game.galaxy().next_entity_id(), "the battle's identities start above the galaxy's");
    take(game.submit({{game.completed_tick(), {1}, 900 + game.completed_tick()}, destroy(*game.conflict())}));
    for (int i = 0; i < 20 && game.battle(); ++i) step();
    expect(!game.battle() && game.latest_tactical_result() && game.latest_tactical_result()->winner == 1, "the won battle returns to the galaxy");
}

// The session class the app plays: the campaign goes on after the battle.
void app_session(const std::size_t workers, const bool linked) {
    const auto initial = setup();
    auto services = std::make_shared<platform::CampaignServiceConfiguration>();
    services->configure = [linked](Game& game) { return install(game, Route::tactical, linked); };
    platform::LiveGameSession::Options options; options.workers = workers;
    options.pacing = platform::LiveGameSession::Pacing::driven; options.services = services;
    auto live = take(platform::LiveGameSession::start(initial, options));
    live->advance_to(1); expect(live->wait_for(1, 5s), "the announcement is published");
    const auto announced = live->frame();
    live->advance_to(2); expect(live->wait_for(2, 5s), "the pause is published");
    const auto paused = live->frame();
    expect(announced.pending_conflict && paused.pending_conflict && !paused.battle && !paused.conflict, "the battle is still only announced");
    if (announced.pending_conflict && paused.pending_conflict) {
        const auto& before = *announced.pending_conflict; const auto& after = *paused.pending_conflict;
        expect(before.conflict == after.conflict && before.arbitration == after.arbitration && !before.choice_ready && !after.choice_ready
            && after.votes.empty() && !after.zoom_wait && !after.retreat.offered,
            "the paused step publishes what the announcement did: no choice, no camera flight, no retreat");
        expect(!platform::battle_choice_order(paused, {1}, after.conflict.id, true)
            && !platform::battle_choice_order(paused, {1}, after.conflict.id, false), "no button of the announcement does anything");
    }
    live->advance_to(3); expect(live->wait_for(3, 5s), "the paused galaxy steps on without any input");
    const auto started = live->frame();
    expect(started.battle && started.conflict, "the battle starts in the next step");
    if (started.conflict) {
        const auto conflict = started.conflict->id;
        auto feed = live->battle_feed(conflict, {1}); live->battle_ready(conflict); feed->set_paused(false);
        const auto enemy = std::find_if(started.conflict->forces.begin(), started.conflict->forces.end(), [](const auto& row) { return row.owner == 2; });
        feed->submit({1, {enemy->id}, tt::DamagePayload{Fixed::from_integer(1000).value()}, {}});
        live->advance_to(40);
        for (std::uint64_t tick = 4; tick <= 40 && !live->failure() && live->wait_for(tick, 5s); ++tick) {}
        if (const auto failure = live->failure()) std::cerr << "session failure: " << failure->message << '\n';
        const auto done = live->frame();
        expect(!live->failure() && done.result && done.result->winner == 1 && !done.battle && live->completed_tick() == 40,
            "the campaign goes on after the won battle");
        feed->stop();
    }
    live->stop();
}

std::vector<std::string> reference_run(const bool linked, const eawr::sim::PartitionExecutor& executor) {
    auto game = take(Game::create(setup())); take(install(game, Route::tactical, linked));
    std::vector<std::string> hashes;
    while (!waiting(game) && hashes.size() < 4) hashes.push_back(take(game.step(executor)).state_hash.get());
    const auto frame = game.galaxy().clock().galactic_frame;
    fight(game, executor, &hashes);
    expect(game.galaxy().clock().galactic_frame <= frame + 1, "the galaxy stands still from the pause to the return");
    for (int i = 0; i < 5; ++i) hashes.push_back(take(game.step(executor)).state_hash.get());

    auto replayed = take(Game::from_recording(game.recording(), resolver, {}, campaign::ScriptRequirement::none));
    while (replayed.completed_tick() < game.completed_tick()) (void)take(replayed.step(executor));
    expect(replayed.galaxy().state_sha256() == game.galaxy().state_sha256(), "the recording replays to the same galaxy");
    return hashes;
}
// A save in every step from the new game into the battle continues exactly like the game that was never saved.
void saves(const bool linked, const std::vector<std::string>& reference, const eawr::sim::PartitionExecutor& executor) {
    const auto config = setup(); const auto identities = ck::game_identities(config);
    bool while_waiting = false, in_battle = false;
    for (std::uint64_t at = 0; at < 5; ++at) {
        auto game = take(Game::create(config)); take(install(game, Route::tactical, linked));
        std::vector<std::string> hashes;
        while (game.completed_tick() < at) hashes.push_back(take(game.step(executor)).state_hash.get());
        if (game.battle()) { in_battle = true; }
        while_waiting = while_waiting || waiting(game);
        const auto saved = take(ck::save_game_checkpoint(game, identities));
        auto loaded = take(ck::load_game_checkpoint(saved, identities, load_options(), executor));
        expect(take(ck::save_game_checkpoint(loaded.session, identities)) == saved, "the save loads to the same bytes");
        if (at > 3) continue; // the order that ends the battle is given in the reference's first battle step
        while (!waiting(loaded.session) && !loaded.session.battle()) hashes.push_back(take(loaded.session.step(executor)).state_hash.get());
        fight(loaded.session, executor, &hashes);
        for (int i = 0; i < 5; ++i) hashes.push_back(take(loaded.session.step(executor)).state_hash.get());
        expect(hashes == reference, "the loaded game continues like the one that was never saved, saved at step " + std::to_string(at));
    }
    expect(while_waiting && in_battle, "a save was made in the paused step and one during the battle");
}
// A recording keeps the step its battle started in, also one from before this rule, whose battle started as the pause began.
void recorded_start(const eawr::sim::PartitionExecutor& executor) {
    auto game = take(Game::create(setup())); take(install(game, Route::tactical, true, false));
    to_waiting(game, executor); fight(game, executor);
    auto recording = game.recording();
    expect(recording.conflicts.size() == 1, "the recording holds the battle");
    if (recording.conflicts.empty()) return;
    const auto started = recording.conflicts.front().entry_tick;
    for (const auto tick : {started, started - 1}) {
        recording.conflicts.front().entry_tick = tick;
        auto replayed = take(Game::from_recording(recording, resolver, {}, campaign::ScriptRequirement::none));
        while (replayed.completed_tick() <= tick) {
            expect(!replayed.battle(), "the replayed battle does not start early");
            (void)take(replayed.step(executor));
        }
        expect(replayed.battle() != nullptr, "the replayed battle starts in its recorded step");
    }
}
// What a player can send in the paused step is answered as it is under a prompt, and nothing a prompt offers is open.
void orders_while_waiting(const eawr::sim::PartitionExecutor& executor) {
    const auto config = setup();
    const auto refusals = [&](const Route route, const galactic::CommandPayload& payload) {
        auto game = take(Game::create(config)); take(install(game, route, true));
        for (int step = 0; step < 4 && !waiting(game); ++step) (void)take(game.step(executor));
        take(game.submit({{game.completed_tick(), {1}, 1}, payload}));
        const auto tick = take(game.step(executor));
        if (route == Route::tactical) expect(game.battle() != nullptr, "no order keeps the battle from starting");
        std::vector<std::string> out;
        for (const auto& row : tick.diagnostics) out.push_back(row.message);
        for (const auto& event : tick.save_events) out.push_back("save event " + std::to_string(static_cast<int>(event.kind)));
        for (const auto& event : tick.galaxy->events())
            if (event.kind == galactic::GalacticEventKind::command_rejected) out.push_back("rejected " + std::to_string(static_cast<int>(event.reason)));
        return out;
    };
    const auto fleet = config.fleets.front().id;
    for (const galactic::CommandPayload& payload : {galactic::CommandPayload{galactic::ResumeGalaxy{}},
            galactic::CommandPayload{galactic::SetFleetOrbitSlot{fleet, 2}}, galactic::CommandPayload{galactic::SaveRequest{7, false, false, false}}})
        expect(refusals(Route::tactical, payload) == refusals(Route::pending_tactical, payload), "an order gets the answer it gets under a prompt");
    expect(!refusals(Route::tactical, galactic::ResumeGalaxy{}).empty(), "the waiting battle keeps the galaxy paused");
    const auto id = take(galactic::GalacticSession::create(config)).next_entity_id();
    for (const bool tactical : {true, false})
        expect(!refusals(Route::tactical, galactic::BattleChoice{id, tactical}).empty(), "a battle choice is refused: nobody was asked");
    const auto autosave = refusals(Route::tactical, galactic::SaveRequest{7, false, true, true});
    expect(autosave == std::vector<std::string>{"save event " + std::to_string(static_cast<int>(galactic::GalacticEventKind::save_rejected))},
        "the autosave before a prompted battle is not made for an unprompted one");
}
// WGM-174/185: a solo story link can require Begin even though the battle must be fought.
void interactive_story_link(const eawr::sim::PartitionExecutor& executor) {
    namespace story = galactic::story;
    const auto config = setup();
    enum class Link { normal, skip_dialog, unavailable };
    for (const auto link : {Link::normal, Link::skip_dialog, Link::unavailable}) {
        auto game = take(Game::create(config));
        take(game.set_interactive_seat({1}));
        take(conflicts(game));
        story::Config names; names.factions = {{"ALPHA", 1}, {"BETA", 2}}; names.planets = {{"HOME", config.planets.front().id}};
        story::EventDef event; event.name = "CLICK"; event.type = "STORY_CLICK_GUI"; event.params[0] = {"probe"};
        event.reward_type = "LINK_TACTICAL";
        event.reward_params[0] = {"HOME"}; event.reward_params[1] = {"SPACE"}; event.reward_params[2] = {"ALPHA"};
        event.reward_params[3] = {"map.ted"}; event.reward_params[4] = {"BETA"};
        if (link == Link::skip_dialog) event.reward_params[12] = {"0"};
        story::SubPlotDef plot; plot.name = "PROBE.xml"; plot.owner = 1; plot.active = true; plot.events = {event};
        take(game.install_story(names, {{1, "PROBE.xml"}}, {plot}));
        game.set_story_battle_service([&](const auto&, const auto& request, const eawr::sim::EntityId next) {
            using Result = core::Result<std::optional<campaign::RecordedAdmission>>;
            if (link == Link::unavailable) return Result::success(std::nullopt);
            auto record = battle(config, next, true);
            record.linked_mission_options = request.options;
            return Result::success(campaign::RecordedAdmission{0, std::move(record), {Route::tactical, true}});
        });
        take(game.submit({{game.completed_tick(), {1}, 1}, galactic::GuiClick{"probe"}}));
        bool reported = false;
        for (int i = 0; i < 10 && !game.battle(); ++i) {
            const auto tick = take(game.step(executor));
            for (const auto& line : tick.diagnostics)
                if (line.message.find("cannot be prepared") != std::string::npos) reported = true;
        }
        if (link == Link::unavailable) {
            expect(reported && !game.pending_conflict() && !game.battle(), "an unavailable story battle reports why it did not open");
            continue;
        }
        if (link == Link::skip_dialog) {
            expect(game.battle() && !game.pending_conflict(), "option 13 off starts the linked battle without input");
            continue;
        }
        const auto prompt = game.pending_conflict_view({1});
        expect(prompt && prompt->choice_ready && prompt->arbitration.forced_tactical && !game.battle_entry_needs_service()
            && !game.battle(), "the default link still waits for Begin after idle steps");
        if (!prompt) continue;
        const auto id = prompt->conflict.id;
        take(game.submit({{game.completed_tick(), {1}, 2}, galactic::BattleChoice{id, false}}));
        const auto refused = take(game.step(executor));
        expect(!refused.battle_choice_responses.empty() && !refused.battle_choice_responses.front().refusal.empty(),
            "a linked battle refuses Auto-Resolve");
        take(game.submit({{game.completed_tick(), {1}, 3}, galactic::BattleChoice{id, true}}));
        (void)take(game.step(executor));
        const auto zoom = game.pending_conflict_view({1});
        expect(zoom && zoom->zoom_wait, "Begin starts the camera flight");
        take(game.submit({{game.completed_tick(), {1}, 4}, galactic::ConflictZoomDone{id}}));
        for (int i = 0; i < 4 && !game.battle(); ++i) (void)take(game.step(executor));
        expect(game.battle() != nullptr, "the story battle starts after Begin and the flight");
    }
}
// A story event in the step the pause begins or the battle starts: its reward's object gets an identity the battle never uses (the
// step that starts a battle applies no reward; it follows the return), and a second linked battle asked for there is built from
// the galaxy the first one leaves.
void story_while_waiting(const eawr::sim::PartitionExecutor& executor) {
    namespace story = galactic::story;
    const auto config = setup();
    for (const bool second_battle : {false, true}) for (const int offset : {-1, 0}) {
        auto game = take(Game::create(config));
        story::Config names; names.factions = {{"ALPHA", 1}, {"BETA", 2}}; names.planets = {{"HOME", config.planets.front().id}};
        story::EventDef event; event.name = "CLICK"; event.type = "STORY_CLICK_GUI"; event.params[0] = {"probe"};
        event.reward_type = second_battle ? "LINK_TACTICAL" : "UNIQUE_UNIT";
        if (second_battle) {
            event.reward_params[0] = {"HOME"}; event.reward_params[1] = {"SPACE"}; event.reward_params[2] = {"ALPHA"};
            event.reward_params[3] = {"map.ted"}; event.reward_params[4] = {"BETA"};
        } else event.reward_params[0] = {"PROBE"};
        story::SubPlotDef plot; plot.name = "PROBE.xml"; plot.owner = 1; plot.active = true; plot.events = {event};
        take(game.install_story(names, {{1, "PROBE.xml"}}, {plot}));
        eawr::sim::EntityId rewarded{};
        game.set_story_rewards([&](galactic::GalacticSession& world, const story::Triggered&, const eawr::sim::PartitionExecutor&) {
            rewarded = world.next_entity_id();
            if (auto made = world.reserve_native_identity_frontier(rewarded, rewarded + 1); !made)
                return core::Result<Game::StoryRewardOutcome>::failure(made.error());
            return core::Result<Game::StoryRewardOutcome>::success({true, {}});
        });
        int built = 0; bool after_first = false;
        game.set_story_battle_service([&](const auto&, const auto&, const eawr::sim::EntityId next) {
            ++built; after_first = game.latest_tactical_result() != nullptr;
            return core::Result<std::optional<campaign::RecordedAdmission>>::success(
                campaign::RecordedAdmission{0, battle(config, next, true), {Route::tactical, true}});
        });
        take(install(game, Route::tactical, true));
        while (game.completed_tick() < static_cast<std::uint64_t>(2 + offset)) (void)take(game.step(executor));
        take(game.submit({{game.completed_tick(), {1}, 1}, galactic::GuiClick{"probe"}}));
        for (int i = 0; i < 4 && !game.battle(); ++i) (void)take(game.step(executor));
        const auto first = game.battle() ? *game.conflict()->tactical.first_free_entity_id : 0;
        if (second_battle) expect(built == 0, "the second battle waits for the first");
        else if (offset < 0) expect(rewarded != 0 && rewarded < first, "the reward's object lies below the battle's identities");
        else expect(rewarded == 0, "the step that starts the battle applies no reward");
        fight(game, executor);
        if (!second_battle) {
            (void)take(game.step(executor));
            expect(rewarded != 0 && (offset < 0 || rewarded >= first), "the reward that waited is applied above the battle's identities");
            continue;
        }
        for (int i = 0; i < 6 && !game.battle(); ++i) (void)take(game.step(executor));
        expect(built == 1 && after_first && game.battle(), "the second battle is built after the first returned, and starts");
    }
}
} // namespace

int case_galactic_unprompted_battle_tests() {
    try {
        std::vector<std::vector<std::string>> reference(2);
        for (const auto workers : platform::determinism_worker_counts()) {
            const platform::ThreadWorkerAdapter executor(workers);
            for (const bool linked : {true, false}) {
                app_session(workers, linked);
                const auto hashes = reference_run(linked, executor);
                if (reference[linked].empty()) reference[linked] = hashes;
                else expect(hashes == reference[linked], "every step has the same state on every worker count");
                saves(linked, hashes, executor);
            }
            recorded_start(executor); orders_while_waiting(executor); interactive_story_link(executor); story_while_waiting(executor);
        }
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return failures ? 1 : 0;
}
