#include "galactic_support.hpp"
#include "../../src/campaign/story_battle.hpp"
#include "game_session_loopback.hpp"

#include "eawr/campaign/game_session.hpp"
#include "eawr/campaign/synthetic.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/script/numeric/lua_number.hpp"
#include "eawr/script/numeric/q24_boundary.hpp"

#include <cstdint>
#include <array>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <algorithm>
#include <stdexcept>

// The game session skeleton (ADR-012, ADR-014): it routes the command layers, its hash is the
// galaxy's while no battle runs, it records and replays the whole session, and synthetic campaigns
// build distinct, deterministic starts.
namespace {

using namespace galactic_test;
using eawr::campaign::GameSession;
using eawr::campaign::SyntheticCampaign;
namespace math = eawr::sim::math;

[[nodiscard]] SyntheticCampaign coop_campaign() {
    SyntheticCampaign campaign;
    campaign.name = "synthetic-coop";
    campaign.galaxy.seed = 11;
    campaign.galaxy.planets = 40;
    campaign.galaxy.players = 3;
    campaign.galaxy.fleets_per_player = 3;
    campaign.galaxy.members_per_fleet = 4;
    campaign.galaxy.coop_seat = true;
    campaign.fiscal_cycle_seconds = math::Fixed::from_decimal("2.5").value();
    return campaign;
}

void synthetic_campaigns() {
    const auto campaign = coop_campaign();
    const auto setup = eawr::campaign::build_synthetic_campaign(campaign);
    expect(static_cast<bool>(setup), "the coop campaign builds");
    expect(setup.value().rules.fiscal_cycle_frames == 75, "2.5 s is 75 frames");
    expect(setup.value() == eawr::campaign::build_synthetic_campaign(campaign).value(), "a campaign builds deterministically");
    auto renamed = campaign;
    renamed.name = "synthetic-coop-2";
    auto reseeded = campaign;
    reseeded.galaxy.seed = 12;
    auto no_fiscal = campaign;
    no_fiscal.fiscal_cycle_seconds.reset();
    for (const auto& other : {renamed, reseeded, no_fiscal}) {
        expect(eawr::campaign::build_synthetic_campaign(other).value().campaign_identity != setup.value().campaign_identity,
            "every difference in the definition changes the campaign identity");
    }
    auto unnamed = campaign;
    unnamed.name.clear();
    expect(!eawr::campaign::build_synthetic_campaign(unnamed), "a campaign needs a name");
    auto zero = campaign;
    zero.fiscal_cycle_seconds = math::Fixed{};
    expect(!eawr::campaign::build_synthetic_campaign(zero), "a zero fiscal cycle is refused");
    auto excessive = campaign;
    excessive.galaxy.players = 64;
    excessive.galaxy.fleets_per_player = 1000;
    excessive.galaxy.members_per_fleet = 1000;
    expect(!eawr::campaign::build_synthetic_campaign(excessive), "over-quota counts fail before allocating fleet members");
    excessive.galaxy.planets = 0;
    expect(!eawr::campaign::build_synthetic_campaign(excessive), "invalid counts are refused instead of clamped");
}

void routing_and_hash() {
    auto campaign = coop_campaign();
    campaign.galaxy.debug_commands = true;
    const auto setup = eawr::campaign::build_synthetic_campaign(campaign).value();
    auto game = GameSession::create(setup).value();
    auto galaxy = galactic::GalacticSession::create(setup).value();
    const auto tactical = game.submit({{0, {1}, 1}, galactic::TacticalLayerCommand{5, 3, {}}});
    expect(has_code(tactical, galactic::diagnostic_codes::invalid_command), "a tactical command without a battle is refused");
    expect(game.state_sha256() != galaxy.state_sha256(), "mode timeline contributes independently to the game hash");
    const auto commands = script(setup, 50);
    for (const auto& command : commands) {
        expect(static_cast<bool>(game.submit(command)) && static_cast<bool>(galaxy.submit(command)), "command routed to the galaxy");
    }
    const eawr::sim::InlineExecutor executor;
    std::vector<std::string> hashes;
    for (int index = 0; index < 50; ++index) {
        const auto tick = game.step(executor).value();
        const auto alone = galaxy.step(executor).value();
        expect(tick.mode == eawr::campaign::SessionMode::galaxy && game.mode() == eawr::campaign::SessionMode::galaxy,
            "every tick runs the galaxy");
        expect(tick.state_sha256 == game.state_sha256() && tick.galaxy->sha256() == alone.snapshot->sha256(),
            "tick " + std::to_string(tick.completed_tick) + ": the game hash and snapshot are the galaxy's");
        hashes.push_back(tick.state_sha256);
    }
    const auto record = game.record();
    expect(record.commands == commands && record.final_tick_count == 50, "the game records the whole session");
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        auto replayed = GameSession::from_replay(record).value();
        replayed.set_state_hasher(std::make_shared<eawr::platform::ThreadStateHasher>());
        std::vector<std::string> again;
        while (replayed.completed_tick() < record.final_tick_count) {
            replayed.scramble_storage_for_testing();
            again.push_back(replayed.step(pool).value().state_hash.get());
        }
        expect(again == hashes, std::to_string(workers) + " workers: the game replays itself");
    }
    auto broken = record;
    broken.final_tick_count = 0;
    expect(!GameSession::from_replay(broken), "an invalid replay creates no game");
}

// #8432: StateHashPolicy::on_demand (solo play that compares no tick hash). A skipped tick returns no hash but the same
// state, snapshot and record; any hash taken later (a save or checkpoint takes state_sha256(), a switch back to always
// takes the next tick's) has the bytes the every-tick session produced for that tick, with and without a hasher.
void hash_policy_on_demand() {
    auto campaign = coop_campaign();
    campaign.galaxy.debug_commands = true;
    const auto setup = eawr::campaign::build_synthetic_campaign(campaign).value();
    const auto commands = script(setup, 50);
    const eawr::sim::InlineExecutor executor;
    for (const bool hasher : {false, true}) {
        const auto label = std::string(hasher ? "hasher: " : "inline: ");
        auto always = GameSession::create(setup).value();
        auto lazy = GameSession::create(setup).value();
        expect(always.state_hash_policy() == eawr::sim::StateHashPolicy::always
            && lazy.state_hash_policy() == eawr::sim::StateHashPolicy::always, label + "every tick hashes by default");
        if (hasher) {
            always.set_state_hasher(std::make_shared<eawr::platform::ThreadStateHasher>());
            lazy.set_state_hasher(std::make_shared<eawr::platform::ThreadStateHasher>());
        }
        for (const auto& command : commands)
            expect(static_cast<bool>(always.submit(command)) && static_cast<bool>(lazy.submit(command)), label + "command routed");
        lazy.set_state_hash_policy(eawr::sim::StateHashPolicy::on_demand);
        expect(lazy.state_hash_policy() == eawr::sim::StateHashPolicy::on_demand, label + "the policy is set");
        std::vector<std::string> every;
        for (int index = 0; index < 50; ++index) {
            const auto full = always.step(executor).value();
            const auto skipped = lazy.step(executor).value();
            every.push_back(full.state_hash.get());
            expect(!every.back().empty(), label + "an always tick carries its hash");
            expect(skipped.state_hash.get().empty() && skipped.state_sha256.empty(),
                label + "tick " + std::to_string(skipped.completed_tick) + ": an on_demand tick carries no hash");
            expect(skipped.galaxy->sha256() == full.galaxy->sha256(), label + "the published snapshot is the same");
            if (index % 7 == 6 || index == 49)
                expect(lazy.state_sha256() == every.back(), label + "a hash taken after skipped ticks has the every-tick bytes");
        }
        expect(lazy.record().commands == always.record().commands, label + "the record is the same");
        lazy.set_state_hash_policy(eawr::sim::StateHashPolicy::always);
        for (int index = 0; index < 8; ++index) {
            const auto full = always.step(executor).value();
            const auto resumed = lazy.step(executor).value();
            expect(resumed.state_hash.get() == full.state_hash.get() && !full.state_hash.get().empty(),
                label + "back on always, the next tick's hash equals the every-tick hash");
        }
    }
}

namespace tactical = eawr::sim::tactical;
namespace campaign = eawr::campaign;

campaign::ConflictRecord conflict_record(const galactic::GalacticSetup& setup) {
    campaign::ConflictRecord record;
    auto galaxy = galactic::GalacticSession::create(setup).value();
    record.id = galaxy.next_entity_id();
    record.planet = setup.planets.front().id;
    record.invader = 1; record.defender = 2;
    record.tactical.content_identity = setup.content_identity;
    record.tactical.first_free_entity_id = record.id + 20;
    record.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
    for (const auto& fleet : setup.fleets) {
        if (fleet.owner > 2 || std::any_of(record.forces.begin(), record.forces.end(), [&](const auto& force) { return force.owner == fleet.owner; })) continue;
        const auto& member = fleet.members.front();
        record.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
        tactical::UnitState unit;
        unit.entity_id = member.id; unit.type_id = member.type; unit.owner = fleet.owner;
        record.tactical.units.push_back(unit);
    }
    std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    std::sort(record.tactical.units.begin(), record.tactical.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
    for (const auto& seat : setup.seats) if (seat.player <= 2) record.seats.push_back({seat.seat_id, seat.player});
    return record;
}

tactical::TacticalContent battle_content(const campaign::ConflictRecord& record) {
    tactical::TacticalContent content;
    for (const auto& force : record.forces) {
        if (std::any_of(content.durability.profiles.begin(), content.durability.profiles.end(), [&](const auto& p) { return p.type_id == force.type; })) continue;
        tactical::DurabilityProfile profile;
        profile.type_id = force.type; profile.max_hull = math::Fixed::from_integer(100).value();
        content.durability.profiles.push_back(profile);
    }
    std::sort(content.durability.profiles.begin(), content.durability.profiles.end(), [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
    content.victory.condition = tactical::VictoryCondition::all_enemy_units_destroyed;
    content.victory.contenders = {1, 2};
    content.victory.controlled_players = {1, 2};
    content.victory.humans = {1}; content.victory.countdown_frames = 2;
    for (const auto& p : content.durability.profiles) content.victory.relevant_types.push_back(p.type_id);
    return content;
}

galactic::TacticalLayerCommand tactical_input(const campaign::ConflictRecord& record, tactical::PlayerCommand command) {
    tactical::TacticalReplay replay;
    replay.setup.players = record.tactical.players;
    replay.final_tick_count = 1; replay.commands.push_back(std::move(command));
    const auto bytes = tactical::write_replay(replay).value();
    const auto header = static_cast<std::size_t>(bytes[10]) | (static_cast<std::size_t>(bytes[11]) << 8U);
    const auto start = header + replay.setup.players.size() * 24 + 4;
    return {record.id, bytes[start + 20], std::vector<std::uint8_t>(bytes.begin() + static_cast<std::ptrdiff_t>(start), bytes.end())};
}

void allocator_extension() {
    tactical::TacticalReplay replay;
    replay.setup.players = {{1, 1, 1, 1}};
    tactical::UnitState unit; unit.entity_id = 17; unit.type_id = 1; unit.owner = 1;
    replay.setup.units = {unit}; replay.final_tick_count = 1;
    const auto legacy = tactical::write_replay(replay).value();
    expect(legacy[8] == 2 && legacy.size() == 104 + 24 + 80, "absent tag 6 retains the exact legacy header/table size");
    replay.setup.first_free_entity_id = 200;
    const auto encoded = tactical::write_replay(replay).value();
    auto parsed = tactical::parse_replay(encoded);
    expect(parsed && parsed.value() == replay, "first-free ID round trips through the ordinary tactical replay");
    expect(tactical::TacticalSession::create(parsed.value().setup).value().next_entity_id() == 200, "sparse child IDs reserve the galactic namespace");
    replay.setup.first_free_entity_id = 17;
    expect(!tactical::write_replay(replay), "allocator cannot overlap an initial unit");
    replay.setup.first_free_entity_id = 0;
    expect(!tactical::write_replay(replay), "allocator extension cannot name zero");
    auto truncated = encoded; truncated.erase(truncated.begin() + 118);
    expect(!tactical::parse_replay(truncated), "truncated extension/table fails closed");
}

void tactical_nesting() {
    const auto setup = eawr::campaign::build_synthetic_campaign(coop_campaign()).value();
    auto record = conflict_record(setup);
    record.forces.back().role = campaign::ForceRole::reinforcement; // reserve already deployed by the entry builder
    const auto content = battle_content(record);
    std::vector<std::string> reference;
    std::optional<campaign::BattleResult> reference_result;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        auto game = GameSession::create(setup).value();
        if (workers != 1) game.set_state_hasher(std::make_shared<eawr::platform::ThreadStateHasher>());
        int applied = 0;
        auto unsupported = record;
        unsupported.seats.insert(unsupported.seats.end() - 1, campaign::BattleSeat{{3}, 3});
        expect(!game.stage_battle(unsupported, content, eawr::campaign::ScriptRequirement::none), "a seat cannot be assigned an absent tactical player");
        unsupported = record; unsupported.forces.front().role = static_cast<campaign::ForceRole>(99);
        expect(!game.stage_battle(unsupported, content, eawr::campaign::ScriptRequirement::none), "unknown persistent force roles fail before entry");
        unsupported = record; unsupported.tactical.units.back().owner = 1;
        expect(!game.stage_battle(unsupported, content, eawr::campaign::ScriptRequirement::none), "a deployed reserve must retain its persistent owner");
        game.set_result_applier([&](galactic::GalacticSession& galaxy, const campaign::BattleResult& result) {
            ++applied;
            expect(galaxy.clock().galactic_frame == 1 && result.conflict == record.id, "return hook runs before next galaxy service");
            galaxy.append_outcome_events(record.planet, record.id, result.winner, 2);
            return eawr::core::Result<void>::success();
        });
        const auto staged = game.stage_battle(record, content, eawr::campaign::ScriptRequirement::none);
        expect(static_cast<bool>(staged), "hand-built conflict stages a scripted tactical child");
        if (!staged) { std::cerr << staged.error().code << ": " << staged.error().message << '\n'; return; }
        expect(!game.stage_battle(record, content, eawr::campaign::ScriptRequirement::none), "only one child may be staged");
        auto entering = game.step(pool).value();
        expect(entering.mode == campaign::SessionMode::galaxy && game.mode() == campaign::SessionMode::battle,
            "entry galaxy tick builds the child without stepping it");
        expect(game.battle()->completed_tick() == 0 && game.conflict()->tactical.seed == campaign::child_seed(setup.seed, record.id), "child starts next tick with derived seed");
        const auto frozen = game.galaxy().state_sha256();
        const auto frozen_frame = game.galaxy().clock().galactic_frame;
        const auto defender = std::find_if(record.forces.begin(), record.forces.end(), [](const auto& force) { return force.owner == 2; })->id;
        auto damage = tactical_input(record, {{0, 1, 1}, {defender}, tactical::DamagePayload{math::Fixed::from_integer(1000).value()}});
        auto wrong = damage; wrong.conflict++;
        expect(!game.submit({{1, {1}, 1}, wrong}), "another battle's command is rejected before queueing");
        expect(!game.submit({{1, {3}, 1}, damage}), "a nonparticipating seat cannot command the child");
        auto malformed = damage; malformed.body.pop_back();
        expect(!game.submit({{1, {1}, 1}, malformed}), "malformed tactical command is rejected before queueing");
        // Two coop seats share one tactical owner. Arrival order is reversed deliberately.
        const auto coop = setup.seats.back().seat_id;
        auto stop = tactical_input(record, {{0, 1, 1}, {record.forces.front().id}, tactical::StopPayload{}});
        expect(static_cast<bool>(game.submit({{1, coop, 1}, stop})), "coop seat submits first");
        expect(static_cast<bool>(game.submit({{1, {1}, 1}, damage})), "lead seat submits second");
        expect(static_cast<bool>(game.submit({{10, {1}, 2}, stop})), "future command names the current battle");
        std::vector<std::string> hashes{entering.state_hash.get()};
        std::string final_world;
        while (game.mode() == campaign::SessionMode::battle && game.completed_tick() < 20) {
            game.scramble_storage_for_testing();
            const auto tick = game.step(pool).value(); hashes.push_back(tick.state_hash.get());
            final_world = tick.battle_state_hash.get();
            expect(tick.mode == campaign::SessionMode::battle && !tick.galaxy_work.serviced, "one layer runs on every battle tick");
            expect(game.galaxy().clock().galactic_frame == frozen_frame, "battle freezes every galactic faction");
            if (!tick.result) expect(game.galaxy().state_sha256() == frozen, "galaxy hash remains frozen before return");
            else {
                expect(tick.result->winner == 1 && tick.result->reserved_health.empty(), "result carries winner without health");
                expect(std::any_of(tick.galaxy->events().begin(), tick.galaxy->events().end(), [](const auto& event) {
                    return event.kind == galactic::GalacticEventKind::auto_resolve_completed;
                }), "battle-ending return keeps the applier events in the published snapshot feed");
                expect(tick.result->forces.back().disposition == campaign::ForceDisposition::destroyed, "persistent casualty is returned");
                expect(tick.result->forces.back().final_blow_player == 1, "deployed reserve retains its final-blow attribution at return");
                if (!reference_result) reference_result = tick.result;
                else expect(tick.result == reference_result, "result records agree on every worker count");
            }
        }
        expect(game.mode() == campaign::SessionMode::galaxy && applied == 1, "outcome plus end delay returns exactly once");
        expect(game.galaxy().next_entity_id() == *record.tactical.first_free_entity_id, "return advances shared allocator without reuse");
        expect(game.galaxy().completed_tick() == game.completed_tick(), "reconciliation seals the global session frontier without galaxy service");
        expect(!game.submit({{game.completed_tick(), {2}, 1}, damage}), "late tactical input is refused after return");
        const auto child = game.battle_record().value();
        expect(child.commands.size() == 2 && child.commands[0].key.sequence < child.commands[1].key.sequence, "coop ordering derives unique owner sequences");
        const auto bytes = tactical::write_replay(child).value();
        auto alone = tactical::TacticalSession::from_replay(tactical::parse_replay(bytes).value(), content).value();
        while (alone.completed_tick() < child.final_tick_count) expect(static_cast<bool>(alone.step(pool)), "exported child replays standalone");
        expect(alone.outcome() && alone.outcome()->winner == 1, "standalone child reproduces its outcome");
        expect(alone.state_sha256() == final_world, "standalone child reproduces the final tactical state exactly");
        expect(!game.stage_battle(record, content, eawr::campaign::ScriptRequirement::none), "completed conflict IDs cannot be reused");
        auto second = record;
        second.id = game.galaxy().next_entity_id();
        second.tactical.first_free_entity_id = second.id + 20;
        expect(!game.stage_battle(second, content, eawr::campaign::ScriptRequirement::none), "a fresh conflict ID cannot restore a destroyed persistent force");
        const auto current = game.galaxy().snapshot();
        for (auto& force : second.forces) {
            const auto fleet = std::find_if(current->fleets().begin(), current->fleets().end(),
                [&](const auto& row) { return row.id == force.parent && row.owner == force.owner; });
            expect(fleet != current->fleets().end() && !fleet->members.empty(), "later battle has surviving parent members");
            if (fleet == current->fleets().end() || fleet->members.empty()) return;
            auto& unit = *std::find_if(second.tactical.units.begin(), second.tactical.units.end(),
                [&](const auto& row) { return row.entity_id == force.id; });
            force.id = unit.entity_id = fleet->members.front().id;
            force.type = unit.type_id = fleet->members.front().type;
        }
        std::sort(second.forces.begin(), second.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        std::sort(second.tactical.units.begin(), second.tactical.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
        expect(static_cast<bool>(game.stage_battle(second, battle_content(second), eawr::campaign::ScriptRequirement::none)), "a fresh conflict can enter with surviving persistent members");
        const auto resumed = game.step(pool).value(); hashes.push_back(resumed.state_hash.get());
        expect(resumed.galaxy_work.serviced && game.galaxy().clock().galactic_frame == frozen_frame + 1, "galaxy resumes on next session tick");
        while (game.completed_tick() <= 10) {
            const auto tick = game.step(pool).value();
            hashes.push_back(tick.state_hash.get());
            if (tick.completed_tick == 11) expect(!tick.diagnostics.empty(), "prequeued stale input cannot reach a later battle");
        }
        const auto whole = game.recording();
        expect(whole.conflicts.size() == 2 && game.conflict()->id == second.id, "stale input was tested against an active later child");
        auto restored = GameSession::from_recording(whole, [](const campaign::ConflictRecord& conflict) {
            return eawr::core::Result<tactical::TacticalContent>::success(battle_content(conflict));
        }, {}, eawr::campaign::ScriptRequirement::none).value();
        std::vector<std::string> replay_hashes;
        while (restored.completed_tick() < whole.commands.final_tick_count) replay_hashes.push_back(restored.step(pool).value().state_hash.get());
        expect(replay_hashes == hashes, "whole-session recording replays entry, battle, return and stale input");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, std::to_string(workers) + " workers: enter, fight and return hashes agree");
    }
}

// WST-41: a lock a galactic plot set is in the setup of the next battle the session stages.
void story_locks_reach_the_battle() {
    namespace st = galactic::story;
    const eawr::sim::InlineExecutor executor;
    const auto setup = eawr::campaign::build_synthetic_campaign(coop_campaign()).value();
    auto game = GameSession::create(setup).value();
    st::EventDef lock;
    lock.name = "UNLOCK"; lock.type = "STORY_ELAPSED"; lock.params[0] = {"0"};
    lock.reward_type = "NEW_POWER_FOR_ALL"; lock.reward_params[0] = {"Ace"}; lock.reward_params[1] = {"Heal"};
    st::SubPlotDef plot; plot.name = "P.xml"; plot.owner = 1; plot.active = true; plot.events = {lock};
    expect(bool(game.install_story({}, {{1, "p.xml"}}, {plot})), "the lock plot installs");
    for (int i = 0; i < 3; ++i) expect(bool(game.step(executor)), "the galaxy steps");
    auto conflict = conflict_record(setup);
    conflict.tactical.campaign.emplace();
    for (const tactical::PlayerId player : {1U, 2U}) {
        tactical::EconomyPlayer account; account.player = player; account.population_cap = 10;
        account.credit_cap = math::Fixed::from_integer(1000).value(); account.ai = player == 2;
        conflict.tactical.campaign->players.push_back(account);
    }
    auto content = battle_content(conflict);
    content.economy.campaign = true; content.economy.players = conflict.tactical.campaign->players;
    const auto staged = game.stage_battle(conflict, content, eawr::campaign::ScriptRequirement::none);
    expect(bool(staged), "the battle stages");
    if (!staged) { std::cerr << staged.error().code << ": " << staged.error().message << '\n'; return; }
    expect(bool(game.step(executor)) && game.battle(), "the battle is entered");
    const auto recorded = game.battle_record();
    expect(recorded && recorded->setup.campaign && recorded->setup.campaign->ability_locks.size() == 1
            && recorded->setup.campaign->ability_locks.front().player == 1
            && recorded->setup.campaign->ability_locks.front().ability == "HEAL"
            && !recorded->setup.campaign->ability_locks.front().locked,
        "WST-41: the staged battle gets the plot's unlock");
}

class IdleEngine final : public eawr::script::authoritative::ScriptEngine {
public:
    eawr::core::Result<eawr::script::authoritative::ServiceOptions> before_service(const tactical::TacticalSession&,
        const tactical::TacticalTick&, eawr::script::authoritative::ScriptScheduler&) override {
        return eawr::core::Result<eawr::script::authoritative::ServiceOptions>::success({});
    }
};

// Runs the battle's story plot in the child, as the stock script factory does; `script` is the plot's Lua (B.lua). Beside
// Story_Event it may call Block_Retreat(player, flag), Destroy_First() (the unit with the lowest identity), Remove_All_Text(),
// Despawn_Unit(index) and Give_Unit(index, player); the last two order the battle's unit at `index` in its first owner's name, as
// the host's own bindings do (script_issuer).
void attach_story_battles(GameSession& game, const tactical::TacticalContent& content, const std::string& script = {}) {
    namespace auth = eawr::script::authoritative;
    auto hooks = std::make_shared<std::optional<GameSession::StoryBattleHooks>>();
    GameSession::ConflictLayerServices services;
    services.content = [content](const campaign::ConflictRecord&) {
        return eawr::core::Result<tactical::TacticalContent>::success(content);
    };
    services.scripts = [hooks, script, ask = game.story_battle_hook_provider()](const campaign::ConflictRecord& record) {
        using Result = eawr::core::Result<auth::ScriptScheduler>;
        auto asked = ask(record);
        if (!asked) return Result::failure(asked.error());
        *hooks = std::move(asked).value();
        auth::SessionConfig config;
        if (script.empty()) return auth::ScriptScheduler::create(config, {});
        auth::ModuleManifest modules;
        if (auto added = modules.add("Data/Scripts/Story/B.lua", script); !added) return Result::failure(added.error());
        auto scheduler = auth::ScriptScheduler::create(config, std::move(modules));
        if (!scheduler) return scheduler;
        auto bound = scheduler.value().register_binding("Story_Event", [](auth::BindingContext& context, const auth::ValueList& arguments) {
            context.issue_command(std::string(eawr::script::foc::verb_story_event), arguments);
            return eawr::core::Result<auth::ValueList>::success({});
        });
        if (!bound) return Result::failure(bound.error());
        const auto number = [](std::int64_t value) { return auth::Value::number(eawr::script::numeric::LuaNumber(value)); };
        bound = scheduler.value().register_binding("Block_Retreat", [number](auth::BindingContext& context, const auth::ValueList& arguments) {
            context.issue_command(std::string(eawr::script::foc::verb_story_world),
                {number(1), number(static_cast<std::int64_t>(tactical::StoryCommand::retreat)), arguments.at(0), arguments.at(1)});
            return eawr::core::Result<auth::ValueList>::success({});
        });
        if (!bound) return Result::failure(bound.error());
        bound = scheduler.value().register_binding("Destroy_First", [](auth::BindingContext& context, const auth::ValueList&) {
            context.issue_command("test.destroy_first", {});
            return eawr::core::Result<auth::ValueList>::success({});
        });
        if (!bound) return Result::failure(bound.error());
        for (const std::string verb : {"Despawn_Unit", "Give_Unit"}) {
            bound = scheduler.value().register_binding(verb, [verb](auth::BindingContext& context, const auth::ValueList& arguments) {
                context.issue_command("test." + verb, arguments);
                return eawr::core::Result<auth::ValueList>::success({});
            });
            if (!bound) return Result::failure(bound.error());
        }
        bound = scheduler.value().register_binding("Remove_All_Text", [](auth::BindingContext& context, const auth::ValueList&) {
            context.issue_command(std::string(eawr::script::foc::verb_presentation_call), {auth::Value::text("Remove_All_Text")});
            return eawr::core::Result<auth::ValueList>::success({});
        });
        if (!bound) return Result::failure(bound.error());
        return scheduler;
    };
    const auto ship = content.durability.profiles.front().type_id;
    services.configure = [hooks, ship](auth::ScriptedTacticalSession& child) {
        if (!*hooks) return eawr::core::Result<void>::success();
        (*hooks)->types(std::make_shared<const std::vector<std::pair<std::string, tactical::TypeId>>>(
            std::vector<std::pair<std::string, tactical::TypeId>>{{"SHIP", ship}}));
        if (auto added = child.register_presentation_verb(eawr::script::foc::verb_presentation_call); !added) return added;
        const auto first = child.world().initial_setup().units.front().entity_id;
        if (auto added = child.register_verb("test.destroy_first", [first](const auth::ScriptCommand&) {
                return eawr::core::Result<auth::TacticalOrder>::success(
                    {1, {first}, tactical::DamagePayload{math::Fixed::from_integer(1000).value()}});
            }); !added) return added;
        const auto whole = [](const auth::ScriptCommand& command, std::size_t at) {
            return static_cast<std::size_t>(eawr::script::numeric::to_exact_integer(
                std::get<eawr::script::numeric::LuaNumber>(command.arguments.at(at).data)).value());
        };
        const auto units = child.world().initial_setup().units;
        if (auto added = child.register_verb("test.Despawn_Unit", [units, whole](const auth::ScriptCommand& command) {
                const auto& unit = units.at(whole(command, 0));
                return eawr::core::Result<auth::TacticalOrder>::success({unit.owner, {unit.entity_id}, tactical::ScriptDespawnPayload{}});
            }); !added) return added;
        if (auto added = child.register_verb("test.Give_Unit", [units, whole](const auth::ScriptCommand& command) {
                const auto& unit = units.at(whole(command, 0));
                return eawr::core::Result<auth::TacticalOrder>::success({unit.owner, {unit.entity_id},
                    tactical::ScriptChangeOwnerPayload{static_cast<tactical::PlayerId>(whole(command, 1))}});
            }); !added) return added;
        auto engine = (*hooks)->wrap(child, std::make_shared<IdleEngine>());
        if (!engine) return eawr::core::Result<void>::failure(engine.error());
        return child.set_engine(std::move(engine).value());
    };
    services.script_requirement = eawr::campaign::ScriptRequirement::none;
    expect(bool(game.install_conflict_layer(campaign::BattleLayer::space, std::move(services))), "the story battle layer installs");
}

// WST-35: a space battle loads the plot a STORY_SPACE_TACTICAL event names, keeps it over a save inside the battle, and
// drops it when the battle ends or does not stage.
void space_battle_loads_its_plot() {
    namespace st = galactic::story;
    const eawr::sim::InlineExecutor executor;
    const auto setup = eawr::campaign::build_synthetic_campaign(coop_campaign()).value();
    const auto record = conflict_record(setup);
    const auto content = battle_content(record);
    st::EventDef space;
    space.name = "SPACE"; space.type = "STORY_SPACE_TACTICAL"; space.params[0] = {"Generic_Space.xml"}; space.perpetual = true;
    st::SubPlotDef galaxy_plot; galaxy_plot.name = "G.xml"; galaxy_plot.owner = 1; galaxy_plot.active = true;
    galaxy_plot.events = {space};
    st::EventDef inside; inside.name = "INSIDE"; inside.type = "STORY_AI_NOTIFICATION";
    st::EventDef clicked; clicked.name = "CLICKED"; clicked.type = "STORY_CLICK_GUI"; clicked.params[0] = {"b_camera_t"};
    st::SubPlotDef battle_plot; battle_plot.name = "B.xml"; battle_plot.active = true; battle_plot.events = {inside, clicked};
    const auto install = [&](GameSession& game) {
        expect(bool(game.install_story({}, {{1, "g.xml"}}, {galaxy_plot})), "the galaxy plot installs");
        game.set_story_missions({{"GENERIC_SPACE.XML", {battle_plot}}});
    };
    const auto asked = [](const GameSession& game) { return game.story_engine()->state().battle_plots.size(); };
    auto game = GameSession::create(setup).value();
    install(game);
    attach_story_battles(game, content);
    auto unsupported = record;
    unsupported.seats.insert(unsupported.seats.end() - 1, campaign::BattleSeat{{3}, 3});
    expect(!game.stage_battle(unsupported, content, eawr::campaign::ScriptRequirement::none) && asked(game) == 0,
        "a battle that does not stage leaves no plot behind");
    expect(bool(game.stage_battle(record, content, eawr::campaign::ScriptRequirement::none)), "the battle stages");
    expect(bool(game.step(executor)) && game.battle(), "the battle is entered");
    if (!game.battle()) return;
    expect(asked(game) == 1 && game.conflict()->tactical.story.has_value(), "the starting battle asks for the plot");
    // WST-37: the command bar's click reaches the running battle's plot.
    const auto* plots = game.battle_story_engine();
    expect(plots != nullptr, "the named plot loads into the battle");
    expect(plots && plots->click_listeners() == std::vector<std::string>{"B_CAMERA_T"}, "the battle plot lists its click");
    const auto clicked_fired = [&] {
        for (const auto& sub : plots->state().subplots)
            for (const auto& event : sub.events)
                if (event.name == "CLICKED") return event.triggered;
        return false;
    };
    expect(plots && !clicked_fired(), "the click event waits for its click");
    expect(bool(game.submit({{game.completed_tick(), {1}, 1}, galactic::GuiClick{"b_camera_t"}})), "the click is submitted");
    for (int i = 0; i < 2; ++i) expect(bool(game.step(executor)), "the battle steps on the click");
    expect(plots && clicked_fired(), "WST-37: the battle plot's click event fires");
    const auto saved = game.save_checkpoint_state();
    expect(bool(saved), "a save inside the battle");
    if (saved) {
        auto loaded = GameSession::create(setup).value();
        install(loaded);
        attach_story_battles(loaded, content);
        const auto restored = loaded.load_checkpoint_state(saved.value());
        expect(bool(restored), "the save loads");
        if (!restored) std::cerr << restored.error().code << ": " << restored.error().message << '\n';
        expect(restored && asked(loaded) == 1 && loaded.battle() && loaded.conflict()->tactical.story.has_value(),
            "the loaded game is in the battle and holds its plot");
        expect(restored && loaded.state_sha256() == game.state_sha256(), "the loaded game has the saved state");
    }
    const auto defender = std::find_if(record.forces.begin(), record.forces.end(), [](const auto& force) { return force.owner == 2; })->id;
    expect(bool(game.submit({{game.completed_tick(), {1}, 2},
               tactical_input(record, {{0, 1, 1}, {defender}, tactical::DamagePayload{math::Fixed::from_integer(1000).value()}})})),
        "the defender is destroyed");
    while (game.mode() == campaign::SessionMode::battle && game.completed_tick() < 20) expect(bool(game.step(executor)), "the battle steps");
    expect(game.mode() == campaign::SessionMode::galaxy && asked(game) == 0, "the battle's end drops the plot");
}

// WST-37: only a battle player's click reaches the battle plot, and a click the plot has not heard yet survives a save.
void story_battle_clicks_follow_their_player() {
    namespace st = galactic::story;
    const eawr::sim::InlineExecutor executor;
    auto campaign = coop_campaign();
    campaign.galaxy.coop_seat = false;
    campaign.galaxy.human_sides = 3; // the third seat is human and outside the battle
    const auto setup = eawr::campaign::build_synthetic_campaign(campaign).value();
    const auto record = conflict_record(setup);
    const auto content = battle_content(record);
    st::EventDef space;
    space.name = "SPACE"; space.type = "STORY_SPACE_TACTICAL"; space.params[0] = {"Generic_Space.xml"}; space.perpetual = true;
    st::EventDef outside; outside.name = "OUTSIDE"; outside.type = "STORY_CLICK_GUI"; outside.params[0] = {"b_camera_t"};
    st::SubPlotDef galaxy_plot; galaxy_plot.name = "G.xml"; galaxy_plot.owner = 1; galaxy_plot.active = true;
    galaxy_plot.events = {space};
    st::SubPlotDef other_plot; other_plot.name = "O.xml"; other_plot.owner = 3; other_plot.active = true;
    other_plot.events = {outside};
    st::EventDef clicked = outside; clicked.name = "CLICKED"; clicked.reward_type = "DISABLE_RETREAT"; clicked.reward_params[0] = {"Rebel"};
    clicked.reward_params[1] = {"1"};
    st::SubPlotDef battle_plot; battle_plot.name = "B.xml"; battle_plot.active = true; battle_plot.events = {clicked};
    st::Config config; config.factions = {{"REBEL", 1}};
    const auto install = [&](GameSession& game) {
        expect(bool(game.install_story(config, {{1, "g.xml"}, {3, "o.xml"}}, {galaxy_plot, other_plot})), "the plots install");
        game.set_story_missions({{"GENERIC_SPACE.XML", {battle_plot}}});
    };
    const auto triggered = [](const st::Engine* engine, std::string_view name) {
        if (engine)
            for (const auto& sub : engine->state().subplots)
                for (const auto& event : sub.events)
                    if (event.name == name) return event.triggered;
        return false;
    };
    auto game = GameSession::create(setup).value();
    install(game);
    attach_story_battles(game, content);
    expect(bool(game.stage_battle(record, content, eawr::campaign::ScriptRequirement::none)), "the versus battle stages");
    for (int i = 0; i < 3; ++i) expect(bool(game.step(executor)), "the battle starts");
    if (!game.battle() || !game.battle_story_engine()) { expect(false, "the battle holds its plot"); return; }
    std::uint64_t sequence{};
    const auto order = [&](GameSession& to, std::uint32_t seat, galactic::CommandPayload payload) {
        expect(bool(to.submit({{to.completed_tick(), {seat}, ++sequence}, std::move(payload)})), "the order is submitted");
        expect(bool(to.step(executor)), "the session steps");
    };
    order(game, 3, galactic::GuiClick{"b_camera_t"});
    order(game, 2, galactic::GuiClick{"b_camera_t"});
    expect(game.step(executor) && !triggered(game.battle_story_engine(), "CLICKED") && game.mode() == campaign::SessionMode::battle,
        "neither an uninvolved seat nor the other side clicks the plot owner's button");
    expect(triggered(game.story_engine(), "OUTSIDE"), "the uninvolved seat's click still reaches its galaxy plot");

    // A pause and a click on the battle's first tick, then a save of the paused battle: the click still has its reward.
    auto early = GameSession::create(setup).value();
    install(early);
    attach_story_battles(early, content);
    expect(bool(early.stage_battle(record, content, eawr::campaign::ScriptRequirement::none)) && early.step(executor)
            && early.battle(),
        "the battle is entered at its first tick");
    if (!early.battle()) return;
    expect(bool(early.submit({{early.completed_tick(), {1}, ++sequence}, galactic::PauseGalaxy{}}))
            && early.submit({{early.completed_tick(), {1}, ++sequence}, galactic::GuiClick{"b_camera_t"}}) && early.step(executor),
        "the pause and the click run on the first tick");
    expect(early.child_paused(), "the battle is paused");
    const auto saved = early.save_checkpoint_state();
    expect(bool(saved), "a save with the click pending");
    if (!saved) return;
    auto loaded = GameSession::create(setup).value();
    install(loaded);
    attach_story_battles(loaded, content);
    const auto restored = loaded.load_checkpoint_state(saved.value());
    expect(bool(restored), "the paused battle reloads");
    if (!restored) { std::cerr << restored.error().code << ": " << restored.error().message << '\n'; return; }
    for (auto* side : {&early, &loaded}) {
        order(*side, 1, galactic::ResumeGalaxy{});
        for (int i = 0; i < 4; ++i) expect(bool(side->step(executor)), "the battle resumes");
        expect(side->battle() && side->battle()->story_world().retreat_blocked == std::vector<tactical::PlayerId>{1},
            side == &early ? "the paused click's reward runs" : "the reloaded paused click's reward runs");
    }
}

// #11260, WST-13/20/55: what a Story_Event, a finished speech line or Escape sets off in a story battle survives a save taken
// before the plot's next service: the reloaded battle gets the same rewards and script calls as the one that went on.
void story_battle_notices_survive_a_save() {
    namespace st = galactic::story;
    const eawr::sim::InlineExecutor executor;
    auto campaign = coop_campaign();
    campaign.galaxy.coop_seat = false;
    const auto setup = eawr::campaign::build_synthetic_campaign(campaign).value();
    const auto record = conflict_record(setup);
    const auto content = battle_content(record);
    const auto event = [](std::string name, std::string type, std::size_t slot, std::string token) {
        st::EventDef row; row.name = std::move(name); row.type = std::move(type); row.params[slot] = {std::move(token)};
        return row;
    };
    const auto blocks_retreat = [](st::EventDef row, std::string faction) {
        row.reward_type = "DISABLE_RETREAT"; row.reward_params[0] = {std::move(faction)}; row.reward_params[1] = {"1"};
        return row;
    };
    st::EventDef space = event("SPACE", "STORY_SPACE_TACTICAL", 0, "Generic_Space.xml"); space.perpetual = true;
    st::SubPlotDef galaxy_plot; galaxy_plot.name = "G.xml"; galaxy_plot.owner = 1; galaxy_plot.active = true;
    galaxy_plot.events = {space};
    st::EventDef line = event("LINE", "STORY_ELAPSED", 0, "0"); line.reward_type = "SPEECH"; line.reward_params[0] = {"Line_One"};
    st::SubPlotDef battle_plot; battle_plot.name = "B.xml"; battle_plot.active = true; battle_plot.script = "B";
    battle_plot.events = {line, blocks_retreat(event("GO", "STORY_AI_NOTIFICATION", 1, "GO"), "Rebel"),
        blocks_retreat(event("SPOKEN", "STORY_SPEECH_DONE", 0, "Line_One"), "Empire"),
        event("HEARD_GO", "STORY_AI_NOTIFICATION", 1, "CALLED_GO"), event("HEARD_SPOKEN", "STORY_AI_NOTIFICATION", 1, "CALLED_SPOKEN"),
        event("HEARD_ESCAPE", "STORY_AI_NOTIFICATION", 1, "CALLED_ESCAPE")};
    // The script answers each trigger call with a Story_Event of its own, so the plot shows which calls it got.
    const std::string script = R"LUA(
function Base_Definitions()
    ServiceRate = 0
end
function main()
    coroutine.yield(true)
    coroutine.yield(true)
    Story_Event("GO")
    while true do coroutine.yield(true) end
end
function Story_Event_Trigger(name)
    Story_Event("CALLED_" .. name)
end
function Story_Handle_Esc()
    Story_Event("CALLED_ESCAPE")
end
)LUA";
    st::Config config; config.factions = {{"REBEL", 1}, {"EMPIRE", 2}}; config.speech = {{"LINE_ONE", "Line_One"}};
    const auto fresh = [&] {
        auto game = GameSession::create(setup).value();
        expect(bool(game.install_story(config, {{1, "g.xml"}}, {galaxy_plot})), "the galaxy plot installs");
        game.set_story_missions({{"GENERIC_SPACE.XML", {battle_plot}}});
        attach_story_battles(game, content, script);
        return game;
    };
    const auto triggered = [](const GameSession& game, std::string_view name) {
        const auto* engine = game.battle_story_engine();
        return engine && engine->triggered("B.xml", name);
    };
    const auto blocked = [](const GameSession& game, tactical::PlayerId player) {
        if (!game.battle()) return false;
        const auto& rows = game.battle()->story_world().retreat_blocked;
        return std::find(rows.begin(), rows.end(), player) != rows.end();
    };
    const auto reload = [&](GameSession& game) -> std::optional<GameSession> {
        const auto saved = game.save_checkpoint_state();
        expect(bool(saved), "the story battle saves");
        if (!saved) return std::nullopt;
        auto loaded = fresh();
        const auto restored = loaded.load_checkpoint_state(saved.value());
        expect(bool(restored), "the story battle reloads");
        if (!restored) { std::cerr << restored.error().code << ": " << restored.error().message << '\n'; return std::nullopt; }
        return loaded;
    };
    const auto advance = [&](GameSession& game) {
        for (int i = 0; i < 6; ++i) expect(bool(game.step(executor)), "the story battle steps");
    };
    std::uint64_t sequence{};

    auto game = fresh();
    expect(bool(game.stage_battle(record, content, eawr::campaign::ScriptRequirement::none)), "the scripted story battle stages");
    for (int i = 0; i < 12 && !triggered(game, "GO"); ++i) expect(bool(game.step(executor)), "the story battle starts");
    expect(triggered(game, "GO"), "the script's Story_Event reaches the plot");
    if (!triggered(game, "GO")) return;
    expect(!blocked(game, 1) && !triggered(game, "HEARD_GO"), "the save falls between the notice and what it sets off");
    auto loaded = reload(game);
    if (!loaded) return;
    advance(game); advance(*loaded);
    expect(blocked(game, 1) && triggered(game, "HEARD_GO"), "a Story_Event's reward and trigger call run");
    expect(blocked(*loaded, 1), "the reloaded Story_Event's reward runs");
    expect(triggered(*loaded, "HEARD_GO"), "the reloaded Story_Event's trigger call runs");
    expect(game.battle() && loaded->battle() && game.battle()->state_sha256() == loaded->battle()->state_sha256(),
        "the reloaded battle goes on as the one that was not saved");

    // A speech line reported finished on the tick the player pauses.
    const auto* speech = game.battle_story_speech();
    expect(speech && speech->lines.size() == 1, "the plot's speech line waits for its report");
    if (!speech || speech->lines.empty()) return;
    const auto line_id = speech->lines.front().line;
    expect(game.submit({{game.completed_tick(), {1}, ++sequence}, galactic::PauseGalaxy{}})
            && game.submit({{game.completed_tick(), {1}, ++sequence}, galactic::StoryBattleSpeechDone{record.id, line_id}})
            && game.step(executor) && game.child_paused(),
        "the pause and the speech report run in one step");
    expect(triggered(game, "SPOKEN"), "the finished line reaches the plot");
    auto spoken = reload(game);
    if (!spoken) return;
    for (auto* side : {&game, &*spoken}) {
        expect(bool(side->submit({{side->completed_tick(), {1}, sequence + 1}, galactic::ResumeGalaxy{}})), "the battle resumes");
        advance(*side);
        expect(blocked(*side, 2) && triggered(*side, "HEARD_SPOKEN"),
            side == &game ? "the finished line's reward and trigger call run" : "the reloaded finished line's reward and trigger call run");
    }

    // Escape on the battle's first tick, which has no plot service.
    auto early = fresh();
    expect(early.stage_battle(record, content, eawr::campaign::ScriptRequirement::none) && early.step(executor) && early.battle(),
        "the battle is entered at its first tick");
    if (!early.battle()) return;
    expect(early.submit({{early.completed_tick(), {1}, 1}, galactic::StoryEscape{record.id}}) && early.step(executor),
        "Escape runs on the first tick");
    expect(!triggered(early, "HEARD_ESCAPE"), "the script has not heard Escape yet");
    auto escaped = reload(early);
    if (!escaped) return;
    advance(early); advance(*escaped);
    expect(triggered(early, "HEARD_ESCAPE"), "WST-122: the script hears Escape");
    expect(triggered(*escaped, "HEARD_ESCAPE"), "WST-122: the reloaded script hears Escape");
}

// #11260, WST-55: a Story_Event's rewards stand at its place in the script's command order, on the battle and on the screen,
// and every tick of the battle saves, loads and goes on as the battle that was not saved.
void story_event_rewards_keep_the_scripts_order() {
    namespace st = galactic::story;
    const eawr::sim::InlineExecutor executor;
    auto campaign = coop_campaign();
    campaign.galaxy.coop_seat = false;
    const auto setup = eawr::campaign::build_synthetic_campaign(campaign).value();
    const auto record = conflict_record(setup);
    const auto content = battle_content(record);
    st::EventDef space; space.name = "SPACE"; space.type = "STORY_SPACE_TACTICAL"; space.params[0] = {"Generic_Space.xml"};
    space.perpetual = true;
    st::SubPlotDef galaxy_plot; galaxy_plot.name = "G.xml"; galaxy_plot.owner = 1; galaxy_plot.active = true;
    galaxy_plot.events = {space};
    st::Config config; config.factions = {{"REBEL", 1}, {"EMPIRE", 2}};
    const auto rewards = [](st::EventDef row, std::string type, std::initializer_list<const char*> words) {
        row.name = st::upper(row.name + "_" + type + "_" + *words.begin()); // the engine finds events by upper-case name
        row.reward_type = std::move(type);
        std::size_t slot{};
        for (const auto* word : words) row.reward_params[slot++] = {word};
        return row;
    };
    st::EventDef go; go.name = "GO"; go.type = "STORY_AI_NOTIFICATION"; go.params[1] = {"GO"};
    st::EventDef start; start.name = "START"; start.type = "STORY_ELAPSED"; start.params[0] = {"0"};

    // Plays 14 ticks of a battle, or fewer when it ends, with these events and this script body.
    struct Played {
        GameSession game;
        std::vector<std::string> shown; // the words it presented
        std::optional<tactical::BattleOutcome> outcome;
    };
    const auto play_record = [&](const campaign::ConflictRecord& entered, const std::string& label, std::vector<st::EventDef> events,
        const std::string& body) {
        st::SubPlotDef battle_plot; battle_plot.name = "B.xml"; battle_plot.active = true; battle_plot.script = "B";
        battle_plot.events = std::move(events);
        const std::string script = "function Base_Definitions() ServiceRate = 0 end\nfunction main()\n" + body
            + "\nwhile true do coroutine.yield(true) end\nend\nfunction Story_Event_Trigger(name) end\n";
        const auto fresh = [&] {
            auto made = GameSession::create(setup).value();
            expect(bool(made.install_story(config, {{1, "g.xml"}}, {galaxy_plot})), label + ": the galaxy plot installs");
            made.set_story_missions({{"GENERIC_SPACE.XML", {battle_plot}}});
            attach_story_battles(made, content, script);
            return made;
        };
        Played out{fresh(), {}, {}};
        auto& [game, shown, outcome] = out;
        const auto staged = game.stage_battle(entered, content, eawr::campaign::ScriptRequirement::none);
        expect(bool(staged), label + ": the battle stages");
        if (!staged) { std::cerr << staged.error().code << ": " << staged.error().message << '\n'; return out; }
        std::vector<GameSession> reloaded;
        const auto step = [&](GameSession& side) {
            auto tick = side.step(executor);
            expect(bool(tick), label + ": the battle steps");
            if (!tick) std::cerr << tick.error().code << ": " << tick.error().message << '\n';
            return tick;
        };
        for (int i = 0; i < 14; ++i) {
            const auto tick = step(game);
            if (!tick) return out;
            for (const auto& command : tick.value().battle_presentation)
                if (!command.arguments.empty())
                    if (const auto* word = std::get_if<std::string>(&command.arguments[0].data)) shown.push_back(*word);
            for (auto& side : reloaded) if (!step(side)) return out;
            if (!game.battle()) break;
            if (!outcome) outcome = game.battle()->outcome();
            const auto saved = game.save_checkpoint_state();
            expect(bool(saved), label + ": the tick saves");
            if (!saved) continue;
            auto loaded = fresh();
            const auto restored = loaded.load_checkpoint_state(saved.value());
            expect(bool(restored), label + ": the save of step " + std::to_string(i) + " loads");
            if (restored) reloaded.push_back(std::move(loaded));
            else std::cerr << restored.error().code << ": " << restored.error().message << '\n';
        }
        expect(game.battle() || outcome, label + ": the battle runs until it is decided");
        for (const auto& side : reloaded)
            expect(side.state_sha256() == game.state_sha256(), label + ": a reloaded battle goes on as the one that was not saved");
        return out;
    };
    const auto play = [&](const std::string& label, std::vector<st::EventDef> events, const std::string& body) {
        return play_record(record, label, std::move(events), body);
    };
    const std::string wait = "coroutine.yield(true) coroutine.yield(true)\n";
    using Players = std::vector<tactical::PlayerId>;

    const auto text = play("text", {rewards(go, "SCREEN_TEXT", {"TEXT_NEW"}), rewards(go, "ADD_OBJECTIVE", {"TEXT_GOAL"})},
        wait + "Remove_All_Text() Remove_All_Text() Story_Event(\"GO\") Remove_All_Text()");
    expect(text.shown == std::vector<std::string>{"Remove_All_Text", "Remove_All_Text", "SCREEN_TEXT", "ADD_OBJECTIVE", "Remove_All_Text"},
        "OPC-17: a Story_Event's text stands between the script's text calls around it");

    const auto world = play("world", {rewards(go, "DISABLE_RETREAT", {"Rebel", "0"}), rewards(go, "DISABLE_REINFORCEMENTS", {"1"}),
            rewards(go, "DISABLE_RETREAT", {"Empire", "1"})},
        wait + "Block_Retreat(1, 1) Block_Retreat(1, 1) Story_Event(\"GO\") Block_Retreat(2, 0)");
    if (world.game.battle()) {
        expect(world.game.battle()->story_world().retreat_blocked.empty(),
            "a Story_Event's rewards run after the script's earlier commands and before its later ones");
        expect(world.game.battle()->story_world().reinforcement_blocked == Players{1, 2}, "each of the event's rewards runs");
    }

    // A reward of the story service itself in the ticks of the script's first commands.
    const auto service = play("service", {rewards(start, "DISABLE_REINFORCEMENTS", {"1"})},
        "Block_Retreat(1, 1) coroutine.yield(true) Block_Retreat(2, 1)");
    if (service.game.battle())
        expect(service.game.battle()->story_world().retreat_blocked == Players{1, 2}
                && service.game.battle()->story_world().reinforcement_blocked == Players{1, 2},
            "the service's reward and the script's first commands all run");

    // WST-40: CHANGE_OWNER takes the units that are left after what the script did before its Story_Event.
    const auto owner = play("owner", {rewards(start, "ENABLE_VICTORY", {"0"}), rewards(go, "CHANGE_OWNER", {"Ship", "Rebel", "1"})},
        wait + "Destroy_First() Story_Event(\"GO\")");
    if (owner.game.battle()) {
        const auto units = owner.game.battle()->units();
        expect(record.tactical.units.size() == 2 && record.tactical.units[0].owner == 1 && units.size() == 1 && units[0].owner == 1
                && units[0].entity_id == record.tactical.units[1].entity_id,
            "CHANGE_OWNER passes over the ship the script destroyed and takes the other one");
    }
    const auto later = play("owner before", {rewards(start, "ENABLE_VICTORY", {"0"}), rewards(go, "CHANGE_OWNER", {"Ship", "Rebel", "1"})},
        wait + "Story_Event(\"GO\") Destroy_First()");
    if (later.game.battle()) {
        const auto units = later.game.battle()->units();
        expect(units.size() == 1 && units[0].owner == 2,
            "WST-55: CHANGE_OWNER takes its ship before the script destroys it, so the other one keeps its owner");
    }

    // The Rebels lose their ship while victory waits. One Story_Event then gives them the other ship and, after that, ends the wait.
    const auto won = play("owner and victory", {rewards(start, "ENABLE_VICTORY", {"0"}), rewards(go, "CHANGE_OWNER", {"Ship", "Rebel", "1"}),
            rewards(go, "ENABLE_VICTORY", {"1"})}, wait + "Destroy_First()\n" + wait + "Story_Event(\"GO\")");
    expect(won.outcome && won.outcome->winner == 1, "a CHANGE_OWNER counts for the ENABLE_VICTORY after it in the same Story_Event");

    // The local player is 1. The script's orders on player 2's ships go out in player 2's name; the reward still comes after them.
    using Owners = std::vector<std::pair<eawr::sim::EntityId, tactical::PlayerId>>;
    const auto owners = [](const Played& played) {
        Owners rows;
        if (played.game.battle()) for (const auto& unit : played.game.battle()->units()) rows.emplace_back(unit.entity_id, unit.owner);
        return rows;
    };
    const auto& ships = record.tactical.units;
    const auto given = play("enemy ship given", {rewards(start, "ENABLE_VICTORY", {"0"}), rewards(go, "CHANGE_OWNER", {"Ship", "Empire", "0"})},
        wait + "Give_Unit(1, 1) Story_Event(\"GO\")");
    expect(owners(given) == Owners{{ships[0].entity_id, 2}, {ships[1].entity_id, 2}},
        "WST-55: CHANGE_OWNER of all has the last word over the script's earlier order on an enemy ship");
    const auto taken_back = play("enemy ship given later", {rewards(start, "ENABLE_VICTORY", {"0"}), rewards(go, "CHANGE_OWNER", {"Ship", "Empire", "0"})},
        wait + "Story_Event(\"GO\") Give_Unit(1, 1)");
    expect(owners(taken_back) == Owners{{ships[0].entity_id, 2}, {ships[1].entity_id, 1}},
        "WST-55: the script's order on an enemy ship after the Story_Event has the last word over its CHANGE_OWNER");
    auto three = record;
    three.tactical.units.push_back(three.tactical.units.back());
    three.tactical.units.back().entity_id = record.id + 1;
    const auto gone = play_record(three, "enemy ship despawned",
        {rewards(start, "ENABLE_VICTORY", {"0"}), rewards(go, "CHANGE_OWNER", {"Ship", "Rebel", "2"})}, wait + "Despawn_Unit(1) Story_Event(\"GO\")");
    expect(owners(gone) == Owners{{ships[0].entity_id, 1}, {record.id + 1, 1}},
        "WST-55: CHANGE_OWNER passes over the enemy ship the script despawned before the Story_Event");
    const auto kept = play("enemy ship given and victory", {rewards(start, "ENABLE_VICTORY", {"0"}), rewards(go, "ENABLE_VICTORY", {"1"})},
        wait + "Destroy_First()\n" + wait + "Give_Unit(1, 1) Story_Event(\"GO\")");
    expect(kept.outcome && kept.outcome->winner == 1,
        "WST-55: the held victory tests of an ENABLE_VICTORY see the enemy ship the script gave away before the Story_Event");
}

// WGS-136: edit the type immediately before the notice. Save at every barrier, including the interval
// between an after-service switch and the new freestore's first call.
void story_battle_control_switches() {
    namespace st = galactic::story;
    namespace foc = eawr::script::foc;
    namespace auth = eawr::script::authoritative;
    using Real = eawr::script::numeric::LuaNumber;
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    setup.units = {{1, 100, 2}};
    setup.story.emplace();
    const auto fixed = [](int value) { return math::Fixed::from_integer(value).value(); };
    const tactical::StoryDifficulty boosted{math::Fixed::from_raw(math::Fixed::scale / 2), fixed(3), fixed(4), fixed(5), fixed(6)};
    tactical::TacticalContent content;
    tactical::DurabilityProfile hull;
    hull.type_id = 100;
    hull.max_hull = fixed(100);
    content.durability.profiles = {hull};
    content.economy.players = {{1, {}, 10, false, {}}, {2, {}, 10, true, {}}};
    campaign::StoryBattleRuntime::Spec spec;
    spec.owner = 1;
    spec.plot = "CONTROL.XML";
    spec.config.factions = {{"LEFT", 1}, {"RIGHT", 2}};
    st::SubPlotDef plot;
    plot.name = spec.plot; plot.active = true; plot.script = "ControlProbe";
    for (const auto& [event, type] : std::map<std::string, std::string>{
            {"CHANGE", "First"}, {"KEEP", "sEcOnD"}, {"UNKNOWN", "Missing"}, {"STOP", "Human"}, {"RETURN", "First"}}) {
        st::EventDef row;
        row.name = event; row.type = "STORY_AI_NOTIFICATION"; row.params[1] = {event};
        row.reward_type = "SWITCH_CONTROL"; row.reward_params[0] = {"RIGHT"}; row.reward_params[1] = {type};
        plot.events.push_back(row);
    }
    spec.subplots = {plot};
    foc::AiSetup host;
    host.players = {{1, "LEFT", false, false, ""}, {2, "RIGHT", false, true, "First"}};
    host.switch_difficulty = [boosted](const foc::AiPlayer& side) {
        return side.player_type == "SECOND" ? boosted : tactical::StoryDifficulty{};
    };
    foc::AiType ship; ship.name = "SHIP"; ship.type_id = 100;
    host.content.types = {ship};
    host.bounds = foc::AiBounds{-Real(1000), Real(1000), Real(1000), -Real(1000)};
    host.xml = {{"data/xml/gameconstants.xml", "<Root><AI_SpaceEvaluatorRegionSize>1000</AI_SpaceEvaluatorRegionSize></Root>"},
        {"data/xml/ai/players/first.xml", "<AIPlayerType><Name>First</Name><SpaceFreeStoreScript>One</SpaceFreeStoreScript></AIPlayerType>"},
        {"data/xml/ai/players/second.xml", "<AIPlayerType><Name>Second</Name><SpaceFreeStoreScript>Two</SpaceFreeStoreScript></AIPlayerType>"}};
    const std::string service = "function Base_Definitions() ServiceRate=0; UnitServiceRate=0 end\n"
        "function main() while true do pumps=pumps+1; coroutine.yield(true) end end";
    const std::map<std::string, std::string> modules{
        {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"},
        {"Data/Scripts/FreeStore/One.lua", "kind=1; pumps=0; " + service},
        {"Data/Scripts/FreeStore/Two.lua", "kind=2; pumps=0; " + service},
        {"Data/Scripts/Story/ControlProbe.lua", R"LUA(
function Base_Definitions() ServiceRate=0 end
function Story_Event_Trigger(name) end
function main()
    coroutine.yield(true)
    Get_Story_Plot("CONTROL.XML").Get_Event("CHANGE").Set_Reward_Parameter(1, "Second")
    Story_Event("CHANGE")
    for i=1,5 do coroutine.yield(true) end
    Story_Event("KEEP")
    Story_Event("UNKNOWN")
    for i=1,3 do coroutine.yield(true) end
    Story_Event("STOP")
    for i=1,3 do coroutine.yield(true) end
    Story_Event("RETURN")
    while true do coroutine.yield(true) end
end
)LUA"}};
    const auto prepare = [&] {
        auto story = campaign::StoryBattleRuntime::create(spec).value();
        auto battle = host;
        battle.switches_control = story->switches_control();
        battle.story_plots = story->link();
        battle.wrap_engine = [story](auto& child, auto inner) { return story->wrap(child, std::move(inner)); };
        return foc::prepare_session(battle, modules).value();
    };
    std::vector<std::string> reference;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto initial = prepare();
        std::vector<std::string> hashes;
        auto child = auth::ScriptedTacticalSession::create(tactical::TacticalSession::create(setup, content).value(),
            std::move(initial.scripts)).value();
        expect(bool(initial.bind(child)), "WGS-136: bind the story battle");
        bool changed = false, removed = false, returned = false;
        Real previous{};
        for (unsigned frame = 0; frame < 24; ++frame) {
            auto result = child.step(executor);
            expect(bool(result), "WGS-136: step the story battle");
            if (!result) return;
            hashes.push_back(result.value().world.state_sha256);
            if (workers == 1) reference.push_back(result.value().state_sha256);
            else expect(reference.at(frame) == result.value().state_sha256, "WGS-136: equal states after reload across workers");
            auto saved = child.save_scripts().value();
            auto next = prepare();
            auto& scripts = next.scripts;
            expect(bool(scripts.load(saved.scheduler)), "WGS-136: inspect the saved controller");
            const auto instance = foc::freestore_instance(2);
            const auto running = scripts.instances();
            if (!std::binary_search(running.begin(), running.end(), instance)) {
                expect(changed && !returned, "WGS-136: only Human has no freestore");
                removed = true;
            } else {
                const auto kind = scripts.read_global(instance, "kind").value();
                const auto pumps = scripts.read_global(instance, "pumps").value();
                if (!kind || !pumps) { expect(false, "WGS-136: the named freestore loaded"); return; }
                const auto count = std::get<Real>(pumps->data);
                if (std::get<Real>(kind->data) == Real(2)) {
                    expect(!removed && (changed ? count >= previous : count == Real(0)),
                        "WGS-136: fresh runtime type, same and unknown types preserve its service");
                    previous = count;
                    changed = true;
                } else if (removed) {
                    if (!returned) expect(count == Real(0), "WGS-136: a former controller starts fresh");
                    returned = true;
                }
            }
            expect(child.world().units().size() == 1 && child.world().units().front().owner == 2,
                "WGS-136: controller changes keep the ship");
            if (child.world().durability().difficulty_of(2))
                expect(child.world().durability_state(1)->hull == fixed(50),
                    "naming the same AI type again does not halve hull a second time");
            if (workers == 1) continue;
            auto world = tactical::TacticalSession::from_replay(child.record(), content).value();
            expect(bool(world.load_checkpoint_state(child.world().save_checkpoint_state().value())), "WGS-136: restore the battle");
            expect(world.state_sha256() == child.world().state_sha256()
                && world.durability().difficulty == child.world().durability().difficulty
                && world.economy().players == child.world().economy().players,
                "load restores executed switches without rescaling saved ships or consuming a pending reward");
            auto restored = auth::ScriptedTacticalSession::restore(std::move(world), std::move(next.scripts), saved);
            if (!restored || !next.bind(restored.value())) { expect(false, "WGS-136: restore the switched controller"); return; }
            child = std::move(restored).value();
        }
        expect(changed && previous > Real(0) && removed && returned, "WGS-136: replace, service, remove and restart the AI");
        const auto bytes = tactical::write_replay(child.record()).value();
        const auto log = tactical::parse_replay(bytes).value();
        auto replay = tactical::TacticalSession::from_replay(log, content).value();
        for (const auto& hash : hashes)
            expect(replay.step(executor).value().state_sha256 == hash, "standalone replay matches each scripted world hash");
        std::vector<tactical::ScriptStoryPayload> switches;
        for (const auto& command : log.commands)
            if (const auto* row = std::get_if<tactical::ScriptStoryPayload>(&command.payload);
                row && row->action == tactical::StoryCommand::switch_control) switches.push_back(*row);
        expect(switches.size() == 3 && switches[0].flag && switches[0].difficulty == boosted
            && !switches[1].flag && switches[1].difficulty == tactical::StoryDifficulty{}
            && switches[2].flag, "only changes produce switches, excluding the same type and an unknown type");
    }
}

void battle_plots_keep_their_player() {
    namespace st = galactic::story;
    campaign::StoryBattleRuntime::Spec spec;
    spec.owner = 1;
    st::SubPlotDef mission; mission.name = "MISSION.XML"; mission.active = true;
    st::SubPlotDef asked; asked.name = "GENERIC.XML"; asked.active = true; asked.owner = 2;
    spec.subplots = {mission, asked};
    const auto runtime = campaign::StoryBattleRuntime::create(std::move(spec));
    expect(bool(runtime), "a battle story with two players' plots is created");
    if (!runtime) return;
    const auto& plots = runtime.value()->engine().definitions();
    expect(plots.size() == 2 && plots[0].owner == 1 && plots[1].owner == 2,
        "WST-35: a mission plot is the local player's; an asked plot keeps the player who asked");
}

// WST-55: a Story_Event and a plot edit of an object script, which runs in the battle's object turn and not in its script
// service, reach the battle's plot in the script's order. The battle runs the real script host.
void object_script_story_events_reach_the_plot() {
    namespace st = galactic::story;
    namespace foc = eawr::script::foc;
    auto campaign = coop_campaign();
    campaign.galaxy.coop_seat = false;
    const auto setup = eawr::campaign::build_synthetic_campaign(campaign).value();
    const auto record = conflict_record(setup);
    const auto content = battle_content(record);
    st::EventDef space; space.name = "SPACE"; space.type = "STORY_SPACE_TACTICAL"; space.params[0] = {"Generic_Space.xml"};
    st::SubPlotDef galaxy_plot; galaxy_plot.name = "G.xml"; galaxy_plot.owner = 1; galaxy_plot.active = true;
    galaxy_plot.events = {space};
    st::EventDef go; go.name = "GO"; go.type = "STORY_AI_NOTIFICATION"; go.params[1] = {"GO"};
    go.reward_type = "DISABLE_RETREAT"; go.reward_params[0] = {"Rebel"}; go.reward_params[1] = {"1"};
    st::SubPlotDef battle_plot; battle_plot.name = "B.xml"; battle_plot.active = true; battle_plot.events = {go};
    st::Config config; config.factions = {{"REBEL", 1}, {"EMPIRE", 2}};

    foc::AiSetup host;
    host.seed = record.tactical.seed;
    host.players = {{1, "REBEL", false, false, ""}, {2, "EMPIRE", false, false, ""}};
    foc::AiType ship; ship.type_id = record.tactical.units.front().type_id; ship.name = "SHIP"; ship.lua_script = "STORY_PROBE";
    host.content.types = {ship};
    const std::map<std::string, std::string> modules{
        {"Data/Scripts/GameObject/STORY_PROBE.lua", R"LUA(
function Base_Definitions() ServiceRate = 0; LastService = 0 end
function main()
    coroutine.yield(true)
    coroutine.yield(true)
    Get_Story_Plot("B.xml").Get_Event("GO").Set_Reward_Parameter(0, "Empire")
    Story_Event("GO")
    while true do coroutine.yield(true) end
end
)LUA"},
        {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};

    std::string reference;
    for (const unsigned workers : {1U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = GameSession::create(setup).value();
        expect(bool(game.install_story(config, {{1, "g.xml"}}, {galaxy_plot})), "the galaxy plot installs");
        game.set_story_missions({{"GENERIC_SPACE.XML", {battle_plot}}});
        auto bind = std::make_shared<GameSession::ChildConfigurator>();
        GameSession::ConflictLayerServices services;
        services.content = [content](const campaign::ConflictRecord&) {
            return eawr::core::Result<tactical::TacticalContent>::success(content);
        };
        services.scripts = [bind, host, modules, ask = game.story_battle_hook_provider()](const campaign::ConflictRecord& entered) {
            using Result = eawr::core::Result<eawr::script::authoritative::ScriptScheduler>;
            auto hooks = ask(entered);
            if (!hooks) return Result::failure(hooks.error());
            auto battle = host;
            if (hooks.value()) { battle.story_plots = hooks.value()->link; battle.wrap_engine = hooks.value()->wrap; }
            auto prepared = foc::prepare_session(battle, modules);
            if (!prepared) return Result::failure(prepared.error());
            *bind = std::move(prepared.value().bind);
            return Result::success(std::move(prepared.value().scripts));
        };
        services.configure = [bind](eawr::script::authoritative::ScriptedTacticalSession& child) { return (*bind)(child); };
        services.script_requirement = eawr::campaign::ScriptRequirement::none;
        expect(bool(game.install_conflict_layer(campaign::BattleLayer::space, std::move(services))), "the script host's battle layer installs");
        const auto staged = game.stage_battle(record, content, eawr::campaign::ScriptRequirement::none);
        expect(bool(staged), "the battle with an object script stages");
        if (!staged) { std::cerr << staged.error().code << ": " << staged.error().message << '\n'; return; }
        std::vector<std::string> reported;
        for (int i = 0; i < 12; ++i) {
            const auto tick = game.step(executor);
            expect(bool(tick), "the battle with an object script steps");
            if (!tick) { std::cerr << tick.error().code << ": " << tick.error().message << '\n'; return; }
            for (const auto& row : tick.value().battle_scripts) reported.push_back(row.code + " " + row.message);
        }
        expect(reported.empty(), "the object script runs without a report");
        for (const auto& row : reported) std::cerr << row << '\n';
        const auto* plot = game.battle_story_engine();
        expect(game.battle() && plot, "the battle still runs with its plot");
        if (!game.battle() || !plot) return;
        expect(plot->triggered("B.xml", "GO"), "WST-55: an object script's Story_Event reaches the battle's plot");
        expect(game.battle()->story_world().retreat_blocked == std::vector<tactical::PlayerId>{2},
            "WST-55/56: the reward reads the parameter the object script set just before its Story_Event");
        if (reference.empty()) reference = game.battle()->state_sha256();
        else expect(reference == game.battle()->state_sha256(), "the object script's story event agrees on 1 and 8 workers");
    }
}

// WST-11/53: a battle's plot is first serviced on the battle's first tick, both a plot a galactic event asked for (WST-35) and
// a story mission's own plot (WST-50): an elapsed event of 0 s fires there. Its script hears the trigger behind its first pump,
// as in the original, which pumps a story script before any trigger reaches it; also over a save made on that first tick. That
// pump is the original's of mode frame 0, so the next one, which starts the triggered state, comes on frame 6 as there.
void battle_plot_first_service_is_the_first_tick() {
    namespace st = galactic::story;
    namespace foc = eawr::script::foc;
    auto campaign = coop_campaign();
    campaign.galaxy.coop_seat = false;
    const auto setup = eawr::campaign::build_synthetic_campaign(campaign).value();
    const auto content = battle_content(conflict_record(setup));
    st::EventDef begin; begin.name = "BEGIN"; begin.authored_name = "Begin"; begin.type = "STORY_ELAPSED"; begin.params[0] = {"0"};
    st::EventDef heard; heard.name = "HEARD"; heard.type = "STORY_AI_NOTIFICATION"; heard.params[1] = {"HEARD"};
    st::EventDef early; early.name = "EARLY"; early.authored_name = "Early"; early.type = "STORY_AI_NOTIFICATION"; early.params[1] = {"EARLY"};
    st::EventDef heard_early; heard_early.name = "HEARD_EARLY"; heard_early.type = "STORY_AI_NOTIFICATION"; heard_early.params[1] = {"HEARD_EARLY"};
    st::EventDef entered; entered.name = "ENTERED"; entered.type = "STORY_AI_NOTIFICATION"; entered.params[1] = {"ENTERED"};
    st::SubPlotDef battle_plot; battle_plot.name = "B.xml"; battle_plot.active = true; battle_plot.script = "First_Probe";
    battle_plot.events = {begin, heard, early, heard_early, entered};
    st::Config config; config.factions = {{"REBEL", 1}, {"EMPIRE", 2}};
    foc::AiSetup host;
    host.players = {{1, "REBEL", false, false, ""}, {2, "EMPIRE", false, false, ""}};
    // As in the story library's state machine: a trigger before the first pump is lost, and the state it asks for starts on
    // the pump after it.
    const std::map<std::string, std::string> modules{
        {"Data/Scripts/Story/First_Probe.lua", R"LUA(
function Base_Definitions() ServiceRate = 0.2; Story_Event("EARLY") end
function Story_Event_Trigger(name)
    if not Pumped then return end
    if name == "Begin" then Begun = true; Story_Event("HEARD") elseif name == "Early" then Story_Event("HEARD_EARLY") end
end
function main()
    Pumped = true
    while true do
        coroutine.yield(true)
        if Begun and not Entered then Entered = true; Story_Event("ENTERED") end
    end
end
)LUA"},
        {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};
    const eawr::sim::InlineExecutor executor;
    for (const bool mission : {false, true}) {
        const std::string label = mission ? "the mission plot" : "the asked plot";
        auto record = conflict_record(setup);
        host.seed = record.tactical.seed;
        if (mission) { record.story_plot = "B.xml"; record.tactical.story = tactical::StoryBattleSetup{}; }
        const auto install = [&](GameSession& game) {
            st::EventDef space; space.name = "SPACE"; space.type = "STORY_SPACE_TACTICAL"; space.params[0] = {"B.xml"};
            st::EventDef idle; idle.name = "IDLE"; idle.type = "STORY_ELAPSED"; idle.params[0] = {"100000"};
            st::SubPlotDef galaxy; galaxy.name = "G.xml"; galaxy.owner = 1; galaxy.active = true; galaxy.events = {mission ? idle : space};
            expect(bool(game.install_story(config, {{1, "g.xml"}}, {galaxy})), label + ": the galaxy plot installs");
            game.set_story_missions({{"B.XML", {battle_plot}}});
            auto bind = std::make_shared<GameSession::ChildConfigurator>();
            GameSession::ConflictLayerServices services;
            services.content = [content](const campaign::ConflictRecord&) {
                return eawr::core::Result<tactical::TacticalContent>::success(content);
            };
            services.scripts = [bind, host, modules, ask = game.story_battle_hook_provider()](const campaign::ConflictRecord& entered) {
                using Result = eawr::core::Result<eawr::script::authoritative::ScriptScheduler>;
                auto hooks = ask(entered);
                if (!hooks) return Result::failure(hooks.error());
                auto battle = host;
                if (hooks.value()) { battle.story_plots = hooks.value()->link; battle.wrap_engine = hooks.value()->wrap; }
                auto prepared = foc::prepare_session(battle, modules);
                if (!prepared) return Result::failure(prepared.error());
                *bind = std::move(prepared.value().bind);
                return Result::success(std::move(prepared.value().scripts));
            };
            services.configure = [bind](eawr::script::authoritative::ScriptedTacticalSession& child) { return (*bind)(child); };
            services.script_requirement = eawr::campaign::ScriptRequirement::none;
            expect(bool(game.install_conflict_layer(campaign::BattleLayer::space, std::move(services))), label + ": the battle layer installs");
        };
        auto game = GameSession::create(setup).value();
        install(game);
        const auto staged = game.stage_battle(record, content, eawr::campaign::ScriptRequirement::none);
        expect(bool(staged), label + ": the battle stages");
        if (!staged) { std::cerr << staged.error().code << ": " << staged.error().message << '\n'; continue; }
        for (int i = 0; i < 8 && !(game.battle() && game.battle()->completed_tick() >= 1); ++i) {
            const auto stepped = game.step(executor);
            expect(bool(stepped), label + ": the game steps");
            if (!stepped) { std::cerr << stepped.error().code << ": " << stepped.error().message << '\n'; break; }
        }
        const auto* plot = game.battle_story_engine();
        expect(game.battle() && game.battle()->completed_tick() == 1 && plot, label + ": the battle has run its first tick");
        if (!game.battle() || !plot) {
            std::cerr << label << ": battle " << (game.battle() ? std::to_string(game.battle()->completed_tick()) : "none")
                      << ", plot " << (plot ? "yes" : "no") << ", story battle "
                      << (game.conflict() && game.conflict()->tactical.story ? "yes" : "no") << '\n';
            continue;
        }
        expect(plot->triggered("B.xml", "Begin"), label + ": WST-11: the elapsed event of 0 s fires on the battle's first tick");
        expect(!plot->triggered("B.xml", "HEARD"), label + ": the script has not heard it yet");
        expect(plot->triggered("B.xml", "Early") && !plot->triggered("B.xml", "HEARD_EARLY"),
            label + ": the first tick's Story_Event triggers its event, whose call waits too");
        const auto saved = game.save_checkpoint_state();
        expect(bool(saved), label + ": a save on the battle's first tick");
        if (!saved) continue;
        auto loaded = GameSession::create(setup).value();
        install(loaded);
        const auto restored = loaded.load_checkpoint_state(saved.value());
        expect(bool(restored), label + ": the save loads");
        if (!restored) { std::cerr << restored.error().code << ": " << restored.error().message << '\n'; continue; }
        for (auto* side : {&game, &loaded}) {
            for (int i = 0; i < 3; ++i) expect(bool(side->step(executor)), label + ": the battle steps");
            const auto* story = side->battle_story_engine();
            expect(story && story->triggered("B.xml", "HEARD"),
                label + (side == &game ? "" : " (reloaded)") + ": WST-53: the script hears the first tick's trigger after its first pump");
            expect(story && story->triggered("B.xml", "HEARD_EARLY"),
                label + (side == &game ? "" : " (reloaded)") + ": and the call of the first tick's Story_Event after it too");
            const std::string side_label = label + (side == &game ? "" : " (reloaded)");
            const auto entered_after = [&](std::uint64_t tick) {
                expect(bool(side->step(executor)) && side->battle() && side->battle()->completed_tick() == tick,
                    side_label + ": the battle steps to tick " + std::to_string(tick));
                const auto* now = side->battle_story_engine();
                return now && now->triggered("B.xml", "ENTERED");
            };
            expect(!entered_after(5), side_label + ": the triggered state has not started on tick 5");
            expect(entered_after(6), side_label + ": WST-11/54: it starts with the second pump, on tick 6 as on mode frame 6");
        }
        expect(game.battle() && loaded.battle() && game.battle()->state_sha256() == loaded.battle()->state_sha256(),
            label + ": the reloaded battle agrees with the one that ran on");
    }
}

// #8016, TL-S3: a TRIGGER_AI reward of the battle's own plot sets the flag its story script waits for. The script reads it once
// (the reset check clears it) and answers the plot. The battle runs the real script host.
void story_battle_script_reads_its_plots_flag() {
    namespace st = galactic::story;
    namespace foc = eawr::script::foc;
    auto campaign = coop_campaign();
    campaign.galaxy.coop_seat = false;
    const auto setup = eawr::campaign::build_synthetic_campaign(campaign).value();
    const auto record = conflict_record(setup);
    const auto content = battle_content(record);
    st::EventDef space; space.name = "SPACE"; space.type = "STORY_SPACE_TACTICAL"; space.params[0] = {"Generic_Space.xml"};
    st::SubPlotDef galaxy_plot; galaxy_plot.name = "G.xml"; galaxy_plot.owner = 1; galaxy_plot.active = true;
    galaxy_plot.events = {space};
    st::EventDef raise; raise.name = "RAISE"; raise.type = "STORY_ELAPSED"; raise.params[0] = {"0"};
    raise.reward_type = "TRIGGER_AI"; raise.reward_params[0] = {"Probe_Flag"}; raise.reward_params[1] = {"Rebel"};
    const auto notice = [](const char* name) {
        st::EventDef row; row.name = name; row.type = "STORY_AI_NOTIFICATION"; row.params[1] = {name};
        return row;
    };
    st::SubPlotDef battle_plot; battle_plot.name = "B.xml"; battle_plot.active = true; battle_plot.script = "Flag_Probe";
    battle_plot.events = {raise, notice("SEEN"), notice("SEEN_AGAIN"), notice("SEEN_BY_OTHER")};
    st::Config config; config.factions = {{"REBEL", 1}, {"EMPIRE", 2}};

    foc::AiSetup host;
    host.seed = record.tactical.seed;
    host.players = {{1, "REBEL", false, false, ""}, {2, "EMPIRE", false, false, ""}};
    foc::AiType ship; ship.type_id = record.tactical.units.front().type_id; ship.name = "SHIP";
    host.content.types = {ship};
    const std::map<std::string, std::string> modules{
        {"Data/Scripts/Story/Flag_Probe.lua", R"LUA(
function Base_Definitions() ServiceRate = 0; LastService = 0; Seen = 0 end
function Story_Event_Trigger(name) end
function main()
    while true do
        if Check_Story_Flag(Find_Player("Empire"), "probe_flag", nil, true) then Story_Event("SEEN_BY_OTHER") end
        if Check_Story_Flag(Find_Player("Rebel"), "probe_flag", nil, true) then
            Seen = Seen + 1
            if Seen == 1 then Story_Event("SEEN") else Story_Event("SEEN_AGAIN") end
        end
        coroutine.yield(true)
    end
end
)LUA"},
        {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};

    std::vector<std::string> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = GameSession::create(setup).value();
        expect(bool(game.install_story(config, {{1, "g.xml"}}, {galaxy_plot})), "the galaxy plot installs");
        game.set_story_missions({{"GENERIC_SPACE.XML", {battle_plot}}});
        auto bind = std::make_shared<GameSession::ChildConfigurator>();
        GameSession::ConflictLayerServices services;
        services.content = [content](const campaign::ConflictRecord&) {
            return eawr::core::Result<tactical::TacticalContent>::success(content);
        };
        services.scripts = [bind, host, modules, ask = game.story_battle_hook_provider()](const campaign::ConflictRecord& entered) {
            using Result = eawr::core::Result<eawr::script::authoritative::ScriptScheduler>;
            auto hooks = ask(entered);
            if (!hooks) return Result::failure(hooks.error());
            auto battle = host;
            if (hooks.value()) { battle.story_plots = hooks.value()->link; battle.wrap_engine = hooks.value()->wrap; }
            auto prepared = foc::prepare_session(battle, modules);
            if (!prepared) return Result::failure(prepared.error());
            *bind = std::move(prepared.value().bind);
            return Result::success(std::move(prepared.value().scripts));
        };
        services.configure = [bind](eawr::script::authoritative::ScriptedTacticalSession& child) { return (*bind)(child); };
        services.script_requirement = eawr::campaign::ScriptRequirement::none;
        expect(bool(game.install_conflict_layer(campaign::BattleLayer::space, std::move(services))), "the script host's battle layer installs");
        const auto staged = game.stage_battle(record, content, eawr::campaign::ScriptRequirement::none);
        expect(bool(staged), "the battle with a story script stages");
        if (!staged) { std::cerr << staged.error().code << ": " << staged.error().message << '\n'; return; }
        std::vector<std::string> trail, reported;
        bool raised = false;
        for (int i = 0; i < 12; ++i) {
            const auto tick = game.step(executor);
            expect(bool(tick), "the battle with a story script steps");
            if (!tick) { std::cerr << tick.error().code << ": " << tick.error().message << '\n'; return; }
            for (const auto& row : tick.value().battle_scripts) reported.push_back(row.code + " " + row.message);
            trail.push_back(game.state_sha256());
            if (const auto* plot = game.battle_story_engine()) raised = raised || plot->triggered("B.xml", "RAISE");
        }
        expect(reported.empty(), "the story script runs without a report");
        for (const auto& row : reported) std::cerr << row << '\n';
        const auto* plot = game.battle_story_engine();
        expect(game.battle() && plot, "the battle still runs with its plot");
        if (!game.battle() || !plot) return;
        expect(raised, "the plot's TRIGGER_AI ran");
        expect(plot->triggered("B.xml", "SEEN"), "TL-S3: the battle script reads the flag its plot set");
        expect(!plot->triggered("B.xml", "SEEN_AGAIN") && plot->state().ai_flags.empty(), "TL-S3: the reset check cleared the flag");
        expect(!plot->triggered("B.xml", "SEEN_BY_OTHER"), "WST-49: another player's check does not see the flag");
        if (reference.empty()) reference = trail;
        else expect(trail == reference, "every step's digest is equal on " + std::to_string(workers) + " workers");
    }
}

// WST-43: a battle that loads empties the retreat list, and what a galactic plot blocks on hearing it start holds in it. The
// blocks reach a battle only for the battle's own players, so a save inside a story battle reloads even when another faction
// is blocked.
void story_retreat_blocks_reach_the_battle() {
    namespace st = galactic::story;
    const eawr::sim::InlineExecutor executor;
    const auto setup = eawr::campaign::build_synthetic_campaign(coop_campaign()).value();
    st::Config config; config.factions = {{"REBEL", 1}, {"EMPIRE", 2}, {"OUTSIDER", 9}};
    const auto block = [](std::string name, const char* event, const char* parameter, const char* faction) {
        st::EventDef row; row.name = std::move(name); row.type = event; row.params[0] = {parameter};
        row.reward_type = "DISABLE_RETREAT"; row.reward_params[0] = {faction}; row.reward_params[1] = {"1"};
        return row;
    };
    st::SubPlotDef plot; plot.name = "P.xml"; plot.owner = 1; plot.active = true; plot.events = {
        block("EARLY", "STORY_ELAPSED", "0", "Empire"), block("ONE", "STORY_SPACE_TACTICAL", "", "Rebel"),
        block("TWO", "STORY_SPACE_TACTICAL", "", "Outsider")};
    auto record = conflict_record(setup);
    record.tactical.campaign.emplace();
    for (const tactical::PlayerId player : {1U, 2U}) {
        tactical::EconomyPlayer account; account.player = player; account.population_cap = 10;
        account.credit_cap = math::Fixed::from_integer(1000).value(); account.ai = player == 2;
        record.tactical.campaign->players.push_back(account);
    }
    record.tactical.story = tactical::StoryBattleSetup{};
    auto content = battle_content(record);
    content.economy.campaign = true; content.economy.players = record.tactical.campaign->players;
    const auto resolver = [content](const campaign::ConflictRecord&) { return eawr::core::Result<tactical::TacticalContent>::success(content); };
    auto game = GameSession::create(setup).value();
    expect(bool(game.install_story(config, {{1, "p.xml"}}, {plot})), "the retreat plot installs");
    for (int i = 0; i < 3; ++i) expect(bool(game.step(executor)), "the galaxy steps");
    expect(game.story_engine()->state().retreat_blocked == std::vector<st::Player>{2}, "a block set in the galaxy is listed");
    expect(bool(game.stage_battle(record, content, eawr::campaign::ScriptRequirement::none)), "the story battle stages");
    expect(game.story_engine()->state().retreat_blocked == std::vector<st::Player>{1, 9},
        "WST-43: the loading battle drops the earlier block and keeps those its start sets");
    expect(bool(game.step(executor)) && game.battle(), "the battle is entered");
    const auto recorded = game.battle_record();
    expect(recorded && recorded->setup.campaign && recorded->setup.campaign->retreat_blocked == std::vector<tactical::PlayerId>{1},
        "WST-43: a block set at the battle's start holds in it, only for its own player");
    const auto saved = game.save_checkpoint_state();
    expect(bool(saved), "a save inside the battle");
    if (!saved) return;
    auto loaded = GameSession::create(setup).value();
    expect(bool(loaded.install_story(config, {{1, "p.xml"}}, {plot})), "the retreat plot installs again");
    loaded.set_conflict_service({}, resolver, {}, eawr::campaign::ScriptRequirement::none);
    const auto restored = loaded.load_checkpoint_state(saved.value());
    expect(bool(restored), "the save inside the story battle reloads");
    if (!restored) std::cerr << restored.error().code << ": " << restored.error().message << '\n';
}

// A campaign space battle between players 1 and 2 with its account rows, fought by each side's first remaining ship.
campaign::ConflictRecord campaign_conflict(const GameSession& game, const galactic::GalacticSetup& setup) {
    auto record = conflict_record(setup);
    const auto snapshot = game.galaxy().snapshot();
    record.id = game.galaxy().next_entity_id();
    record.tactical.first_free_entity_id = record.id + 20;
    for (auto& force : record.forces) {
        const auto fleet = std::find_if(snapshot->fleets().begin(), snapshot->fleets().end(),
            [&](const auto& row) { return row.id == force.parent && row.owner == force.owner; });
        if (fleet == snapshot->fleets().end() || fleet->members.empty()) throw std::runtime_error("the side has no ship left");
        auto& unit = *std::find_if(record.tactical.units.begin(), record.tactical.units.end(),
            [&](const auto& row) { return row.entity_id == force.id; });
        force.id = unit.entity_id = fleet->members.front().id;
        force.type = unit.type_id = fleet->members.front().type;
    }
    std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    std::sort(record.tactical.units.begin(), record.tactical.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
    record.tactical.campaign.emplace();
    for (const tactical::PlayerId player : {1U, 2U}) {
        tactical::EconomyPlayer account; account.player = player; account.population_cap = 10;
        account.credit_cap = math::Fixed::from_integer(1000).value(); account.ai = player == 2;
        record.tactical.campaign->players.push_back(account);
    }
    return record;
}
tactical::TacticalContent campaign_content(const campaign::ConflictRecord& record) {
    auto content = battle_content(record);
    if (!record.tactical.campaign) return content;
    content.economy.campaign = true; content.economy.players = record.tactical.campaign->players;
    return content;
}

// WST-42/43 (#11233): what a story battle's plot, or a galactic plot, switched of the reinforcements and the fog holds in the
// next space battle, which has no plot of its own, and over a save before and inside that battle. A retreat block of either
// plot does not reach that battle (#11342).
void story_switches_outlive_their_battle() {
    namespace st = galactic::story;
    const eawr::sim::InlineExecutor executor;
    const auto setup = eawr::campaign::build_synthetic_campaign(coop_campaign()).value();
    st::Config config; config.factions = {{"REBEL", 1}, {"EMPIRE", 2}};
    const auto act = [](std::string name, const char* reward, const char* first, const char* second) {
        st::EventDef row; row.name = std::move(name); row.type = "STORY_ELAPSED"; row.params[0] = {"0"};
        row.reward_type = reward; row.reward_params[0] = {first}; row.reward_params[1] = {second};
        return row;
    };
    // The fog flag shares the autosave's byte, so a load that leaves the fog alone writes the bytes it always did.
    for (const bool autosave : {false, true}) for (const bool fog_on : {false, true}) {
        const galactic::CommandPayload fixup{galactic::PostLoadFixup{0, true, false, autosave, fog_on}};
        const auto bytes = galactic::encode_payload(fixup);
        expect(bytes.size() == 7 && bytes.back() == (autosave ? 1 : 0) + (fog_on ? 2 : 0)
                && galactic::decode_payload(galactic::CommandLayer::session, galactic::session_opcodes::post_load_fixup, bytes) == std::optional(fixup),
            "a load prologue keeps its autosave and fog flags");
        auto wrong = bytes; wrong.back() = 4;
        expect(!galactic::decode_payload(galactic::CommandLayer::session, galactic::session_opcodes::post_load_fixup, wrong),
            "an unknown load prologue flag is refused");
    }
    const std::vector<st::EventDef> switches{act("GROUND", "DISABLE_REINFORCEMENTS", "1", "Rebel"), act("DARK", "ENABLE_FOW", "0", ""),
        act("HOLD", "DISABLE_RETREAT", "Rebel", "1")};
    for (const bool from_battle : {true, false}) {
        const std::string source = from_battle ? "a battle plot: " : "a galactic plot: ";
        st::EventDef space; // asks for the plot once, so only the first battle has one
        space.name = "SPACE"; space.type = "STORY_SPACE_TACTICAL"; space.params[0] = {"Generic_Space.xml"};
        st::SubPlotDef galaxy_plot; galaxy_plot.name = "G.xml"; galaxy_plot.owner = 1; galaxy_plot.active = true;
        galaxy_plot.events = from_battle ? std::vector<st::EventDef>{space} : switches;
        st::SubPlotDef battle_plot; battle_plot.name = "B.xml"; battle_plot.active = true; battle_plot.events = switches;
        const auto install = [&](GameSession& game, const tactical::TacticalContent& content) {
            expect(bool(game.install_story(config, {{1, "g.xml"}}, {galaxy_plot})), source + "the galaxy plot installs");
            game.set_story_missions({{"GENERIC_SPACE.XML", {battle_plot}}});
            attach_story_battles(game, content);
        };
        const auto switched = [](const GameSession& game) {
            return game.battle() && game.battle()->story_world().fog_off
                && game.battle()->story_world().reinforcement_blocked == std::vector<tactical::PlayerId>{1};
        };
        const auto enter = [&](GameSession& game, const campaign::ConflictRecord& record) {
            const auto staged = game.stage_battle(record, campaign_content(record), eawr::campaign::ScriptRequirement::none);
            expect(bool(staged), source + "the battle stages");
            if (!staged) std::cerr << staged.error().code << ": " << staged.error().message << '\n';
            expect(bool(game.step(executor)) && game.battle(), source + "the battle is entered");
            return game.battle() != nullptr;
        };
        const auto win_first = [&](GameSession& game, const campaign::ConflictRecord& first) {
            const auto defender = std::find_if(first.forces.begin(), first.forces.end(), [](const auto& force) { return force.owner == 2; })->id;
            expect(bool(game.submit({{game.completed_tick(), {1}, 1}, tactical_input(first,
                       {{0, 1, 1}, {defender}, tactical::DamagePayload{math::Fixed::from_integer(1000).value()}})})),
                source + "the defender is destroyed");
            for (int i = 0; i < 40 && game.mode() == campaign::SessionMode::battle; ++i)
                expect(bool(game.step(executor)), source + "the first battle ends");
            expect(game.mode() == campaign::SessionMode::galaxy, source + "the first battle returned");
            return game.mode() == campaign::SessionMode::galaxy;
        };
        // WST-42: what a player load sends first; `fog_on` as a load from the menu has it.
        const auto player_load = [&](GameSession& game, const bool fog_on) {
            return bool(game.apply_load_fixup({{game.completed_tick(), {1}, 0}, galactic::PostLoadFixup{0, false, false, false, fog_on}}));
        };
        auto game = GameSession::create(setup).value();
        // The first battle has no account rows: with them the coop side's units have a commander each, and the seat may not
        // send the damage order that ends it.
        const auto first = conflict_record(setup);
        install(game, campaign_content(first));
        if (from_battle) {
            if (!enter(game, first)) return;
            expect(game.conflict()->tactical.story.has_value() && !switched(game), source + "the first battle starts unswitched");
            const auto identities = eawr::checkpoint::game_identities(setup);
            std::optional<std::vector<std::uint8_t>> reward_waits; // the plot has run ENABLE_FOW, its battle takes it next tick
            for (int i = 0; i < 4; ++i) {
                expect(bool(game.step(executor)), source + "the first battle steps");
                if (reward_waits || !game.battle_story_engine()->state().fog_off.value_or(false) || game.battle()->story_world().fog_off) continue;
                auto bytes = eawr::checkpoint::save_game_checkpoint(game, identities);
                expect(bool(bytes), source + "a save while the fog reward waits");
                if (bytes) reward_waits = std::move(bytes).value();
            }
            expect(reward_waits.has_value(), source + "the battle takes the fog reward a tick after its plot ran it");
            if (!reward_waits) return;
            expect(switched(game), source + "the rewards act in their own battle");
            expect(game.battle()->story_world().retreat_blocked == std::vector<tactical::PlayerId>{1}, source + "the retreat is off in its own battle");
            const auto during = game.save_checkpoint_state();
            expect(bool(during), source + "a save inside its own battle");
            if (!during || !win_first(game, first)) return;
            for (const bool fog_on : {false, true}) {
                const std::string which = source + (fog_on ? "a load from the menu inside its battle, " : "a load by a game with the fog off inside its battle, ");
                auto loaded = GameSession::create(setup).value();
                install(loaded, campaign_content(first));
                expect(bool(loaded.load_checkpoint_state(during.value())) && player_load(loaded, fog_on), which + "loads");
                expect(loaded.battle() && loaded.battle()->story_world().fog_off, which + "the running battle keeps its fog off");
                expect(loaded.fog_switched_off() == !fog_on, which + "the switch the campaign gets back");
                const auto again = loaded.save_checkpoint_state();
                auto exact = GameSession::create(setup).value();
                install(exact, campaign_content(first));
                expect(again && bool(exact.load_checkpoint_state(again.value())) && exact.state_sha256() == loaded.state_sha256(),
                    which + "an immediate second save restores the same battle digest");
                if (!loaded.battle() || !win_first(loaded, first)) return;
                expect(loaded.fog_switched_off() == !fog_on, which + "the campaign's switch after the battle");
            }
            // The same through the save file and the load's own decision, with the reward still on its way to the battle.
            eawr::checkpoint::GameLoadOptions options;
            options.script_requirement = eawr::campaign::ScriptRequirement::none;
            options.content = [content = campaign_content(first)](const campaign::ConflictRecord&) {
                return eawr::core::Result<tactical::TacticalContent>::success(content);
            };
            options.configure_session = [&](GameSession& session) {
                install(session, campaign_content(first));
                return eawr::core::Result<void>::success();
            };
            const auto load = [&](const std::vector<std::uint8_t>& bytes, const std::string& what) {
                auto result = eawr::checkpoint::load_game_checkpoint(bytes, identities, options, executor);
                expect(bool(result), what);
                if (!result) std::cerr << result.error().code << ": " << result.error().message << '\n';
                return result;
            };
            for (const bool fog_on : {false, true}) {
                const std::string which = source + (fog_on ? "a load from the menu while the fog reward waits, "
                                                          : "a load by a game with the fog off while the fog reward waits, ");
                options.player_load = true; options.fog_on = fog_on;
                auto restored = load(*reward_waits, which + "loads");
                if (!restored) return;
                auto& loaded = restored.value().session;
                expect(loaded.battle() && !loaded.battle()->story_world().fog_off, which + "the battle has not taken the reward yet");
                expect(loaded.fog_switched_off() == !fog_on, which + "the switch the campaign gets back");
                const auto again = eawr::checkpoint::save_game_checkpoint(loaded, identities);
                expect(bool(again), which + "saves again at once");
                if (!again) return;
                options.player_load = options.fog_on = false;
                const auto exact = load(again.value(), which + "the immediate second save loads");
                if (!exact) return;
                expect(exact.value().session.state_sha256() == loaded.state_sha256(), which + "the second save restores the same game");
                expect(bool(loaded.step(executor)) && loaded.battle() && loaded.battle()->story_world().fog_off,
                    which + "the running battle still takes the reward");
                if (!loaded.battle() || !win_first(loaded, first)) return;
                expect(loaded.fog_switched_off() == !fog_on, which + "the campaign's switch after the battle");
                if (!enter(loaded, campaign_conflict(loaded, setup))) return;
                expect(loaded.battle()->story_world().fog_off == !fog_on, which + "the next space battle's fog");
            }
        } else for (int i = 0; i < 3; ++i) expect(bool(game.step(executor)), source + "the galaxy steps");

        const auto second = campaign_conflict(game, setup);
        const auto saved = game.save_checkpoint_state();
        expect(bool(saved), source + "a save between the battles");
        if (!saved) return;
        auto loaded = GameSession::create(setup).value();
        install(loaded, campaign_content(second));
        const auto restored = loaded.load_checkpoint_state(saved.value());
        expect(bool(restored), source + "the save between the battles loads");
        if (!restored) { std::cerr << restored.error().code << ": " << restored.error().message << '\n'; return; }
        for (auto* side : {&game, &loaded}) {
            if (!enter(*side, second)) return;
            const std::string which = source + (side == &game ? "" : "after a load, ");
            expect(!side->conflict()->tactical.story.has_value(), which + "the next battle has no plot");
            expect(switched(*side), which + "the next space battle keeps the reinforcement block and the fog off");
            expect(side->battle()->story_world().retreat_blocked.empty() && side->story_engine()->state().retreat_blocked.empty(),
                which + "WST-43: the next battle allows the retreat again");
        }
        expect(loaded.state_sha256() == game.state_sha256(), source + "the loaded game enters the same battle");
        // WST-42: the save itself does not decide the fog. The load does, and the reinforcement block stays either way.
        for (const bool fog_on : {false, true}) {
            const std::string which = source + (fog_on ? "after a load from the menu, " : "after a load by a game with the fog off, ");
            auto player = GameSession::create(setup).value();
            install(player, campaign_content(second));
            expect(bool(player.load_checkpoint_state(saved.value())) && player.fog_switched_off() && player_load(player, fog_on), which + "loads");
            expect(player.fog_switched_off() == !fog_on, which + "the campaign's switch");
            const auto again = player.save_checkpoint_state();
            auto exact = GameSession::create(setup).value();
            install(exact, campaign_content(second));
            expect(again && bool(exact.load_checkpoint_state(again.value())) && exact.state_sha256() == player.state_sha256(),
                which + "an exact restore of the next save changes nothing");
            expect(player_load(exact, false) && exact.fog_switched_off() == !fog_on,
                which + "a load by a game with the fog off takes the switch from the save");
            if (!enter(player, second)) return;
            expect(player.battle()->story_world().fog_off == !fog_on
                    && player.battle()->story_world().reinforcement_blocked == std::vector<tactical::PlayerId>{1},
                which + "the next space battle's fog and reinforcement block");
        }
        const auto inside = game.save_checkpoint_state();
        expect(bool(inside), source + "a save inside the next battle");
        if (!inside) return;
        auto resumed = GameSession::create(setup).value();
        install(resumed, campaign_content(second));
        expect(bool(resumed.load_checkpoint_state(inside.value())) && switched(resumed), source + "a save inside the next battle keeps both");
    }
}

void campaign_battle_debug_permission() {
    const eawr::sim::InlineExecutor executor;
    for (const bool multiplayer : {false, true}) {
        auto definition = coop_campaign();
        definition.galaxy.coop_seat = false;
        definition.galaxy.human_sides = 1;
        definition.galaxy.debug_commands = false;
        auto setup = eawr::campaign::build_synthetic_campaign(definition).value();
        if (multiplayer) mark_multiplayer(setup);
        auto game = GameSession::create(setup).value();
        const auto conflict = conflict_record(setup);
        expect(bool(game.stage_battle(conflict, battle_content(conflict), eawr::campaign::ScriptRequirement::none)),
            "debug permission fixture stages");
        expect(bool(game.step(executor)) && game.battle(), "debug permission fixture enters battle");
        expect(game.battle()->debug_permitted() == !multiplayer,
            "local single-player permits battle debug commands; networked campaign without permission refuses them");
    }
}
void multiplayer_boolean_pause_and_child() {
    auto setup = eawr::campaign::build_synthetic_campaign(coop_campaign()).value();
    mark_multiplayer(setup);
    std::vector<eawr::sim::SeatId> humans;
    for (const auto& seat : setup.seats) if (seat.active && seat.kind == galactic::SeatKind::human) humans.push_back(seat.seat_id);
    expect(humans.size() >= 2, "pause fixture has two humans");
    const eawr::sim::InlineExecutor executor;
    auto game = GameSession::create(setup).value();
    expect(bool(game.submit({{0, humans[0], 0}, galactic::PauseGalaxy{}})), "first human pause queued");
    expect(bool(game.submit({{0, humans[1], 0}, galactic::PauseGalaxy{}})), "concurrent human pause queued");
    expect(bool(game.step(executor)) && game.galaxy().clock().pause_depth == 1, "MP concurrent pauses establish one player hold");
    expect(bool(game.submit({{1, humans[1], 1}, galactic::ResumeGalaxy{}})), "other human resume queued");
    expect(bool(game.step(executor)) && game.galaxy().clock().pause_depth == 0, "one resume releases the shared galaxy hold");
    const auto conflict = conflict_record(setup);
    expect(bool(game.stage_battle(conflict, battle_content(conflict), eawr::campaign::ScriptRequirement::none)), "MP child stages");
    expect(bool(game.step(executor)) && game.battle(), "MP child enters");
    const auto galaxy_frame = game.galaxy().clock().galactic_frame;
    const auto child_tick = game.battle()->completed_tick();
    const auto boundary = game.completed_tick();
    expect(bool(game.submit({{boundary, humans[0], 2}, galactic::PauseGalaxy{}})), "child pause queued");
    expect(bool(game.submit({{boundary, humans[1], 2}, galactic::PauseGalaxy{}})), "duplicate child pause queued");
    expect(bool(game.step(executor)) && game.child_paused() && game.battle()->completed_tick() == child_tick,
        "shared child pause freezes its tactical tick");
    expect(bool(game.submit({{game.completed_tick(), humans[1], 3}, galactic::ResumeGalaxy{}})), "child resume queued");
    expect(bool(game.step(executor)) && !game.child_paused() && game.battle()->completed_tick() == child_tick + 1,
        "one human resume releases only the tactical player hold");
    expect(game.galaxy().clock().galactic_frame == galaxy_frame, "galaxy remains frozen throughout child pause and resume");
}

void battle_context_hash() {
    const auto setup = eawr::campaign::build_synthetic_campaign(coop_campaign()).value();
    const auto record = conflict_record(setup);
    const auto content = battle_content(record);
    const eawr::sim::InlineExecutor executor;
    auto plain = GameSession::create(setup).value();
    expect(static_cast<bool>(plain.stage_battle(record, content, eawr::campaign::ScriptRequirement::none)), "context fixture stages");
    const auto original = plain.step(executor).value();
    for (int variant = 0; variant < 4; ++variant) {
        auto changed = record;
        if (variant == 0) changed.forces.front().destroy_after_tactical = true;
        if (variant == 1) changed.seats.front().player = 0;
        if (variant == 2) changed.forces.front().hero = true;
        if (variant == 3) changed.linked_mission_options = {1, 2, 3};
        auto game = GameSession::create(setup).value();
        game.set_state_hasher(std::make_shared<eawr::platform::ThreadStateHasher>());
        expect(static_cast<bool>(game.stage_battle(changed, content, eawr::campaign::ScriptRequirement::none)), "changed conflict context stages");
        const auto tick = game.step(executor).value();
        expect(tick.battle_state_hash.get() == original.battle_state_hash.get()
            && tick.galaxy->sha256() == original.galaxy->sha256(), "context changes leave both worlds identical");
        expect(tick.state_hash.get() != original.state_hash.get(), "game hash seals each authoritative conflict difference");
        expect(tick.state_hash.get() == game.state_sha256(), "asynchronous published hash agrees with direct context hashing");
    }
}

void container_result_and_invalid_allocator() {
    auto setup = eawr::campaign::build_synthetic_campaign(coop_campaign()).value();
    auto galaxy = galactic::GalacticSession::create(setup).value();
    const auto initial_hash = galaxy.state_sha256();
    expect(!galaxy.reconcile_battle(eawr::sim::invalid_entity_id, 1, 1), "return refuses the invalid allocator sentinel");
    expect(galaxy.state_sha256() == initial_hash, "invalid return leaves the galaxy frontier and allocator unchanged");
    auto publication = galactic::GalacticSession::create(setup).value();
    publication.append_outcome_events(setup.planets.front().id, 900, 1, 2);
    expect(static_cast<bool>(publication.reconcile_battle(publication.next_entity_id(), 5, 5))
        && publication.snapshot()->events().empty(), "battle return drops events left in the frozen entry snapshot");
    const galactic::GameCommand control{{5, setup.seats.front().seat_id, 1}, galactic::PauseGalaxy{}};
    expect(static_cast<bool>(publication.apply_session_controls(std::span(&control, 1))), "return-step control produces events");
    const auto event_count = publication.snapshot()->events().size();
    expect(event_count != 0 && static_cast<bool>(publication.reconcile_battle(publication.next_entity_id(), 6, 6))
        && publication.snapshot()->events().size() == event_count, "battle return preserves its current-step control events");
    for (auto& fleet : setup.fleets) if (fleet.owner == 2) fleet.members.front().type = 1001;
    auto record = conflict_record(setup);
    auto& force = *std::find_if(record.forces.begin(), record.forces.end(), [](const auto& row) { return row.owner == 2; });
    force.role = campaign::ForceRole::reinforcement; force.hero = true;
    const auto container = force.id;
    const auto craft_id = record.id + 1;
    constexpr tactical::TypeId craft_type = 9001;
    tactical::UnitState craft_unit; craft_unit.entity_id = craft_id; craft_unit.type_id = craft_type; craft_unit.owner = 2;
    record.tactical.units.push_back(craft_unit);
    record.tactical.squadrons = {{container, {craft_id}}};
    auto content = battle_content(record);
    std::erase_if(content.durability.profiles, [&](const auto& profile) { return profile.type_id == force.type; });
    tactical::DurabilityProfile hull; hull.type_id = craft_type; hull.max_hull = math::Fixed::from_integer(100).value();
    content.durability.profiles.push_back(hull);
    tactical::CraftProfile craft; craft.type_id = craft_type;
    craft.max_speed = math::Fixed::from_integer(10).value(); craft.min_speed = math::Fixed::from_integer(1).value();
    craft.rate_of_turn = craft.lift = craft.thrust = craft.roll_rate = craft.min_speed;
    content.motion.squadrons.craft = {craft};
    tactical::SquadronProfile team; team.type_id = force.type; team.members = {craft_type}; team.offsets = {{}};
    content.motion.squadrons.squadrons = {team};
    std::optional<campaign::BattleResult> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = GameSession::create(setup).value();
        const auto staged = game.stage_battle(record, content, eawr::campaign::ScriptRequirement::none);
        expect(static_cast<bool>(staged), "persistent squadron reserve stages with one craft");
        if (!staged) { std::cerr << staged.error().message << '\n'; return; }
        expect(static_cast<bool>(game.step(executor)), "persistent squadron enters");
        const auto hit = tactical_input(record, {{0, 1, 1}, {craft_id}, tactical::DamagePayload{math::Fixed::from_integer(1000).value()}});
        expect(static_cast<bool>(game.submit({{1, {1}, 1}, hit})), "last craft hit routes into the child");
        std::optional<campaign::BattleResult> result;
        for (int tick = 0; game.mode() == campaign::SessionMode::battle && tick < 20; ++tick) {
            auto stepped = game.step(executor);
            expect(static_cast<bool>(stepped), "persistent squadron battle steps");
            if (!stepped) { std::cerr << stepped.error().message << '\n'; return; }
            if (stepped.value().result) result = stepped.value().result;
        }
        expect(result.has_value(), "last craft loss ends the battle");
        if (!result) return;
        const auto row = std::find_if(result->forces.begin(), result->forces.end(), [container](const auto& value) { return value.id == container; });
        expect(row != result->forces.end() && row->disposition == campaign::ForceDisposition::destroyed
            && row->final_blow_player == 1 && row->hero_defeated, "empty reserve container returns destroyed with its killer and hero defeat");
        if (!reference) reference = result;
        else expect(result == reference, "container result agrees on every worker count");
    }
}

void child_scripts_and_failure() {
    const auto setup = eawr::campaign::build_synthetic_campaign(coop_campaign()).value();
    const auto record = conflict_record(setup);
    const auto content = battle_content(record);
    const eawr::sim::InlineExecutor executor;
    const auto scripts = [](const campaign::ConflictRecord& entry) {
        namespace auth = eawr::script::authoritative;
        auth::SessionConfig config; config.seed = campaign::child_seed(11, entry.id);
        auth::ModuleManifest manifest;
        auto added = manifest.add("child.lua", "Count = 0\nfunction Main() while true do Count = Count + 1 coroutine.yield(true) end end\nCreate_Thread('Main')\n");
        if (!added) return eawr::core::Result<auth::ScriptScheduler>::failure(added.error());
        auto host = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!host) return host;
        auto instance = host.value().create_instance(1, "child.lua");
        if (!instance) return eawr::core::Result<auth::ScriptScheduler>::failure(instance.error());
        return host;
    };
    auto game = GameSession::create(setup).value();
    auto plain = GameSession::create(setup).value();
    expect(static_cast<bool>(game.stage_battle(record, content, scripts(record).value())), "pinned scripts can be installed on the child");
    expect(static_cast<bool>(plain.stage_battle(record, content, eawr::campaign::ScriptRequirement::none)), "empty scheduler builds the same world");
    std::vector<std::string> hashes;
    for (int i = 0; i < 4; ++i) {
        hashes.push_back(game.step(executor).value().state_hash.get());
        expect(static_cast<bool>(plain.step(executor)), "plain child steps beside scripted child");
        expect(game.battle()->state_sha256() == plain.battle()->state_sha256(), "pure script state changes no tactical world state");
        expect(game.state_sha256() != plain.state_sha256(), "combined game hash seals the child script state");
    }
    auto replayed = GameSession::from_recording(game.recording(), [content](const campaign::ConflictRecord&) {
        return eawr::core::Result<tactical::TacticalContent>::success(content);
    }, scripts).value();
    for (const auto& hash : hashes) expect(replayed.step(executor).value().state_hash.get() == hash, "recorded child restores with its pinned script factory");

    auto failed = GameSession::create(setup).value();
    failed.set_result_applier([](galactic::GalacticSession&, const campaign::BattleResult&) -> eawr::core::Result<void> {
        throw std::runtime_error("synthetic return failure");
    });
    expect(static_cast<bool>(failed.stage_battle(record, content, eawr::campaign::ScriptRequirement::none)), "failure fixture stages");
    expect(static_cast<bool>(failed.step(executor)), "failure fixture enters battle");
    auto quit = tactical_input(record, {{0, 2, 1}, {}, tactical::QuitPayload{}});
    expect(static_cast<bool>(failed.submit({{1, {2}, 1}, quit})), "intentional quit goes through the typed battle route");
    auto ending = failed.step(executor);
    for (int i = 0; ending && i < 10; ++i) ending = failed.step(executor);
    expect(!ending && ending.error().code == galactic::diagnostic_codes::worker_failure, "return callback exception becomes a terminal diagnostic");
    expect(!failed.step(executor) && !failed.submit({{failed.completed_tick(), {1}, 1}, galactic::PauseGalaxy{}}), "failed session isolates every subsequent tick/input");
}

// A battle script's faults reach the galactic step's diagnostics, which the log and the degradation summary read: the
// same fault of several instances in one step is one line with their count, and the battle goes on.
void child_script_faults_reach_the_galactic_tick() {
    namespace auth = eawr::script::authoritative;
    const auto setup = eawr::campaign::build_synthetic_campaign(coop_campaign()).value();
    const auto record = conflict_record(setup);
    const auto content = battle_content(record);
    const eawr::sim::InlineExecutor executor;
    auth::SessionConfig config; config.seed = campaign::child_seed(11, record.id);
    auth::ModuleManifest manifest;
    expect(static_cast<bool>(manifest.add("child.lua",
        "function Main() error('synthetic lookup failure') end\nCreate_Thread('Main')\n")), "failing child module is admitted");
    auto host = auth::ScriptScheduler::create(config, std::move(manifest));
    expect(static_cast<bool>(host), "child script host is created");
    if (!host) return;
    expect(host.value().create_instance(1, "child.lua") && host.value().create_instance(2, "child.lua"), "two failing instances");
    auto game = GameSession::create(setup).value();
    expect(static_cast<bool>(game.stage_battle(record, content, std::move(host).value())), "failing scripts stage on the child");
    std::vector<eawr::core::Diagnostic> forwarded;
    for (int i = 0; i < 6; ++i) {
        auto tick = game.step(executor);
        expect(static_cast<bool>(tick), "a failing battle script never stops the galactic step");
        if (!tick) return;
        for (const auto& row : tick.value().diagnostics)
            if (row.message.find("synthetic lookup failure") != std::string::npos) forwarded.push_back(row);
    }
    expect(forwarded.size() == 1, "the battle script fault reaches the galactic step once");
    if (forwarded.size() != 1) return;
    expect(forwarded.front().code == "EAWR-SCRIPT-0211" && forwarded.front().severity == eawr::core::Severity::error
        && forwarded.front().message.starts_with("battle script at tick ")
        && forwarded.front().message.find("(2 instances)") != std::string::npos,
        "the forwarded line keeps the script error code and counts the instances that hit it");
}

namespace lockstep = eawr::testing::lockstep;
using Adapter = lockstep::GameSessionAdapter;
using LoopbackPeer = lockstep::Peer<Adapter>;
using Executors = std::array<const eawr::sim::PartitionExecutor*, 4>;

[[nodiscard]] std::vector<LoopbackPeer> loopback_peers(const galactic::GalacticSetup& setup,
    const std::vector<galactic::GameCommand>& commands, const std::size_t count, const Executors& executors) {
    const auto split = lockstep::split_by_issuer<Adapter>(commands, count);
    std::vector<LoopbackPeer> peers;
    for (std::size_t index = 0; index < count; ++index) {
        auto session = GameSession::create(setup).value();
        if (index != 0) session.set_state_hasher(std::make_shared<eawr::platform::ThreadStateHasher>());
        peers.push_back({std::move(session), executors[index % executors.size()], split[index],
            [](GameSession& game, std::uint64_t) { game.scramble_storage_for_testing(); }, {}});
    }
    return peers;
}

[[nodiscard]] std::vector<LoopbackPeer*> peer_pointers(std::vector<LoopbackPeer>& peers) {
    std::vector<LoopbackPeer*> pointers;
    for (auto& peer : peers) pointers.push_back(&peer);
    return pointers;
}

[[nodiscard]] std::vector<galactic::GameCommand> loopback_script(const galactic::GalacticSetup& setup) {
    constexpr std::uint64_t ticks = 95;
    auto commands = script(setup, ticks);
    // Every extra coop seat drives the same faction's fleet, with its own sequence stream.
    // Issuer grouping must use the seat, never collapse it to the owning player (ADR-020).
    for (const auto& seat : setup.seats) {
        if (seat.seat_id.value <= setup.players.size()) continue;
        for (std::uint64_t tick = 1; tick < ticks; tick += 7) {
            commands.push_back(orbit(tick, seat.seat_id, tick + 1, setup.fleets.front().id,
                setup.planets[(tick + seat.seat_id.value) % setup.planets.size()].id));
        }
    }
    commands.push_back({{11, {1}, 1000}, galactic::PauseGalaxy{}});
    commands.push_back({{14, {1}, 1001}, galactic::ResumeGalaxy{}});
    // Sequence numbers are monotonically increasing per seat across the whole script.
    std::sort(commands.begin(), commands.end(), [](const auto& left, const auto& right) { return left.key < right.key; });
    std::vector<std::uint64_t> sequence(setup.seats.back().seat_id.value + 1, 0);
    for (auto& command : commands) command.key.sequence = ++sequence[command.key.seat.value];
    return commands;
}

void game_session_loopback() {
    const eawr::sim::InlineExecutor one;
    const eawr::platform::ThreadWorkerAdapter two(2), four(4), eight(8);
    // The second peer uses four workers, as required by FT-06; eight peers cover every count.
    const Executors executors{&one, &four, &two, &eight};
    for (const bool coop : {false, true}) {
        auto campaign = coop_campaign();
        campaign.galaxy.coop_seat = coop;
        campaign.galaxy.debug_commands = true;
        auto setup = eawr::campaign::build_synthetic_campaign(campaign).value();
        if (coop) {
            // Eight human seats share one faction; the other factions retain their AI seats.
            for (std::uint32_t id = 5; id <= 10; ++id) {
                setup.seats.push_back({{id}, 1, galactic::SeatKind::human, id - 1, true, 1});
            }
        }
        const auto commands = loopback_script(setup);
        constexpr std::uint64_t ticks = 95; // final exchange is off the 30-tick cadence
        auto reference = GameSession::create(setup).value();
        for (const auto& command : commands) expect(static_cast<bool>(reference.submit(command)), "reference submit");
        for (std::uint64_t tick = 0; tick < ticks; ++tick) expect(static_cast<bool>(reference.step(one)), "reference step");
        const auto reference_hash = reference.state_sha256();
        const auto reference_bytes = Adapter::encoding(reference);
        for (const std::size_t count : {std::size_t{2}, lockstep::max_peers}) {
            for (const std::uint64_t delay : {0ULL, 3ULL, 9ULL}) {
                for (const bool held : {false, true}) {
                    for (const std::uint64_t every : {1ULL, 30ULL}) {
                        lockstep::Options options;
                        options.final_tick = ticks;
                        options.input_delay = delay;
                        options.compare_every = every;
                        options.hold_every = held ? 7 : 0;
                        options.hold_rounds = 5;
                        auto peers = loopback_peers(setup, commands, count, executors);
                        const auto report = lockstep::run(peer_pointers(peers), options);
                        const auto where = std::string(coop ? "coop" : "versus") + " peers=" + std::to_string(count)
                            + " D=" + std::to_string(delay) + " N=" + std::to_string(every)
                            + " held=" + std::to_string(held);
                        expect(report.agreed(), where + ": " + report.describe());
                        expect(report.completed_ticks == ticks && report.final_hash == reference_hash, where + ": final hash");
                        expect(report.exchanges == (ticks + every - 1) / every + 1, where + ": exchange count");
                        expect(report.batches == count * ticks, where + ": every peer seals every tick, including empty batches");
                        expect(report.remote_commands == commands.size() * (count - 1), where + ": commands delivered once");
                        if (held) expect(report.total_stalls() > 0, where + ": transport must stall");
                        for (const auto& peer : peers) {
                            expect(peer.session.record().commands == commands, where + ": complete canonical command record");
                            expect(Adapter::encoding(peer.session) == reference_bytes, where + ": final encoding");
                            expect(peer.session.galaxy().pending_command_count() == 0, where + ": no pending input");
                        }
                    }
                }
            }

            // A lost pause is a one-tick fault in input which first changes completed tick 12.
            lockstep::Options options;
            options.final_tick = ticks;
            auto peers = loopback_peers(setup, commands, count, executors);
            const auto target = count - 1;
            bool dropped = false;
            peers[target].on_receive = [&dropped](auto& batch, std::uint64_t, std::size_t) {
                std::erase_if(batch, [&dropped](const auto& command) {
                    if (!std::holds_alternative<galactic::PauseGalaxy>(command.payload)) return false;
                    dropped = true;
                    return true;
                });
            };
            const auto report = lockstep::run(peer_pointers(peers), options);
            expect(dropped && !report.error && report.divergence.has_value(), "lost pause: " + report.describe());
            if (report.divergence) {
                const auto& divergence = *report.divergence;
                expect(divergence.completed_tick == 12 && divergence.detected_at == 30 && divergence.peer == target,
                    "lost pause: exact completed tick, exchange and peer");
                const auto& left = divergence.encoding_reference;
                const auto& right = divergence.encoding_peer;
                const auto at = divergence.first_differing_byte;
                expect(!left.empty() && !right.empty() && left != right, "lost pause: both canonical encodings");
                expect(at <= std::min(left.size(), right.size())
                        && std::equal(left.begin(), left.begin() + static_cast<std::ptrdiff_t>(at), right.begin())
                        && (at == std::min(left.size(), right.size()) || left[at] != right[at]),
                    "lost pause: exact first differing byte");
                expect(divergence.hash_reference != divergence.hash_peer, "lost pause: distinct hashes");
            }
        }

        auto peers = loopback_peers(setup, {}, 2, executors);
        auto changed = setup;
        changed.seed += 1;
        peers[1].session = GameSession::create(changed).value();
        lockstep::Options options;
        options.final_tick = ticks;
        const auto mismatch = lockstep::run(peer_pointers(peers), options);
        expect(!mismatch.error && mismatch.divergence && mismatch.divergence->completed_tick == 0
                && mismatch.divergence->detected_at == 0 && mismatch.divergence->peer == 1,
            "setup mismatch: " + mismatch.describe());
    }
}

} // namespace

int case_galactic_game_session_tests() {
    {
        const auto setup = eawr::campaign::build_synthetic_campaign(coop_campaign()).value();
        auto game = GameSession::create(setup);
        // A missing stock factory is refused before any child world is staged.
        if (game) {
            campaign::GameSession::ConflictLayerServices services;
            expect(static_cast<bool>(game.value().install_conflict_layer(campaign::BattleLayer::space, std::move(services))), "stock layer installs once");
            const auto record = conflict_record(setup);
            const auto refused = game.value().stage_battle(record, battle_content(record));
            expect(!refused && refused.error().code == campaign::missing_conflict_scripts
                && refused.error().message == "conflict layer requires a script factory", "missing stock scripts have a named diagnostic and message");
            auto land = record; land.layer = campaign::BattleLayer::land;
            expect(static_cast<bool>(game.value().install_conflict_layer(campaign::BattleLayer::land, {})), "land layer installs independently");
            const auto land_refused = game.value().stage_battle(land, battle_content(land));
            expect(!land_refused && land_refused.error().code == campaign::missing_conflict_scripts
                && land_refused.error().message == refused.error().message, "land layer has the same required-script refusal");
            expect(!game.value().install_conflict_layer(campaign::BattleLayer::space, {}), "stock layer cannot be replaced");
            expect(!game.value().battle(), "refusal creates no child");
        }
        expect(static_cast<bool>(game), "script requirement fixture creates");
        auto composed = GameSession::create(setup).value();
        auto record = conflict_record(setup);
        const auto queries = composed.conflict_parent_queries(campaign::BattleLayer::space);
        std::size_t factory_calls{};
        campaign::GameSession::ConflictLayerServices services;
        services.scripts = [&, queries](const auto& conflict) {
            ++factory_calls;
            const auto query = queries(conflict);
            expect(query && query("parent", 1) == eawr::script::numeric::LuaNumber{7}, "parent queries augment the installed factory");
            eawr::script::authoritative::SessionConfig config;
            config.seed = campaign::child_seed(setup.seed, conflict.id);
            return eawr::script::authoritative::ScriptScheduler::create(config, {});
        };
        expect(static_cast<bool>(composed.install_conflict_layer(campaign::BattleLayer::space, std::move(services))), "scripted layer installs");
        expect(static_cast<bool>(composed.add_conflict_parent_queries(campaign::BattleLayer::space, [](const auto&) {
            return campaign::GalacticParentQuery([](auto, auto) { return std::optional<eawr::script::numeric::LuaNumber>{7}; });
        })), "parent query binding adds after the factory install");
        expect(static_cast<bool>(composed.stage_battle(record, battle_content(record))), "composed stock factory stages");
        expect(factory_calls == 1, "parent binding preserves the original script factory");
    }
    synthetic_campaigns();
    routing_and_hash();
    hash_policy_on_demand();
    allocator_extension();
    tactical_nesting();
    story_locks_reach_the_battle();
    story_retreat_blocks_reach_the_battle();
    story_switches_outlive_their_battle();
    space_battle_loads_its_plot();
    story_battle_clicks_follow_their_player();
    story_battle_notices_survive_a_save();
    story_event_rewards_keep_the_scripts_order();
    battle_plots_keep_their_player();
    story_battle_control_switches();
    object_script_story_events_reach_the_plot();
    battle_plot_first_service_is_the_first_tick();
    story_battle_script_reads_its_plots_flag();
    campaign_battle_debug_permission();
    multiplayer_boolean_pause_and_child();
    battle_context_hash();
    container_result_and_invalid_allocator();
    child_scripts_and_failure();
    child_script_faults_reach_the_galactic_tick();
    game_session_loopback();
    if (failures != 0) {
        std::cerr << failures << " game session check(s) failed\n";
        return 1;
    }
    std::cout << "game session contracts passed\n";
    return 0;
}
