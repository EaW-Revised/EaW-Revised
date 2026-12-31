#include "eawr/checkpoint/skirmish.hpp"
#include "eawr/checkpoint/tactical.hpp"
#include "eawr/core/object_type_crc.hpp"
#include "eawr/core/tick_profile.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/platform/live_session.hpp"
#include "eawr/platform/tactical_feed.hpp"
#include "eawr/presentation/console/battle.hpp"
#include "eawr/presentation/live/land_ground.hpp"
#include "eawr/presentation/ui/battle_results.hpp"
#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/presentation/ui/pads.hpp"
#include "eawr/sim/galactic/synthetic.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"
#include "eawr/sim/tactical/motion.hpp"
#include "eawr/skirmish/land_fog.hpp"
#include "eawr/skirmish/land_terrain.hpp"
#include "eawr/vfs/vfs.hpp"
#include "land_test_support.hpp"
#include "../support/env.hpp"
#include "../support/reverse_partition_executor.hpp"
#include "../../src/sim/tactical/checkpoint_fields_internal.hpp"
#include "../../src/sim/tactical/land_checkpoint_fields_internal.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>

namespace {
using namespace eawr;
using namespace sim::tactical;
using namespace land_test;
using Bytes = std::vector<std::uint8_t>;
testing::Checker checks;
void expect(bool ok, const char* message) { checks.check(ok, message, std::cerr); }
template <class T> T take(core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}
void must(core::Result<void> result) { if (!result) throw std::runtime_error(result.error().message); }

TacticalContent content(std::shared_ptr<const LandTerrain> terrain, std::size_t member_count = 3, Fixed turn_rate = whole(2)) {
    TacticalContent result;
    result.domain = BattleDomain::land; result.land_terrain = std::move(terrain);
    result.land.clear_bit = clear;
    result.land.contacts = {4096, 1, Fixed::from_ratio(1, 3).value(), whole(1)};
    LandCompanyBinding binding;
    binding.type = 11; binding.company.id = "synthetic-company";
    binding.company.team_max_speed = whole(60); binding.company.max_squad_size = static_cast<std::uint32_t>(member_count);
    binding.company.team_collision_class = units::LandCollisionGroup::infantry; // WLPA-82: the container's class makes the squad a body
    binding.effective_team_max_speed = whole(60);
    binding.formation_spacing = Fixed::from_ratio(1, 5).value();
    for (std::size_t i = 0; i < member_count; ++i) {
        units::LandCompanyMember member;
        member.type = "synthetic-member"; member.kind = units::LandObjectKind::infantry;
        member.create_team = true; member.movement_class = "walker"; member.max_speed = whole(80);
        member.locomotor = "synthetic-walking";
        binding.company.members.push_back(member);
        binding.members.push_back({12, {whole(80), whole(120), whole(150), turn_rate, whole(1), false, eawr::units::LandCollisionGroup::infantry}, 0, {}, {}, {}});
    }
    result.land.companies.push_back(std::move(binding));
    return result;
}

TacticalSetup setup() {
    TacticalSetup result;
    result.domain = BattleDomain::land;
    result.seed = 49;
    result.content_identity[0] = 7;
    result.players = {{1, 1, 1, player_flag_commandable}, {2, 2, 2, player_flag_commandable}};
    for (sim::EntityId id = 1; id <= 4; ++id) {
        UnitState unit;
        unit.entity_id = id; unit.type_id = 11; unit.owner = id <= 2 ? 1U : 2U;
        unit.position = {whole(60), whole(80 + static_cast<std::int64_t>(id) * 100), {}};
        result.units.push_back(unit);
    }
    return result;
}

Bytes checkpoint_bytes(const TacticalSession& session);
PlayerCommand end_battle(std::uint64_t tick, std::uint64_t sequence, PlayerId winner) {
    return {{tick, 1, sequence}, {}, BattleCheatPayload{BattleCheatKind::end_battle, winner, 0},
        {}, CommandOrigin::ordinary, true};
}

std::optional<session_detail::LandDominationHold> saved_hold(const TacticalSession& game) {
    const auto bytes = take(game.save_land_checkpoint_state());
    checkpoint_detail::Reader in(bytes);
    std::uint16_t id{}, version{};
    std::array<std::uint8_t, 32> terrain{};
    std::uint32_t clear_bit{};
    std::optional<session_detail::LandDominationHold> hold;
    in(id, version, terrain, clear_bit, hold);
    return hold;
}

void victory_contracts() {
    auto input = setup();
    input.units.resize(2);
    input.units[0].position = {whole(100), whole(100), {}};
    input.units[1].owner = 2;
    input.units[1].position = {whole(190), whole(100), {}};
    auto field = make_field(std::vector<std::string>(40, std::string(64, '.')));
    auto rules = content(field.terrain, 1);
    rules.victory.condition = VictoryCondition::all_enemy_units_destroyed;
    rules.victory.relevant_types = {11};
    rules.victory.contenders = {1, 2};
    rules.victory.controlled_players = {1, 2};
    rules.victory.installed_players = {1, 2};
    DamageRules damage;
    damage.shield_recharge_frames = 30; damage.damage_types = 1; damage.armor_types = 1;
    damage.armor_mods = {whole(1)}; rules.durability.damage = damage;
    DurabilityProfile health;
    health.type_id = 12; health.max_hull = whole(4); health.allow_diminishing_firepower = false;
    rules.durability.profiles.push_back(health);
    CombatProfile gun;
    gun.type_id = 12; gun.max_attack_distance = whole(150); gun.living_projectile_collision = true;
    gun.collision = CollisionBox{{whole(-2), whole(-2), whole(-2)}, {whole(2), whole(2), whole(4)}};
    WeaponProfile weapon;
    weapon.range = whole(150); weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 100;
    weapon.pulse_count = 1;
    ShotProfile shot; shot.damage = whole(4); shot.speed = whole(4); shot.max_travel = whole(500);
    weapon.shot = shot; gun.weapons.push_back(weapon); rules.combat.profiles.push_back(gun);
    rules.combat.footprints.push_back({12, whole(2), whole(2), whole(2)});
    std::vector<std::string> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        auto session = take(TacticalSession::create(input, rules));
        must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        must(session.submit({{0, 2, 1}, {2}, AttackPayload{1}}));
        std::vector<std::string> hashes;
        bool restored = false;
        for (int frame = 0; frame < 300; ++frame) {
            const bool kept = frame % 50 == 0;
            session.set_state_bytes_kept(kept);
            const auto tick = take(session.step(executor));
            hashes.push_back(tick.state_sha256);
            // #7556: a land tick hands out the encoding its hash came from, only when asked.
            expect(kept == static_cast<bool>(tick.state_bytes) && (!kept || *tick.state_bytes == session.canonical_state_bytes()),
                "a land tick's kept encoding is the canonical state");
            if (session.outcome() && !restored) {
                const auto bytes = checkpoint_bytes(session);
                auto loaded = take(checkpoint::load_tactical_checkpoint(bytes,
                    checkpoint::tactical_identities(input.content_identity),
                    [&rules](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, rules); }, executor));
                session = std::move(loaded.session);
                expect(checkpoint_bytes(session) == bytes, "pending land victory restores exactly");
                restored = true;
            }
        }
        expect(restored && session.outcome() && session.outcome()->winner >= 1 && session.outcome()->winner <= 2
            && session.outcome()->end_tick <= session.completed_tick(), "mutual fire retains the first winner through battle end");
        if (reference.empty()) reference = std::move(hashes);
        else expect(hashes == reference, "land victory digests agree on 1/2/4/8 workers");
    }
    // One unarmed enemy and a distant allied component exercise the LC-70 relationship filter.
    input.players.push_back({3, 1, 3, player_flag_commandable});
    input.units[1].type_id = 22;
    UnitState ally = input.units[0]; ally.entity_id = 3; ally.owner = 3;
    ally.position = {whole(500), whole(500), {}}; input.units.push_back(ally);
    rules.land.static_objects.push_back(22);
    LandOccupation target_occupation; target_occupation.object = 2;
    rules.land.occupations.push_back(target_occupation);
    auto target_health = health; target_health.type_id = 22; rules.durability.profiles.push_back(target_health);
    auto target_body = gun; target_body.type_id = 22; target_body.weapons.clear();
    rules.combat.profiles.push_back(target_body);
    rules.combat.footprints.push_back({22, whole(2), whole(2), whole(2)});
    rules.victory.condition = VictoryCondition::enemy_base_components_destroyed;
    rules.victory.starbase_types = {11, 22};
    rules.victory.contenders = {1, 2, 3}; rules.victory.controlled_players = {1, 2, 3};
    rules.victory.installed_players = {1, 2, 3};
    sim::InlineExecutor executor;
    input.debug_permitted = true;
    auto base = take(TacticalSession::create(input, rules));
    expect(players_allied(base.snapshot()->players(), 1, 3)
        && players_hostile(base.snapshot()->players(), 1, 2), "LC-70 fixture has the intended player relationships");
    expect(!base.outcome(), "LC-70 is event driven at battle start");
    must(base.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    must(base.submit({{0, 2, 1}, {}, BeaconPayload{}}));
    bool target_destroyed = false;
    for (int frame = 0; frame < 180 && !base.outcome(); ++frame) {
        const auto step = take(base.step(executor));
        if (frame == 0) expect(!step.snapshot->events().empty() && step.snapshot->events().front() ==
            Event{0, EventKind::order_rejected, 2, 1, sim::invalid_entity_id, OrderKind::beacon, RejectReason::beacon_unavailable},
            "an ordinary combat frame retains the beacon refusal before the impact journal");
        for (const auto& event : step.snapshot->events())
            target_destroyed |= event.kind == EventKind::unit_destroyed && event.unit == 2;
    }
    expect(target_destroyed && base.outcome() && base.outcome()->winner == 1 && base.unit_state(3),
        "last enemy component ends battle while an allied component remains");
    const auto now = base.completed_tick();
    if (now == 0) throw std::runtime_error("missing destruction tick");
    // LC-71: repeat the same attack with a capturable target. Removal
    // either leaves a point held only by our ally, or empties the set.
    for (const bool keep_ally : {false, true}) {
        auto battle = input;
        auto points = rules;
        battle.players.push_back({4, 4, 4, 0});
        points.economy.pads.neutral = 4;
        points.economy.pads.capture = {{22, whole(10), {}, {1, 2, 3}, true}};
        points.victory.condition = VictoryCondition::control_point_domination;
        points.victory.starbase_types = {22};
        points.land.domination_services = 60;
        if (keep_ally) {
            battle.units.back().type_id = 22;
            auto occupation = target_occupation;
            occupation.object = 3;
            points.land.occupations.push_back(occupation);
        }
        auto game = take(TacticalSession::create(battle, points));
        must(game.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        for (int frame = 0; frame < 180 && game.unit_state(2); ++frame) take(game.step(executor));
        expect(!game.unit_state(2), "LC-71 the enemy point was removed");
        expect(!game.outcome() && !saved_hold(game), "LC-71 removal alone cannot arm even if an allied point remains");
        if (keep_ally) continue;

        // Now let the first squad capture the sole point before an enemy destroys it.
        battle.units[1].owner = 4;
        battle.units[2].owner = 2;
        // Land attack orders do not chase. Stand 120 from the point (outside 105,
        // inside 150) and 210 from the captor so the squads cannot trade fire.
        battle.units[2].position = {whole(310), whole(100), {}};
        points.economy.pads.capture.front().radius = whole(105);
        auto active = take(TacticalSession::create(battle, points));
        for (int i = 0; i < 3; ++i) take(active.step(executor));
        const auto neutral = active.unit_state(2);
        expect(neutral && neutral->owner == 4 && !saved_hold(active), "LC-71 no hold before neutral capture");
        const auto capture = take(active.step(executor));
        expect(std::ranges::count(capture.snapshot->events(), Event{3, EventKind::pad_captured, 1, 4, 2}) == 1,
            "LC-71 player 1 captures point 2 from neutral on tick 3");
        const auto captured = active.unit_state(2);
        expect(captured && captured->owner == 1, "LC-71 the captor owns the sole point");
        expect(saved_hold(active) == session_detail::LandDominationHold{1, 59}, "LC-71 the sole point arms");
        expect(!active.outcome(), "LC-71 capture starts a hold without deciding victory");

        must(active.submit({{4, 2, 1}, {3}, AttackPayload{2}}));
        bool fired = false, hit = false;
        constexpr std::uint64_t expiry = 3 + 59;
        for (std::uint64_t frame = 4; frame < expiry; ++frame) {
            const auto step = take(active.step(executor));
            if (frame == 4) {
                const auto shooter = active.unit_state(5); // Squad 3's single armed member.
                expect(shooter && shooter->owner == 2 && shooter->type_id == 12
                    && shooter->order.kind == OrderKind::attack && shooter->order.target == 2,
                    "LC-71 player 2's member receives the attack on the captured point");
            }
            for (const auto& event : step.snapshot->combat_events()) {
                if (event.shooter != 5 || event.target != 2) continue;
                if (event.kind == CombatEventKind::weapon_fired) fired = true;
                if (event.kind == CombatEventKind::projectile_hit) {
                    expect(fired && !hit, "LC-71 a single impact follows enemy fire");
                    expect(std::ranges::count(step.snapshot->events(), Event{frame, EventKind::unit_destroyed, 1, 0, 2}) == 1,
                        "LC-71 the hit destroys player 1's point on the impact tick");
                    hit = true;
                }
            }
            const auto point = active.unit_state(2);
            expect(hit ? !point : point && point->owner == 1, "LC-71 the point leaves play only on impact");
            expect(!active.outcome(), "LC-71 no victory before expiry");
            expect(saved_hold(active) == session_detail::LandDominationHold{1, static_cast<std::int64_t>(expiry - frame)},
                "LC-71 the original hold counts down to one even after removal");
        }
        expect(fired, "LC-71 the enemy fired at the captured point");
        expect(hit, "LC-71 the enemy shot hit before expiry");
        expect(!active.unit_state(2), "LC-71 the sole point was destroyed before expiry");
        const auto expired = take(active.step(executor));
        expect(!active.unit_state(2), "LC-71 the roster stays empty at expiry");
        expect(!active.outcome(), "LC-71 an empty roster defeats expiry");
        expect(!saved_hold(active), "LC-71 failed expiry clears the hold");
        expect(std::ranges::none_of(expired.snapshot->events(), [](const Event& e) { return e.kind == EventKind::victory; }),
            "LC-71 failed expiry publishes no victory");
    }
    expect(base.outcome() && base.outcome()->end_tick > now, "the natural victory countdown is still running");
    must(base.submit(end_battle(now, 2, 2)));
    take(base.step(executor));
    expect(base.outcome() && base.outcome()->winner == 2 && base.outcome()->end_tick == now
            && base.outcome()->condition == VictoryCondition::enemy_base_components_destroyed,
        "endbattle replaces a countdown and keeps the configured victory condition");
    // Repeat the shot with a decision on the destruction tick itself. Keep the death but publish only the typed winner.
    auto collision = take(TacticalSession::create(input, rules));
    must(collision.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    must(collision.submit(end_battle(now - 1, 2, 2)));
    while (collision.completed_tick() < now) take(collision.step(executor));
    const auto events = collision.snapshot()->events();
    expect(collision.outcome() && collision.outcome()->winner == 2 && collision.outcome()->end_tick == now - 1
        && std::any_of(events.begin(), events.end(), [](const Event& e) { return e.kind == EventKind::unit_destroyed && e.unit == 2; })
        && std::count_if(events.begin(), events.end(), [](const Event& e) { return e.kind == EventKind::victory; }) == 1
        && events.back() == Event{now - 1, EventKind::victory, 2}, "the component loss cannot publish a competing winner");
    // WBF-43: quit on the destruction frame, during the countdown, and exactly at maturity.
    auto quitting = rules;
    quitting.victory.humans = {1};
    quitting.victory.countdown_frames = 2;
    const auto destruction = now - 1;
    const auto maturity = destruction + quitting.victory.countdown_frames;
    for (const auto when : {destruction, now, maturity}) {
        auto battle = take(TacticalSession::create(input, quitting));
        must(battle.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        must(battle.submit({{when, 1, 2}, {}, QuitPayload{}}));
        while (battle.completed_tick() <= when) take(battle.step(executor));
        const auto final = battle.snapshot();
        const auto expected = when == maturity
            ? BattleOutcome{VictoryCondition::enemy_base_components_destroyed, 1, 1, destruction, 2, maturity}
            : BattleOutcome{VictoryCondition::intentional_quit, 2, 2, when, sim::invalid_entity_id, when + 1};
        expect(final->outcome() == expected && final->quits().size() == 1 && !battle.unit_state(2)
            && !final->events().empty() && final->events().front() == Event{when, EventKind::player_quit, 1, 2}
            && std::none_of(final->events().begin(), final->events().end(),
                [](const Event& e) { return e.kind == EventKind::victory; }),
            "WBF-43 retains the kill, replaces only a pending winner and emits no competing victory");
    }
    rules.victory.starbase_types.clear();
    auto no_components = take(TacticalSession::create(input, rules));
    must(no_components.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    for (int frame = 0; frame < 180; ++frame) take(no_components.step(executor));
    expect(!no_components.outcome(), "LC-70 never ends a component-free map at start or on unrelated deaths");
}

void commands(TacticalSession& session) {
    for (std::uint32_t player = 1; player <= 2; ++player) {
        const auto first = static_cast<sim::EntityId>((player - 1) * 2 + 1);
        for (sim::EntityId id = first; id < first + 2; ++id)
            must(session.submit({{0, player, id}, {id}, MovePayload{{whole(620), whole(80 + static_cast<std::int64_t>(id) * 100), {}}}}));
        must(session.submit({{75, player, 10}, {first}, StopPayload{}}));
        must(session.submit({{90, player, 11}, {first}, MovePayload{{whole(620), whole(80 + static_cast<std::int64_t>(first) * 100), {}}}}));
    }
}

Bytes checkpoint_bytes(const TacticalSession& session) {
    return take(checkpoint::save_tactical_checkpoint(session, session.pending_commands(),
        checkpoint::default_seats(session.record().setup), checkpoint::tactical_identities(session.record().setup.content_identity)));
}
checkpoint::TacticalSessionFactory factory(const TacticalContent& tables) {
    return [&tables](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, tables); };
}

void land_quit_contracts() {
    auto initial = setup();
    initial.players[0].team_id = 2; // The first player is an ally of the local player in slot 2.
    initial.players.push_back({3, 7, 3, player_flag_commandable});
    initial.players.push_back({4, 8, 4, 0});
    initial.units.front().owner = 3;
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    auto tables = content(field.terrain);
    auto& rules = tables.victory;
    rules.condition = VictoryCondition::all_enemy_units_destroyed;
    rules.contenders = rules.controlled_players = {1, 2, 3};
    rules.installed_players = {1, 2, 3, 4};
    rules.humans = {2};
    const PlayerCommand quit{{1, 2, 1}, {}, QuitPayload{}};
    auto invalid = take(TacticalSession::create(initial, tables));
    expect(!invalid.submit({{1, 1, 0}, {}, QuitPayload{}}) && !invalid.submit({{1, 4, 0}, {}, QuitPayload{}})
        && !invalid.submit({{1, 2, 0}, {3}, QuitPayload{}})
        && !invalid.submit({{1, 2, 0}, {}, QuitPayload{}, {}, CommandOrigin::engine})
        && !invalid.submit({{1, 2, 0}, {}, QuitPayload{}, {2}, CommandOrigin::seat})
        && !invalid.submit({{1, 2, 0}, {}, QuitPayload{}, {2}})
        && !invalid.submit_human({{2}, 2}, {{1, {2}, 0}, 2, {}, QuitPayload{}}, 0)
        && !invalid.submit({{1, 2, 0}, {}, RetreatPayload{}}) && invalid.pending_commands().empty(),
        "land quit refuses AI, scenery, units, engine, seats and retreat before recording");
    auto restricted = initial;
    restricted.debug_permitted = true;
    auto debug = take(TacticalSession::create(restricted, tables));
    expect(!debug.submit({{1, 2, 0}, {}, QuitPayload{}, {}, CommandOrigin::ordinary, true}),
        "debug permission cannot wrap a land quit");
    restricted.departure_policy = MultiplayerDeparturePolicy{{1, 2}};
    expect(!take(TacticalSession::create(restricted, tables)).submit(quit), "network policy excludes local land quit");
    restricted = initial;
    restricted.players[2].team_id = 2;
    expect(!take(TacticalSession::create(restricted, tables)).submit(quit), "no enemy means no invented land quit winner");
    auto other_lobby = tables;
    other_lobby.victory.humans = {1};
    expect(!TacticalSession::from_replay({initial, 2, {quit}}, other_lobby),
        "land replay needs the original issuer's human lobby metadata");

    const BattleOutcome wanted{VictoryCondition::intentional_quit, 3, 7, 1, sim::invalid_entity_id, 2};
    const auto identities = checkpoint::tactical_identities(initial.content_identity);
    const auto run_quit = [&](const sim::PartitionExecutor& executor) {
        auto game = take(TacticalSession::create(initial, tables));
        auto& state = checkpoint_detail::Access::state_for_testing(game);
        // Summon, deployment and unhosted special attack all mature on the quit tick.
        for (const auto kind : {AbilityKind::summon, AbilityKind::deploy_troopers, AbilityKind::none})
            state.land->ongoing_effects.emplace_back(session_detail::LandCharge{
                2, 21, {}, {}, session_detail::ChargeTrigger::timer, 0, 1, 1, {}, kind, 3});
        must(game.submit({{1, 2, 0}, {}, BeaconPayload{}}));
        must(game.submit(quit));
        must(game.submit({{1, 2, 2}, {}, QuitPayload{}}));
        take(game.step(executor));
        expect(!game.outcome() && game.snapshot()->quits().empty(), "a queued quit waits for its command tick");
        auto resumed = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(game), identities, factory(tables), executor));
        const auto step = take(game.step(executor));
        const auto restored = take(resumed.session.step(executor));
        const auto events = step.snapshot->events();
        expect(events.size() == 3 && events[0].order == OrderKind::beacon
            && events[1] == Event{1, EventKind::player_quit, 2, 1}
            && events[2] == Event{1, EventKind::order_rejected, 2, 2, sim::invalid_entity_id,
                OrderKind::intentional_quit, RejectReason::battle_decided}
            && step.snapshot->quits().size() == 1 && step.snapshot->quits().front() == PlayerQuit{2, 1}
            && step.snapshot->outcome() == wanted && step.completed_tick == wanted.end_tick,
            "WBF-48 publishes a single ordered departure and refuses a duplicate");
        const auto saved = checkpoint_bytes(game);
        auto loaded = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(tables), executor));
        expect(restored.state_sha256 == step.state_sha256 && restored.snapshot->canonical_bytes() == step.snapshot->canonical_bytes()
            && checkpoint_bytes(resumed.session) == saved
            && loaded.session.outcome() == wanted && checkpoint_bytes(loaded.session) == saved,
            "pending and terminal land quits restore exactly");
        const auto replay = take(parse_replay(take(write_replay(game.record()))));
        auto playback = take(TacticalSession::from_replay(replay, tables));
        while (playback.completed_tick() < replay.final_tick_count) take(playback.step(executor));
        expect(checkpoint_bytes(playback) == saved && replay.commands.size() == 3 && replay.commands[1] == quit,
            "opcode 16 retains the issuer, sequence, rejected duplicate and final land state");
        must(loaded.session.submit({{2, 2, 3}, {3}, StopPayload{}}));
        const auto later = take(loaded.session.step(executor));
        expect(later.snapshot->events().size() == 1 && later.snapshot->events().front().kind == EventKind::order_rejected
            && later.snapshot->outcome() == wanted, "the departing player is inactive after end-frame");
        return saved;
    };
    const auto reference = run_quit(sim::InlineExecutor{});
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        expect(run_quit(threads) == reference, "land quit checkpoint agrees on 1/2/4/8 workers");
    }

    // The setup screen marks unattended opponents human. Only the selected player's HUD may quit.
    namespace ui = presentation::ui;
    for (const bool unattended : {false, true}) {
        if (unattended) rules.humans = rules.controlled_players;
        const auto drive = [&](std::optional<PlayerId> local) {
            ui::CommandScheduler scheduler{2};
            platform::LiveSession::Options options;
            options.pacing = platform::LiveSession::Pacing::driven;
            options.initially_paused = true;
            options.local_land_player = local;
            if (!local) options.land_landing_player = 2; // Private landing visibility grants no commands.
            options.command_source = [&](std::uint64_t tick) { return scheduler.take(tick); };
            auto live = take(platform::LiveSession::start(initial, tables, options));
            const auto before = live->frame().latest->instances().size();
            ui::TacticalIntent intent;
            intent.verb = ui::TacticalVerb::intentional_quit;
            intent.origin = ui::CommandOrigin::hud_button;
            must(scheduler.issue(intent));
            live->advance_to(scheduler.open_tick() + 1U);
            expect(live->completed_tick() == 0, "paused land quit waits for resume");
            live->set_paused(false);
            if (!live->wait_for(1, std::chrono::seconds(30))) throw std::runtime_error("land quit did not resume");
            live->stop();
            const auto final = live->frame().latest;
            const auto log = live->record();
            if (local != PlayerId{2}) {
                expect(!live->failure() && live->rejected_orders().size() == 1 && log.commands.empty()
                    && !final->outcome() && final->quits().empty(), "a spectator or another human cannot quit for slot 2");
                return;
            }
            const BattleOutcome immediate{VictoryCondition::intentional_quit, 3, 7, 0, sim::invalid_entity_id, 1};
            expect(!live->failure() && live->rejected_orders().empty() && final->outcome() == immediate
                && final->instances().size() == before && final->losses().empty() && final->debug_use() == DebugUse{}
                && final->events().size() == 1 && final->events().front() == Event{0, EventKind::player_quit, 2, 0}
                && log.commands == std::vector<PlayerCommand>{{{0, 2, 0}, {}, QuitPayload{}}}
                && log.final_tick_count == immediate.end_tick, "the local HUD quit publishes an enemy win with survivors intact");
            const auto replay = take(parse_replay(take(write_replay(log))));
            const auto hashes = take(platform::headless_tick_hashes(replay, tables));
            options.command_source = {};
            options.local_land_player.reset();
            options.initially_paused = false;
            auto playback = take(platform::LiveSession::start(replay, tables, options));
            playback->advance_to(1);
            if (!playback->wait_for(1, std::chrono::seconds(30))) throw std::runtime_error("land quit playback stalled");
            playback->stop();
            expect(playback->frame().latest->canonical_bytes() == final->canonical_bytes() && playback->rejected_orders().empty()
                && hashes == live->tick_hashes() && hashes == playback->tick_hashes(),
                "live and headless playback reproduce the departure without local command authority");
        };
        drive(2);
        if (unattended) { drive(1); drive(std::nullopt); }
    }
}

void end_battle_contracts() {
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    const auto tables = content(field.terrain);
    auto initial = setup();
    initial.players[1].team_id = 7;
    auto locked = take(TacticalSession::create(initial, tables));
    expect(!locked.submit(end_battle(0, 1, 2)), "endbattle needs the battle's debug permission");
    initial.debug_permitted = true;
    auto restricted = initial;
    restricted.departure_policy.emplace();
    expect(!validate_command_provenance(end_battle(0, 1, 2), restricted), "a multiplayer policy excludes land endbattle");
    restricted = initial;
    restricted.campaign.emplace();
    expect(!validate_command_provenance(end_battle(0, 1, 2), restricted), "a campaign cannot admit land endbattle");
    restricted = initial;
    restricted.controllers.emplace();
    auto engine = end_battle(0, 1, 2);
    engine.origin = CommandOrigin::engine;
    expect(!validate_command_provenance(engine, restricted), "a controller policy cannot admit land endbattle as an engine command");
    restricted = initial;
    auto& slots = restricted.skirmish.emplace().slots;
    slots.resize(2);
    slots[0].player = 1;
    slots[1].player = 2;
    slots[1].human = true;
    expect(!validate_command_provenance(end_battle(0, 1, 2), restricted), "an AI cannot issue a land decision");
    slots[0].human = true;
    expect(!validate_command_provenance(end_battle(0, 1, 2), restricted), "multiple humans exclude land decisions");
    slots[1].human = false;
    expect(static_cast<bool>(validate_command_provenance(end_battle(0, 1, 2), restricted)), "the local human can choose an AI winner");
    auto invalid = take(TacticalSession::create(initial, tables));
    auto unwrapped = end_battle(0, 1, 2);
    unwrapped.debug = false;
    auto with_unit = end_battle(0, 1, 2);
    with_unit.units = {1};
    auto with_type = end_battle(0, 1, 2);
    std::get<BattleCheatPayload>(with_type.payload).type = 11;
    auto destructive = end_battle(0, 1, 2);
    std::get<BattleCheatPayload>(destructive.payload).kind = BattleCheatKind::victory;
    expect(!invalid.submit(unwrapped) && !invalid.submit(end_battle(0, 1, 3))
            && !invalid.submit(with_unit) && !invalid.submit(with_type) && !invalid.submit(destructive)
            && invalid.pending_commands().empty(),
        "land refuses unwrapped orders, absent winners, units, nonzero types and destructive victory before recording");

    const auto identities = checkpoint::tactical_identities(initial.content_identity);
    const sim::InlineExecutor serial;
    const PlayerCommand move{{0, 2, 1}, {3}, MovePayload{{whole(620), whole(380), {}}}};
    const PlayerCommand stop{{1, 2, 2}, {3}, StopPayload{}};
    auto control = take(TacticalSession::create(initial, tables));
    must(control.submit(move));
    must(control.submit(stop));
    take(control.step(serial));
    take(control.step(serial));
    const auto stopped = control.units();
    const auto decide = [&](PlayerId winner, const sim::PartitionExecutor& executor) {
        auto session = take(TacticalSession::create(initial, tables));
        must(session.submit(move));
        must(session.submit(stop));
        must(session.submit(end_battle(1, 1, winner)));
        must(session.submit(end_battle(1, 2, 3U - winner)));
        take(session.step(executor));
        expect(!session.outcome(), "a queued endbattle waits for its tick");
        auto restored = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(session), identities, factory(tables), executor));
        auto& game = restored.session;
        const auto step = take(game.step(executor));
        const BattleOutcome wanted{VictoryCondition::all_enemy_units_destroyed, winner,
            winner == 1 ? 1U : 7U, 1, sim::invalid_entity_id, 1};
        expect(game.outcome() == wanted && step.snapshot->outcome() == wanted && game.units() == stopped,
            "endbattle names the winning team immediately and preserves the same-tick stop and both rosters");
        const auto results = presentation::ui::battle_results(*step.snapshot, 1, [](TypeId) {
            return presentation::ui::ResultType{"member", true, false, {}, 0.0};
        });
        expect(results.cheats_used && step.snapshot->losses().empty() && results.totals[0] == 0 && results.totals[1] == 0,
            "results mark the debug decision without counting survivors as losses");
        const auto events = step.snapshot->events();
        expect(std::count_if(events.begin(), events.end(), [](const Event& e) { return e.kind == EventKind::victory; }) == 1
                && events.back() == Event{1, EventKind::victory, winner}
                && std::find(events.begin(), events.end(), Event{1, EventKind::order_rejected, 1, 2,
                    sim::invalid_entity_id, OrderKind::battle_cheat, RejectReason::battle_decided}) != events.end(),
            "only the first decision wins and the conflicting command has its own refusal");
        const auto records = game.debug_use_records(0);
        expect(records.size() == 2 && records[0].player == 1 && records[0].verb == "endbattle"
                && records[0].accepted && !records[1].accepted, "the ledger distinguishes the issuer from the winner and records refusal");
        const auto saved = checkpoint_bytes(game);
        auto loaded = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(tables), executor));
        expect(loaded.session.outcome() == wanted && checkpoint_bytes(loaded.session) == saved,
            "the terminal decision restores byte for byte");
        must(loaded.session.submit(end_battle(2, 3, 3U - winner)));
        const auto retry = take(loaded.session.step(executor));
        const auto later = loaded.session.debug_use_records(2);
        expect(loaded.session.outcome() == wanted && later.size() == 1 && !later.front().accepted
                && std::none_of(retry.snapshot->events().begin(), retry.snapshot->events().end(),
                    [](const Event& e) { return e.kind == EventKind::victory; }),
            "a later debug order cannot replace a finished battle");
        auto replay = take(parse_replay(take(write_replay(game.record()))));
        auto playback = take(TacticalSession::from_replay(replay, tables));
        for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) take(playback.step(executor));
        expect(checkpoint_bytes(playback) == saved && playback.debug_use_records(0) == records,
            "replay reproduces the terminal state and both command results");
        replay.setup.debug_permitted = false;
        expect(!write_replay(replay), "a replay cannot strip permission from a recorded land decision");
        return saved;
    };
    decide(1, serial);
    const auto loss = decide(2, serial);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        expect(decide(2, threads) == loss && decide(2, reverse) == loss,
            "endbattle agrees with serial execution on 1/2/4/8 workers and reversed partitions");
    }
}

struct Result { Bytes state, checkpoint; };
Result run(const TacticalSetup& initial, const TacticalContent& tables, const sim::PartitionExecutor& executor,
    bool restore) {
    auto session = take(TacticalSession::create(initial, tables));
    commands(session);
    expect(session.land_movement()->squads().size() == 4 && session.land_movement()->members().size() == 12,
        "two squads per side expand from L2 company plans");
    const auto start = session.land_movement()->squads()[0].position;
    const auto identities = checkpoint::tactical_identities(initial.content_identity);
    for (int tick = 0; tick < 360; ++tick) {
        const auto stepped = take(session.step(executor));
        expect(stepped.diagnostics.empty(), "land moves and stops execute without rejections");
        if (restore && (tick == 0 || tick == 1 || tick == 12 || tick == 74 || tick == 75 || tick == 90 || tick == 210)) {
            const auto saved = checkpoint_bytes(session);
            auto resumed = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(tables), executor));
            expect(resumed.work.resimulated_ticks == 0, "land checkpoint restores directly without replaying elapsed ticks");
            expect(checkpoint_bytes(resumed.session) == saved, "full land checkpoint bytes round trip at a barrier");
            expect(resumed.session.land_movement()->checkpoint() == session.land_movement()->checkpoint(),
                "immutable member and container grids rebind at every restore barrier");
            session = std::move(resumed.session);
        }
    }
    expect(session.land_movement()->squads()[0].position != start, "an ordered land squad physically moves");
    auto replay = take(parse_replay(take(write_replay(session.record()))));
    auto playback = take(TacticalSession::from_replay(replay, tables));
    for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) take(playback.step(executor));
    expect(playback.canonical_state_bytes() == session.canonical_state_bytes(), "land replay reproduces full movement/contact/path state");
    expect(checkpoint_bytes(playback) == checkpoint_bytes(session), "land replay reproduces checkpoint bytes");
    return {session.canonical_state_bytes(), checkpoint_bytes(session)};
}

void live_contracts() {
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    const auto tables = content(field.terrain);
    const auto initial = setup();
    platform::LiveSession::Options options;
    options.workers = 2;
    options.pacing = platform::LiveSession::Pacing::driven;
    auto live = take(platform::LiveSession::start(initial, tables, options));
    expect(live->land_roster().size() == 12, "live adapter retains expanded land member membership");
    for (const auto& [member, root] : live->land_roster())
        expect(member != root && root >= 1 && root <= 4, "live member binds to its actual commandable root");
    must(live->submit({1, {1}, MovePayload{{whole(620), whole(180), {}}}, 0}));
    must(live->submit({1, {1}, StopPayload{}, 75}));
    live->advance_to(90);
    expect(live->wait_for(90, std::chrono::seconds(30)), "live land move/stop reaches driven tick");
    live->stop();
    expect(!live->failure() && live->rejected_orders().empty(), "live land commands are admitted");
    const auto motion = live->land_motion();
    expect(motion && motion->tick == 90 && motion->members.size() == live->land_roster().size(),
        "land motion view copies the completed member state");
    if (motion) for (const auto& member : motion->members) {
        expect(member.entity != 0 && !member.spread_out && !member.stop_point,
            "land motion view retains identity and the unpublished inputs default false");
    }
    const auto motion_history = live->land_motion_after(0);
    expect(motion_history.size() == 90 && motion_history.front().tick == 1 && motion_history.back().tick == 90,
        "land motion history preserves each completed tick in order");
    expect(std::any_of(motion_history.begin(), motion_history.end(), [](const auto& frame) {
        return std::any_of(frame.members.begin(), frame.members.end(), [](const auto& member) {
            return member.has_path_target && member.turn_rate_limit.raw() > 0;
        });
    }), "land motion history carries the current path target and maximum turn rate");
    std::vector<platform::LiveLandMotion> reused_motion;
    const auto partial_count = live->land_motion_through(0, 2, reused_motion);
    expect(partial_count == 2 && reused_motion[0].tick == 1 && reused_motion[1].tick == 2,
        "bounded motion sampling stops at the presented tick");
    const auto* retained_members = reused_motion[0].members.data();
    const auto repeat_count = live->land_motion_through(0, 1, reused_motion);
    expect(repeat_count == 1 && reused_motion[0].members.data() == retained_members,
        "bounded motion sampling reuses roster storage");
    const auto recording = live->record();
    const auto hashes = take(platform::headless_tick_hashes(recording, tables));
    expect(hashes == live->tick_hashes(), "viewer feed land hashes equal headless replay");
    auto playback = take(platform::LiveSession::start(recording, tables, options));
    playback->advance_to(90);
    expect(playback->wait_for(90, std::chrono::seconds(30)), "land live replay retains full content");
    playback->stop();
    expect(playback->tick_hashes() == hashes, "land live replay is identical");
    const auto ground = presentation::live::land_ground_point(*field.terrain,
        {{60, 180, 1000}, {0, 0, -1}});
    expect(ground && std::abs((*ground)[2]) < 0.01F, "vertical land pick reaches the L1 field");
    expect(!presentation::live::land_ground_point(*field.terrain, {{-1, 180, 1000}, {0, 0, -1}}),
        "land pick outside field has no plane fallback");
    expect(!presentation::live::land_ground_point(*field.terrain, {{60, 180, 1000}, {0, 0, 1}}),
        "land pick behind the camera is rejected");
    sim::tactical::LandTerrainInput sloped;
    sloped.width = 3; sloped.height = 2; sloped.spacing = whole(10);
    sloped.heights = {whole(0), whole(10), whole(0), whole(0), whole(10), whole(0)};
    sloped.surfaces.resize(6); sloped.passability.resize(6, 1);
    const auto ridge = take(sim::tactical::LandTerrain::build(std::move(sloped)));
    const auto hit = presentation::live::land_ground_point(ridge, {{0, 5, 5}, {1, 0, 0}});
    expect(hit && std::abs((*hit)[0] - 5) < 0.01F && std::abs((*hit)[2] - 5) < 0.01F,
        "shallow land pick finds the nearest ridge instead of the space plane");
    const auto back = presentation::live::land_ground_point(ridge, {{20, 5, 5}, {-1, 0, 0}});
    expect(back && std::abs((*back)[0] - 15) < 0.01F, "negative land ray traverses grid boundaries");
}

// #6537 N4: a live session that rebuilds its world (LAN recovery) replays the earlier ticks on the staged world. The motion
// history the presenter reads afterwards holds every tick once, in order, as the uninterrupted run captured it.
void rebuilt_motion_contracts() {
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    const auto tables = content(field.terrain);
    const auto initial = setup();
    constexpr std::uint64_t last = 60;
    const std::vector<PlayerCommand> orders{
        {{1, 1, 0}, {1}, MovePayload{{whole(620), whole(180), {}}}},
        {{30, 2, 0}, {3}, MovePayload{{whole(620), whole(380), {}}}}};
    // `rebuild_at` is the held tick; `last` or later never rebuilds.
    const auto run = [&](const std::size_t workers, const std::uint64_t rebuild_at) {
        platform::LiveSession* session = nullptr;
        bool rebuilt = false;
        platform::LiveSession::Options options;
        options.workers = workers; options.pacing = platform::LiveSession::Pacing::driven;
        options.command_source = [&](const std::uint64_t tick) {
            std::vector<PlayerCommand> due;
            for (const auto& order : orders) if (order.key.tick == tick) due.push_back(order);
            return due;
        };
        options.step_driver = [&](platform::LiveStepContext& context, const std::span<const PlayerCommand> due, std::uint64_t) {
            using Result = core::Result<bool>;
            if (context.completed_tick() == rebuild_at && !rebuilt) {
                auto staged = context.rebuild(); if (!staged) return Result::failure(staged.error());
                std::vector<PlayerCommand> earlier;
                for (const auto& order : orders) if (order.key.tick < rebuild_at) earlier.push_back(order);
                auto installed = staged.value()->install(earlier); if (!installed) return Result::failure(installed.error());
                while (staged.value()->completed_tick() < rebuild_at) {
                    auto stepped = staged.value()->step(); if (!stepped) return Result::failure(stepped.error());
                }
                expect(staged.value()->state_hash() == context.state_hash(), "the replayed land world equals the held one");
                auto activated = staged.value()->activate(); if (!activated) return Result::failure(activated.error());
                rebuilt = true;
                const auto held = session->land_motion();
                expect(held && held->tick == rebuild_at && held->members.size() == 12,
                    "#6537 N4: the held tick's motion is there right after activation, also when no tick was replayed");
            }
            auto installed = context.install(due); if (!installed) return Result::failure(installed.error());
            auto stepped = context.step();
            return stepped ? Result::success(true) : Result::failure(stepped.error());
        };
        auto live = take(platform::LiveSession::start(initial, tables, options));
        session = live.get();
        live->advance_to(last);
        expect(live->wait_for(last, std::chrono::seconds(30)), "the rebuilt land session reaches its last tick");
        live->stop();
        expect(!live->failure() && live->rejected_orders().empty(), "the rebuilt land session runs without a refusal");
        expect(rebuilt == (rebuild_at < last), "the fixture rebuilds exactly when it is told to");
        return live->land_motion_after(0);
    };
    const auto same = [](const platform::LiveLandMotion& a, const platform::LiveLandMotion& b) {
        return a.tick == b.tick && std::equal(a.members.begin(), a.members.end(), b.members.begin(), b.members.end(),
            [](const auto& x, const auto& y) {
                return x.entity == y.entity && x.squad_object == y.squad_object && x.state == y.state && x.position == y.position
                    && x.facing == y.facing && x.speed == y.speed && x.team_speed == y.team_speed && x.turning == y.turning
                    && x.has_path_target == y.has_path_target && x.path_target == y.path_target
                    && x.has_motion_input == y.has_motion_input && x.heading_error == y.heading_error
                    && x.has_turn_fraction == y.has_turn_fraction && x.turn_fraction == y.turn_fraction
                    && x.transition_frame == y.transition_frame;
            });
    };
    const auto reference = run(1, last);
    expect(reference.size() == last && reference.front().tick == 1 && reference.back().tick == last
        && reference.front().members[0].position != reference.back().members[0].position,
        "the uninterrupted run keeps one motion frame per tick and its squad moves");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) for (const std::uint64_t rebuild_at : {0U, 1U, 40U}) {
        const auto history = run(workers, rebuild_at);
        expect(std::equal(history.begin(), history.end(), reference.begin(), reference.end(), same),
            "#6537 N4: the motion history after a rebuild equals the uninterrupted one on 1/2/4/8 workers");
    }
}

// WLPA-25, LP-21: the search for a new unit's place names no unit, so each ring starts at world +X, whatever way the unit faces.
// The wanted cell is closed; the ring of 13 is the first that leaves it.
void creation_ring_contract() {
    auto picture = std::vector<std::string>(40, std::string(48, '.'));
    picture[10][10] = '#';
    auto field = make_field(picture);
    const auto tables = content(field.terrain, 1);
    for (const auto degrees : {0, 90, 180}) {
        auto initial = setup();
        initial.units[0].position = {whole(200), whole(200), {}};
        initial.units[0].rotation = take(yaw_rotation(whole(degrees)));
        const auto session = take(TacticalSession::create(initial, tables));
        expect(distance(session.land_movement()->members()[0].position, at(213, 200)) < Fixed::from_ratio(1, 10).value(),
            "WLPA-25: a new unit's ring starts at world +X, not at its own facing");
    }
}

void contracts() {
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    auto tables = content(field.terrain);
    auto initial = setup();
    UnitState structure; structure.entity_id = 5; structure.type_id = 13; structure.owner = 1;
    structure.position = {whole(300), whole(180), whole(17)};
    initial.units.push_back(structure);
    tables.land.static_objects.push_back(structure.type_id);
    LandOccupation building; building.object = structure.entity_id; building.primary_passability = wall;
    for (std::uint32_t y = 7; y <= 11; ++y) for (std::uint32_t x = 14; x <= 16; ++x)
        building.primary_cells.push_back(y * field.columns + x);
    building.primary_cells.push_back(building.primary_cells.front());
    std::reverse(building.primary_cells.begin(), building.primary_cells.end());
    tables.land.occupations.push_back(building);
    expect(!TacticalSession::create(initial), "the content-free land seam still refuses creation");
    auto absent = tables; absent.land_terrain.reset();
    const auto refused = TacticalSession::create(initial, absent);
    expect(!refused && refused.error().code == diagnostic_codes::land_provider_unavailable,
        "land terrain absence retains the provider diagnostic");
    const sim::InlineExecutor serial;
    auto unordered = initial;
    std::swap(unordered.units[0], unordered.units[1]);
    expect(!TacticalSession::create(unordered, tables), "land roots require ascending identities before member allocation");
    auto session = take(TacticalSession::create(initial, tables));
    expect(session.unit_state(5) == structure, "static root preserves identity, owner and authored pose");
    expect(!session.land_occupancy()->admits(15, 9, walker), "static building blocks before the first tick");
    auto normalized = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(session),
        checkpoint::tactical_identities(initial.content_identity), factory(tables), serial));
    expect(normalized.session.canonical_state_bytes() == session.canonical_state_bytes(),
        "unsorted and repeated explicit static cells round trip through normalized occupancy");
    auto static_order = take(TacticalSession::create(initial, tables));
    must(static_order.submit({{0, 1, 50}, {5}, MovePayload{{whole(500), whole(180), {}}}}));
    expect(take(static_order.step(serial)).diagnostics.size() == 1 && static_order.unit_state(5) == structure,
        "owned static roots reject movement and remain fixed during publication");
    // The wider formation at the same building is the #4825 corner case (corner_formation below);
    // a single-member squad proves static occupancy routing on its own.
    auto routed_tables = tables;
    routed_tables.land.companies.front().company.members.resize(1);
    routed_tables.land.companies.front().members.resize(1);
    auto routed = take(TacticalSession::create(initial, routed_tables));
    must(routed.submit({{0, 1, 1}, {1}, MovePayload{{whole(620), whole(180), {}}}}));
    bool detoured = false, crossed = false;
    for (int tick = 0; tick < 360; ++tick) {
        take(routed.step(serial));
        const auto position = routed.land_movement()->squads().front().position;
        detoured = detoured || position.y < whole(140) || position.y > whole(220);
        crossed = crossed || position.x > whole(340);
        const auto column = land_cell_of(position.x, field.terrain->spacing(), field.columns);
        const auto row = land_cell_of(position.y, field.terrain->spacing(), field.rows);
        expect(column && row && std::find(building.primary_cells.begin(), building.primary_cells.end(),
            *row * field.columns + *column) == building.primary_cells.end(),
            "routed squad never enters a static structure's occupied cell");
        expect(routed.unit_state(5) == structure, "static structure remains fixed while squads move");
    }
    expect(detoured && crossed, "squad ordered through blocking structure routes around and passes it");
    expect(static_cast<bool>(session.submit({{0, 1, 1}, {1}, AttackPayload{3}})), "land command surface accepts attack");
    expect(!session.submit({{0, 1, 2}, {1}, AttackMovePayload{}}), "land attack-move remains explicitly unavailable");
    expect(!session.submit({{0, 1, 1}, {1}, MovePayload{{}, false, true}}), "land waypoint queue is explicitly unavailable");
    auto partial = tables;
    partial.land.companies[0].members[1].type = 0;
    auto survivors = take(TacticalSession::create(initial, partial));
    expect(survivors.land_movement()->members().size() == 8 && survivors.land_movement()->squads().size() == 4,
        "LC-01 failed members leave surviving company members grouped");
    auto space = initial; space.domain = BattleDomain::space;
    auto space_session = take(TacticalSession::create(space));
    const auto space_saved = checkpoint_bytes(space_session);
    const auto space_container = take(checkpoint::parse_checkpoint(space_saved));
    expect(!space_container.find(checkpoint::SectionId::land_state), "space checkpoint contains no land section");
    expect(take(space_session.save_land_checkpoint_state()).empty(), "space raw land checkpoint bytes are absent");
    auto parsed = take(checkpoint::parse_checkpoint(checkpoint_bytes(session)));
    const auto* section = parsed.find(checkpoint::SectionId::land_state);
    expect(section && section->version == checkpoint::land_state_section_version && !section->required,
        "land services use the optional allocated section");
    for (const auto prior_version : {24, 27, 28, 30, 31, 32, 41, 42, 43, 44, 51, 52, 53}) for (const bool embedded : {false, true}) {
        auto prior = parsed;
        for (auto& row : prior.sections) if (row.id == static_cast<std::uint16_t>(checkpoint::SectionId::land_state)) {
            if (embedded) row.bytes.at(2) = static_cast<std::uint8_t>(prior_version);
            else row.version = static_cast<std::uint16_t>(prior_version);
        }
        expect(!checkpoint::load_tactical_checkpoint(take(checkpoint::write_checkpoint(prior)),
            checkpoint::tactical_identities(initial.content_identity), factory(tables), serial),
            "LC-71 both the outer and embedded versions refuse land v24, v27, v28, v30, v31, v32, v41, v42, v43, v44, v51, v52 and v53");
    }

    auto missing = parsed;
    std::erase_if(missing.sections, [](const auto& s) { return s.id == static_cast<std::uint16_t>(checkpoint::SectionId::land_state); });
    expect(!checkpoint::load_tactical_checkpoint(take(checkpoint::write_checkpoint(missing)),
        checkpoint::tactical_identities(initial.content_identity), factory(tables), serial), "land checkpoint refuses a missing state section");
    auto corrupt = parsed;
    corrupt.sections.back().bytes[4] ^= 1;
    expect(!checkpoint::load_tactical_checkpoint(take(checkpoint::write_checkpoint(corrupt)),
        checkpoint::tactical_identities(initial.content_identity), factory(tables), serial), "land checkpoint refuses a different terrain identity");
    auto extra = take(space_session.save_checkpoint_state());
    const auto before = space_session.canonical_state_bytes();
    expect(!space_session.load_land_checkpoint_state(extra) && space_session.canonical_state_bytes() == before,
        "space session refuses a land section without mutation");

    auto accepted = take(TacticalSession::create(initial, tables));
    auto rejected = take(TacticalSession::create(initial, tables));
    const PlayerCommand first_move{{0, 1, 1}, {1}, MovePayload{{whole(620), whole(180), {}}}};
    must(accepted.submit(first_move)); must(rejected.submit(first_move));
    for (std::uint64_t tick : {0U, 1U}) {
        must(rejected.submit({{tick, 1, tick + 2}, {1}, MovePayload{{whole(1000000), whole(1000000), {}}}}));
        take(accepted.step(serial));
        const auto refusal = take(rejected.step(serial));
        expect(refusal.diagnostics.size() == 1 && refusal.diagnostics[0].code == diagnostic_codes::command_rejected,
            "a move without a legal placement reports a command rejection");
        expect(rejected.land_movement()->checkpoint() == accepted.land_movement()->checkpoint()
            && take(rejected.save_land_checkpoint_state()) == take(accepted.save_land_checkpoint_state())
            && rejected.unit_state(1) == accepted.unit_state(1),
            "a refused land move preserves the existing order, pending search and movement");
    }

    tables.land.companies.front().company.container_occupation_width = 1;
    for (auto& row : tables.land.companies.front().members) row.locomotion.occupation_width = 3;
    const auto baseline = run(initial, tables, serial, false);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        const auto result = run(initial, tables, threads, true);
        expect(result.state == baseline.state && result.checkpoint == baseline.checkpoint,
            "land final state and checkpoints equal on 1/2/4/8 workers with restore boundaries");
        test_support::ReverseOrderExecutor reverse(workers);
        const auto reversed = run(initial, tables, reverse, true);
        expect(reversed.state == baseline.state && reversed.checkpoint == baseline.checkpoint,
            "reverse partition execution preserves full land state and checkpoints");
    }
    test_support::ReverseOrderExecutor observed;
    auto phases = take(TacticalSession::create(initial, tables)); commands(phases);
    std::vector<std::string> names;
    phases.set_commit_observer([&](std::string_view name, bool begin) { if (begin) names.emplace_back(name); });
    take(phases.step(observed));
    const auto path = std::find_if(observed.phases.begin(), observed.phases.end(), [](const auto& p) { return p.name == "land-path-slices"; });
    const auto movement = std::find_if(observed.phases.begin(), observed.phases.end(), [](const auto& p) { return p.name == "land-member-proposals"; });
    expect(path != observed.phases.end() && movement != observed.phases.end() && path < movement,
        "land path slices precede partitioned member proposals");
    expect(names == std::vector<std::string>{"land-occupancy-commit"}, "land has an explicit ordered occupancy commit barrier");

    auto blocked = initial;
    blocked.units[0].position = {whole(100), whole(100), {}};
    blocked.units[1].position = {whole(140), whole(100), {}};
    auto contact_session = take(TacticalSession::create(blocked, tables));
    must(contact_session.submit({{0, 1, 1}, {1}, MovePayload{{whole(300), whole(100), {}}}}));
    bool retained = false;
    for (int i = 0; i < 80; ++i) {
        take(contact_session.step(serial));
        if (contact_session.land_movement()->contacts().empty()) continue;
        retained = true;
        auto counted = contact_session.land_movement()->checkpoint();
        const auto before_counts = contact_session.state_sha256();
        counted.contacts.front().retry_remaining = counted.contacts.front().retry_remaining == 15 ? 14 : 15;
        *const_cast<LandMovement*>(contact_session.land_movement()) = LandMovement::from_checkpoint(counted).value();
        expect(contact_session.state_sha256() != before_counts, "contact retry contributes to the canonical hash");
        auto hash = contact_session.state_sha256();
        counted.squads.front().straggler_wait_remaining = counted.squads.front().straggler_wait_remaining == 14 ? 13 : 14;
        *const_cast<LandMovement*>(contact_session.land_movement()) = LandMovement::from_checkpoint(counted).value();
        expect(contact_session.state_sha256() != hash, "straggler count contributes to the canonical hash");
        hash = contact_session.state_sha256();
        counted.members.front().straggler_best_lag = whole(19);
        *const_cast<LandMovement*>(contact_session.land_movement()) = LandMovement::from_checkpoint(counted).value();
        expect(contact_session.state_sha256() != hash, "straggler best lag contributes to the canonical hash");
        const auto saved = checkpoint_bytes(contact_session);
        auto resumed = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(blocked.content_identity),
            factory(tables), serial));
        expect(resumed.session.land_movement()->checkpoint() == contact_session.land_movement()->checkpoint(),
            "a nonempty retained contact ledger round trips through the session section");
        expect(resumed.session.land_movement()->contacts().front().retry_remaining == counted.contacts.front().retry_remaining
            && resumed.session.land_movement()->squads().front().straggler_wait_remaining == counted.squads.front().straggler_wait_remaining
            && resumed.session.land_movement()->members().front().straggler_best_lag == whole(19),
            "checkpoint bytes restore both guards and best lag mid-count");
        for (int j = 0; j < 12; ++j) {
            take(contact_session.step(serial)); take(resumed.session.step(serial));
            expect(contact_session.canonical_state_bytes() == resumed.session.canonical_state_bytes(),
                "restored retained contacts continue identically");
        }
        break;
    }
    expect(retained, "session fixture exercises a moving/stopped retained contact");
}

// #4825 / WLPA-36/69: a three-member squad passes a building corner. Only the container tests its centre point; a soldier
// whose slot falls into the blocked belt walks straight through it (retail clips corners) and holds nothing.
struct CornerResult { Bytes state, checkpoint; bool crossed{}, settled{}, clipped{}, squad_route_untouched{true}; };
CornerResult corner_formation(const sim::PartitionExecutor& executor, bool restore, bool reverse) {
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    auto tables = content(field.terrain);
    auto initial = setup();
    UnitState structure; structure.entity_id = 5; structure.type_id = 13; structure.owner = 1;
    structure.position = {whole(300), whole(180), whole(17)};
    initial.units.push_back(structure);
    if (reverse) initial.units[0].position.x = whole(620);
    tables.land.static_objects.push_back(structure.type_id);
    LandOccupation building; building.object = structure.entity_id; building.primary_passability = wall;
    for (std::uint32_t y = 7; y <= 11; ++y) for (std::uint32_t x = 14; x <= 16; ++x)
        building.primary_cells.push_back(y * field.columns + x);
    tables.land.occupations.push_back(building);
    auto session = take(TacticalSession::create(initial, tables));
    must(session.submit({{0, 1, 1}, {1}, MovePayload{{whole(reverse ? 60 : 620), whole(180), {}}}}));
    const auto identities = checkpoint::tactical_identities(initial.content_identity);
    CornerResult result;
    bool restored = !restore;
    for (int tick = 0; tick < 900; ++tick) {
        take(session.step(executor));
        const auto& squad = session.land_movement()->squads().front();
        result.crossed = result.crossed || (reverse ? squad.position.x < whole(260) : squad.position.x > whole(340));
        result.squad_route_untouched = result.squad_route_untouched && squad.temporary_first == 0;
        for (const auto& member : session.land_movement()->members()) {
            const auto column = land_cell_of(member.position.x, field.terrain->spacing(), field.columns);
            const auto row = land_cell_of(member.position.y, field.terrain->spacing(), field.rows);
            result.clipped = result.clipped || !column || !row || std::find(building.primary_cells.begin(),
                building.primary_cells.end(), *row * field.columns + *column) != building.primary_cells.end();
        }
        if (!restored && tick == 150) {
            const auto saved = checkpoint_bytes(session);
            auto resumed = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(tables), executor));
            expect(checkpoint_bytes(resumed.session) == saved, "mid-corner land checkpoint bytes round trip");
            session = std::move(resumed.session);
            restored = true;
        }
    }
    const auto& squad = session.land_movement()->squads().front();
    result.settled = squad.order == LandMoveOrder::reached;
    result.state = session.canonical_state_bytes(); result.checkpoint = checkpoint_bytes(session);
    return result;
}

// WLPA-88/89: a move order given to a squad that is walking does not stop it. The result of the search from the end of
// its bounded segment is spliced in; the corner keeps the walk at its turn speed (an authored minimum fraction would stop it).
struct ReorderResult { Bytes state, checkpoint; bool never_stopped{true}, turned{}, reached{}, old_end{}; };
ReorderResult reorder_while_walking(const sim::PartitionExecutor& executor, bool restore, Fixed turn_rate, bool backward = false) {
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    const auto tables = content(field.terrain, 3, turn_rate);
    const auto initial = setup();
    auto session = take(TacticalSession::create(initial, tables));
    must(session.submit({{0, 1, 1}, {1}, MovePayload{{whole(620), whole(180), {}}}}));
    must(session.submit({{60, 1, 20}, {1}, MovePayload{{whole(backward ? 60 : 400), whole(backward ? 180 : 500), {}}}}));
    const auto identities = checkpoint::tactical_identities(initial.content_identity);
    ReorderResult result;
    for (int tick = 0; tick < 1100; ++tick) {
        const auto before = session.land_movement()->squads().front().position;
        take(session.step(executor));
        const auto& squad = session.land_movement()->squads().front();
        if (tick >= 60 && tick < 90 && turn_rate >= whole(1))
            result.never_stopped = result.never_stopped && squad.position != before && squad.order == LandMoveOrder::following;
        if (tick >= 60) result.turned = result.turned || squad.turning;
        if (tick >= 60) result.old_end = result.old_end || squad.position.x >= whole(610);
        if (restore && tick % 37 == 0) {
            const auto saved = checkpoint_bytes(session);
            auto resumed = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(tables), executor));
            expect(checkpoint_bytes(resumed.session) == saved, "land checkpoint bytes round trip across the re-order");
            session = std::move(resumed.session);
        }
    }
    const auto& squad = session.land_movement()->squads().front();
    result.reached = squad.order == LandMoveOrder::reached && (backward ? squad.position.x < whole(100) : squad.position.y > whole(400));
    result.state = session.canonical_state_bytes(); result.checkpoint = checkpoint_bytes(session);
    return result;
}

void reorder_contracts() {
    const sim::InlineExecutor serial;
    for (const bool independent_hull : {false, true}) {
        auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
        auto tables = content(field.terrain, 1);
        auto& company = tables.land.companies.front();
        company.company.members.front().create_team = false;
        company.company.members.front().kind = units::LandObjectKind::vehicle;
        auto& profile = company.members.front().locomotion;
        if (independent_hull) {
            profile.secondary_angle = Fixed::from_ratio(1, 4).value();
            profile.secondary_min = profile.secondary_max = profile.secondary_in_place = Fixed::from_ratio(1, 2).value();
        }
        auto session = take(TacticalSession::create(setup(), tables));
        must(session.submit({{0, 1, 1}, {1}, MovePayload{{whole(620), whole(180), {}}}}));
        must(session.submit({{60, 1, 2}, {1}, MovePayload{{whole(60), whole(180), {}}}}));
        for (int tick = 0; tick < 60; ++tick) take(session.step(serial));
        const auto before = session.land_movement()->members().front();
        expect(before.speed > Fixed{} && before.position.x > whole(60), "vehicle is moving before reversal");
        take(session.step(serial));
        const auto& after = session.land_movement()->members().front();
        expect(after.hull_facing() != before.hull_facing() && after.position.x <= before.position.x,
            "WLPA-88 a lone vehicle responds on the reversal tick without walking to the old anchor");
    }
    for (const auto turn_rate : {whole(2), Fixed::from_ratio(1, 10).value()}) {
        const bool smooth = turn_rate >= whole(1);
        const auto baseline = reorder_while_walking(serial, false, turn_rate);
        expect(baseline.reached, "the re-ordered squad reaches the new destination");
        expect(!baseline.old_end, "a perpendicular re-order does not reach the old endpoint");
        if (smooth) expect(baseline.never_stopped && !baseline.turned,
            "WLPA-88 a smooth re-order keeps the squad walking: it never stops or turns in place");
        else expect(baseline.reached && !baseline.turned,
            "WLPA-89 a slow turn rate slows the corner (WLPA-90) but never falls back to a stop without an authored minimum");
        const auto restored = reorder_while_walking(serial, true, turn_rate);
        expect(restored.state == baseline.state && restored.checkpoint == baseline.checkpoint,
            "save/restore across the re-order equals uninterrupted motion");
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter threads(workers);
            const auto parallel = reorder_while_walking(threads, false, turn_rate);
            expect(parallel.state == baseline.state && parallel.checkpoint == baseline.checkpoint, "re-order equals on 1/2/4/8 workers");
            test_support::ReverseOrderExecutor order(workers);
            const auto reversed = reorder_while_walking(order, false, turn_rate);
            expect(reversed.state == baseline.state && reversed.checkpoint == baseline.checkpoint, "re-order equals with reverse partitions");
        }
    }
    const auto backward = reorder_while_walking(serial, false, whole(2), true);
    expect(backward.reached && !backward.old_end, "a backward re-order does not walk to the old endpoint");
}

// Inspect the archived searches so this fixture proves the save is inside the search, rather than just near the order.
std::map<sim::EntityId, LandSearch::Checkpoint> archived_land_searches(const TacticalSession& session) {
    const auto bytes = take(session.save_land_checkpoint_state());
    checkpoint_detail::Reader in(bytes);
    checkpoint_detail::configure_land_archive(in);
    std::uint16_t id{}, version{};
    std::array<std::uint8_t, 32> terrain{};
    std::uint32_t clear_bit{};
    LandOccupancy::Checkpoint occupancy;
    LandMovement::Checkpoint movement;
    std::map<sim::EntityId, LandPathRequest> requests;
    session_detail::LandCombatState combat;
    std::vector<sim::EntityId> dynamic_children; // the economy's created objects precede the searches (version 11)
    std::map<sim::EntityId, LandFormationOrder> formations; // the pending formation orders follow them (version 12)
    std::vector<session_detail::LandLanding> landings; // version 13: companies on their way down, the landed ids and the counter
    std::vector<sim::EntityId> landed;
    std::uint64_t next_landing{};
    std::map<sim::EntityId, session_detail::LandWalkingFormation> walking_formations; // version 15
    std::map<sim::EntityId, session_detail::LandGarrisonEntry> garrison_entries; // version 16: the garrison records follow the walking formations
    std::vector<session_detail::LandOngoingEffect> ongoing_effects;
    std::vector<session_detail::LandDuel> duels;
    std::map<sim::EntityId, std::uint64_t> force_disable_stamps;
    std::map<sim::EntityId, session_detail::LandAbilityMotion> ability_motion; // version 19: the ability motion records follow the stamps (version 20: each ends with the projectile index)
    std::vector<session_detail::LandBaseShield> base_shields; // version 45: the shield states follow the motion records
    std::vector<session_detail::LandShieldCrossing> shield_crossings; // version 46: the crossing units follow the shield states
    std::vector<session_detail::LandBombardment> bombardments; // version 47: the bombardments follow the crossing units
    std::vector<session_detail::LandBombingRun> bombing_runs; // version 59: the bombing runs follow the bombardments
    std::optional<session_detail::LandDominationHold> domination;
    std::uint32_t light{}; // version 33
    in(id, version, terrain, clear_bit, domination, light, occupancy, movement, requests, combat, dynamic_children, formations, landings, landed,
        next_landing, walking_formations, garrison_entries, ongoing_effects, duels);
    for (auto& member : movement.members) in(member.walker, member.hover, member.settling); // hover: version 53
    for (auto& [object, entry] : garrison_entries)
        if (entry.detached) for (auto& member : entry.detached->members) in(member.walker, member.hover, member.settling);
    in(force_disable_stamps, ability_motion, base_shields, shield_crossings, bombardments, bombing_runs);
    std::map<sim::EntityId, LandSearch::Checkpoint> searches;
    const auto count = in.count();
    for (std::uint64_t i = 0; i < count; ++i) {
        sim::EntityId object{};
        LandSearch::Checkpoint search;
        in(object, search);
        searches.emplace(object, std::move(search));
    }
    return searches;
}

void grid_restore_contracts() {
    std::vector<std::string> picture(60, std::string(150, '.'));
    for (std::size_t row = 0; row + 5 < picture.size(); ++row) picture[row][75] = '#';
    const auto field = make_field(picture);
    auto tables = content(field.terrain);
    auto& company = tables.land.companies.front();
    company.company.max_squad_size = 2;
    company.company.container_occupation_width = 3;
    // Two aliases share a numeric type. The repeated source has no style (radius fallback).
    company.company.members[1].type = "synthetic-alias";
    company.members[1].locomotion.occupation_width = 2;
    auto initial = setup();
    initial.units.resize(1);
    const sim::InlineExecutor serial;
    auto session = take(TacticalSession::create(initial, tables));
    const auto before = session.land_movement()->checkpoint();
    expect(before.squads.size() == 2 && before.members.size() == 3
        && before.squads[0].occupation_width == 3 && before.squads[1].occupation_width == 3
        && before.members[0].profile.occupation_width == 0 && before.members[1].profile.occupation_width == 2,
        "both wrappers retain the container grid while member aliases have independent widths");
    must(session.submit({{0, 1, 1}, {1}, MovePayload{{whole(2600), whole(180), {}}}}));
    take(session.step(serial));
    const auto pending = archived_land_searches(session);
    expect(pending.size() == 1 && pending.contains(1) && pending.at(1).stats.work > 0,
        "one squad has an in-flight search while its sibling is idle");
    auto loaded = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(session),
        checkpoint::tactical_identities(initial.content_identity), factory(tables), serial));
    expect(loaded.session.land_movement()->checkpoint() == session.land_movement()->checkpoint(),
        "restore resolves every live member and idle wrapper after company expansion");
    for (int tick = 0; tick < 32; ++tick) {
        take(session.step(serial));
        take(loaded.session.step(serial));
    }
    expect(checkpoint_bytes(loaded.session) == checkpoint_bytes(session),
        "a three-cell search resumes with the same frontier beside a wall");
    company.members.back().locomotion.occupation_width = 1;
    expect(!TacticalSession::create(initial, tables), "indistinguishable repeated source rows cannot disagree on their grid");
}

void width_repair_checkpoint() {
    // A single squad gets the full tick budget. Each member fits the one-cell door, but the
    // squad needs three cells. The offset door makes the first pass cost more than two slices.
    std::vector<std::string> rows(212, std::string(224, '.'));
    rows[200].assign(224, '#');
    rows[200][118] = '.';
    auto tables = content(make_field(rows).terrain, 16);
    auto& company = tables.land.companies.front();
    company.formation_spacing = whole(1);
    for (auto& member : company.members) member.locomotion.radius = whole(8);
    auto initial = setup();
    initial.units.resize(1);
    const auto start = centre(100, 50), goal = centre(100, 206);
    initial.units.front().position = {start.x, start.y, {}};
    sim::InlineExecutor serial;
    auto live = take(TacticalSession::create(initial, tables));
    must(live.submit({{0, 1, 1}, {1}, MovePayload{{goal.x, goal.y, {}}}}));

    // Skip to the cumulative limit, allowing for the last pop of each slice to overshoot.
    constexpr auto slice = session_detail::land_session_path_budget;
    constexpr auto limit = land_wide_pass_work_limit;
    for (std::uint64_t tick = 0; tick < limit / slice; ++tick) take(live.step(serial));
    auto pending = archived_land_searches(live);
    if (pending.contains(1) && pending.at(1).stats.work <= limit) {
        take(live.step(serial));
        pending = archived_land_searches(live);
    }
    testing::require(pending.size() == 1 && pending.contains(1), "the squad still has its search at the budget margin");
    const auto& repair = pending.at(1);
    testing::require(repair.request.start == start && repair.request.end == goal && repair.pass == 1
        && repair.restarts == 0 && repair.cells.empty() && !repair.open.empty()
        && repair.stats.work > limit && repair.pass_work_base <= repair.stats.work
        && repair.stats.work - repair.pass_work_base <= limit - slice,
        "cumulative work exceeds the limit while the second pass has another full slice");

    const auto saved = checkpoint_bytes(live);
    auto restored = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(initial.content_identity),
        factory(tables), serial));
    expect(restored.work.resimulated_ticks == 0 && checkpoint_bytes(restored.session) == saved,
        "a complete session restores the pending width repair directly and byte for byte");
    auto spent = repair.stats.work - repair.pass_work_base;
    for (std::uint64_t tick = 0; tick <= limit / slice; ++tick) {
        const auto a = take(live.step(serial));
        const auto b = take(restored.session.step(serial));
        const auto searches = archived_land_searches(live);
        expect(archived_land_searches(restored.session) == searches,
            "restored and uninterrupted width searches have identical frontiers and work each tick");
        if (tick == 0) {
            expect(searches.contains(1) && searches.at(1).stats.pops > repair.stats.pops,
                "the first tick after the save still pops from the repair frontier");
        }
        if (searches.empty()) {
            expect(spent > limit - slice, "the search reaches its final budget slice before rejection");
            expect(a.diagnostics.size() == 1 && b.diagnostics.size() == 1
                && a.diagnostics.front().code == diagnostic_codes::command_rejected
                && b.diagnostics.front().code == diagnostic_codes::command_rejected,
                "the sealed door rejects both orders on the same tick");
            expect(live.canonical_state_bytes() == restored.session.canonical_state_bytes()
                && checkpoint_bytes(live) == checkpoint_bytes(restored.session),
                "both sessions agree after width rejection removes the search");
            return;
        }
        spent = searches.at(1).stats.work - repair.pass_work_base;
        expect(a.diagnostics.empty() && b.diagnostics.empty(), "neither session rejects the order early");
    }
    expect(false, "the second pass must terminate within its work budget");
}

struct MazeReorderResult { Bytes state, checkpoint; bool saved_in_flight{}, restarted{}, old_end{}, reached{}, cut{true}; };
MazeReorderResult maze_reorder(const sim::PartitionExecutor& executor, bool restore, bool repeated = false) {
    std::vector<std::string> picture(128, std::string(128, '.'));
    for (int row = 20, wall_index = 0; row <= 110; row += 15, ++wall_index) {
        for (int col = 0; col < 128; ++col) picture[row][col] = '#';
        const int gap = wall_index % 2 == 0 ? 4 : 118;
        for (int col = gap; col < gap + 6; ++col) picture[row][col] = '.';
    }
    const auto field = make_field(picture);
    const auto tables = content(field.terrain, 1);
    auto initial = setup();
    initial.units.resize(1);
    auto session = take(TacticalSession::create(initial, tables));
    must(session.submit({{0, 1, 1}, {1}, MovePayload{{whole(2300), whole(180), {}}}}));
    must(session.submit({{60, 1, 2}, {1}, MovePayload{{whole(2200), whole(2300), {}}}}));
    if (repeated) must(session.submit({{70, 1, 3}, {1}, MovePayload{{whole(2100), whole(2300), {}}}}));
    const auto identities = checkpoint::tactical_identities(initial.content_identity);
    MazeReorderResult result;
    std::optional<sim::math::Vec2> first_anchor;
    std::uint64_t previous_work = 0;
    for (int tick = 0; tick < 15000; ++tick) {
        take(session.step(executor));
        if (tick < 60) continue;
        const auto& squad = session.land_movement()->squads().front();
        result.old_end = result.old_end || (squad.position.x >= whole(2290) && squad.position.y < whole(200));
        if (tick == 60 || (repeated && tick == 70))
            result.cut = result.cut && squad.path.nodes.size() == squad.next_node + 1;
        if (tick % 5 != 0) continue;
        const auto searches = archived_land_searches(session);
        const auto search = searches.find(1);
        if (search != searches.end()) {
            if (!first_anchor) first_anchor = search->second.request.start;
            else if (search->second.request.start != *first_anchor && (!repeated || tick > 70)) result.restarted = true;
            if ((!repeated || tick != 70) && search->second.stats.work < previous_work) result.restarted = true;
            previous_work = search->second.stats.work;
            if (tick == 65 && search->second.stats.work > 256) {
                result.saved_in_flight = true;
                if (restore) {
                    const auto saved = checkpoint_bytes(session);
                    auto resumed = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(tables), executor));
                    expect(checkpoint_bytes(resumed.session) == saved, "in-flight re-order checkpoint round trips");
                    session = std::move(resumed.session);
                }
            }
        }
        const auto& current = session.land_movement()->squads().front();
        if (current.order == LandMoveOrder::reached && current.position.y > whole(2200)) {
            result.reached = current.position.x == whole(repeated ? 2100 : 2200);
            break;
        }
    }
    result.state = session.canonical_state_bytes(); result.checkpoint = checkpoint_bytes(session);
    return result;
}

void maze_reorder_contracts() {
    grid_restore_contracts();
    const sim::InlineExecutor serial;
    const auto baseline = maze_reorder(serial, false);
    const auto restored = maze_reorder(serial, true);
    expect(baseline.saved_in_flight && restored.saved_in_flight, "maze re-order search spans several ticks at save");
    expect(!baseline.restarted && !baseline.old_end && baseline.reached && baseline.cut,
        "long search does not restart or reach the old end, and reaches the new destination");
    expect(restored.state == baseline.state && restored.checkpoint == baseline.checkpoint,
        "in-flight re-order save and restore matches uninterrupted session");
    const auto repeated = maze_reorder(serial, false, true);
    expect(repeated.saved_in_flight && !repeated.restarted && !repeated.old_end && repeated.reached && repeated.cut,
        "repeated long-search re-order cuts old nodes and the last order wins without a restart");
}

void corner_formation_contracts() {
    const sim::InlineExecutor serial;
    for (const bool reverse : {false, true}) {
        const auto baseline = corner_formation(serial, false, reverse);
        expect(baseline.crossed && baseline.settled, "three-member squad passes the building corner and settles");
        expect(baseline.squad_route_untouched, "corner soldiers never install a squad-wide terrain route");
        std::cout << "land corner formation reverse=" << reverse << " soldiers-clipped=" << baseline.clipped << '\n';
        const auto restored = corner_formation(serial, true, reverse);
        expect(restored.state == baseline.state && restored.checkpoint == baseline.checkpoint,
            "save/restore at the corner equals uninterrupted motion");
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter threads(workers);
            const auto parallel = corner_formation(threads, false, reverse);
            expect(parallel.state == baseline.state && parallel.checkpoint == baseline.checkpoint,
                "corner formation equals on 1/2/4/8 workers");
            test_support::ReverseOrderExecutor order(workers);
            const auto reversed = corner_formation(order, false, reverse);
            expect(reversed.state == baseline.state && reversed.checkpoint == baseline.checkpoint,
                "corner formation equals with reverse partitions");
        }
    }
}

// LE-OCCUPY (WLPA-66): a placed non-obstacle pad (an empty terrain occupation) is a dynamic collision body when the content binds
// its authored hard extents: a squad ordered through it goes round and never enters its body; without the binding it walks
// through it as before.
struct PadResult { Bytes state, checkpoint; bool crossed{}; Fixed least_gap{whole(100000)}; };
PadResult pad_session(const sim::PartitionExecutor& executor, bool restore, bool bound) {
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    auto tables = content(field.terrain);
    tables.land.companies.front().company.members.resize(1);
    tables.land.companies.front().members.resize(1);
    auto initial = setup();
    UnitState pad; pad.entity_id = 5; pad.type_id = 13; pad.owner = 1;
    pad.position = {whole(300), whole(180), whole(17)};
    pad.rotation = {Fixed{}, Fixed{}, Fixed{}, whole(1)};
    initial.units.push_back(pad);
    tables.land.static_objects.push_back(pad.type_id);
    LandOccupation footprint; footprint.object = pad.entity_id; // a pad is no terrain raster: its occupation is empty
    tables.land.occupations.push_back(footprint);
    if (bound) tables.land.pad_bodies.push_back({pad.type_id, whole(10), whole(10), units::LandCollisionGroup::build_pad});
    auto session = take(TacticalSession::create(initial, tables));
    must(session.submit({{0, 1, 1}, {1}, MovePayload{{whole(620), whole(180), {}}}}));
    const auto identities = checkpoint::tactical_identities(initial.content_identity);
    PadResult result;
    for (int tick = 0; tick < 700; ++tick) {
        take(session.step(executor));
        const auto position = session.land_movement()->squads().front().position;
        result.crossed = result.crossed || position.x > whole(340);
        result.least_gap = std::min(result.least_gap, distance(position, {whole(300), whole(180)}));
        expect(session.unit_state(5) && session.unit_state(5)->position == pad.position, "the pad stays where it was placed");
        if (restore && tick % 37 == 0) {
            const auto saved = checkpoint_bytes(session);
            auto resumed = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(tables), executor));
            expect(checkpoint_bytes(resumed.session) == saved, "land checkpoint bytes round trip while a pad body holds a row");
            session = std::move(resumed.session);
        }
    }
    result.state = session.canonical_state_bytes(); result.checkpoint = checkpoint_bytes(session);
    return result;
}

void pad_occupancy_contracts() {
    const sim::InlineExecutor serial;
    const auto without = pad_session(serial, false, false);
    expect(without.crossed && without.least_gap < whole(6), "control: without a bound pad body the squad walks through the pad");
    const auto baseline = pad_session(serial, false, true);
    expect(baseline.crossed, "a squad ordered through a pad passes it");
    expect(baseline.least_gap >= whole(15), "and never enters the pad's collision body");
    std::cout << "land pad session least_gap_raw=" << baseline.least_gap.raw() << " control_raw=" << without.least_gap.raw() << '\n';
    const auto restored = pad_session(serial, true, true);
    expect(restored.state == baseline.state && restored.checkpoint == baseline.checkpoint,
        "save/restore around a pad equals uninterrupted motion (pad bodies are derived, never saved)");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        const auto parallel = pad_session(threads, false, true);
        expect(parallel.state == baseline.state && parallel.checkpoint == baseline.checkpoint, "pad avoidance equals on 1/2/4/8 workers");
        test_support::ReverseOrderExecutor order(workers);
        const auto reversed = pad_session(order, false, true);
        expect(reversed.state == baseline.state && reversed.checkpoint == baseline.checkpoint, "pad avoidance equals with reverse partitions");
    }
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    auto tables = content(field.terrain);
    auto initial = setup();
    UnitState pad; pad.entity_id = 5; pad.type_id = 13; pad.owner = 1; pad.position = {whole(300), whole(180), whole(17)};
    initial.units.push_back(pad);
    tables.land.static_objects.push_back(pad.type_id);
    LandOccupation footprint; footprint.object = pad.entity_id;
    tables.land.occupations.push_back(footprint);
    auto unordered = tables;
    unordered.land.pad_bodies.push_back({13, whole(10), whole(10), units::LandCollisionGroup::build_pad});
    unordered.land.pad_bodies.push_back({13, whole(10), whole(10), units::LandCollisionGroup::build_pad});
    expect(!TacticalSession::create(initial, unordered), "pad body rows must be strictly increasing by type");
    auto spare = tables;
    spare.land.pad_bodies.push_back({99, whole(10), whole(10), units::LandCollisionGroup::build_pad});
    expect(static_cast<bool>(TacticalSession::create(initial, spare)), "a pad body row for a type with no static root is never matched");
    auto flat = tables; flat.land.pad_bodies.push_back({13, whole(10), Fixed{}, units::LandCollisionGroup::build_pad});
    expect(!TacticalSession::create(initial, flat), "a pad body row without positive extents refuses the content");
}

void stress(bool repulsion = true) {
    auto field = make_field(std::vector<std::string>(128, std::string(128, '.')));
    auto tables = content(field.terrain, 10);
    auto initial = setup(); initial.units.clear();
    for (sim::EntityId id = 1; id <= 80; ++id) {
        UnitState unit; unit.entity_id = id; unit.type_id = 11; unit.owner = id <= 40 ? 1U : 2U;
        unit.position = {whole(60 + static_cast<std::int64_t>((id - 1) % 10) * 180),
            whole(60 + static_cast<std::int64_t>((id - 1) / 10) * 240), {}};
        initial.units.push_back(unit);
    }
    const auto create = [&](bool full_scan) {
        auto session = take(TacticalSession::create(initial, tables));
        // This session owns a mutable LandMovement; the public observer is const.
        // Change only the debug scan policy, outside authoritative checkpoint state.
        const_cast<LandMovement*>(session.land_movement())->set_reference_pair_scans(full_scan);
        const_cast<LandMovement*>(session.land_movement())->set_straggler_repulsion(repulsion);
        for (const auto& unit : initial.units) must(session.submit({{0, unit.owner, unit.entity_id}, {unit.entity_id},
            MovePayload{{whole(2200), unit.position.y, {}}}}));
        return session;
    };
    auto reference = create(true);
    const sim::InlineExecutor serial;
    for (int i = 0; i < 24; ++i) take(reference.step(serial));
    const auto baseline = checkpoint_bytes(reference);
    for (const std::size_t workers : {1U, 2U, 4U, 6U, 8U}) {
        if (!repulsion && workers != 1 && workers != 6) continue;
        auto session = create(false);
        platform::ThreadWorkerAdapter executor(workers, platform::ThreadWorkerAdapter::Dispatch::by_cost);
        core::tick_profile::Recording timing;
        std::string last_hash;
        timing.costs.reserve(24 * 32);
        const auto begin = std::chrono::steady_clock::now();
        {
            core::tick_profile::Capture capture(timing);
            for (int i = 0; i < 24; ++i) last_hash = take(session.step(executor)).state_sha256;
        }
        const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() / 24;
        std::cout << "land session stress objects=880 radius=1 contacts=enabled ticks=24 workers=" << workers << " ms/tick=" << ms;
        std::cout << " mode=" << (repulsion ? "head" : "main-policy");
        double accounted = 0;
        for (const auto name : {"land-path-slices", "land-member-proposals", "land-contacts",
            "land-occupancy-commit", "land-publication"}) {
            double total = 0;
            for (const auto& cost : timing.costs) {
                // Scope rows are exclusive: add the new nested index rows back to
                // their owning wall phase so this table stays comparable to BASE.
                const bool movement_index = std::string_view(name) == "land-member-proposals"
                    && (cost.name == "land-movement-index" || cost.name == "land-movement-index-build");
                const bool contact_index = std::string_view(name) == "land-contacts"
                    && (cost.name == "land-contact-index" || cost.name == "land-contact-index-build");
                if (cost.name == name || movement_index || contact_index) total += cost.ms;
            }
            const auto per_tick = total / 24;
            accounted += per_tick;
            std::cout << ' ' << name << '=' << per_tick;
        }
        std::cout << " serial-remainder=" << std::max(0.0, ms - accounted);
        for (const auto name : {"land-serial-prepare", "land-canonical-state", "land-state-hash",
            "land-movement-index-build", "land-contact-index-build",
            "serial.tactical.finish.records", "serial.tactical.finish.encoding"}) {
            double total = 0;
            for (const auto& cost : timing.costs) if (cost.name == name) total += cost.ms;
            std::cout << ' ' << name << '=' << total / 24;
        }
        std::cout << '\n';
        expect(session.snapshot()->instances().size() == 880, "stress exercises 880 land objects");
        expect(last_hash == session.state_sha256(),
            "partitioned land canonical encoding hashes like the serial encoding");
        expect(checkpoint_bytes(session) == baseline, "indexed stress final checkpoint equals old full scans on all worker counts");
        test_support::ReverseOrderExecutor reverse(workers);
        auto reversed = create(false);
        for (int i = 0; i < 24; ++i) take(reversed.step(reverse));
        expect(checkpoint_bytes(reversed) == baseline, "indexed stress checkpoint equals old full scans with reverse partitions");
    }
}


// LC-54..57 (#5893): the land step runs the shared tactical economy and pad services on authored profiles.
constexpr sim::tactical::TypeId pad_type = 20, station_type = 21, site_type = 30, turret_type = 40, upgrade_type = 50;
struct EconomyCase { TacticalSetup setup; TacticalContent content; };

// A pad (id 5) and an income station (id 6), both static roots of player 1 with their own occupation, on any terrain.
EconomyCase economy_case(const std::shared_ptr<const LandTerrain>& terrain, const std::uint32_t pad_column,
    const std::uint32_t pad_row, const std::uint32_t station_row) {
    EconomyCase result;
    result.content = content(terrain, 1);
    result.setup = setup();
    result.setup.players.push_back({3, 3, 3, 0}); // the declared neutral player pad capture requires
    const auto place = [&](sim::EntityId id, TypeId type, std::uint32_t row) {
        UnitState unit; unit.entity_id = id; unit.type_id = type; unit.owner = 1;
        unit.position = {land_cell_centre(pad_column, terrain->spacing()), land_cell_centre(row, terrain->spacing()), whole(17)};
        result.setup.units.push_back(unit);
        result.content.land.static_objects.push_back(type);
        LandOccupation occupation; occupation.object = id; occupation.primary_passability = wall;
        for (std::uint32_t y = row - 1; y <= row + 1; ++y) for (std::uint32_t x = pad_column - 1; x <= pad_column + 1; ++x)
            occupation.primary_cells.push_back(y * terrain->width() + x);
        result.content.land.occupations.push_back(std::move(occupation));
    };
    place(5, pad_type, pad_row);
    place(6, station_type, station_row);
    for (const TypeId type : {pad_type, station_type, site_type, turret_type}) {
        DurabilityProfile health; health.type_id = type; health.max_hull = whole(type == turret_type ? 600 : 300);
        result.content.durability.profiles.push_back(health);
    }
    auto& economy = result.content.economy;
    economy.players = {{1, whole(1000), 0}, {2, whole(1000), 0}};
    StationMenu pad_menu; pad_menu.station = pad_type; pad_menu.faction = 1; pad_menu.station_producer = false;
    pad_menu.options = {{site_type, BuildKind::structure, BuildQueue::units, whole(100), 30, 30, 0, true}};
    StationMenu station_menu; station_menu.station = station_type; station_menu.faction = 1;
    BuildOption upgrade; upgrade.type = upgrade_type; upgrade.kind = BuildKind::upgrade; upgrade.queue = BuildQueue::upgrades;
    upgrade.price = whole(200); upgrade.build_frames = upgrade.ai_build_frames = 60; upgrade.available = true;
    station_menu.options = {upgrade};
    economy.menus = {pad_menu, station_menu};
    UpgradeProfile profile; profile.type = upgrade_type; economy.upgrades = {profile};
    IncomeProfile stream; stream.source = station_type; stream.per_frame = Fixed::from_raw(Fixed::scale); economy.income = {stream};
    economy.pads.neutral = 3;
    economy.pads.capture = {{pad_type, whole(100), whole(5), {1, 2}, false, true, true}};
    economy.pads.construction = {{site_type, turret_type, whole(100), 1, 1}};
    economy.pads.influence = {{pad_type, false}, {site_type, false}, {turret_type, false}};
    return result;
}

std::size_t count_events(const TacticalTick& tick, EventKind kind) {
    return static_cast<std::size_t>(std::count_if(tick.snapshot->events().begin(), tick.snapshot->events().end(),
        [kind](const auto& event) { return event.kind == kind; }));
}

// WBP-32 / G-04 / G-09: a custom completed child is both sellable and a structure host.
// No combat profiles: the sale must reconcile the roster before this very checkpoint.
enum class HostSale { approaching, inside, locked, mixed, blocked };
void sold_garrison_contract(EconomyCase input, const HostSale scenario) {
    const sim::InlineExecutor serial;
    const bool approaching = scenario == HostSale::approaching;
    const bool blocked = scenario == HostSale::blocked;
    input.content.economy.pad_sales = {{turret_type, Fixed::from_ratio(1, 2).value()}};
    input.content.economy.pads.capture.front().captures = false;
    auto& land = input.content.land;
    land.static_objects.push_back(turret_type);
    land.occupations.front().primary_cells.clear(); // keep the pad centre reachable by both squads
    land.companies.front().company.population_value = 1;
    input.setup.free_garrisons = {{1, 60, {11}, {2}}};
    input.setup.units[1].position.x = whole(200);
    units::LandGarrisonData entrant, host;
    entrant.entrant = true; entrant.categories = {"Infantry"};
    host.host = true; host.categories = entrant.categories; host.slots = 2;
    host.radius = whole(approaching ? 180 : 300);
    host.exit_distance = whole(blocked ? 2000 : 80); // beyond all placement rings in the blocked case
    land.garrisons = {{11, entrant}, {turret_type, host}};
    auto& victory = input.content.victory;
    victory.condition = VictoryCondition::all_enemy_units_destroyed;
    victory.relevant_types = {11, turret_type};
    victory.contenders = victory.controlled_players = victory.installed_players = {1, 2};
    victory.countdown_frames = 10;

    auto session = take(TacticalSession::create(input.setup, input.content));
    auto& state = checkpoint_detail::Access::state_for_testing(session);
    const auto member = session.land_movement()->members().front().object;
    const auto free_member = state.free_garrisons.front().registered.at(0);
    const auto original = session.unit_state(member).value();
    must(session.submit({{0, 1, 1}, {5}, PadBuildPayload{site_type}}));
    while (session.completed_tick() < 31) take(session.step(serial));
    const auto child = session.pads().at(5).constructed;
    testing::require(child && session.unit_state(child) && session.unit_state(child)->type_id == turret_type,
        "sale fixture built the linked final structure");
    must(session.submit({{session.completed_tick(), 1, 2}, {1, 2}, LandGarrisonPayload{child, 0}}));
    const auto ordered = take(session.step(serial));
    using Phase = session_detail::LandGarrisonPhase;
    const auto& entries = state.land->garrison_entries;
    testing::require(ordered.diagnostics.empty() && entries.size() == 2, "both garrison orders admitted");
    if (approaching) {
        testing::require(entries.at(1).phase == Phase::moving && entries.at(2).phase == Phase::fading,
            "sale fixture has one walker and one fading entrant");
    } else {
        for (auto i = 0U; i < session_detail::land_garrison_fade_frames; ++i) take(session.step(serial));
        testing::require(!session.unit_state(1) && !session.unit_state(2) && session.unit_state(child)
            && session.unit_state(child)->contained.size() == 2 && state.shares.contains(member),
            "both squads are inside the completed structure");
    }
    if (scenario == HostSale::locked) {
        // The lock has no command setter. Synchronize the retained pad stage on the next begin.
        state.pads.at(5).contents_locked = true;
        state.pad_stage.touch(5);
    } else if (scenario == HostSale::mixed) {
        must(session.submit({{session.completed_tick(), 1, 3}, {child}, LandUnloadPayload{2, false}}));
    } else if (blocked) {
        must(session.submit({{session.completed_tick(), 1, 3}, {child}, LandUnloadPayload{0, true}}));
        take(session.step(serial));
        testing::require(entries.at(1).phase == Phase::waiting_exit && entries.at(2).phase == Phase::waiting_exit,
            "blocked normal unload leaves both occupants waiting");
    }
    const auto tick = session.completed_tick();
    const auto credits = session.ledgers().front().credits;
    must(session.submit({{tick, 1, 4}, {child}, PadSellPayload{}}));
    const auto result = take(session.step(serial));
    const auto& pad = session.pads().at(5);
    const auto& garrison = state.free_garrisons.front();
    const auto events = result.snapshot->events();
    const auto losses = result.snapshot->losses();
    if (scenario == HostSale::locked) {
        expect(count_events(result, EventKind::order_rejected) == 1 && count_events(result, EventKind::pad_structure_sold) == 0
            && pad.constructed == child && session.unit_state(child) && session.unit_state(child)->contained.size() == 2
            && entries.size() == 2 && session.ledgers().front().credits.raw() == credits.raw() + whole(1).raw()
            && !session.unit_state(1) && !session.unit_state(2), "WBP-30: a locked sale leaves both squads inside");
    } else {
        expect(result.diagnostics.empty() && count_events(result, EventKind::pad_structure_sold) == 1
            && std::any_of(events.begin(), events.end(), [&](const Event& event) {
                return event.kind == EventKind::order_accepted && event.sequence == 4 && event.unit == child;
            }) && !session.unit_state(child) && !pad.constructed && !pad.cooldown_until && entries.empty()
            && session.ledgers().front().credits.raw() == credits.raw() + whole(51).raw(),
            "WBP-32: accepted child sale clears the link and entries, with one refund plus station income");
        if (approaching) {
            expect(session.unit_state(1) && session.unit_state(1)->order.kind == OrderKind::stop
                && session.unit_state(2) && session.unit_state(2)->order.kind == OrderKind::stop
                && session.unit_state(member) && session.unit_state(member)->order.kind == OrderKind::stop
                && state.land->searches.empty(), "G-04: late removal stops the walker and clears the fade");
        } else if (blocked) {
            const auto destroyed_once = [&](sim::EntityId id) {
                return std::count_if(events.begin(), events.end(), [&](const Event& event) {
                    return event.kind == EventKind::unit_destroyed && event.unit == id;
                }) == 1;
            };
            expect(!session.unit_state(1) && !session.unit_state(2) && !session.unit_state(member) && !session.unit_state(free_member)
                && !state.shares.contains(member) && garrison.registered.empty() && garrison.due_frame == tick + 60
                && count_events(result, EventKind::unit_destroyed) == 4 && destroyed_once(1) && destroyed_once(2)
                && destroyed_once(member) && destroyed_once(free_member) && losses.size() == 2
                && losses[0] == BattleLoss{1, 12, 0, 1, tick} && losses[1] == losses[0]
                && session.outcome() && session.outcome()->winner == 2 && count_events(result, EventKind::victory) == 1,
                "LG-DEADEXIT: two wrappers and two members lost, only members charged, refill and victory once");
        } else {
            // A targeted exit wins over entrant order. Otherwise the lower id gets the first spot.
            const bool mixed = scenario == HostSale::mixed;
            const auto first = session.unit_state(mixed ? 2 : 1), second = session.unit_state(mixed ? 1 : 2);
            const auto restored = session.unit_state(member);
            expect(first && second && restored && restored->owner == original.owner && restored->control == original.control
                && restored->controller_seat == original.controller_seat && session.land_movement()->squads().size() == 4
                && distance({first->position.x, first->position.y}, at(380, 180)) < Fixed::from_ratio(1, 100).value()
                && distance({first->position.x, first->position.y}, {second->position.x, second->position.y}) >= whole(2),
                "G-07/G-09: the first release keeps the exit and the sold structure releases the other squad clear of it");
        }
    }
    if (!blocked) expect(losses.empty() && count_events(result, EventKind::unit_destroyed) == 0 && !session.outcome()
        && state.shares.contains(member) && garrison.registered.size() == 1 && garrison.registered.front() == free_member
        && !garrison.due_frame,
        "survivors retain their population and free registration without host or occupant deaths");
    const auto saved = checkpoint_bytes(session);
    auto loaded = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(input.setup.content_identity),
        factory(input.content), serial));
    expect(loaded.work.resimulated_ticks == 0 && checkpoint_bytes(loaded.session) == saved,
        "the sale barrier restores byte for byte before another entrant poll");
    expect(take(loaded.session.step(serial)).state_sha256 == take(session.step(serial)).state_sha256,
        "the tick after the sale agrees with uninterrupted play");
}

struct EconomyOutcome { Bytes state, checkpoint; };
EconomyOutcome economy_run(const EconomyCase& input, const sim::PartitionExecutor& executor, const bool restore) {
    auto session = take(TacticalSession::create(input.setup, input.content));
    expect(session.ledgers().size() == 2 && session.ledgers()[0].credits == whole(1000) && session.pads().size() == 1
        && session.pads().begin()->first == 5, "LC-54: the land session opens its ledgers and registers the pad from the authored rows");
    // Player 1 builds on its pad; player 2 cannot (no menu of its faction on that pad); the upgrade is bought, cancelled
    // with a full refund, and bought again.
    must(session.submit({{0, 1, 1}, {5}, PadBuildPayload{site_type}}));
    must(session.submit({{0, 2, 1}, {5}, PadBuildPayload{site_type}}));
    must(session.submit({{3, 1, 2}, {6}, BuyPayload{upgrade_type}}));
    must(session.submit({{6, 1, 3}, {}, CancelPayload{1, 0}}));
    must(session.submit({{8, 1, 4}, {6}, BuyPayload{upgrade_type}}));
    const auto identities = checkpoint::tactical_identities(input.setup.content_identity);
    sim::EntityId site = 0;
    for (std::uint64_t tick = 0; tick < 120; ++tick) {
        const auto stepped = take(session.step(executor));
        const auto completed = tick + 1;
        const auto& player = session.ledgers()[0];
        if (tick == 0) {
            expect(count_events(stepped, EventKind::pad_construction_started) == 1 && stepped.diagnostics.size() == 1
                && stepped.diagnostics[0].code == diagnostic_codes::command_rejected,
                "LC-55: the pad build starts and the other faction's request is rejected with a diagnostic");
            site = session.pads().at(5).under_construction;
            expect(site != 0 && session.construction().size() == 1 && session.unit_state(site)
                && session.unit_state(site)->type_id == site_type && session.unit_state(site)->owner == 1,
                "LC-55: the construction site exists as a unit of the builder");
        }
        if (completed == 1) expect(player.credits == whole(901), "the price is debited once and one frame of income is paid");
        if (completed == 5) expect(player.queues[1].size() == 1 && player.credits == whole(1000 - 100 - 200 + 5),
            "the upgrade purchase debits its price into the upgrade queue");
        if (completed == 8) expect(player.queues[1].empty() && player.credits == whole(1000 - 100 + 8),
            "cancelling the queued upgrade refunds its full price");
        if (completed == 30) expect(session.pads().at(5).constructed == 0 && session.pads().at(5).under_construction == site,
            "the site stays under construction until its deadline");
        if (completed == 31) {
            const auto built = session.pads().at(5).constructed;
            expect(count_events(stepped, EventKind::pad_construction_completed) == 1 && built != 0 && built != site
                && session.pads().at(5).under_construction == 0 && session.construction().empty()
                && !session.unit_state(site) && session.unit_state(built) && session.unit_state(built)->type_id == turret_type
                && session.unit_state(built)->owner == 1 && session.durability_state(built)->hull == whole(600),
                "LC-55: completion replaces the site by the constructed turret with the hull the site grew");
        }
        if (restore && (tick == 0 || tick == 10 || tick == 29 || tick == 30 || tick == 70)) {
            const auto saved = checkpoint_bytes(session);
            auto resumed = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(input.content), executor));
            expect(resumed.work.resimulated_ticks == 0 && checkpoint_bytes(resumed.session) == saved,
                "a land checkpoint inside a build, a queue or after completion restores its created objects exactly");
            session = std::move(resumed.session);
        }
    }
    const auto& owner = session.ledgers()[0];
    expect(owner.credits == whole(1000 + 120 - 100 - 200) && owner.queues[1].empty() && owner.completed.size() == 1
        && owner.completed[0].type == upgrade_type && session.ledgers()[1].credits == whole(1000),
        "income streams pay the owner every frame and the second upgrade completes");
    auto replay = take(parse_replay(take(write_replay(session.record()))));
    auto playback = take(TacticalSession::from_replay(replay, input.content));
    for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) take(playback.step(executor));
    expect(playback.canonical_state_bytes() == session.canonical_state_bytes(), "the economy routes replay to the same land state");
    return {session.canonical_state_bytes(), checkpoint_bytes(session)};
}

// #6976 (WLPA-66, DEV-16): a buildable pad is a collision body only while it carries a building or its construction. A squad
// ordered onto an EMPTY pad walks up to it and onto it; ordered onto the same pad once a building stands there it stops beside
// the body, near it and not far away. The pad is the economy's pad (id 5, buildable by player 1) with the stock-like empty
// occupation; the stop distances are printed for the stage log.
struct ApproachResult { Bytes state; Fixed gap{whole(100000)}; bool reached{}; };
ApproachResult pad_approach(const sim::PartitionExecutor& executor, const bool built, const bool restore) {
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    auto input = economy_case(field.terrain, 15, 9, 15);
    for (auto& occupation : input.content.land.occupations) if (occupation.object == 5) occupation.primary_cells.clear();
    input.content.land.pad_bodies.push_back({pad_type, whole(10), whole(10), units::LandCollisionGroup::build_pad});
    const sim::math::Vec2 pad_centre{land_cell_centre(15, field.terrain->spacing()), land_cell_centre(9, field.terrain->spacing())};
    auto session = take(TacticalSession::create(input.setup, input.content));
    if (built) must(session.submit({{0, 1, 1}, {5}, PadBuildPayload{site_type}}));
    must(session.submit({{0, 1, 2}, {1}, MovePayload{{pad_centre.x, pad_centre.y, {}}}}));
    const auto identities = checkpoint::tactical_identities(input.setup.content_identity);
    ApproachResult result;
    for (int tick = 0; tick < 500; ++tick) {
        take(session.step(executor));
        const auto& squad = session.land_movement()->squads().front(); // the ordered squad (unit 1) has the lowest id
        result.gap = std::min(result.gap, distance(squad.position, pad_centre));
        result.reached = squad.order == LandMoveOrder::reached;
        if (restore && tick % 41 == 0) {
            const auto saved = checkpoint_bytes(session);
            auto resumed = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(input.content), executor));
            expect(checkpoint_bytes(resumed.session) == saved, "a land checkpoint taken while a squad approaches a pad restores exactly");
            session = std::move(resumed.session);
        }
    }
    result.state = session.canonical_state_bytes();
    return result;
}

void pad_approach_contracts() {
    const sim::InlineExecutor serial;
    const auto empty = pad_approach(serial, false, false);
    const auto occupied = pad_approach(serial, true, false);
    std::cout << "land pad approach: empty pad closest raw=" << empty.gap.raw() << " reached=" << empty.reached
              << ", occupied pad closest raw=" << occupied.gap.raw() << " reached=" << occupied.reached << '\n';
    expect(empty.reached && empty.gap < whole(8), "#6976: a squad ordered onto an empty pad walks up to its centre");
    expect(occupied.gap >= whole(10), "#6976: a pad that carries a building is still a body the squad does not enter");
    // Retail stops a walker beside a live building 72.5 from the pad centre, a distance that follows the building's size; this
    // fixture's 10 x 10 body and one-member squad stop at 16.5, so the bound is the fixture's, not the retail number.
    expect(occupied.gap < whole(60), "#6976: and a move ordered onto it ends beside it, not far away");
    expect(pad_approach(serial, false, true).state == empty.state && pad_approach(serial, true, true).state == occupied.state,
        "#6976: save and restore while a squad approaches a pad equals the uninterrupted run");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        test_support::ReverseOrderExecutor order(workers);
        for (const bool built : {false, true}) {
            const auto& reference = built ? occupied : empty;
            expect(pad_approach(threads, built, false).state == reference.state, "#6976: the pad approach equals on 1/2/4/8 workers");
            expect(pad_approach(order, built, false).state == reference.state, "#6976: the pad approach equals with reverse partitions");
        }
    }
}

// The enemy squad (ids 3 and 4) stands 130 units north of the pad, inside gun range, and kills what is built on it.
// The player's own squads (ids 1 and 2) are far away. A shot does 6 and a built object has 8 hull, so it takes two hits.
EconomyCase battle_case(const std::shared_ptr<const LandTerrain>& terrain, const std::uint32_t seconds, const bool pad_targetable) {
    auto result = economy_case(terrain, 15, 9, 15);
    auto& economy = result.content.economy;
    economy.pads.construction.front().seconds = seconds;
    economy.pads.capture.front().rebuild_frames = 15; // LC-56: the rebuild cooldown, 15 frames in this fixture
    for (auto& unit : result.setup.units) if (unit.entity_id == 5 || unit.entity_id == 6) unit.position.z = {};
    result.setup.units[0].position = {whole(60), whole(700), {}};
    result.setup.units[1].position = {whole(60), whole(740), {}};
    result.setup.units[2].position = {whole(310), whole(60), {}};
    result.setup.units[3].position = {whole(350), whole(60), {}};
    auto& rules = result.content;
    DamageRules damage;
    damage.shield_recharge_frames = 30; damage.damage_types = 1; damage.armor_types = 1; damage.armor_mods = {whole(1)};
    rules.durability.damage = damage;
    rules.durability.profiles.clear();
    for (const TypeId type : std::array<TypeId, 5>{12, pad_type, station_type, site_type, turret_type}) {
        DurabilityProfile health; health.type_id = type; health.allow_diminishing_firepower = false;
        health.max_hull = whole(type == 12 ? 4 : type == station_type || (type == pad_type && !pad_targetable) ? 300 : 8);
        rules.durability.profiles.push_back(health);
    }
    CombatProfile gun;
    gun.type_id = 12; gun.max_attack_distance = whole(150); gun.living_projectile_collision = true;
    gun.collision = CollisionBox{{whole(-2), whole(-2), whole(-2)}, {whole(2), whole(2), whole(4)}};
    WeaponProfile weapon;
    weapon.range = whole(150); weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 100;
    weapon.pulse_count = 1;
    ShotProfile shot; shot.damage = whole(6); shot.speed = whole(4); shot.max_travel = whole(500);
    weapon.shot = shot; gun.weapons.push_back(weapon);
    rules.combat.profiles.push_back(gun);
    rules.combat.footprints.push_back({12, whole(2), whole(2), whole(2)});
    for (const TypeId type : std::array<TypeId, 3>{pad_type, site_type, turret_type}) {
        if (type == pad_type && !pad_targetable) continue;
        if (type != pad_type && pad_targetable) continue; // the pad case shoots the pad alone
        auto body = gun; body.type_id = type; body.weapons.clear();
        rules.combat.profiles.push_back(body);
        rules.combat.footprints.push_back({type, whole(2), whole(2), whole(2)});
    }
    return result;
}

struct BattleResult {
    Bytes state;
    std::uint64_t death{};
    bool built{}, pad_present{}, rejected{}, clean{};
    std::uint32_t owner{};
    std::uint64_t cooldown_until{};
};

TacticalSession start_pad_battle(const EconomyCase& input) {
    auto session = take(TacticalSession::create(input.setup, input.content));
    must(session.submit({{0, 1, 1}, {5}, PadBuildPayload{site_type}}));
    return session;
}

void hacked_pad_checkpoints(EconomyCase input) {
    const sim::InlineExecutor serial;
    input.content.land.ability_effects = make_land_ability_effects();
    input.content.land.hacks[11] = {12, 1, {}, whole(1000), {turret_type}};
    AbilityProfile hack;
    hack.kind = AbilityKind::targeted_hack;
    hack.team = true;
    hack.recharge_frames = 10;
    UnitAbilityProfile team;
    team.type_id = 11;
    team.abilities = {hack};
    input.content.abilities.profiles = {team};
    input.setup.units.front().position = {whole(370), whole(190), {}};
    auto& point = input.content.economy.pads.capture.front();
    point.transition_seconds = whole(1);
    const auto restore = [&](const TacticalSession& session, const char* message) {
        const auto bytes = checkpoint_bytes(session);
        const auto loaded = checkpoint::load_tactical_checkpoint(bytes, checkpoint::tactical_identities(input.setup.content_identity),
            factory(input.content), serial);
        if (!loaded) std::cerr << message << ": " << loaded.error().message << '\n';
        expect(loaded && checkpoint_bytes(loaded.value().session) == bytes, message);
    };
    for (const bool linked : {false, true}) {
        point.destroy_when_child_dies = linked;
        auto session = start_pad_battle(input);
        while (session.completed_tick() < 31) take(session.step(serial));
        const auto child = session.pads().at(5).constructed;
        testing::require(child && session.unit_state(child), "the hack fixture completed its turret");
        must(session.submit({{31, 2, 1}, {3}, AbilityPayload{AbilityKind::targeted_hack, AbilityAction::activate, child}}));
        take(session.step(serial));
        take(session.step(serial));
        expect(session.unit_state(5)->owner == 2 && session.unit_state(child)->owner == 2,
            "the hack transfers the turret and its pad");
        restore(session, "the hacked turret and pad restore before any further changes");
        must(session.submit({{33, 2, 2}, {child}, DamagePayload{whole(600)}}));
        take(session.step(serial));
        expect(!session.unit_state(child), "the hacked turret was destroyed");
        if (linked) {
            expect(!session.unit_state(5), "the linked hacked pad dies during economy");
            restore(session, "the checkpoint immediately after linked pad death restores");
            continue;
        }
        expect(session.unit_state(5)->owner == 3, "the lost turret returns its hacked pad to neutral");
        restore(session, "the neutral pad restores after turret loss");
        for (int i = 0; i < 90 && session.unit_state(5)->owner != 1; ++i) take(session.step(serial));
        expect(session.unit_state(5)->owner == 1, "the nearby first squad recaptures the empty pad");
        restore(session, "the recaptured pad restores with its new owner");
        must(session.submit({{session.completed_tick(), 1, 2}, {5}, ScriptChangeOwnerPayload{3}}));
        take(session.step(serial));
        expect(session.unit_state(5)->owner == 3, "the script transfers the formerly hacked pad");
        restore(session, "the script-transferred pad restores with its new owner");
    }
}

// WBP-27/28: combat kills the turret first. Only the linked pad can die later in economy.
void turret_loss_contract(const EconomyCase& input, const bool destroy_pad) {
    const sim::InlineExecutor serial;
    auto session = start_pad_battle(input);
    for (std::uint64_t tick = 0; tick < 260; ++tick) {
        const auto pad = session.pads().find(5);
        if (pad == session.pads().end()) break;
        const auto turret = pad->second.constructed;
        const auto before = session.snapshot();
        const auto step = take(session.step(serial));
        if (turret == 0 || session.unit_state(turret)) {
            expect(step.snapshot->losses().empty() && count_events(step, EventKind::unit_destroyed) == 0,
                "building the turret does not count as a death");
            continue;
        }

        std::vector<Event> deaths;
        for (const auto& event : step.snapshot->events())
            if (event.kind == EventKind::unit_destroyed) deaths.push_back(event);
        std::vector<Event> expected{{tick, EventKind::unit_destroyed, 1, 0, turret}};
        std::vector<BattleLoss> losses{{1, turret_type, 2, 1, tick}};
        if (destroy_pad) {
            expected.push_back({tick, EventKind::unit_destroyed, 1, 0, 5});
            losses.push_back({1, pad_type, 0, 1, tick});
            expect(!session.unit_state(5) && !session.pads().contains(5), "the linked pad and its record are gone");
        } else {
            const auto survivor = session.unit_state(5);
            const PlayerId holder = input.content.economy.pads.capture.front().captures ? 3 : 1;
            expect(survivor && survivor->owner == holder && session.pads().contains(5)
                && session.pads().at(5).constructed == 0, "the default pad survives unlinked, and only a capture point goes neutral");
            expect(count_events(step, EventKind::pad_captured) == (holder == 3 ? 1U : 0U), "only a capture point reports a new owner");
        }
        expect(deaths == expected, "the turret destruction precedes any pad destruction on the same tick");
        expect(std::ranges::equal(step.snapshot->losses(), losses), "only the turret loss credits the shooter");
        const auto saved = checkpoint_bytes(session);
        auto loaded = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(input.setup.content_identity),
            factory(input.content), serial));
        expect(loaded.work.resimulated_ticks == 0 && checkpoint_bytes(loaded.session) == saved
            && std::ranges::equal(loaded.session.snapshot()->losses(), losses),
            "the death tick restores the complete ordered loss history without replay");
        const auto next = take(session.step(serial));
        const auto resumed = take(loaded.session.step(serial));
        expect(next.state_sha256 == resumed.state_sha256 && checkpoint_bytes(session) == checkpoint_bytes(loaded.session)
            && count_events(next, EventKind::unit_destroyed) == 0 && count_events(resumed, EventKind::unit_destroyed) == 0
            && std::ranges::equal(next.snapshot->losses(), losses) && std::ranges::equal(resumed.snapshot->losses(), losses),
            "continued and restored play agree without repeating a destruction or loss");
        expect(before->losses().empty(), "the snapshot before turret death retains its empty loss history");
        return;
    }
    expect(false, "the enemy destroys a completed turret during the pad battle");
}

BattleResult economy_battle(const EconomyCase& input, const sim::PartitionExecutor& executor, const bool restore) {
    auto session = start_pad_battle(input);
    const auto identities = checkpoint::tactical_identities(input.setup.content_identity);
    BattleResult result;
    bool started = false;
    for (std::uint64_t tick = 0; tick < 260; ++tick) {
        take(session.step(executor));
        if (const auto pad = session.pads().find(5); pad != session.pads().end()) {
            started = started || pad->second.under_construction != 0;
            result.built = result.built || pad->second.constructed != 0;
            if (started && result.death == 0 && pad->second.under_construction == 0 && pad->second.constructed == 0)
                result.death = tick;
        }
        // A save at every third frame: inside the build, while an enemy squad holds the site or the turret as its
        // target, on the frame a built object dies, and after the pad changed hands or died.
        if (restore && tick % 3 == 0) {
            const auto saved = checkpoint_bytes(session);
            auto resumed = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(input.content), executor));
            expect(resumed.work.resimulated_ticks == 0 && checkpoint_bytes(resumed.session) == saved,
                "a land checkpoint taken during a pad battle restores exactly");
            session = std::move(resumed.session);
        }
    }
    result.pad_present = session.pads().contains(5);
    if (result.pad_present) {
        result.owner = session.unit_state(5)->owner;
        result.cooldown_until = session.pads().at(5).cooldown_until;
        // The player cannot build again on the pad it lost: the build is rejected and nothing is created.
        must(session.submit({{session.completed_tick(), 1, 2}, {5}, PadBuildPayload{site_type}}));
        const auto again = take(session.step(executor));
        result.rejected = count_events(again, EventKind::order_rejected) == 1 && session.construction().empty();
    }
    // units() returns a vector by value: take one copy so begin and end belong to the same vector.
    const auto survivors = session.units();
    result.clean = session.construction().empty() && std::none_of(survivors.begin(), survivors.end(),
        [](const UnitState& unit) { return unit.type_id == site_type || unit.type_id == turret_type; });
    result.state = session.canonical_state_bytes();
    return result;
}

// LR4-06/24: the completed child offers two projects. Its death cancels the long
// project at that producer. Only the already held object can move to station 6.
void research_holder_loss(EconomyCase input, const bool alternate, const bool income = false) {
    auto& economy = input.content.economy;
    // WPR-87: the held card is also a tech card, whose loss lowers the level it gave.
    for (auto& player : economy.players) player.max_tech = 2;
    economy.upgrades.front().increments_tech = economy.upgrades.front().loss_lowers_tech = true;
    if (income) {
        // Keep the station stream alive through producer death. Its next
        // payment distinguishes reassignment from a stale attachment.
        auto& stream = economy.income.front();
        stream.base_value = whole(30); stream.interval_seconds = whole(1);
        IncomeModifier effect;
        effect.target_source = stream.source; effect.percentage = whole(1);
        economy.upgrades.front().income_modifiers.push_back(effect);
    }
    auto menu = economy.menus.back();
    menu.station = turret_type;
    menu.options.front().build_frames = menu.options.front().ai_build_frames = 1;
    auto long_project = menu.options.front();
    long_project.type = 51;
    long_project.build_frames = long_project.ai_build_frames = 300;
    menu.options.push_back(long_project);
    if (!alternate) economy.menus.back().options.clear();
    economy.menus.back().options.push_back(long_project);
    economy.menus.push_back(menu);
    UpgradeProfile profile; profile.type = long_project.type;
    economy.upgrades.push_back(profile);
    const sim::InlineExecutor serial;
    auto session = take(TacticalSession::create(input.setup, input.content));
    must(session.submit({{0, 1, 1}, {5}, PadBuildPayload{site_type}}));
    for (unsigned frame = 0; frame < 31; ++frame) take(session.step(serial));
    const auto producer = session.pads().at(5).constructed;
    expect(producer != 0, "the completed child can start research");
    if (!producer) return;
    must(session.submit({{31, 1, 2}, {producer}, BuyPayload{upgrade_type}}));
    must(session.submit({{31, 1, 3}, {producer}, BuyPayload{long_project.type}}));
    take(session.step(serial));
    take(session.step(serial));
    const auto& active = session.ledgers().front();
    expect(active.completed.size() == 1 && active.completed.front().station == producer
        && active.queues[1].size() == 1 && active.queues[1].front().station == producer,
        "the producer holds one completion and still has work queued");
    if (active.completed.empty()) return;
    expect(active.tech_level == 1, "WPR-22: the held tech card raised its owner");
    const auto object = active.completed.front().object;
    std::int64_t extra = 0;
    while (session.completed_tick() < 260 && session.unit_state(producer)) {
        const auto before = session.ledgers().front().credits;
        take(session.step(serial));
        if (income) {
            const bool retained = session.unit_state(producer) || alternate;
            if (retained) ++extra;
            expect(session.ledgers().front().credits.raw() - before.raw() == whole(retained ? 2 : 1).raw(),
                "a surviving stream loses its bonus before payment only when the last eligible holder dies");
        }
    }
    const auto& after = session.ledgers().front();
    expect(!session.unit_state(producer) && after.queues[1].empty() && after.pool.empty()
        && after.credits == whole(1000 - 100 - 400 + static_cast<std::int64_t>(session.completed_tick()) + extra),
        "losing the producer invalidates queued research without a human refund or reassignment");
    expect(object != 0 && after.lifetime.at(upgrade_type) == 1 && (alternate
        ? after.completed.size() == 1 && after.completed.front().station == 6 && after.completed.front().object == object
        : after.completed.empty()), "only a matching menu retains the original research object after holder loss");
    expect(after.tech_level == (alternate ? 1U : 0U), "WPR-87: tech falls with the card, not with a holder it can leave");
    const auto saved = checkpoint_bytes(session);
    auto resumed = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(input.setup.content_identity),
        factory(input.content), serial));
    expect(checkpoint_bytes(resumed.session) == saved, "research after holder loss restores exactly");
}

// WBP-28: a stock base slot is no capture point. It stays with its owner, who builds there again after the cooldown.
void base_slot_rebuild(EconomyCase input) {
    const sim::InlineExecutor serial;
    input.setup.units[2].position = {whole(900), whole(700), {}}; // no enemy near the slot
    input.setup.units[3].position = {whole(900), whole(740), {}};
    auto session = start_pad_battle(input);
    while (session.completed_tick() < 31) take(session.step(serial));
    const auto lost = session.pads().at(5).constructed;
    testing::require(lost && session.unit_state(lost), "the base slot completed its building");
    must(session.submit({{31, 2, 1}, {lost}, DamagePayload{whole(600)}}));
    take(session.step(serial));
    const auto& slot = session.pads().at(5);
    expect(!session.unit_state(lost) && slot.constructed == 0 && session.unit_state(5)->owner == 1 && slot.target == 1,
        "a base slot stays with its owner when its building is destroyed");
    expect(slot.cooldown_until > session.completed_tick(), "the base slot starts its rebuild cooldown");
    must(session.submit({{32, 1, 2}, {5}, PadBuildPayload{site_type}}));
    expect(count_events(take(session.step(serial)), EventKind::order_rejected) == 1 && session.construction().empty(),
        "nothing is built on the slot during the cooldown");
    while (session.completed_tick() < session.pads().at(5).cooldown_until) take(session.step(serial));
    must(session.submit({{session.completed_tick(), 1, 3}, {5}, PadBuildPayload{site_type}}));
    for (int frame = 0; frame < 32; ++frame) take(session.step(serial));
    const auto rebuilt = session.pads().at(5).constructed;
    expect(rebuilt && rebuilt != lost && session.unit_state(rebuilt)->owner == 1, "the owner rebuilds on the same slot");
    const auto saved = checkpoint_bytes(session);
    expect(checkpoint_bytes(take(checkpoint::load_tactical_checkpoint(saved,
        checkpoint::tactical_identities(input.setup.content_identity), factory(input.content), serial)).session) == saved,
        "the rebuilt base slot restores exactly");
}

void battle_contracts() {
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    const sim::InlineExecutor serial;
    // A turret killed on its pad: the pad goes to the neutral player and starts its rebuild cooldown (WBP-28).
    const auto turret = battle_case(field.terrain, 1, false);
    turret_loss_contract(turret, false);
    auto base = turret;
    base.content.economy.pads.capture.front().captures = false;
    turret_loss_contract(base, false);
    base_slot_rebuild(base);
    auto linked = turret;
    linked.content.economy.pads.capture.front().destroy_when_child_dies = true;
    turret_loss_contract(linked, true);
    research_holder_loss(turret, true);
    research_holder_loss(turret, false);
    research_holder_loss(turret, true, true);
    research_holder_loss(turret, false, true);
    const auto killed = economy_battle(turret, serial, true);
    expect(killed.built && killed.death != 0 && killed.pad_present && killed.owner == 3 && killed.clean
        && killed.cooldown_until == killed.death + 15 && killed.rejected,
        "LC-55/56: a killed turret neutralizes its pad, starts the rebuild cooldown and leaves no object behind");
    // A site killed while it is being built.
    const auto site = battle_case(field.terrain, 4, false);
    const auto unfinished = economy_battle(site, serial, true);
    expect(!unfinished.built && unfinished.death != 0 && unfinished.pad_present && unfinished.owner == 3 && unfinished.clean
        && unfinished.cooldown_until == unfinished.death + 15 && unfinished.rejected,
        "LC-55/56: a killed construction site neutralizes its pad and starts the rebuild cooldown");
    // The pad itself killed while a site stands on it: the site goes with it.
    const auto pad = battle_case(field.terrain, 4, true);
    const auto destroyed = economy_battle(pad, serial, true);
    expect(!destroyed.pad_present, "LC-55: the enemy squad kills the pad");
    expect(destroyed.clean, "LC-55: a killed pad takes its construction site with it");
    for (const auto* input : std::initializer_list<const EconomyCase*>{&turret, &base, &site, &pad}) {
        const auto baseline = economy_battle(*input, serial, false);
        expect(economy_battle(*input, serial, true).state == baseline.state,
            "a land pad battle with a save every third frame ends in the state of the straight run");
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter threads(workers);
            expect(economy_battle(*input, threads, false).state == baseline.state,
                "land pad battle state equals on 1/2/4/8 workers");
        }
    }
}

// WPR-33: a buy with a prerequisite reads the ownership census, which a restore does not carry. The same buys give the
// same state with and without a save between them.
void prerequisite_contracts() {
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    auto input = economy_case(field.terrain, 15, 9, 15);
    BuildOption gated; gated.type = 51; gated.kind = BuildKind::upgrade; gated.queue = BuildQueue::upgrades;
    gated.price = whole(50); gated.build_frames = gated.ai_build_frames = 10; gated.available = true;
    gated.requirements.prerequisites = {pad_type};
    input.content.economy.menus[1].options.push_back(gated);
    UpgradeProfile profile; profile.type = 51; input.content.economy.upgrades.push_back(profile);
    const sim::InlineExecutor serial;
    const auto buy_twice = [&](const bool restore) {
        auto session = take(TacticalSession::create(input.setup, input.content));
        must(session.submit({{2, 1, 1}, {6}, BuyPayload{51}}));
        must(session.submit({{5, 1, 2}, {6}, BuyPayload{51}}));
        const auto identities = checkpoint::tactical_identities(input.setup.content_identity);
        for (std::uint64_t tick = 0; tick < 8; ++tick) {
            take(session.step(serial));
            if (restore && tick == 3) {
                auto resumed = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(session), identities,
                    factory(input.content), serial));
                session = std::move(resumed.session);
            }
        }
        expect(session.ledgers()[0].queues[1].size() == 2 && session.ledgers()[0].credits == whole(1000 - 50 - 50 + 8),
            "a buy whose prerequisite the player owns is accepted before and after a save");
        return session.canonical_state_bytes();
    };
    expect(buy_twice(false) == buy_twice(true), "the same buys give the same state with and without a save between them");
}

struct LandConsole final : presentation::console::SequenceSource {
    presentation::ui::CommandScheduler scheduler{1};
    presentation::console::BattleFacts facts;

    LandConsole() {
        facts.space = false;
        facts.permitted = true;
        facts.me = 1;
        facts.players = {{1, "Blue", true}, {2, "Red", true}, {3, "Neutral", false}};
        facts.sequences = this;
    }
    std::uint64_t next(PlayerId) override { return scheduler.reserve_sequence(); }
    void issue(std::string_view line) {
        facts.tick = scheduler.open_tick();
        auto result = presentation::console::execute_battle_line(line, facts);
        if (result.refused || result.commands.size() != 1) throw std::runtime_error(std::string(line));
        must(scheduler.issue_debug(std::move(result.commands)));
    }
};

// RCC-031: one typed catalog and one allocator serve both kinds of placement.
void land_console_pair(EconomyCase input) {
    const sim::InlineExecutor serial;
    auto& rules = input.content;
    auto& land = rules.land;
    land.occupations.front().primary_cells.clear(); // an empty pad is walkable
    land.reinforcement.enabled = true;
    land.reinforcement.use_points = false;
    land.reinforcement.base_capacity = 3;
    land.reinforcement.caps = {{1, 3}, {2, 3}};
    auto mounted = land.companies.front();
    mounted.type = 60;
    mounted.company.id = "Officer_Team";
    mounted.company.population_value = 1;
    auto& hero = mounted.company.members.front();
    hero.type = "Officer";
    hero.kind = units::LandObjectKind::hero;
    hero.named_hero = true;
    hero.create_team = false;
    hero.unique_ground_unit = "Officer_Walker";
    const TypeId rider = core::object_type_crc(hero.type);
    const TypeId walker_type = core::object_type_crc(hero.unique_ground_unit);
    mounted.members.front().type = walker_type;
    land.companies.push_back(mounted);
    // Include all four types in the production census, even the non-spatial rider.
    auto gated = rules.economy.menus[1].options.front();
    gated.type = 51;
    gated.requirements.prerequisites = {turret_type, mounted.type, walker_type, rider};
    std::sort(gated.requirements.prerequisites.begin(), gated.requirements.prerequisites.end());
    rules.economy.menus[1].options.push_back(gated);
    UpgradeProfile profile;
    profile.type = gated.type;
    rules.economy.upgrades.push_back(profile);
    const auto pad = input.setup.units.at(4).position;
    const sim::math::Vec3 clear_ground{whole(500), whole(400), {}};
    for (const auto alias : {mounted.type, walker_type, rider}) {
        auto ambiguous = rules.economy;
        ambiguous.pads.construction.front().constructed = alias;
        auto health = rules.durability;
        health.profiles.back().type_id = alias;
        auto unambiguous = land;
        unambiguous.companies.pop_back();
        expect(land_console_structure(unambiguous, ambiguous, health, rules.abilities, pad_type, 1, alias) != nullptr,
            "the same completed type is otherwise admitted on this pad");
        expect(!land_console_company(land, mounted, ambiguous)
            && !land_console_structure(land, ambiguous, health, rules.abilities, pad_type, 1, alias),
            "a completed type cannot double as the company, vehicle or passenger");
    }
    {
        // #10887: a building that pays or serves is a result of its pad like any other.
        auto earning = rules.economy;
        IncomeProfile stream;
        stream.source = turret_type;
        stream.per_frame = whole(1);
        earning.income = {stream};
        auto serving = land;
        serving.reinforcement.capacities = {{turret_type, 2}};
        expect(land_console_structure(serving, earning, rules.durability, rules.abilities, pad_type, 1, turret_type) != nullptr,
            "income and population room keep a completed structure on its pad's list");
    }

    {
        auto fogged = rules;
        const auto& terrain = *rules.land_terrain;
        fogged.fog = take(skirmish::land_fog_rules(terrain.width(), terrain.height(), terrain.spacing(),
            terrain.spacing(), whole(6)));
        SensorProfile sensor;
        sensor.type_id = 12;
        sensor.reveal_range = whole(100);
        fogged.sensors.push_back(sensor);
        auto game = take(TacticalSession::create(input.setup, fogged));
        const sim::math::Vec3 hidden{whole(310), whole(100), {}};
        expect(take(game.reinforcement_point(2, mounted.type, hidden))
            && !take(game.reinforcement_point(1, mounted.type, hidden)), "only the requested owner can see this point");
        LandConsole console;
        console.facts.types = {{mounted.type, mounted.company.id, true, true, {}}};
        console.facts.cursor = hidden;
        console.issue("su Officer_Team 1 p2");
        must(game.submit(console.scheduler.take(0).at(0)));
        // Owner 12-22: the paid drop above keeps its fog rule; the console spawn has none (RCC-031).
        expect(count_events(take(game.step(serial)), EventKind::order_rejected) == 0 && !game.script_references().empty(),
            "the console spawns where the issuer cannot see");
    }

    for (const bool site_first : {false, true}) {
        LandConsole console;
        console.facts.types = {{turret_type, "Completed_Tower", true, true, {}}, {mounted.type, mounted.company.id, true, true, {}}};
        console.facts.cursor = pad;
        console.issue(site_first ? "su Completed_Tower" : "su Officer_Team");
        console.issue(site_first ? "su Officer_Team" : "su Completed_Tower");
        console.facts.cursor = clear_ground;
        console.issue("su Officer_Team");
        auto orders = console.scheduler.take(0);
        auto game = take(TacticalSession::create(input.setup, rules));
        const auto first = game.next_entity_id();
        for (const auto& order : orders) must(game.submit(order));
        must(game.submit({{0, 1, 10}, {6}, BuyPayload{upgrade_type}}));
        const auto step = take(game.step(serial));
        const auto log = game.debug_use_records(0);
        testing::require(log.size() == 3 && log[0].accepted && !log[1].accepted && log[2].accepted
            && count_events(step, EventKind::order_rejected) == 1, "the first occupant blocks the second in either order");
        const auto team = first + (site_first ? 1U : 3U);
        const auto vehicle = game.unit_state(team + 1);
        const auto& state = checkpoint_detail::Access::state_for_testing(game);
        const auto ref = console_spawn_reference(orders.at(2).key.sequence);
        const auto refs = game.script_references();
        expect(game.next_entity_id() == team + 3 && vehicle && vehicle->type_id == walker_type
            && vehicle->contained.size() == 1 && vehicle->contained.front().entity_id == team + 2
            && vehicle->contained.front().type_id == rider && !game.unit_state(team + 2)
            && !state.land->bindings.contains(team + 2) && !state.shares.contains(team + 2)
            && state.shares.contains(team + 1) && state.shares.size() == (site_first ? 1U : 2U)
            && refs.size() == (site_first ? 3U : 4U) && refs[refs.size() - 2] == std::pair{ref, team + 1}
            && refs.back() == std::pair{ref + 1, team}, "the passenger consumes an id but no share or script reference");
        expect(game.pads().at(5).constructed == (site_first ? first : 0)
            && !game.production_counts(1, turret_type).current_player && !game.production_counts(1, mounted.type).current_player
            && !game.production_counts(1, walker_type).current_player && !game.production_counts(1, rider).current_player
            && game.ledgers()[0].queues[1].size() == 1 && game.ledgers()[0].queues[1].front().type == upgrade_type
            && game.ledgers()[0].credits == whole(801), "only the ordinary upgrade enters the queue and costs credits");
        if (!site_first) {
            // Move only the first order off the pad. The next free id must
            // skip the nested rider before the structure takes its slot.
            auto separate = take(TacticalSession::create(input.setup, rules));
            std::get<ScriptCreateObjectPayload>(orders.front().payload).position = clear_ground;
            must(separate.submit(orders.front()));
            must(separate.submit(orders.at(1)));
            const auto placed = take(separate.step(serial));
            expect(!count_events(placed, EventKind::order_rejected) && !separate.unit_state(first + 2)
                && separate.pads().at(5).constructed == first + 3 && separate.next_entity_id() == first + 4
                && separate.script_references().size() == 3, "a following pad result cannot reuse the rider id");
            continue;
        }
        auto reused = orders.front();
        reused.key.tick = 1;
        auto& payload = std::get<ScriptCreateObjectPayload>(reused.payload);
        payload.type = mounted.type;
        payload.position = {whole(600), whole(400), {}};
        must(game.submit(reused));
        expect(count_events(take(game.step(serial)), EventKind::order_rejected) == 1
            && game.next_entity_id() == team + 3 && game.script_references() == refs,
            "a later company cannot claim a pad's block even on clear ground");
        const auto saved = checkpoint_bytes(game);
        auto loaded = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(input.setup.content_identity),
            factory(rules), serial));
        expect(!loaded.work.resimulated_ticks && checkpoint_bytes(loaded.session) == saved
            && !loaded.session.production_counts(1, turret_type).current_player
            && !loaded.session.production_counts(1, mounted.type).current_player
            && !loaded.session.pad_sale_allowed(1, first), "both live exclusions survive direct recovery and refused reuse");
        auto swapped = game.record();
        std::swap(std::get<ScriptCreateObjectPayload>(swapped.commands.at(0).payload).type,
            std::get<ScriptCreateObjectPayload>(swapped.commands.at(2).payload).type);
        auto mismatched = take(TacticalSession::from_replay(swapped, rules));
        must(mismatched.load_checkpoint_state(take(game.save_checkpoint_state())));
        expect(!mismatched.load_land_checkpoint_state(take(game.save_land_checkpoint_state())),
            "a structure and a mounted company cannot exchange creation blocks on recovery");
        auto replay = take(TacticalSession::from_replay(take(parse_replay(take(write_replay(game.record())))), rules));
        test_support::ReverseOrderExecutor reverse(4);
        while (replay.completed_tick() < game.completed_tick()) take(replay.step(reverse));
        expect(checkpoint_bytes(replay) == saved, "mixed console orders and a normal queue replay together");
    }
}

void land_console_site(EconomyCase input) {
    const sim::InlineExecutor serial;
    input.setup.debug_permitted = true;
    auto& rules = input.content;
    rules.land.pad_bodies.push_back({pad_type, whole(10), whole(10), units::LandCollisionGroup::build_pad});
    rules.economy.pad_sales = {{turret_type, Fixed::from_ratio(1, 2).value()}};
    rules.economy.pads.capture.front().attachment.x = whole(2);
    auto producer = rules.economy.menus.back();
    producer.station = turret_type;
    rules.economy.menus.push_back(producer);
    land_console_pair(input);
    const auto& pad = input.setup.units.at(4);
    LandConsole console;
    console.facts.types = {{turret_type, "Completed_Tower", true, true, {}}};
    console.facts.cursor = pad.position;
    console.issue("su Completed_Tower");
    const auto spawn = console.scheduler.take(0).at(0);
    const auto& create = std::get<ScriptCreateObjectPayload>(spawn.payload);
    const auto refused = [&](const EconomyCase& scene, ScriptCreateObjectPayload request) {
        auto session = take(TacticalSession::create(scene.setup, scene.content));
        const auto cursor = session.next_entity_id();
        auto order = spawn;
        order.payload = request;
        must(session.submit(order));
        const auto step = take(session.step(serial));
        expect(count_events(step, EventKind::order_rejected) == 1 && session.next_entity_id() == cursor
            && !session.pads().at(5).constructed && session.construction().empty(), "a refused site reserves nothing");
    };
    auto wrong = create;
    wrong.type = site_type;
    refused(input, wrong);
    wrong = create;
    wrong.position.x = whole(50);
    refused(input, wrong);
    wrong = create;
    wrong.owner = 2;
    refused(input, wrong);
    auto unavailable = input;
    unavailable.content.economy.menus.front().options.front().available = false;
    refused(unavailable, create);
    auto open = input;
    open.content.land.pad_bodies.clear();
    refused(open, create);
    auto blocked = input;
    blocked.content.economy.pads.capture.front().radius = whole(160);
    refused(blocked, create);
    auto occupied = input;
    occupied.content.land.occupations.front().primary_cells.clear();
    occupied.setup.units.front().position = pad.position;
    refused(occupied, create);
    {
        auto income = rules;
        auto stream = income.economy.income.front();
        stream.source = turret_type;
        income.economy.income.push_back(stream);
        auto game = take(TacticalSession::create(input.setup, income));
        const auto id = game.next_entity_id();
        must(game.submit(spawn));
        const auto placed = take(game.step(serial));
        expect(!count_events(placed, EventKind::order_rejected) && game.pads().at(5).constructed == id
            && game.next_entity_id() == id + 1 && game.construction().empty(),
            "an income tower occupies the pad immediately without a build queue");
        const auto before = game.ledgers()[0].credits;
        take(game.step(serial));
        expect(game.ledgers()[0].credits.raw() - before.raw() == whole(2).raw(),
            "the station and the console tower each pay their owner one credit per frame");
    }
    auto fogged_site = input;
    const auto& terrain = *rules.land_terrain;
    fogged_site.content.fog = take(skirmish::land_fog_rules(terrain.width(), terrain.height(), terrain.spacing(),
        terrain.spacing(), whole(6)));
    SensorProfile sensor;
    sensor.type_id = 12;
    sensor.reveal_range = whole(10);
    fogged_site.content.sensors.push_back(sensor);
    {   // Owner 12-22: the console needs no sight of the pad.
        auto session = take(TacticalSession::create(fogged_site.setup, fogged_site.content));
        const auto id = session.next_entity_id();
        must(session.submit(spawn));
        take(session.step(serial));
        expect(session.pads().at(5).constructed == id, "a fogged pad takes a console structure");
    }
    // An earlier human pad order still owns the delayed build pass.
    auto paid = take(TacticalSession::create(input.setup, rules));
    auto later = spawn;
    later.key.sequence = 2;
    std::get<ScriptCreateObjectPayload>(later.payload).identity = console_spawn_reference(2);
    must(paid.submit({{0, 1, 1}, {5}, PadBuildPayload{site_type}}));
    must(paid.submit(later));
    const auto paid_step = take(paid.step(serial));
    expect(count_events(paid_step, EventKind::order_rejected) == 1 && paid.pads().at(5).under_construction
        && !paid.pads().at(5).constructed && paid.ledgers()[0].credits == whole(901), "the paid order keeps its site and charge");

    auto session = take(TacticalSession::create(input.setup, rules));
    const auto child = session.next_entity_id();
    must(session.submit(spawn));
    must(session.submit(later));
    const auto step = take(session.step(serial));
    const auto& state = checkpoint_detail::Access::state_for_testing(session);
    const auto unit = session.unit_state(child);
    testing::require(unit && unit->owner == 1 && unit->type_id == turret_type && !unit->purchase_token
        && unit->position.x == take(sim::math::add(pad.position.x, whole(2))) && unit->position.z == Fixed::from_raw(Fixed::scale / 10)
        && session.pads().at(5).constructed == child && session.next_entity_id() == child + 1,
        "one real completed structure at the pad attachment");
    expect(count_events(step, EventKind::order_rejected) == 1 && !count_events(step, EventKind::pad_construction_completed)
        && session.ledgers()[0].credits == whole(1001) && session.construction().empty()
        && !session.production_counts(1, turret_type).current_player && !session.build_allowed(1, child, upgrade_type)
        && !session.pad_sale_allowed(1, child) && !state.shares.contains(child) && !state.land->requests.contains(child)
        && state.land->dynamic_children.size() == 1 && state.land->dynamic_children.front() == child
        && std::any_of(step.snapshot->instances().begin(), step.snapshot->instances().end(), [&](const auto& instance) {
            return instance.entity_id == child && instance.script_identity == create.identity;
        }), "no purchase, second occupant, mobile wrapper, sale, seller or prerequisite credit");
    const auto saved = checkpoint_bytes(session);
    const auto ids = checkpoint::tactical_identities(input.setup.content_identity);
    auto recovered = take(checkpoint::load_tactical_checkpoint(saved, ids, factory(rules), serial));
    expect(!recovered.work.resimulated_ticks && checkpoint_bytes(recovered.session) == saved
        && !recovered.session.production_counts(1, turret_type).current_player
        && !recovered.session.pad_sale_allowed(1, child), "the linked console child restores with its exclusions");
    for (auto* game : {&session, &recovered.session}) {
        must(game->submit({{1, 1, 3}, {child}, PadSellPayload{}}));
        const auto sale = take(game->step(serial));
        expect(count_events(sale, EventKind::order_rejected) == 1 && !count_events(sale, EventKind::pad_structure_sold)
            && game->ledgers()[0].credits == whole(1002) && game->land_movement()->pads().size() == 1,
            "sale cannot turn a debug child into credits or release its collision body");
    }
    expect(checkpoint_bytes(session) == checkpoint_bytes(recovered.session), "live and restored pad service agree");
    for (unsigned i = 0; i < 260 && session.unit_state(child); ++i) take(session.step(serial));
    expect(!session.unit_state(child) && !session.pads().at(5).constructed && session.unit_state(5)->owner == 3
        && session.pads().at(5).cooldown_until > session.completed_tick() && state.land->dynamic_children.empty(),
        "combat removes the child, releases the pad and starts its normal cooldown");
    test_support::ReverseOrderExecutor reverse(4);
    const auto log = take(parse_replay(take(write_replay(session.record()))));
    auto replay = take(TacticalSession::from_replay(log, rules));
    while (replay.completed_tick() < log.final_tick_count) take(replay.step(reverse));
    expect(checkpoint_bytes(replay) == checkpoint_bytes(session), "reverse partition replay includes site creation and loss");

    auto exposed = battle_case(rules.land_terrain, 1, true);
    exposed.setup.debug_permitted = true;
    exposed.content.land.pad_bodies = rules.land.pad_bodies;
    auto parent_loss = take(TacticalSession::create(exposed.setup, exposed.content));
    must(parent_loss.submit(spawn));
    take(parent_loss.step(serial));
    const auto linked = parent_loss.pads().at(5).constructed;
    testing::require(linked != 0, "the vulnerable pad carries its console structure");
    for (unsigned i = 0; i < 260 && parent_loss.unit_state(5); ++i) take(parent_loss.step(serial));
    const auto& removed = checkpoint_detail::Access::state_for_testing(parent_loss);
    expect(!parent_loss.unit_state(5) && !parent_loss.unit_state(linked) && !parent_loss.pads().contains(5)
        && !removed.land->bindings.contains(linked) && removed.land->dynamic_children.empty(),
        "parent destruction also removes the attached debug structure");
    const auto after_loss = checkpoint_bytes(parent_loss);
    auto resumed = take(checkpoint::load_tactical_checkpoint(after_loss, ids, factory(exposed.content), serial));
    expect(checkpoint_bytes(resumed.session) == after_loss, "no stale child link survives parent loss");
}

void land_switch_orders(EconomyCase input) {
    input.setup.debug_permitted = true;
    LandConsole console;
    platform::LiveSession::Options options;
    options.workers = 2;
    options.pacing = platform::LiveSession::Pacing::driven;
    options.initially_paused = true;
    options.command_source = [&](std::uint64_t tick) { return console.scheduler.take(tick); };
    auto live = take(platform::LiveSession::start(input.setup, input.content, options));
    console.issue("ObjectsDamaged off");
    console.issue("damage");
    console.issue("CeaseFire");
    console.issue("ceasefire");
    console.issue("ceasefire");
    live->advance_to(1);
    expect(live->paused() && live->completed_tick() == 0 && live->frame().latest->debug_use() == DebugUse{},
        "paused console orders wait for a simulation tick");
    live->set_paused(false);
    if (!live->wait_for(1, std::chrono::seconds(30))) throw std::runtime_error("land switches resume");
    live->stop();
    const auto flags = live->frame().latest->debug_use();
    expect(!live->failure() && live->rejected_orders().empty() && flags.count == 5 && !flags.objects_off && flags.cease_fire,
        "resume applies both switches in sequence, including repeated flips");
    const auto replay = take(parse_replay(take(write_replay(live->record()))));
    expect(take(platform::headless_tick_hashes(replay, input.content)) == live->tick_hashes(),
        "paused land switches replay to the live hashes");
    auto world = take(TacticalSession::from_replay(replay, input.content));
    const sim::InlineExecutor serial;
    take(world.step(serial));
    const auto records = world.debug_use_records(0);
    expect(records.size() == 5 && records.front().verb == "damage" && records.back().verb == "ceasefire"
        && std::all_of(records.begin(), records.end(), [](const auto& row) { return row.accepted; })
        && world.debug_use() == flags, "the replay credits every accepted switch");

    // A decision and a refusal between flips must neither swallow a switch nor apply it twice.
    LandConsole mixed;
    for (const char* line : {"damage", "ceasefire", "endbattle p2", "endbattle p1", "ceasefire", "damage"})
        mixed.issue(line);
    auto decision = take(TacticalSession::create(input.setup, input.content));
    for (const auto& command : mixed.scheduler.take(0)) must(decision.submit(command));
    take(decision.step(serial));
    const auto history = decision.debug_use_records(0);
    expect(history.size() == 6 && history[0].accepted && history[1].accepted && history[2].accepted
        && !history[3].accepted && history[4].accepted && history[5].accepted && decision.outcome()
        && decision.outcome()->winner == 2 && decision.debug_use().count == 6
        && !decision.debug_use().objects_off && !decision.debug_use().cease_fire,
        "both pairs cancel in order and only the second decision is refused");

    auto guarded = take(TacticalSession::create(input.setup, input.content));
    auto order = replay.commands.at(0);
    order.debug = false;
    expect(!guarded.submit(order), "plain switches are invalid");
    order.debug = true;
    order.units = {1};
    expect(!guarded.submit(order), "switches cannot name a unit");
    order.units.clear();
    order.payload = BattleCheatPayload{BattleCheatKind::cease_fire, 3, 0};
    expect(!guarded.submit(order), "only off, on and flip are valid");
    order.payload = BattleCheatPayload{BattleCheatKind::objects_damaged, 0, 1};
    expect(!guarded.submit(order), "switches cannot carry a type");
    auto denied = replay;
    denied.setup.debug_permitted = false;
    auto locked = take(TacticalSession::create(denied.setup, input.content));
    expect(!locked.submit(replay.commands.at(0)) && !write_replay(denied), "switches need permission at submission and on replay");
    auto lobby = input.setup;
    auto& slots = lobby.skirmish.emplace().slots;
    slots.resize(2);
    slots[0].player = 1;
    slots[0].human = true;
    slots[1].player = 2;
    const auto bytes = take(encode_command_body(replay.commands.at(0), lobby));
    expect(!decode_command_body(bytes, lobby, 3), "a passive slot cannot issue a switch");
    slots[1].human = true;
    expect(!decode_command_body(bytes, lobby), "multiple humans close switch admission");
    slots[0].human = false;
    expect(!decode_command_body(bytes, lobby), "only the recorded human may issue a switch");
    slots[0].human = true;
    slots[1].human = false;
    lobby.skirmish->campaign_origin = true;
    expect(!decode_command_body(bytes, lobby), "campaign origin closes admission even without campaign rules");
    auto restricted = input.setup;
    restricted.controllers.emplace();
    expect(!decode_command_body(bytes, restricted), "a controller policy closes admission");
    restricted.controllers.reset();
    restricted.departure_policy.emplace();
    expect(!decode_command_body(bytes, restricted), "a departure policy closes admission");
    restricted.departure_policy.reset();
    restricted.campaign.emplace();
    expect(!decode_command_body(bytes, restricted), "campaign setups cannot issue switches");
}

void land_console_tech(EconomyCase input) {
    constexpr TypeId tech = 51, successor = 52;
    input.setup.debug_permitted = true;
    auto& economy = input.content.economy;
    economy.income.clear();
    economy.players.front().max_tech = 2;
    auto& options = economy.menus[1].options;
    // Both are upgrades, but tech shares Tactical_Units with the following company.
    auto tier = options.front();
    tier.type = tech;
    tier.queue = BuildQueue::units;
    auto next = tier;
    next.type = successor;
    next.requirements.prerequisites = {tech};
    options.insert(options.begin(), BuildOption{11, BuildKind::unit, BuildQueue::units, whole(100), 60, 60, 0, true});
    options.push_back(tier);
    options.push_back(next);
    UpgradeProfile level;
    level.type = tech;
    level.increments_tech = true;
    economy.upgrades.push_back(level);
    level.type = successor;
    economy.upgrades.push_back(level);
    DurabilityProfile health;
    health.type_id = 12;
    health.max_hull = whole(40);
    input.content.durability.profiles.insert(input.content.durability.profiles.begin(), health);
    UpgradeBonus bonus;
    bonus.applicable = {12};
    bonus.stacking_category = 1;
    bonus.percentages[0] = Fixed::from_ratio(1, 4).value();
    economy.upgrades.front().bonuses.push_back(bonus);

    LandConsole console;
    const sim::InlineExecutor serial;
    auto world = take(TacticalSession::create(input.setup, input.content));
    const auto buy = [&](TypeId type) {
        presentation::ui::TacticalIntent intent;
        intent.verb = presentation::ui::TacticalVerb::buy;
        intent.units = {6};
        intent.type = type;
        must(console.scheduler.issue(intent));
    };
    const auto advance = [&](std::uint64_t tick) {
        for (const auto& command : console.scheduler.take(tick)) must(world.submit(command));
        return take(world.step(serial));
    };
    const auto check_members = [&](const TacticalTick& frame, Fixed friendly) {
        unsigned recipients = 0;
        for (const auto& unit : frame.snapshot->instances()) {
            if (unit.type_id != 12) continue;
            if (unit.owner == 1) ++recipients;
            const auto hull = unit.owner == 1 ? friendly : whole(40);
            expect(unit.durability && unit.durability->hull == hull && unit.durability->max_hull == hull,
                "held research raises only the buyer's member hull, exactly once");
        }
        expect(recipients == 2, "both friendly companies have a physical recipient");
    };
    buy(tech);
    buy(11);
    buy(upgrade_type);
    advance(0);
    buy(successor);
    const auto refused = advance(1);
    check_members(refused, whole(40));
    const auto before = world.ledgers().front();
    expect(count_events(refused, EventKind::order_rejected) == 1 && before.credits == whole(500)
        && before.tech_level == 0 && before.completed.empty() && before.pool.empty()
        && before.queues[0].size() == 2 && before.queues[0][0].type == tech && before.queues[0][0].paid == whole(200)
        && before.queues[0][0].complete_frame > 2 && before.queues[0][1].type == 11 && before.queues[0][1].paid == whole(100)
        && before.queues[1].size() == 1 && before.queues[1][0].type == upgrade_type
        && before.queues[1][0].paid == whole(200) && before.queues[1][0].complete_frame > 2,
        "queued tech cannot unlock its successor while both paid fronts wait");

    console.issue("complete me");
    check_members(advance(2), whole(50));
    const auto records = world.debug_use_records(0);
    expect(records.size() == 1 && records.front().accepted && records.front().verb == "complete",
        "the typed completion is accepted once");
    const auto& paid = world.ledgers().front();
    expect(paid.credits == whole(500) && world.ledgers()[1].credits == whole(1000)
        && paid.tech_level == 1 && paid.pool.empty() && paid.completed.size() == 2
        && paid.completed[0].type == tech && paid.completed[1].type == upgrade_type
        && paid.completed[0].station == 6 && paid.completed[1].station == 6
        && paid.completed[0].object && paid.completed[1].object && paid.completed[0].object != paid.completed[1].object,
        "both paid upgrades become distinct held objects, including tech from the unit queue");
    expect(paid.queues[1].empty() && paid.queues[0].size() == 1 && before.queues[0].size() == 2
        && paid.queues[0].front().entry_id == before.queues[0][1].entry_id && paid.queues[0].front().complete_frame == 62,
        "the following company starts its full timer");
    const auto saved = checkpoint_bytes(world);
    auto restored = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(input.setup.content_identity),
        factory(input.content), serial));
    expect(restored.work.resimulated_ticks == 0 && checkpoint_bytes(restored.session) == saved
        && restored.session.debug_use() == world.debug_use(), "direct restore preserves paid production and the debug marker");
    world = std::move(restored.session);
    buy(successor);
    check_members(advance(3), whole(50));
    const auto& after = world.ledgers().front();
    expect(after.credits == whole(300) && after.tech_level == 1 && after.completed.size() == 2 && after.pool.empty()
        && after.queues[0].size() == 2 && after.queues[0][0].type == 11 && after.queues[0][0].complete_frame == 62
        && after.queues[0][1].type == successor && after.queues[0][1].paid == whole(200),
        "held tech unlocks a paid successor behind the still pending company");
}

void land_console_contracts(EconomyCase input) {
    input.content.economy.income.clear();
    input.content.economy.menus[1].options.push_back({11, BuildKind::unit, BuildQueue::units, whole(100), 60, 60, 0, true});
    auto locked = take(TacticalSession::create(input.setup, input.content));
    input.setup.debug_permitted = true;
    // Exercise both winners on the same live credit path, including a refused slot before the valid command.
    for (const PlayerId winner : {1U, 2U}) {
        LandConsole typed;
        platform::LiveSession::Options driven;
        driven.workers = 2;
        driven.pacing = platform::LiveSession::Pacing::driven;
        driven.command_source = [&](std::uint64_t tick) { return typed.scheduler.take(tick); };
        auto battle = take(platform::LiveSession::start(input.setup, input.content, driven));
        typed.issue("money 50 p2");
        const auto absent = presentation::console::execute_battle_line("endbattle p9", typed.facts);
        expect(absent.refused && absent.commands.empty(), "an unknown winning slot queues no land command");
        typed.issue(winner == 1 ? "endbattle p1" : "endbattle p2");
        battle->advance_to(1);
        if (!battle->wait_for(1, std::chrono::seconds(30))) throw std::runtime_error("land decision tick");
        battle->stop();
        const auto frame = battle->frame().latest;
        expect(!battle->failure() && battle->rejected_orders().empty() && frame && frame->outcome()
            && frame->outcome()->winner == winner && frame->outcome()->winner_team == winner
            && frame->outcome()->end_tick == 0 && frame->debug_use().count == 2,
            "the first live frame publishes the typed result and both debug orders");
        const auto recorded = take(parse_replay(take(write_replay(battle->record()))));
        expect(take(platform::headless_tick_hashes(recorded, input.content)) == battle->tick_hashes(),
            "the mixed grant and endbattle replay matches the live decision");
        auto played = take(TacticalSession::from_replay(recorded, input.content));
        const sim::InlineExecutor executor;
        take(played.step(executor));
        expect(played.outcome() && played.outcome()->winner == winner && played.ledgers()[0].credits == whole(1000)
            && played.ledgers()[1].credits == whole(1050), "only the targeted grant changes a balance");
    }
    LandConsole console;
    platform::LiveSession::Options options;
    options.workers = 2;
    options.pacing = platform::LiveSession::Pacing::driven;
    options.command_source = [&](std::uint64_t tick) { return console.scheduler.take(tick); };
    auto live = take(platform::LiveSession::start(input.setup, input.content, options));
    // The local grant pays for the pad, two companies and an upgrade after a debit that bottoms out at zero.
    console.issue("money -2000");
    console.issue("money 500");
    console.issue("cash 120 Red");
    console.issue("$ -50 p2");
    must(live->submit({1, {5}, PadBuildPayload{site_type}, 0}));
    must(live->submit({1, {6}, BuyPayload{11}, 0}));
    must(live->submit({1, {6}, BuyPayload{11}, 0}));
    must(live->submit({1, {6}, BuyPayload{upgrade_type}, 0}));
    const auto advance = [&](std::uint64_t tick) {
        live->advance_to(tick);
        if (!live->wait_for(tick, std::chrono::seconds(30))) throw std::runtime_error("land console tick");
    };
    advance(1);
    console.issue("complete p2");
    advance(2);
    console.issue("complete");
    advance(3);
    live->stop();
    expect(!live->failure() && live->rejected_orders().empty(), "the live land command source accepts paid production and cheats");
    const auto replay = take(parse_replay(take(write_replay(live->record()))));
    expect(take(platform::headless_tick_hashes(replay, input.content)) == live->tick_hashes(),
        "land console orders replay to the live tick hashes");
    for (const auto& command : replay.commands) if (command.debug)
        expect(!locked.submit(command), "a land session without the setup flag refuses every console order");
    auto denied = replay;
    denied.setup.debug_permitted = false;
    expect(!write_replay(denied), "the replay needs the same setup permission");

    const sim::InlineExecutor serial;
    auto world = take(TacticalSession::from_replay(replay, input.content));
    take(world.step(serial));
    take(world.step(serial));
    expect(world.ledgers()[0].credits == whole(0) && world.ledgers()[1].credits == whole(1070)
        && world.ledgers()[0].queues[0].size() == 2 && world.ledgers()[0].queues[1].size() == 1
        && world.construction().size() == 1, "targeting the other player leaves all local paid builds pending");
    for (const auto& view : world.snapshot()->economy())
        for (auto& row : console.facts.players) if (row.id == view.player) row.credits = view.credits.raw() / Fixed::scale;
    const auto balance = presentation::console::execute_battle_line("credits p2", console.facts);
    expect(balance.commands.empty() && balance.listing.find("1070") != std::string::npos, "balance reads the published ledger locally");
    const auto completed = take(world.step(serial));
    const auto& account = world.ledgers()[0];
    expect(account.credits == whole(0) && account.pool == std::vector<TypeId>{11}
        && account.queues[0].size() == 1 && account.queues[0].front().complete_frame > 2
        && account.queues[1].empty() && account.completed.size() == 1 && account.completed.front().type == upgrade_type,
        "complete finishes one paid front per queue without refunding or deploying the company");
    const auto built = world.pads().at(5).constructed;
    expect(count_events(completed, EventKind::pad_construction_completed) == 1 && world.construction().empty()
        && built != 0 && world.durability_state(built) && world.durability_state(built)->hull == whole(600),
        "complete finishes the actual pad child at full hull");
    const auto records = world.debug_use_records(0);
    expect(records.size() == 6 && records.front().verb == "money" && records.back().verb == "complete"
        && std::all_of(records.begin(), records.end(), [](const auto& row) { return row.accepted; }),
        "only the six console orders mark the replay and all are accepted");
    const auto saved = checkpoint_bytes(world);
    auto restored = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(input.setup.content_identity),
        factory(input.content), serial));
    expect(restored.session.debug_use() == world.debug_use() && checkpoint_bytes(restored.session) == saved,
        "a land checkpoint keeps the marker and production state");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        test_support::ReverseOrderExecutor reverse(workers);
        auto other = take(TacticalSession::from_replay(replay, input.content));
        for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) take(other.step(reverse));
        expect(other.canonical_state_bytes() == world.canonical_state_bytes(), "land cheats agree under reversed partitions");
    }

    auto guarded = take(TacticalSession::create(input.setup, input.content));
    PlayerCommand forged{{0, 1, 0}, {}, CreditGrantPayload{whole(1)}};
    expect(!guarded.submit(forged), "plain credit grants stay unavailable on land");
    forged.debug = true;
    forged.payload = CreditGrantPayload{whole(battle_cheat_credit_cap + 1)};
    expect(!guarded.submit(forged), "an oversized grant cannot bypass the land console limit");
    forged.payload = BattleCheatPayload{BattleCheatKind::complete, 3, 0};
    expect(!guarded.submit(forged), "complete needs a commandable target");
    forged.payload = BattleCheatPayload{BattleCheatKind::grant_credits, 2, 0};
    expect(!guarded.submit(forged), "an empty targeted grant is invalid");
    forged.payload = BattleCheatPayload{BattleCheatKind::remove_type, 0, 11};
    expect(!guarded.submit(forged), "an unsupported battle cheat cannot enter the land economy");
    const auto prior = guarded.canonical_state_bytes();
    const auto credit = static_cast<TypeId>(whole(50).raw());
    for (const auto kind : {BattleCheatKind::end_battle, BattleCheatKind::complete, BattleCheatKind::victory,
            BattleCheatKind::objects_damaged, BattleCheatKind::cease_fire,
            static_cast<BattleCheatKind>(battle_cheat_kind_count)}) {
        forged.payload = BattleCheatPayload{kind, 2, credit};
        expect(!guarded.submit(forged) && !encode_command_body(forged, input.setup),
            "a forged battle kind with a credit amount cannot act as a grant");
    }
    expect(guarded.pending_commands().empty() && guarded.canonical_state_bytes() == prior,
        "malformed commands leave balances, rosters and the journal alone");
    auto bare = setup();
    bare.debug_permitted = true;
    auto empty = take(TacticalSession::create(bare, content(input.content.land_terrain)));
    forged.payload = CreditGrantPayload{whole(1)};
    must(empty.submit(forged));
    take(empty.step(serial));
    const auto refused = empty.debug_use_records(0);
    expect(refused.size() == 1 && !refused.front().accepted, "a missing account reports an execution refusal");
}

void land_reservation_contracts() {
    const PlayerCommand refund{{0, 1, 0}, {}, CreditGrantPayload{whole(1)}, {}, CommandOrigin::engine};
    const auto check = [&](TacticalSetup battle, const std::string& mode) {
        // The script bridge tags the debit as engine input only under a controller policy.
        const PlayerCommand debit{{0, 1, 0}, {}, AiReservationDebitPayload{whole(1)}, {},
            battle.controllers ? CommandOrigin::engine : CommandOrigin::ordinary};
        expect(validate_command_provenance(debit, battle).has_value(), (mode + " admits an AI reservation").c_str());
        expect(validate_command_provenance(refund, battle).has_value(), (mode + " admits its refund").c_str());
        for (const auto& order : {debit, refund}) {
            const auto body = encode_command_body(order, battle);
            expect(body && take(decode_command_body(body.value(), battle)) == order, (mode + " carries both through the command codec").c_str());
        }
        const auto refused = [&](PlayerCommand forged, const char* what) {
            expect(!validate_command_provenance(forged, battle), (mode + " refuses " + what).c_str());
        };
        auto forged = refund;
        forged.origin = CommandOrigin::ordinary;
        refused(forged, "an ordinary grant");
        forged = refund;
        forged.issuing_seat = {1};
        refused(forged, "an engine grant that names a seat");
        forged.origin = CommandOrigin::seat;
        refused(forged, "a seat's grant");
        // Without the permission every debug grant fails; with it, only the console of a local standalone battle may grant.
        forged = refund;
        forged.debug = true;
        refused(forged, "a debug grant without permission");
        battle.debug_permitted = true;
        refused(forged, "a debug grant with engine provenance");
        forged.origin = CommandOrigin::ordinary;
        expect(validate_command_provenance(forged, battle).has_value() == local_land_console_permitted(battle, 1),
            (mode + " keeps the console rule for a debug grant").c_str());
    };
    auto battle = setup();
    check(battle, "a standalone land skirmish");
    battle.controllers.emplace();
    check(battle, "a land battle under controller policy");
    battle = setup();
    battle.departure_policy.emplace();
    check(battle, "a land battle under departure policy");
    battle = setup();
    battle.campaign.emplace();
    check(battle, "a campaign land battle");
    battle = setup();
    battle.skirmish.emplace().campaign_origin = true;
    check(battle, "a land battle of campaign origin");
    battle = setup();
    battle.story.emplace();
    check(battle, "a story land battle");
    battle = setup();
    battle.native_scene.emplace();
    check(battle, "a native land scene");
    battle = setup();
    battle.attract_pool.emplace();
    check(battle, "an attract land battle");
}

// WAS-25/26: the AI engine reserves in the first service and gives the unused credits back in the second.
struct ReservingEngine final : script::authoritative::ScriptEngine {
    core::Result<script::authoritative::ServiceOptions> before_service(const TacticalSession&, const TacticalTick&,
        script::authoritative::ScriptScheduler&) override {
        return core::Result<script::authoritative::ServiceOptions>::success({});
    }
    core::Result<void> after_service(script::authoritative::ServiceReport& report) override {
        if (service < 2) {
            script::authoritative::ScriptCommand order;
            order.verb = service == 0 ? "reserve" : "refund";
            report.commands.push_back(std::move(order));
        }
        ++service;
        return core::Result<void>::success();
    }
    int service{};
};

// #12340: a refund refused in one mode would cost the AI its reservation there. A land session cannot start with campaign rules
// or, as that needs them, a controller policy; land_reservation_contracts covers those setups.
void land_reservation_round_trip(EconomyCase input) {
    namespace auth = script::authoritative;
    input.content.economy.income.clear();
    input.content.economy.players.front().ai = true;
    auto online = input.setup;
    online.departure_policy.emplace().humans = {2};
    auto campaign = input.setup;
    auto& entry = campaign.skirmish.emplace();
    entry.campaign_origin = true;
    entry.map = "data/art/maps/reservation_fixture.ted";
    entry.map_sha256 = std::string(64, '0');
    entry.victory_condition = 1;
    entry.slots.resize(2);
    entry.slots[0].player = 1;
    entry.slots[1].player = 2;
    entry.slots[1].human = true;
    campaign.first_free_entity_id = 100;
    const sim::InlineExecutor serial;
    for (const auto& [mode, battle_setup] : {std::pair{std::string("departure policy"), online},
            std::pair{std::string("campaign origin"), campaign}}) {
        std::optional<Bytes> recorded;
        std::vector<std::string> hashes;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            test_support::ReverseOrderExecutor executor(workers);
            auth::SessionConfig config;
            config.seed = battle_setup.seed;
            config.tick_duration = {tick_numerator, tick_denominator};
            auto battle = take(auth::ScriptedTacticalSession::create(take(TacticalSession::create(battle_setup, input.content)),
                take(auth::ScriptScheduler::create(config, auth::ModuleManifest{}))));
            must(battle.register_verb("reserve", [](const auth::ScriptCommand&) {
                return core::Result<auth::TacticalOrder>::success({1, {}, AiReservationDebitPayload{whole(40)}});
            }));
            must(battle.register_verb("refund", [](const auth::ScriptCommand&) {
                return core::Result<auth::TacticalOrder>::success({1, {}, CreditGrantPayload{whole(40)}});
            }));
            must(battle.set_engine(std::make_shared<ReservingEngine>()));
            std::vector<Fixed> credits;
            std::vector<std::string> ticks;
            for (int tick = 0; tick < 3; ++tick) {
                const auto stepped = take(battle.step(executor));
                expect(std::ranges::all_of(stepped.script_input, [](const auto& row) { return row.submitted; }),
                    (mode + ": the bridge admits the AI's own orders").c_str());
                credits.push_back(battle.world().ledgers()[0].credits);
                ticks.push_back(stepped.state_sha256);
            }
            expect(credits == std::vector<Fixed>{whole(1000), whole(960), whole(1000)},
                (mode + ": the reservation is paid and the refund gives it back").c_str());
            const auto bytes = take(write_replay(battle.world().record()));
            if (!recorded) { recorded = bytes; hashes = ticks; }
            expect(*recorded == bytes && hashes == ticks, (mode + ": record and state agree on 1/2/4/8 workers").c_str());
            const auto replay = take(parse_replay(bytes));
            expect(replay.commands.size() == 2 && std::holds_alternative<AiReservationDebitPayload>(replay.commands[0].payload)
                && std::holds_alternative<CreditGrantPayload>(replay.commands[1].payload), (mode + ": the record holds both orders").c_str());
            auto playback = take(TacticalSession::from_replay(replay, input.content));
            take(playback.step(executor));
            take(playback.step(executor));
            expect(playback.ledgers()[0].credits == whole(960) && playback.pending_commands().size() == 1,
                (mode + ": the replay stands between the reservation and its refund").c_str());
            auto loaded = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(playback),
                checkpoint::tactical_identities(battle_setup.content_identity), factory(input.content), serial));
            take(playback.step(executor));
            take(loaded.session.step(executor));
            expect(playback.ledgers()[0].credits == whole(1000) && loaded.session.ledgers()[0].credits == whole(1000)
                && playback.canonical_state_bytes() == battle.world().canonical_state_bytes()
                && loaded.session.canonical_state_bytes() == battle.world().canonical_state_bytes(),
                (mode + ": the replay and the loaded checkpoint give the credits back as well").c_str());
        }
    }
}

void land_script_reward(EconomyCase input) {
    namespace auth = script::authoritative;
    input.content.economy.income.clear();
    const sim::InlineExecutor serial;
    const auto prepare = [&](const TacticalReplay&) {
        auth::ModuleManifest modules;
        must(modules.add("Reward.lua", "function Base_Definitions() Award() end function main() end"));
        auth::SessionConfig config;
        config.seed = input.setup.seed;
        config.tick_duration = {tick_numerator, tick_denominator};
        auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
        must(scripts.register_binding("Award", [](auth::BindingContext& context, const auth::ValueList&) {
            context.issue_command("reward", {});
            return core::Result<auth::ValueList>::success({});
        }));
        return core::Result<checkpoint::SkirmishHost>::success({std::move(scripts), [](auth::ScriptedTacticalSession& host) {
            return host.register_verb("reward", [](const auth::ScriptCommand&) {
                return core::Result<auth::TacticalOrder>::success({1, {}, CreditGrantPayload{whole(37)}});
            });
        }});
    };
    auto world = take(TacticalSession::create(input.setup, input.content));
    auto host = take(prepare(world.record()));
    // Both instances issue the same verb. Only the first is attached to a map object.
    expect(take(host.scripts.reconcile_objects({{{1, 5}, 1, 7, "Reward.lua"}})).empty(), "attach the reward script");
    must(host.scripts.create_instance(8, "Reward.lua"));
    auth::ScriptEvent event;
    event.key = {1, auth::first_simulation_producer, 8, 0};
    event.target = 8;
    event.kind = auth::ScriptEvent::Kind::call;
    event.name = "Base_Definitions";
    must(host.scripts.submit_event(std::move(event)));
    auto battle = take(auth::ScriptedTacticalSession::create(std::move(world), std::move(host.scripts)));
    must(host.bind(battle));
    take(battle.step(serial));
    expect(battle.pending_script_commands() == 2 && battle.world().ledgers()[0].credits == whole(1000),
        "both commands wait for the next barrier");
    const auto build = checkpoint::skirmish_identities(input.setup.content_identity, {});
    const auto saved = take(checkpoint::save_skirmish_checkpoint(battle, checkpoint::default_seats(input.setup), build));
    auto restored = take(checkpoint::load_skirmish_checkpoint(saved, build, factory(input.content), prepare, serial));
    const PlayerCommand reward{{1, 1, 0}, {}, CreditGrantPayload{whole(37)}, {}, CommandOrigin::engine};
    const auto paid = take(battle.step(serial, std::span(&reward, 1)));
    expect(paid.refused_input.size() == 1 && paid.script_input.size() == 2
        && paid.script_input[0].submitted && !paid.script_input[1].submitted,
        "player input cannot claim engine origin and a non-object script cannot grant credits");
    test_support::ReverseOrderExecutor reverse(4);
    const auto resumed = take(restored.session.step(reverse));
    expect(resumed.state_sha256 == paid.state_sha256 && battle.world().ledgers()[0].credits == whole(1037)
        && battle.world().ledgers()[1].credits == whole(1000) && battle.world().debug_use().count == 0,
        "the restored object pays once without a debug command");
    const auto bytes = take(write_replay(battle.record()));
    const auto replay = take(parse_replay(bytes));
    expect(replay.commands == std::vector<PlayerCommand>{reward} && take(write_replay(replay)) == bytes
        && take(write_replay(restored.session.record())) == bytes, "the engine reward survives the host save and replay codec");
    auto playback = take(TacticalSession::from_replay(replay, input.content));
    take(playback.step(serial));
    const auto queued = checkpoint_bytes(playback);
    auto loaded = take(checkpoint::load_tactical_checkpoint(queued, checkpoint::tactical_identities(input.setup.content_identity),
        factory(input.content), serial));
    expect(loaded.session.pending_commands() == replay.commands && checkpoint_bytes(loaded.session) == queued,
        "the tactical queue preserves the engine tail byte for byte");
    take(loaded.session.step(reverse));
    expect(checkpoint_bytes(loaded.session) == checkpoint_bytes(battle.world()), "playback pays the same reward without scripts");

    auto body = take(encode_command_body(reward, input.setup));
    expect(body.size() == 56 && take(decode_command_body(body, input.setup)) == reward && !decode_command_body(body, input.setup, 1),
        "only a trusted command body can carry a land reward");
    body.resize(40); // strip CTRL
    expect(!decode_command_body(body, input.setup), "stripping engine provenance cannot produce an ordinary reward");
    auto guarded = take(TacticalSession::create(input.setup, input.content));
    expect(!human_wire_payload(reward.payload) && !guarded.submit_human({{1}, 1}, {{1, {1}, 0}, 1, {}, reward.payload}, 0),
        "human wire refuses a reward");
    const auto refuse = [&](PlayerCommand forged) {
        auto log = replay;
        log.commands = {forged};
        expect(!guarded.submit(forged) && !write_replay(log) && !encode_command_body(forged, input.setup),
            "malformed land rewards fail at submission and recording");
    };
    auto forged = reward;
    forged.origin = CommandOrigin::ordinary;
    refuse(forged);
    forged = reward;
    forged.issuing_seat = {1};
    refuse(forged);
    forged.origin = CommandOrigin::seat;
    refuse(forged);
    forged = reward;
    forged.units = {5};
    refuse(forged);
    forged.payload = StopPayload{};
    refuse(forged);
    forged = reward;
    forged.key.player_id = 3;
    refuse(forged);
    // TL-27: Neutral has no account on land, so no reward names it; its own objects still take its orders.
    const auto unpaid = guarded.submit(forged);
    expect(!unpaid && unpaid.error().code == diagnostic_codes::invalid_issuer, "a land reward for Neutral is refused for its issuer");
    const PlayerCommand halt{{0, 3, 0}, {5}, StopPayload{}};
    expect(encode_command_body(halt, input.setup) && guarded.submit(halt), "Neutral's unit orders stay admitted on land");
    for (const auto amount : {whole(-1), whole(0), whole(battle_cheat_credit_cap + 1)}) {
        forged = reward;
        forged.payload = CreditGrantPayload{amount};
        refuse(forged);
    }
    forged.payload = ScriptDebitPayload{whole(1)};
    refuse(forged);
    forged.payload = AiReservationDebitPayload{whole(1)};
    refuse(forged);
    auto restricted = input.setup;
    restricted.debug_permitted = true;
    forged = reward;
    forged.debug = true;
    expect(!encode_command_body(forged, restricted), "a debug wrapper cannot reuse engine provenance");
    restricted = input.setup;
    restricted.skirmish.emplace().campaign_origin = true;
    expect(encode_command_body(reward, restricted).has_value(), "a campaign skirmish pays a land reward");
    restricted = input.setup;
    restricted.controllers.emplace();
    expect(encode_command_body(reward, restricted).has_value(), "a battle under controller policy pays a land reward");
    restricted = input.setup;
    restricted.departure_policy.emplace();
    expect(encode_command_body(reward, restricted).has_value(), "a battle under departure policy pays a land reward");
    restricted = input.setup;
    restricted.domain = BattleDomain::space;
    expect(!encode_command_body(reward, restricted), "space grants still need controllers for engine provenance");
}

// LC-52, WPR-33. Point 6 sells research after capture. Point 5 is
// independent, outside the seller's radius and in reach of one physical member.
void capture_research(EconomyCase input) {
    auto& economy = input.content.economy;
    economy.income.clear();
    auto& target = input.setup.units[4];
    auto& seller = input.setup.units[5];
    seller.owner = 3;
    target.owner = 2;
    input.content.land.reinforcement.multiplayer = true;
    input.setup.players.push_back({4, 1, 4, player_flag_commandable});
    economy.players.push_back({4, whole(1000), 0});
    input.setup.units[0].owner = 4;
    input.setup.units[0].position = {whole(370), whole(190), {}};
    input.setup.units[1].position = {whole(370), whole(310), {}};
    economy.pads.capture.front().transition_seconds = whole(1);
    economy.pads.capture.front().affiliation.push_back(4);
    economy.pads.capture.push_back({station_type, whole(100), Fixed::from_ratio(1, 2).value(), {1, 2}, true, false, false});
    auto& options = economy.menus.back().options;
    options.front().build_frames = options.front().ai_build_frames = 3;
    options.front().requirements.current_allies = 1;
    CommandBonusProfile capture;
    capture.type = upgrade_type; capture.battlefield = true; capture.all_allies = true;
    capture.bonus.stacking_category = 3;
    capture.capture_delta = Fixed::from_ratio(-1, 2).value();
    economy.command_bonuses.push_back(capture);
    auto speed = options.front();
    speed.type = 51;
    options.push_back(speed);
    UpgradeProfile mobility; mobility.type = speed.type;
    UpgradeBonus bonus; bonus.applicable = {12}; bonus.stacking_category = 3;
    bonus.percentages[5] = Fixed::from_ratio(1, 4).value();
    mobility.bonuses.push_back(bonus);
    economy.upgrades.push_back(mobility);
    auto equivalent = options.front();
    equivalent.type = 52;
    options.push_back(equivalent);
    UpgradeProfile alias; alias.type = equivalent.type;
    economy.upgrades.push_back(alias);
    capture.type = equivalent.type;
    economy.command_bonuses.push_back(capture);

    const sim::InlineExecutor serial;
    const auto restore = [&](TacticalSession& session, const sim::PartitionExecutor& executor) {
        const auto bytes = checkpoint_bytes(session);
        auto loaded = take(checkpoint::load_tactical_checkpoint(bytes, checkpoint::tactical_identities(input.setup.content_identity),
            factory(input.content), executor));
        expect(!loaded.work.resimulated_ticks && checkpoint_bytes(loaded.session) == bytes,
            "capture progress, holder and player ledger restore directly");
        session = std::move(loaded.session);
    };
    const auto run = [&](const sim::PartitionExecutor& executor, bool resume, bool share) {
        economy.command_bonuses.front().all_allies = share;
        auto session = take(TacticalSession::create(input.setup, input.content));
        expect(!session.build_option(1, 6, upgrade_type) && !session.build_allowed(1, 6, upgrade_type),
            "a neutral capture point has no seller for the buyer");
        must(session.submit({{0, 1, 1}, {6}, BuyPayload{upgrade_type}}));
        must(session.submit({{16, 1, 2}, {6}, BuyPayload{upgrade_type}}));
        must(session.submit({{17, 1, 3}, {6}, BuyPayload{upgrade_type}}));
        must(session.submit({{20, 1, 4}, {6}, BuyPayload{upgrade_type}}));
        must(session.submit({{21, 1, 5}, {6}, BuyPayload{speed.type}}));
        if (share) must(session.submit({{22, 1, 6}, {6}, BuyPayload{equivalent.type}}));
        const auto finish = share ? 48U : 64U;
        for (unsigned frame = 1; frame <= finish; ++frame) {
            const auto tick = take(session.step(executor));
            const auto& account = session.ledgers().front();
            const bool rejected = frame == 1 || frame == 18 || frame == 21 || (share && frame == 23);
            expect(count_events(tick, EventKind::order_rejected) == (rejected ? 1U : 0U),
                "neutral seller and pending or held duplicates reject before debit");
            expect(session.unit_state(6)->owner == (frame < 16 ? 3U : 1U)
                && account.credits == whole(frame < 17 ? 1000 : frame < 22 ? 800 : 600),
                "the captured point charges the owner once per project");
            if (frame == 16) {
                const auto* offer = session.build_option(1, 6, upgrade_type);
                expect(offer && offer->price == whole(200) && session.build_allowed(1, 6, upgrade_type)
                    && !session.build_allowed(4, 6, upgrade_type) && !take(session.pad_build_allowed(1, 6)),
                    "the captured station offers research only to its owner and never opens a pad palette");
            }
            if (frame == 17) expect(account.queues[1].size() == 1 && account.queues[1].front().station == 6
                && !session.build_allowed(1, 6, upgrade_type) && (!share || !session.build_allowed(1, 6, equivalent.type)),
                "the paid order uses the captured producer's upgrade queue");
            if (frame == 20) expect(account.completed.size() == 1 && account.completed.front().station == 6
                && !session.build_allowed(1, 6, upgrade_type) && session.build_allowed(1, 6, speed.type)
                && (!share || !session.build_allowed(1, 6, equivalent.type)),
                "the captured producer holds the completed object");
            if (frame >= 25) expect(account.completed.size() == 2
                && session.land_movement()->members().front().speed_limit() == whole(100),
                "a separate movement upgrade in the same category still gives its full speed gain");
            expect(session.unit_state(5)->owner == (frame < 32 ? 2U : frame < finish ? 3U : 4U),
                "only a qualifying ally's claim shortens after eight neutralization services");
            if (resume && (frame == 17 || frame == 20 || frame == 40)) restore(session, executor);
        }
        expect(session.pads().at(5).progress == Fixed{}, "completed claim resets the progress bar");
        return session.canonical_state_bytes();
    };
    run(serial, false, false);
    const auto reference = run(serial, false, true);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter parallel(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        expect(run(parallel, true, true) == reference && run(reverse, true, true) == reference,
            "capture and mobility agree after restore across worker counts and partition orders");
    }

    seller.owner = 1;
    {
        auto test = input;
        auto& menus = test.content.economy.menus;
        menus.back().options.push_back(menus.front().options.front());
        menus.front().options.push_back(menus.back().options.front());
        test.setup.units[4].owner = 1;
        auto session = take(TacticalSession::create(test.setup, test.content));
        expect(!session.build_option(1, 5, upgrade_type) && !session.build_allowed(1, 5, upgrade_type),
            "a non-child upgrade on a real pad cannot reach the research or cooldown verdict");
        expect(session.build_allowed(1, 5, site_type) && !session.build_option(1, 6, site_type)
            && !session.build_allowed(1, 6, site_type), "only a build pad can offer the construction child");
        must(session.submit({{0, 1, 1}, {6}, PadBuildPayload{site_type}}));
        must(session.submit({{0, 1, 2}, {6}, BuyPayload{site_type}}));
        must(session.submit({{0, 1, 3}, {5}, BuyPayload{site_type}}));
        must(session.submit({{0, 1, 4}, {5}, BuyPayload{upgrade_type}}));
        const auto tick = take(session.step(serial));
        expect(count_events(tick, EventKind::order_rejected) == 4 && session.construction().empty()
            && session.ledgers().front().credits == whole(1000), "neither route can bypass the construction gate");
    }
    const auto feed_reservation = [&](const EconomyCase& test, bool useful) {
        presentation::ui::CommandScheduler scheduler(1);
        scheduler.present_snapshot(0);
        platform::LiveSession::Options settings;
        settings.workers = 1;
        settings.pacing = platform::LiveSession::Pacing::driven;
        settings.command_source = [&](std::uint64_t tick) { return scheduler.take(tick); };
        const auto buys = [&](std::uint64_t tick) { return scheduler.pending_buys(tick); };
        platform::StandaloneTacticalFeed feed(take(platform::LiveSession::start(test.setup, test.content, settings)));
        expect(feed.land_research_view(1, 6, upgrade_type, buys).second && feed.land_research_view(1, 6, equivalent.type, buys).second,
            "both cards are useful before the order");
        presentation::ui::TacticalIntent buy;
        buy.verb = presentation::ui::TacticalVerb::buy;
        buy.units = {6};
        buy.type = upgrade_type;
        must(scheduler.issue(buy));
        const auto [pending, projected] = feed.land_research_view(1, 6, equivalent.type, buys);
        expect(projected == useful && pending.snapshot && pending.snapshot->completed_tick() == 0
            && !pending.snapshot->economy().empty() && pending.snapshot->economy().front().credits == whole(1000),
            "the local reservation projects only remaining capture gains without charging");
        feed.advance_to(1);
        if (!feed.wait_for(1, std::chrono::seconds(30))) throw std::runtime_error("capture purchase tick");
        const auto [view, allowed] = feed.land_research_view(1, 6, equivalent.type, buys);
        feed.stop();
        expect(!feed.failure() && feed.rejected_orders().empty() && allowed == useful && view.snapshot
            && scheduler.pending_buys(1).empty() && view.snapshot->completed_tick() == 1 && view.counts.queued_player == 0
            && !view.snapshot->economy().empty() && view.snapshot->economy().front().credits == whole(800),
            "the paid queue gives the same verdict after handoff even with zero copies of the other card");
    };
    feed_reservation(input, false);
    const auto refused = [&](const EconomyCase& test, RejectReason reason = RejectReason::cannot_produce) {
        auto session = take(TacticalSession::create(test.setup, test.content));
        expect(!session.build_allowed(1, 6, upgrade_type), "an invalid purchase is disabled before submission");
        must(session.submit({{0, 1, 1}, {6}, BuyPayload{upgrade_type}}));
        const auto tick = take(session.step(serial));
        const auto& account = session.ledgers().front();
        const auto events = tick.snapshot->events();
        expect(std::any_of(events.begin(), events.end(), [&](const Event& event) {
            return event.kind == EventKind::order_rejected && event.sequence == 1 && event.reason == reason;
        }) && account.credits == test.content.economy.players.front().credits
            && account.queues[0].empty() && account.queues[1].empty(), "an invalid order cannot charge either queue");
    };
    // The seller itself also supplies a live battlefield modifier. A
    // negative purchase cannot improve any occupied signed-max category.
    const auto overlap = [&](int eighths, bool shares, unsigned category, bool buy) {
        auto test = input;
        CommandBonusProfile live;
        live.type = station_type; live.battlefield = true; live.enabled_players = {1};
        live.all_allies = shares; live.bonus.stacking_category = category;
        live.capture_delta = take(Fixed::from_ratio(eighths, 8));
        auto& rows = test.content.economy.command_bonuses;
        rows.insert(rows.begin(), live);
        if (!buy) { refused(test); return; }
        auto session = take(TacticalSession::create(test.setup, test.content));
        expect(session.build_allowed(1, 6, upgrade_type), "a useful capture improvement remains enabled");
        must(session.submit({{0, 1, 1}, {6}, BuyPayload{upgrade_type}}));
        const auto tick = take(session.step(serial));
        const auto& account = session.ledgers().front();
        expect(!count_events(tick, EventKind::order_rejected) && account.credits == whole(800)
            && account.queues[1].size() == 1, "an uncovered ally or separate category still justifies payment");
    };
    overlap(-4, true, 3, false);
    overlap(-2, true, 3, false);
    overlap(-6, true, 3, false);
    overlap(-4, false, 3, true);
    overlap(-2, true, 4, true);

    // A queued card in another category can leave no whole service to save.
    // Submit both orders together so debit must read the staged reservation.
    for (const bool useful : {false, true}) {
        auto test = input;
        auto& rules = test.content.economy;
        rules.command_bonuses.back().bonus.stacking_category = 4;
        if (!useful) rules.pads.capture.front().transition_seconds = take(Fixed::from_ratio(1, 5));
        feed_reservation(test, useful);
        auto session = take(TacticalSession::create(test.setup, test.content));
        expect(session.build_allowed(1, 6, equivalent.type), "the second category helps in isolation");
        must(session.submit({{0, 1, 1}, {6}, BuyPayload{upgrade_type}}));
        must(session.submit({{0, 1, 2}, {6}, BuyPayload{equivalent.type}}));
        const auto tick = take(session.step(serial));
        const auto& account = session.ledgers().front();
        expect(count_events(tick, EventKind::order_rejected) == (useful ? 0U : 1U)
            && account.queues[1].size() == (useful ? 2U : 1U) && account.queues[1].front().type == upgrade_type
            && account.credits == whole(useful ? 600 : 800) && !session.build_allowed(1, 6, equivalent.type),
            "a second category charges only for a further reduction");
    }

    auto blocked = input;
    // A caller can supply decoded rules directly. Check debit independently of the XML filter.
    auto extra = blocked.content.economy.command_bonuses.front();
    extra.slot = 1;
    auto& rows = blocked.content.economy.command_bonuses;
    rows.insert(rows.begin() + 1, extra);
    refused(blocked);
    blocked = input;
    blocked.content.economy.command_bonuses.front().reveal_delta = Fixed::from_ratio(1, 2).value();
    refused(blocked);
    blocked = input;
    blocked.content.economy.upgrades.front().bonuses.push_back(bonus);
    refused(blocked);
    blocked = input;
    blocked.content.economy.upgrades.front().increments_tech = true;
    refused(blocked);
    blocked = input;
    blocked.content.economy.command_bonuses.front().capture_delta = {};
    refused(blocked);
    blocked = input;
    blocked.content.economy.command_bonuses.clear();
    refused(blocked);
    blocked = input;
    blocked.content.economy.menus.back().options.front().available = false;
    refused(blocked);
    blocked = input;
    blocked.content.economy.menus.back().options.front().kind = BuildKind::unit;
    refused(blocked);
    blocked = input;
    blocked.content.economy.players.front().credits = whole(199);
    refused(blocked, RejectReason::insufficient_credits);
    blocked = input;
    blocked.content.economy.max_queue = 0;
    refused(blocked, RejectReason::queue_full);
    blocked = input;
    blocked.content.economy.menus.back().options.front().requirements.prerequisites = {speed.type};
    refused(blocked);
    blocked = input;
    blocked.content.economy.menus.back().faction = 2;
    refused(blocked);
    blocked = input;
    blocked.content.economy.menus.back().options.front().queue = BuildQueue::units;
    refused(blocked);
    blocked = input;
    blocked.content.economy.pads.capture.back().build_pad = true;
    refused(blocked);
    blocked = input;
    blocked.content.economy.pads.capture.back().affiliation = {2};
    refused(blocked);
    blocked = input;
    blocked.setup.units[5].owner = 4;
    blocked.setup.players.back().faction_id = 1; // Same menu and team, different owner.
    refused(blocked);
    blocked = input;
    blocked.setup.units[4].owner = 4;
    refused(blocked);
    blocked = input;
    blocked.content.economy.pads.capture.front().affiliation = {2};
    refused(blocked);
    blocked = input;
    blocked.content.economy.pads.capture.front().captures = false;
    refused(blocked);
    blocked = input;
    blocked.content.economy.pads.capture.front().transition_seconds = Fixed::from_ratio(1, 10).value();
    refused(blocked);

    // Check both the committed query and the staged buy with a stale seller, a
    // dead body or an SCP-01 target which the capture service would skip.
    enum class Unavailable { disabled, dead_target, dead_seller, missing };
    for (const auto reason : {Unavailable::disabled, Unavailable::dead_target, Unavailable::dead_seller, Unavailable::missing}) {
        auto session = take(TacticalSession::create(input.setup, input.content));
        auto& world = checkpoint_detail::Access::state_for_testing(session);
        const sim::EntityId station = reason == Unavailable::missing ? 999 : 6;
        if (reason == Unavailable::disabled) {
            auto& view = world.registry.get_or_emplace<session_detail::ScriptView>(world.handles.at(5));
            view.value.capture_disable_count = 1;
        } else if (reason != Unavailable::missing) {
            const auto body = world.handles.at(reason == Unavailable::dead_target ? 5 : 6);
            world.registry.get<session_detail::Health>(body).value.hull = {};
        }
        if (reason == Unavailable::dead_seller || reason == Unavailable::missing)
            expect(!session.build_option(1, station, upgrade_type), "a missing or dead seller has no offer");
        expect(!session.build_allowed(1, station, upgrade_type), "an unavailable seller or target disables the card");
        must(session.submit({{0, 1, 1}, {station}, BuyPayload{upgrade_type}}));
        const auto tick = take(session.step(serial));
        const auto& account = session.ledgers().front();
        expect(count_events(tick, EventKind::order_rejected) == 1 && account.credits == whole(1000)
            && account.queues[1].empty() && account.completed.empty(),
            "a stale seller or a target the capture service cannot use never costs credits");
    }

    // FD-42. The first service coincides with completion, the fourth with
    // producer loss. Each sees the previously committed player ledger.
    target.owner = 3;
    economy.pads.capture.front().transition_seconds = whole(32);
    input.setup.units[1].owner = 2;
    constexpr auto normal = (Fixed::scale + 239) / 240;
    constexpr auto fast = (Fixed::scale + 119) / 120;
    for (const bool alternate : {false, true}) {
        if (alternate) {
            auto replacement = seller;
            replacement.entity_id = 7; replacement.position = {whole(600), whole(600), {}};
            input.setup.units.push_back(replacement);
            LandOccupation occupation; occupation.object = 7;
            input.content.land.occupations.push_back(occupation);
        }
        auto session = take(TacticalSession::create(input.setup, input.content));
        must(session.submit({{0, 1, 1}, {6}, BuyPayload{upgrade_type}}));
        sim::EntityId object{};
        for (unsigned frame = 1; frame <= 32; ++frame) {
            take(session.step(serial));
            const auto ledgers_rows = session.ledgers(); // named: clang -Wdangling-gsl
            const auto& held = ledgers_rows.front().completed;
            if (frame == 4 && !held.empty()) object = held.front().object;
            if (frame >= 16) expect(object && (alternate
                ? held.size() == 1 && held.front().station == 7 && held.front().object == object : held.empty()),
                "neutralization transfers only to another owned producer, otherwise prunes the effect");
            if (frame % 4 == 0) {
                const auto services = frame / 4;
                const auto sped = alternate ? services - 1 : std::min(3U, services - 1);
                expect(session.pads().at(5).progress.raw() == (services - sped) * normal + sped * fast,
                    "capture progress retains prior steps through completion and producer loss");
            }
            if (frame == 8 || frame == 16) restore(session, serial);
        }
        expect(session.unit_state(6)->owner == 2, "the hostile owner receives the building without the paid effect");
        const auto& point = economy.pads.capture.back();
        auto state = session.pads().at(6);
        expect(!session.build_option(1, 6, upgrade_type) && !session.build_option(2, 6, upgrade_type),
            "neither the previous owner nor the new owner has a purchase route");
        for (const auto& viewer : input.setup.players) {
            if (!viewer.commandable()) continue;
            const auto* menu = economy.producer_menu(station_type, 2, viewer.faction_id);
            expect(!menu && presentation::ui::placed_research_model(economy, point, state),
                "the captured seller keeps its model even when the new owner has no menu");
        }
        state.under_construction = 7;
        expect(!presentation::ui::placed_research_model(economy, point, state), "construction hides the fallback");
        state.under_construction = 0;
        state.constructed = 7;
        expect(!presentation::ui::placed_research_model(economy, point, state), "occupancy hides the fallback");
        state.constructed = 0;
        auto other = point;
        other.build_pad = true;
        expect(!presentation::ui::placed_research_model(economy, other, state), "real pads keep their own gates");
        other.build_pad = false;
        other.captures = false;
        expect(!presentation::ui::placed_research_model(economy, other, state),
            "a non-capturable object cannot use the fallback");
        other.captures = true;
        other.type = turret_type;
        expect(!presentation::ui::placed_research_model(economy, other, state),
            "an unrelated capturable object gains no model from the seller fallback");
    }
}

// PU-06 (legacy #11881): on land an alliance that loses its last ground structure is beaten for good and gets no losing-team
// bonus. The sides earn 12, 8 and (0, 0) a frame, at 25%. The last pair, players 4 and 5, has troops and, by default, one structure.
constexpr sim::tactical::TypeId small_station_type = 22, depot_type = 23;
constexpr sim::EntityId depot = 8, second_depot = 9;
using Pay = std::map<PlayerId, Fixed>;

EconomyCase beaten_case(const std::shared_ptr<const LandTerrain>& terrain, const bool has_depot, const PlayerId second_owner = 0) {
    EconomyCase result;
    result.content = content(terrain, 1);
    result.setup = setup();
    result.setup.players.push_back({3, 3, 3, 0});
    result.setup.players.push_back({4, 4, 1, player_flag_commandable});
    result.setup.players.push_back({5, 4, 2, player_flag_commandable});
    for (auto& unit : result.setup.units) unit.owner = std::array<PlayerId, 4>{1, 2, 4, 5}[unit.entity_id - 1];
    const auto place = [&](const sim::EntityId id, const TypeId type, const PlayerId owner, const std::uint32_t row) {
        constexpr std::uint32_t column = 15;
        UnitState unit; unit.entity_id = id; unit.type_id = type; unit.owner = owner;
        unit.position = {land_cell_centre(column, terrain->spacing()), land_cell_centre(row, terrain->spacing()), whole(17)};
        result.setup.units.push_back(unit);
        auto& types = result.content.land.static_objects;
        if (std::find(types.begin(), types.end(), type) == types.end()) types.push_back(type);
        LandOccupation occupation; occupation.object = id; occupation.primary_passability = wall;
        for (std::uint32_t y = row - 1; y <= row + 1; ++y) for (std::uint32_t x = column - 1; x <= column + 1; ++x)
            occupation.primary_cells.push_back(y * terrain->width() + x);
        result.content.land.occupations.push_back(std::move(occupation));
    };
    place(5, pad_type, 4, 5);
    place(6, station_type, 1, 11);
    place(7, small_station_type, 2, 17);
    if (has_depot) place(depot, depot_type, 4, 23);
    if (second_owner != 0) place(second_depot, depot_type, second_owner, 29);
    for (const TypeId type : {TypeId{12}, pad_type, station_type, small_station_type, depot_type, site_type, turret_type}) {
        DurabilityProfile health; health.type_id = type; health.max_hull = whole(300);
        result.content.durability.profiles.push_back(health);
    }
    auto& economy = result.content.economy;
    economy.players = {{1, whole(1000), 0}, {2, whole(1000), 0}, {4, whole(1000), 0}, {5, whole(1000), 0}};
    StationMenu menu; menu.station = pad_type; menu.faction = 1; menu.station_producer = false;
    menu.options = {{site_type, BuildKind::structure, BuildQueue::units, whole(100), 30, 30, 0, true}};
    economy.menus = {menu};
    IncomeProfile large; large.source = station_type; large.per_frame = whole(12);
    IncomeProfile small; small.source = small_station_type; small.per_frame = whole(8);
    economy.income = {large, small};
    economy.losing_team_bonus = Fixed::from_ratio(1, 4).value();
    economy.ground_structures = {depot_type, turret_type};
    economy.pads.neutral = 3;
    economy.pads.capture = {{pad_type, whole(100), whole(5), {1, 2}, false, true, true}};
    economy.pads.capture.front().captures = false;
    economy.pads.construction = {{site_type, turret_type, whole(100), 1, 1}};
    economy.pad_sales = {{turret_type, Fixed::from_ratio(1, 2).value()}};
    economy.pads.influence = {{pad_type, false}, {site_type, false}, {turret_type, false}};
    return result;
}

void beaten_contracts(const std::shared_ptr<const LandTerrain>& terrain) {
    const sim::InlineExecutor serial;
    const auto half = Fixed::from_ratio(3, 2).value();
    const Pay paid{{1, whole(12)}, {2, whole(9)}, {4, half}, {5, half}};
    const Pay unpaid{{1, whole(12)}, {2, whole(9)}, {4, Fixed{}}, {5, Fixed{}}};
    const std::set<PlayerId> pair{4, 5};
    const auto balances = [](const TacticalSession& session) {
        Pay result;
        for (const auto& view : session.snapshot()->economy()) result[view.player] = view.credits;
        return result;
    };
    // What one frame gives each account.
    const auto frame = [&](TacticalSession& session, const sim::PartitionExecutor& executor) {
        const auto before = balances(session);
        take(session.step(executor));
        auto result = balances(session);
        for (auto& [player, credits] : result) credits = Fixed::from_raw(credits.raw() - before.at(player).raw());
        return result;
    };
    const auto marked = [](TacticalSession& session) { return checkpoint_detail::Access::state_for_testing(session).beaten_players; };
    const auto domain = [](const TacticalSession& session) {
        const auto bytes = take(session.save_checkpoint_state());
        checkpoint_detail::Reader in(bytes);
        std::uint32_t version{};
        in(version);
        return version;
    };
    const auto destroy = [](TacticalSession& session, const PlayerId owner, const std::uint64_t sequence, const sim::EntityId id) {
        must(session.submit({{session.completed_tick(), owner, sequence}, {id}, DamagePayload{whole(1000)}}));
    };

    // The very last structure of the whole battle falls while both owners are connected and have troops.
    std::vector<std::string> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        const auto input = beaten_case(terrain, true);
        const auto identities = checkpoint::tactical_identities(input.setup.content_identity);
        auto session = take(TacticalSession::create(input.setup, input.content));
        std::vector<std::string> hashes;
        const auto next = [&] {
            const auto result = frame(session, executor);
            hashes.push_back(session.state_sha256());
            return result;
        };
        static_cast<void>(next());
        expect(next() == paid, "PU-06: 12, 8 and (0, 0) at 25% pay 0, 1 and (1.5, 1.5) while the pair's structure stands");
        expect(marked(session).empty() && domain(session) < 67108864U, "PU-06: nobody is marked, and the save has no block for it");
        destroy(session, 4, 1, depot);
        expect(next() == unpaid && !session.unit_state(depot), "PU-06: with its last structure gone the pair gets nothing, from that frame on");
        expect(marked(session) == pair && domain(session) >= 67108864U, "PU-06: the owner and its ally are marked, and the save holds it");
        expect(session.unit_state(3) && session.unit_state(4) && !session.outcome(), "PU-06: troops change nothing, and the battle goes on");
        const auto saved = checkpoint_bytes(session);
        auto loaded = take(checkpoint::load_tactical_checkpoint(saved, identities, factory(input.content), executor));
        expect(checkpoint_bytes(loaded.session) == saved && marked(loaded.session) == pair, "PU-06: the mark survives a save");
        // A structure built later does not take the mark back.
        const PlayerCommand build{{session.completed_tick(), 4, 2}, {5}, PadBuildPayload{site_type}};
        must(session.submit(build));
        must(loaded.session.submit(build));
        for (int i = 0; i < 35; ++i) {
            static_cast<void>(next());
            take(loaded.session.step(executor));
            expect(loaded.session.state_sha256() == hashes.back(), "PU-06: the loaded battle goes on the same");
        }
        const auto turret = session.pads().at(5).constructed;
        expect(turret != 0 && session.unit_state(turret) && next() == unpaid && marked(session) == pair,
            "PU-06: a structure built after the mark does not bring the bonus back");
        auto replay = take(TacticalSession::from_replay(take(parse_replay(take(write_replay(session.record())))), input.content));
        for (const auto& hash : hashes) {
            take(replay.step(executor));
            expect(replay.state_sha256() == hash, "PU-06: the recording plays back exactly");
        }
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "PU-06: hashes with a beaten pair equal on 1/2/4/8 workers");
    }

    { // An ally's structure is enough; the second loss marks both.
        const auto input = beaten_case(terrain, true, 5);
        auto session = take(TacticalSession::create(input.setup, input.content));
        take(session.step(serial));
        destroy(session, 4, 1, depot);
        expect(frame(session, serial) == paid && marked(session).empty(), "PU-06: an ally's standing structure keeps the bonus");
        destroy(session, 5, 1, second_depot);
        expect(frame(session, serial) == unpaid && marked(session) == pair, "PU-06: the loss of the alliance's last one ends it");
    }
    { // An enemy's structure does not help, and its owner is not marked.
        const auto input = beaten_case(terrain, true, 1);
        auto session = take(TacticalSession::create(input.setup, input.content));
        take(session.step(serial));
        destroy(session, 4, 1, depot);
        expect(frame(session, serial) == unpaid && marked(session) == pair, "PU-06: an enemy's structure does not count");
    }
    { // Both structures of the pair in one frame.
        const auto input = beaten_case(terrain, true, 5);
        auto session = take(TacticalSession::create(input.setup, input.content));
        take(session.step(serial));
        destroy(session, 4, 1, depot);
        destroy(session, 5, 1, second_depot);
        expect(frame(session, serial) == unpaid && marked(session) == pair, "PU-06: two losses in one frame leave none standing");
    }
    { // A player that only left. The departure record is set directly: only who is beaten matters here.
        const auto input = beaten_case(terrain, true);
        auto session = take(TacticalSession::create(input.setup, input.content));
        take(session.step(serial));
        checkpoint_detail::Access::state_for_testing(session).quits.push_back({5, 0});
        expect(frame(session, serial) == paid && marked(session).empty(), "PU-06: a player that left is still paid while a structure stands");
        destroy(session, 4, 1, depot);
        expect(frame(session, serial) == unpaid && marked(session) == pair, "PU-06: the structure's loss marks the player that left too");
    }
    { // No structure from the start, then no troops either: no mark. Neither does a structure that is built and sold.
        const auto input = beaten_case(terrain, false);
        auto session = take(TacticalSession::create(input.setup, input.content));
        take(session.step(serial));
        expect(frame(session, serial) == paid && marked(session).empty(), "PU-06: a start without structures beats nobody");
        std::vector<std::pair<sim::EntityId, PlayerId>> troops;
        for (const auto& member : session.land_movement()->members())
            if (const auto unit = session.unit_state(member.object); unit && pair.contains(unit->owner)) troops.emplace_back(member.object, unit->owner);
        testing::require(troops.size() == 2, "the pair has one soldier each");
        for (const auto& [id, owner] : troops) destroy(session, owner, 1, id);
        expect(frame(session, serial) == paid && !session.unit_state(troops[0].first) && !session.unit_state(troops[1].first)
            && marked(session).empty(), "PU-06: the loss of the last troops beats nobody");
        must(session.submit({{session.completed_tick(), 4, 2}, {5}, PadBuildPayload{site_type}}));
        for (int i = 0; i < 35; ++i) take(session.step(serial));
        const auto turret = session.pads().at(5).constructed;
        testing::require(turret != 0 && session.unit_state(turret).has_value(), "the pair built its first structure");
        expect(frame(session, serial) == paid && marked(session).empty(), "PU-06: the first structure changes nothing");
        must(session.submit({{session.completed_tick(), 4, 3}, {turret}, PadSellPayload{}}));
        take(session.step(serial));
        expect(!session.unit_state(turret) && marked(session).empty(), "PU-06: the sale of the last structure beats nobody");
        expect(frame(session, serial) == paid, "PU-06: the pair is still paid after the sale");
    }
    // Pads and their children: which of the two has the role, whether the pad goes with its child, and which is killed.
    struct PadCase {
        TypeId role{};
        bool finished{};
        bool kill_pad{};
        bool beaten{};
        const char* message{};
    };
    for (const auto& test : {
            PadCase{turret_type, true, true, true, "PU-06: a killed pad kills its finished structure, which counts"},
            PadCase{site_type, false, true, true, "PU-06: a killed pad kills its construction site, which counts"},
            PadCase{pad_type, true, false, false, "PU-06: a pad deleted because its structure was killed does not count"},
            PadCase{pad_type, true, true, true, "PU-06: a killed pad with the role counts itself"}}) {
        auto input = beaten_case(terrain, false);
        input.content.economy.ground_structures = {test.role};
        input.content.economy.pads.capture.front().destroy_when_child_dies = true;
        auto session = take(TacticalSession::create(input.setup, input.content));
        must(session.submit({{0, 4, 1}, {5}, PadBuildPayload{site_type}}));
        for (int i = 0; i < (test.finished ? 35 : 10); ++i) take(session.step(serial));
        const auto& link = session.pads().at(5);
        const auto child = test.finished ? link.constructed : link.under_construction;
        testing::require(child != 0 && session.unit_state(child).has_value() && marked(session).empty(), "the pair built on its pad");
        destroy(session, 4, 2, test.kill_pad ? 5 : child);
        const auto gained = frame(session, serial);
        expect(!session.unit_state(5) && !session.unit_state(child), "PU-06: the pad and its structure are both gone");
        expect(gained == (test.beaten ? unpaid : paid) && marked(session) == (test.beaten ? pair : std::set<PlayerId>{}), test.message);
        expect(frame(session, serial) == (test.beaten ? unpaid : paid), test.message);
    }
}

void economy_contracts() {
    auto field = make_field(std::vector<std::string>(40, std::string(48, '.')));
    land_console_site(battle_case(field.terrain, 1, false));
    const auto input = economy_case(field.terrain, 15, 9, 15);
    beaten_contracts(field.terrain);
    for (const auto scenario : {HostSale::approaching, HostSale::inside, HostSale::locked, HostSale::mixed, HostSale::blocked})
        sold_garrison_contract(input, scenario);
    land_script_reward(input);
    land_reservation_round_trip(input);
    land_console_contracts(input);
    land_console_tech(input);
    land_switch_orders(input);
    capture_research(input);
    hacked_pad_checkpoints(input);
    auto prebuilt = input;
    prebuilt.content.land.pad_bodies.push_back({pad_type, whole(10), whole(10), units::LandCollisionGroup::build_pad});
    prebuilt.content.land.initial_pad_children.emplace_back(5, 6);
    prebuilt.content.economy.pad_sales = {{station_type, Fixed::from_ratio(1, 2).value()}};
    // The prebuilt child participates in combat before the economy sells it.
    // Even an idle gun owns a clock at that point.
    const auto armed = battle_case(field.terrain, 1, false);
    prebuilt.content.durability = armed.content.durability;
    auto gun = armed.content.combat.profiles.front();
    gun.type_id = station_type;
    gun.weapons.front().muzzles.push_back({{}, {}, whole(1)});
    auto rig = std::make_shared<LandWeaponAnimation>();
    rig->clips[LandWeaponAnimation::idle].frames = 1;
    rig->clips[LandWeaponAnimation::idle].fps = whole(30);
    gun.land_rig.data = std::move(rig);
    prebuilt.content.combat.profiles.push_back(std::move(gun));
    prebuilt.content.combat.footprints.push_back({station_type, whole(2), whole(2), whole(2)});
    for (auto& unit : prebuilt.setup.units) if (unit.entity_id == 5)
        unit.rotation = {Fixed{}, Fixed{}, Fixed{}, whole(1)};
    auto prebuilt_session = take(TacticalSession::create(prebuilt.setup, prebuilt.content));
    expect(prebuilt_session.pads().at(5).constructed == 6 && prebuilt_session.land_movement()->pads().size() == 1,
        "a starting child makes its pad body available before the first tick");
    const sim::InlineExecutor serial;
    must(prebuilt_session.submit({{0, 1, 1}, {6}, PadSellPayload{}}));
    must(prebuilt_session.submit({{0, 1, 2}, {6}, PadSellPayload{}}));
    const auto sale = take(prebuilt_session.step(serial));
    const auto sold_bytes = checkpoint_bytes(prebuilt_session);
    const auto sold = checkpoint::load_tactical_checkpoint(sold_bytes,
        checkpoint::tactical_identities(prebuilt.setup.content_identity), factory(prebuilt.content), serial);
    expect(sold && checkpoint_bytes(sold.value().session) == sold_bytes,
        "the checkpoint immediately after selling an animated gun restores without a stale clock");
    const auto events = sale.snapshot->events();
    expect(count_events(sale, EventKind::pad_structure_sold) == 1
        && std::find(events.begin(), events.end(), Event{0, EventKind::order_accepted, 1, 1, 6, OrderKind::pad_sell}) != events.end()
        && std::find(events.begin(), events.end(), Event{0, EventKind::order_rejected, 1, 2, 6,
            OrderKind::pad_sell, RejectReason::unit_not_live}) != events.end(),
        "WBP-30: the sale and the refused repeat both report pad_sell");
    const auto baseline = economy_run(input, serial, false);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        const auto result = economy_run(input, threads, true);
        expect(result.state == baseline.state && result.checkpoint == baseline.checkpoint,
            "land economy state and checkpoints equal on 1/2/4/8 workers with restore boundaries");
        test_support::ReverseOrderExecutor reverse(workers);
        const auto reversed = economy_run(input, reverse, true);
        expect(reversed.state == baseline.state && reversed.checkpoint == baseline.checkpoint,
            "reverse partition execution preserves the land economy state");
    }
    // The routes the economy does not take on land stay refused, and a content without rows keeps the old behaviour.
    auto session = take(TacticalSession::create(input.setup, input.content));
    // LC-42..51 (#5894): the land command surface takes Reinforce; a content with no reinforcement rules refuses it by reason.
    expect(static_cast<bool>(session.submit({{0, 1, 9}, {}, ReinforcePayload{}})), "land reinforcement is a land command");
    bool refused = false;
    for (const auto& event : take(session.step(serial)).snapshot->events())
        refused = refused || (event.kind == EventKind::order_rejected && event.sequence == 9 && event.reason == RejectReason::cannot_produce);
    expect(refused, "a land content without reinforcement rules refuses Reinforce with cannot_produce");
    auto plain = take(TacticalSession::create(setup(), content(field.terrain)));
    expect(plain.ledgers().empty() && plain.pads().empty(), "a land content without economy rows has no ledgers or pads");
    battle_contracts();
    prerequisite_contracts();
}

// Chief request 11-06: one stock map, two forced stuck squads, run at workers 1 and 8 with the state hash compared every
// tick. Squad 0 has a member that can never move (WLPA-93: the leader is held by the lag cap, then released and walks on).
// Squad 2 is a hard body walking into an idle hard body that cannot be pushed, with its route lock refused (WLPA-92: the pair
// becomes unresolvable and re-decides after the retry count; since #4840 B2 a refused lock is known before the search, so the
// re-decision charges no search). The test fails if either guard never fires.
struct GuardOutcome {
    std::vector<std::string> hashes;
    bool released{}, advanced{}, unresolvable{}, exhausted{};
    std::size_t redecisions{};
    std::uint64_t charged{}, redecision_charged{};
};
GuardOutcome stock_guard_run(const std::shared_ptr<const LandTerrain>& terrain, const TacticalContent& tables,
    const TacticalSetup& initial, const sim::PartitionExecutor& executor) {
    GuardOutcome out;
    auto session = take(TacticalSession::create(initial, tables));
    auto edited = session.land_movement()->checkpoint();
    expect(edited.squads.size() == 4, "stock guard case has four squads");
    LandMovingMember* stuck = nullptr;
    for (auto& member : edited.members) {
        if (member.squad == 0) stuck = &member;
    }
    if (stuck) stuck->profile.maximum_speed = Fixed{};
    for (const std::size_t index : {2U, 3U}) edited.squads[index].collision_class = units::LandCollisionGroup::vehicle;
    edited.squads[3].maximum_speed = Fixed{}; // an immobile blocker cannot be pushed aside (WLPA-57)
    *const_cast<LandMovement*>(session.land_movement()) = LandMovement::from_checkpoint(edited).value();
    for (const std::size_t index : {0U, 2U}) {
        const auto& unit = initial.units[index];
        must(session.submit({{0, unit.owner, unit.entity_id}, {unit.entity_id},
            MovePayload{{land_cell_centre(terrain->width() * 2 / 3, terrain->spacing()), unit.position.y, {}}}}));
    }
    Fixed release_x;
    std::map<std::pair<sim::EntityId, sim::EntityId>, std::uint8_t> previous_retry;
    std::map<std::pair<sim::EntityId, sim::EntityId>, std::uint64_t> previous_spent;
    std::map<std::pair<sim::EntityId, sim::EntityId>, bool> previous_failed;
    bool locked = false;
    for (int tick = 0; tick < 240; ++tick) {
        out.hashes.push_back(take(session.step(executor)).state_sha256);
        const auto* movement = session.land_movement();
        if (!locked && movement->squads()[2].order == LandMoveOrder::following) {
            // The route lock of another peer (as the contact tests set it): every installation of a route is refused. It is
            // set once the order has been installed, because a new order releases the locks of its squad.
            auto locks = movement->checkpoint();
            for (auto& member : locks.members) if (member.squad == 2 || member.squad == 3) member.collision_lock = 99;
            *const_cast<LandMovement*>(session.land_movement()) = LandMovement::from_checkpoint(locks).value();
            locked = true;
        }
        const auto& leader = movement->squads()[0];
        if (!out.released && leader.straggler_wait_remaining == 0) { out.released = true; release_x = leader.position.x; }
        if (out.released && leader.position.x.raw() > release_x.raw() + whole(40).raw()) out.advanced = true;
        std::map<std::pair<sim::EntityId, sim::EntityId>, std::uint8_t> retry;
        std::map<std::pair<sim::EntityId, sim::EntityId>, std::uint64_t> spent;
        std::map<std::pair<sim::EntityId, sim::EntityId>, bool> failed;
        std::uint64_t charged = 0;
        for (const auto& contact : movement->contacts()) {
            charged += contact.charged_nodes;
            out.unresolvable |= contact.state == LandContactState::unresolvable;
            const auto key = std::pair{contact.first, contact.second};
            // A re-decision restarts the count from its last visit: the row was at one or zero and is full again.
            const auto before = previous_retry.find(key);
            if (before != previous_retry.end() && before->second <= 1 && contact.retry_remaining == land_contact_retry_visits
                && contact.state == LandContactState::unresolvable) {
                ++out.redecisions;
                // B2: the refused re-decision charges no search.
                const auto charged_before = previous_spent.find(key);
                out.redecision_charged += contact.charged_nodes
                    - (charged_before != previous_spent.end() ? charged_before->second : contact.charged_nodes);
            }
            retry.emplace(key, contact.retry_remaining);
            spent.emplace(key, contact.charged_nodes);
            failed.emplace(key, contact.state == LandContactState::unresolvable && contact.retry_failed);
        }
        // WLPA-97: a failed row that re-decides (its count was at one or zero) and fails again takes the terminal rung: the
        // mover's move ends in front of the idle blocker and the row is gone after the same service.
        for (const auto& [key, count] : previous_retry)
            if (count <= 1 && previous_failed[key] && !retry.contains(key) && movement->squads()[2].order == LandMoveOrder::reached
                && !out.exhausted) {
                ++out.redecisions;
                out.exhausted = true;
            }
        previous_retry = std::move(retry);
        previous_spent = std::move(spent);
        previous_failed = std::move(failed);
        out.charged = charged;
    }
    expect(locked, "stock guard case: the pair's mover started its order");
    return out;
}

void stock_guard_case(const std::shared_ptr<const LandTerrain>& terrain, const TacticalContent& base, const TacticalSetup& setup_in) {
    auto tables = base;
    tables.land.contacts.complexity_quota = 100000000; // the stock graph is larger than the fixture quota: admit the searches
    auto initial = setup_in;
    // Unit 4 stands 60 units east of unit 3 on its row: the idle blocker of the pair.
    initial.units[3].position.y = initial.units[2].position.y;
    initial.units[3].position.x = Fixed::from_raw(initial.units[2].position.x.raw() + whole(60).raw());
    platform::ThreadWorkerAdapter one(1), eight(8);
    const auto first = stock_guard_run(terrain, tables, initial, one);
    const auto second = stock_guard_run(terrain, tables, initial, eight);
    std::size_t mismatch = 0;
    while (mismatch < first.hashes.size() && mismatch < second.hashes.size() && first.hashes[mismatch] == second.hashes[mismatch]) ++mismatch;
    const bool equal = first.hashes.size() == second.hashes.size() && mismatch == first.hashes.size();
    if (equal) std::cout << "stock guard case workers 1 vs 8: state hash matches on all " << first.hashes.size() << " ticks";
    else std::cout << "stock guard case workers 1 vs 8: first mismatching tick=" << mismatch;
    std::cout << " straggler_released=" << first.released << " leader_advanced=" << first.advanced
        << " pair_unresolvable=" << first.unresolvable << " pair_redecisions=" << first.redecisions
        << " charged_nodes=" << first.charged << '\n';
    expect(equal, "stock guard case: the state hash is equal at workers 1 and 8 on every tick");
    expect(first.released && first.advanced,
        "stock guard case: the straggler guard (WLPA-93) released the held leader and the leader walked on");
    expect(first.unresolvable && first.redecisions >= 1 && first.exhausted,
        "stock guard case: the unresolvable pair (WLPA-92) re-decided after the retry count and, failing again, took the "
        "terminal rung: the mover's move ended in front of the idle blocker (WLPA-97)");
    expect(first.redecision_charged == 0,
        "stock guard case: the lock-refused re-decision charged no search (B2)");
}

int installed() {
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) { std::cout << "SKIPPED: no game data\n"; return 77; }
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto map = take(assets::load_map(filesystem, "data/art/maps/_mp_land_naboo.ted"));
    auto terrain = std::make_shared<const LandTerrain>(take(skirmish::load_land_terrain(map, {{"walker", 0xffffffffU}})));
    auto tables = content(terrain);
    auto initial = setup();
    // Use authored cell centres safely inside the actual decoded grid; no local retail data is read.
    for (std::size_t i = 0; i < initial.units.size(); ++i) {
        initial.units[i].position.x = land_cell_centre(terrain->width() / 3, terrain->spacing());
        initial.units[i].position.y = land_cell_centre(terrain->height() / 3 + static_cast<std::uint32_t>(i) * 3, terrain->spacing());
    }
    const sim::InlineExecutor serial;
    auto reference = take(TacticalSession::create(initial, tables));
    // The fixture's commands remain synthetic; the field is the stock map's verified decoded terrain.
    const auto queue = [&](TacticalSession& session) {
        for (const auto& unit : initial.units) must(session.submit({{0, unit.owner, unit.entity_id}, {unit.entity_id},
            MovePayload{{land_cell_centre(terrain->width() * 2 / 3, terrain->spacing()), unit.position.y, {}}}}));
    };
    queue(reference);
    for (int i = 0; i < 64; ++i) take(reference.step(serial));
    const auto baseline = reference.canonical_state_bytes();
    const auto saved_baseline = checkpoint_bytes(reference);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        for (const auto* runner : std::array<const sim::PartitionExecutor*, 2>{&executor, &reverse}) {
            auto session = take(TacticalSession::create(initial, tables)); queue(session);
            for (int i = 0; i < 64; ++i) {
                take(session.step(*runner));
                if (i == 0 || i == 7 || i == 31) {
                    auto resumed = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(session),
                        checkpoint::tactical_identities(initial.content_identity), factory(tables), *runner));
                    session = std::move(resumed.session);
                }
            }
            expect(session.canonical_state_bytes() == baseline && checkpoint_bytes(session) == saved_baseline,
                "stock land terrain session is equal across workers, reverse partitions and direct restores");
        }
    }
    auto playback = take(TacticalSession::from_replay(take(parse_replay(take(write_replay(reference.record())))), tables));
    for (int i = 0; i < 64; ++i) take(playback.step(serial));
    expect(playback.canonical_state_bytes() == baseline, "stock land terrain session replay round trips");
    // LC-54..57: the same pad, build, queue and income sequence on the stock map's decoded terrain. The pad rows are
    // authored synthetic profiles (the land loader reads no pad types yet); the field, the cells and the squads are stock.
    {
        auto input = economy_case(terrain, terrain->width() * 2 / 3, terrain->height() / 3, terrain->height() / 3 + 8);
        for (std::size_t i = 0; i < 4; ++i) {
            input.setup.units[i].position.x = land_cell_centre(terrain->width() / 3, terrain->spacing());
            input.setup.units[i].position.y = land_cell_centre(terrain->height() / 3 + static_cast<std::uint32_t>(i) * 3, terrain->spacing());
        }
        const auto economy_baseline = economy_run(input, serial, false);
        for (const std::size_t workers : {1U, 4U, 8U}) {
            platform::ThreadWorkerAdapter executor(workers);
            const auto result = economy_run(input, executor, true);
            expect(result.state == economy_baseline.state && result.checkpoint == economy_baseline.checkpoint,
                "stock land terrain economy session is equal across workers with restore boundaries");
        }
    }
    stock_guard_case(terrain, tables, initial);
    std::cout << "stock land session map=data/art/maps/_mp_land_naboo.ted width=" << terrain->width() << " height=" << terrain->height() << '\n';
    return checks.finish();
}
// LC-85..87: a land content with a fog grid and sensor rows fogs the session. The grid covers the terrain, the members
// reveal circles of their authored range, and the state (cells, anchors, checkpoint) is equal for every worker count.
TacticalContent fogged(const std::shared_ptr<const LandTerrain>& terrain, const std::int64_t range) {
    auto result = content(terrain);
    result.fog = take(skirmish::land_fog_rules(terrain->width(), terrain->height(), terrain->spacing(), whole(15), whole(6)));
    SensorProfile sensor;
    sensor.type_id = 12; sensor.reveal_range = whole(range);
    result.sensors.push_back(sensor);
    return result;
}

std::uint64_t instance_mask(const TacticalSession& session, const sim::EntityId id) {
    for (const auto& instance : session.snapshot()->instances())
        if (instance.entity_id == id) return instance.visible_to;
    throw std::runtime_error("land fog test: no published instance for the entity");
}

// The mask an enemy squad's members have for player 1 (bit 0) when it stands `distance` units from player 1's squad.
struct SeenResult { std::size_t seen{}, total{}; std::size_t revealed_cells{}; };
SeenResult seen_enemy_members(const std::shared_ptr<const LandTerrain>& terrain, const std::int64_t distance,
    const std::int64_t range) {
    auto input = setup();
    input.units.resize(2);
    input.units[0].position = {whole(100), whole(100), {}};
    input.units[1].owner = 2;
    input.units[1].position = {whole(100 + distance), whole(100), {}};
    const auto rules = fogged(terrain, range);
    auto session = take(TacticalSession::create(input, rules));
    SeenResult result;
    const auto members = session.land_movement()->members();
    const auto squads = session.land_movement()->squads();
    for (const auto& member : members) {
        if (squads[member.squad].object != 2) continue; // player 2's squad is the second root
        ++result.total;
        if ((instance_mask(session, member.object) & 1U) != 0U) ++result.seen;
    }
    const auto values = session.fog_cells()->values(0);
    result.revealed_cells = static_cast<std::size_t>(std::count_if(values.begin(), values.end(), [](const auto value) { return value != 0; }));
    return result;
}

// Exercise the campaign's child step and its live event log with the synthetic land map below.
void campaign_land_notices(TacticalSetup input, TacticalContent rules) {
    using Live = platform::LiveGameSession;
    const auto galaxy = sim::galactic::synthetic_galaxy({.human_sides = 1});
    campaign::ConflictRecord entry;
    entry.id = take(campaign::GameSession::create(galaxy)).galaxy().next_entity_id();
    entry.layer = campaign::BattleLayer::land;
    entry.planet = galaxy.planets.front().id;
    entry.invader = 1; entry.defender = 2;
    entry.seats.push_back({{1}, 1});
    // The first squad takes the sole Domination objective. The enemy contests the other point.
    input.units.resize(4);
    input.units.back().type_id = 21;
    input.units.back().owner = 1;
    auto next = entry.id + 1;
    for (auto& unit : input.units) unit.entity_id = next++;
    input.first_free_entity_id = next;
    entry.tactical = std::move(input);
    const auto seconds = domination_marks.back();
    rules.land.domination_services = seconds * logical_frames_per_second;

    auto services = std::make_shared<platform::CampaignServiceConfiguration>();
    services->configure = [](campaign::GameSession& game) {
        campaign::GameSession::ConflictLayerServices land;
        land.script_requirement = campaign::ScriptRequirement::none;
        return game.install_conflict_layer(campaign::BattleLayer::land, std::move(land));
    };
    Live::Options options;
    options.pacing = Live::Pacing::driven;
    options.services = services;
    options.entries.push_back({0, entry, rules, campaign::ScriptRequirement::none});
    auto live = take(Live::start(galaxy, std::move(options)));
    live->advance_to(1);
    expect(live->wait_for(1, std::chrono::seconds(5)), "campaign stages the land child");
    auto feed = live->battle_feed(entry.id, {1});
    expect(bool(feed), "the owner receives a land battle feed");
    if (!feed) return;
    feed->set_paused(false);
    live->battle_ready(entry.id);
    live->advance_to(9);
    expect(live->wait_for(9, std::chrono::seconds(5)), "campaign advances through two capture services");
    const auto events = feed->events_after(0, feed->completed_tick());
    std::vector<LandNotice> heard;
    for (const auto& tick : events.ticks)
        heard.insert(heard.end(), tick.land_notices.begin(), tick.land_notices.end());
    expect(heard == std::vector<LandNotice>{{LandNotice::Kind::domination_mark, 1, {}, seconds},
        {LandNotice::Kind::point_contested, 1, 21, 0}},
        "campaign retains the owner's contested point and Domination mark once each in service order");
    live->stop();
}

void domination_contracts() {
    auto field = make_field(std::vector<std::string>(48, std::string(48, '.')));
    auto initial = setup();
    initial.players.push_back({3, 1, 3, player_flag_commandable});
    initial.players.push_back({4, 1, 4, 0}); // Neutral even with a matching team number.
    initial.units.resize(2);
    initial.units[0].position = {whole(100), whole(100), {}};
    initial.units[1].position = {whole(500), whole(100), {}};
    initial.units[1].owner = 2;
    auto rules = content(field.terrain, 1);
    rules.land.point_objects = {20, 21};
    rules.economy.pads.neutral = 4;
    rules.economy.pads.capture = {{20, whole(50), {}, {1, 2, 3}, true}, {21, whole(50), {}, {1, 2, 3}, true}};
    rules.economy.pads.influence = {{20, false}, {21, false}};
    rules.victory.condition = VictoryCondition::control_point_domination;
    rules.victory.starbase_types = {20};
    rules.victory.contenders = rules.victory.controlled_players = rules.victory.installed_players = {1, 2, 3};
    rules.victory.countdown_frames = 9;
    UnitState point;
    point.type_id = 20; point.entity_id = 5; point.owner = 4; point.position = initial.units[0].position;
    initial.units.push_back(point);
    point.entity_id = 6; point.owner = 3; point.position = initial.units[1].position;
    initial.units.push_back(point);
    point.type_id = 21; point.entity_id = 7; point.owner = 4;
    initial.units.push_back(point); // Capturable, irrelevant.
    campaign_land_notices(initial, rules);
    using session_detail::LandDominationHold;
    using session_detail::domination_control;
    using session_detail::domination_transfer;
    using session_detail::service_domination;
    rules.land.domination_services = 4;
    sim::InlineExecutor serial;
    test_support::ReverseOrderExecutor reverse(4);

    // Exercise handoffs ordinary capture would split into two notifications or suppress between allies.
    const std::array<SnapshotPlayer, 4> players{{{1, 1}, {2, 2}, {3, 1}, {4, 1, true}}};
    std::array<StarbaseEntry, 2> points{{{5, 1}, {6, 2}}};
    std::optional<LandDominationHold> clock;
    const auto transfer = [&](PlayerId player, std::int64_t services) {
        domination_transfer(clock, rules.victory, players, points, {6, player}, services);
        points.back().owner = player;
    };
    for (const auto duration : {4, 60}) {
        const int before_loss = duration == 4 ? 1 : 20;
        const int gap = duration == 4 ? 1 : 8;
        transfer(3, duration);
        expect(clock == LandDominationHold{3, duration}, "LC-71 a stale switching owner cannot veto the recipient");
        for (int i = 0; i < before_loss; ++i) expect(!service_domination(clock, true), "no early expiry");
        transfer(2, duration);
        expect(!clock, "LC-71 split control clears the whole hold");
        for (int i = 0; i < gap; ++i) expect(!service_domination(clock, true), "no credit during a split");
        transfer(3, duration);
        for (int i = 1; i < duration; ++i) {
            expect(!service_domination(clock, true) && clock == LandDominationHold{3, duration - i},
                "LC-71 recapture earns no prior credit, including at the discarded deadline");
            if (i == duration / 2) {
                auto fork = clock;
                domination_transfer(fork, rules.victory, players, points, {6, 1}, duration);
                expect(fork == LandDominationHold{1, duration}, "LC-71 a delivered allied handoff restarts for the new player");
                domination_transfer(fork, rules.victory, players, points, {6, 4}, duration);
                expect(!fork, "LC-71 a nonplayable recipient clears the hold");
                fork = clock;
                domination_transfer(fork, rules.victory, players, std::span(points).last(1), {6, 2}, duration);
                expect(fork == LandDominationHold{2, duration}, "LC-71 a sole point can change sides directly");
            }
        }
        expect(service_domination(clock, true) == PlayerId{3} && !clock && domination_control(rules.victory, players, points, 3),
            "LC-71 only the stored recipient reaches the final test");
        points.back().owner = 2;
    }
    transfer(3, 0);
    expect(clock == LandDominationHold{3, 0} && !service_domination(clock, false)
        && clock == LandDominationHold{3, -1}, "LC-71 zero arms, and a closed expiry gate retains the hold");
    expect(service_domination(clock, true) == PlayerId{3} && !clock && !domination_control(rules.victory, players, {}, 3),
        "LC-71 an empty expiry roster cannot win and the elapsed hold clears");
    points.back().owner = 4;
    expect(!domination_control(rules.victory, players, points, 3), "LC-71 expiry includes the switching point");

    const auto undecided = [&](const TacticalSetup& input, const TacticalContent& tables) {
        auto game = take(TacticalSession::create(input, tables));
        for (int frame = 0; frame < 8; ++frame) {
            const auto step = take(game.step(serial));
            expect(!game.outcome() && !count_events(step, EventKind::victory) && !saved_hold(game),
                "LC-71 no spurious victory or residual hold");
            if (frame == 3) expect(count_events(step, EventKind::pad_captured) == 3 && game.unit_state(7)->owner == 2,
                "LC-71 ordered capture service remains active");
            if (frame == 7) expect(game.unit_state(5)->owner == 2 || game.unit_state(6)->owner == 2,
                "LC-71 the enemy completes its capture after neutralization");
        }
    };
    undecided(initial, rules); // Allied control, then a loss within the same capture service.
    auto reversed = initial;
    std::swap(reversed.units[2].owner, reversed.units[3].owner);
    std::swap(reversed.units[2].position, reversed.units[3].position);
    undecided(reversed, rules);
    auto other = rules;
    other.victory.starbase_types.clear();
    undecided(initial, other);
    other = rules;
    other.victory.condition = VictoryCondition::none;
    undecided(initial, other);
    auto held = initial;
    held.units[2].owner = 1;
    held.units[1].owner = 3;
    auto passive = take(TacticalSession::create(held, rules));
    for (int i = 0; i < 8; ++i) take(passive.step(serial));
    expect(!passive.outcome() && !saved_hold(passive), "LC-71 passive allied ownership never synthesizes a transfer");

    // A takes P on frame 3. Allied B takes Q on frame 7. A is installed first. An unrelated pad
    // changes on frame 11, while the longer hold is still running.
    auto split = initial;
    split.units[1].owner = 3;
    split.units[3].owner = 4;
    split.units[3].type_id = 21;
    split.units[4].type_id = 22;
    auto delayed = rules;
    delayed.land.point_objects.push_back(22);
    delayed.victory.starbase_types = {20, 21};
    delayed.economy.pads.capture.back().transition_seconds = Fixed::from_ratio(1, 4).value();
    delayed.economy.pads.capture.push_back({22, whole(50), Fixed::from_ratio(3, 8).value(), {1, 2, 3}, true});
    delayed.economy.pads.influence.push_back({22, false});
    for (const auto duration : {0, 4, 60}) {
        delayed.land.domination_services = duration;
        delayed.victory.installed_players = duration == 4 ? std::vector<PlayerId>{3} : rules.victory.installed_players;
        delayed.victory.countdown_frames = duration == 60 ? victory_countdown_frames : 9U;
        const auto decision = 7U + static_cast<std::uint64_t>(std::max(1, duration) - 1);
        const BattleOutcome expected{VictoryCondition::control_point_domination, 3, 1, decision, 5,
            decision + delayed.victory.countdown_frames};
        auto game = take(TacticalSession::create(split, delayed));
        auto peer = take(TacticalSession::create(split, delayed));
        for (std::uint64_t frame = 0; frame <= expected.end_tick; ++frame) {
            const auto step = take(game.step(serial));
            const auto other_step = take(peer.step(reverse));
            const auto events = step.snapshot->events();
            expect(step.state_sha256 == other_step.state_sha256 && game.outcome() == peer.outcome()
                && std::ranges::equal(events, other_step.snapshot->events()), "LC-71 restored reverse traversal agrees every tick");
            expect(count_events(step, EventKind::victory) == (frame == decision ? 1U : 0U),
                "LC-71 exactly one event on expiry");
            if (frame < decision) expect(!game.outcome(), "LC-71 no outcome during the hold");
            else expect(game.outcome() == expected, "LC-71 recipient wins once with the full separate delay");
            if (frame == decision) expect(!events.empty() && events.back() == Event{decision, EventKind::victory, 3, 0, 5},
                "LC-71 expiry announces the recipient after the capture");
            if (frame == 3) expect(game.unit_state(5)->owner == 1 && game.unit_state(6)->owner == 4,
                "LC-71 partial control does not arm");
            if (frame == 11) expect(game.unit_state(7)->owner == 3, "LC-71 an unrelated capture leaves the clock alone");
            if (frame < 7 || frame == decision) expect(!saved_hold(game), "LC-71 passive or expired clock is absent");
            else if (frame < decision) {
                const LandDominationHold active{3, static_cast<std::int64_t>(decision - frame)};
                expect(saved_hold(game) == active && saved_hold(peer) == active, "LC-71 one service per tick");
            }
            if (frame == 3 || frame == 8 || frame == 22 || frame + 1 == decision || frame == decision) {
                const auto bytes = checkpoint_bytes(game);
                auto loaded = take(checkpoint::load_tactical_checkpoint(bytes, checkpoint::tactical_identities(split.content_identity),
                    factory(delayed), reverse));
                expect(loaded.work.resimulated_ticks == 0 && checkpoint_bytes(loaded.session) == bytes
                    && loaded.session.state_sha256() == game.state_sha256(), "LC-71 direct load preserves the exact clock and hash");
                if (duration == 4 && frame == 8) {
                    // Version 25 places the hold after id, version, terrain digest and Clear bit.
                    auto section = take(peer.save_land_checkpoint_state());
                    constexpr std::size_t recipient = 2 + 2 + 32 + 4 + 1;
                    section.at(recipient) = 4;
                    expect(!peer.load_land_checkpoint_state(section) && peer.state_sha256() == game.state_sha256(),
                        "LC-71 a nonplayable holder is refused without mutation");
                    section.at(recipient) = 3;
                    section.at(recipient + sizeof(PlayerId)) = 1;
                    must(peer.load_land_checkpoint_state(section));
                    expect(peer.state_sha256() != game.state_sha256(), "LC-71 the remaining service count changes the hash");
                }
                peer = std::move(loaded.session);
            }
        }
    }
    delayed.land.domination_services = 4;
    delayed.victory.installed_players = {1};
    auto uninstalled = take(TacticalSession::create(split, delayed));
    for (int frame = 0; frame <= 10; ++frame) {
        take(uninstalled.step(serial));
        if (frame == 7) expect(saved_hold(uninstalled) == LandDominationHold{3, 3},
            "LC-71 any installed player enables arming for a playable recipient");
    }
    expect(!uninstalled.outcome() && !saved_hold(uninstalled), "LC-71 failed expiry never falls back to another ally");

    // Let a non-sticky point lapse by walking away, then retake it. Count the restart
    // from the actual capture notification so movement timing is independent of the test.
    split.units.pop_back();
    split.units[2].owner = 1;
    delayed.victory.installed_players = {1, 3};
    delayed.victory.countdown_frames = victory_countdown_frames;
    delayed.land.domination_services = 60;
    auto& objective = delayed.economy.pads.capture[1];
    objective.transition_seconds = {};
    objective.ownership_sticks = false;
    objective.radius = whole(30);
    auto interrupted = take(TacticalSession::create(split, delayed));
    const auto move = [&](TacticalSession& session, std::uint64_t sequence, std::int64_t x) {
        must(session.submit({{session.completed_tick(), 3, sequence}, {2}, MovePayload{{whole(x), whole(100), {}}}}));
    };
    for (int i = 0; i < 4; ++i) take(interrupted.step(serial));
    expect(saved_hold(interrupted) == LandDominationHold{3, 59}, "LC-71 a real capture begins a full hold");
    move(interrupted, 1, 700);
    for (int i = 0; i < 59 && interrupted.unit_state(6)->owner == 3; ++i) take(interrupted.step(serial));
    expect(interrupted.unit_state(6)->owner == 4 && !interrupted.outcome() && !saved_hold(interrupted),
        "LC-71 a neutral handoff cancels before the original expiry");
    move(interrupted, 2, 500);
    for (int i = 0; i < 300 && interrupted.unit_state(6)->owner != 3; ++i) take(interrupted.step(serial));
    const auto recapture = interrupted.completed_tick() - 1;
    expect(saved_hold(interrupted) == LandDominationHold{3, 59}, "LC-71 recapture restarts from full");
    for (int i = 1; i < 16; ++i) take(interrupted.step(serial));
    expect(saved_hold(interrupted) == LandDominationHold{3, 44}, "LC-71 the second hold is saved after 16 services");
    auto resumed = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(interrupted),
        checkpoint::tactical_identities(split.content_identity), factory(delayed), reverse));
    const BattleOutcome retained{VictoryCondition::control_point_domination, 3, 1, recapture + 59, 5,
        recapture + 59 + victory_countdown_frames};
    for (int service = 17; service <= 60; ++service) {
        const auto step = take(interrupted.step(serial));
        const auto copy = take(resumed.session.step(reverse));
        expect(step.state_sha256 == copy.state_sha256 && std::ranges::equal(step.snapshot->events(), copy.snapshot->events())
            && interrupted.outcome() == resumed.session.outcome() && count_events(step, EventKind::victory) == (service == 60 ? 1U : 0U),
            "LC-71 interrupted continuation agrees across restore");
        if (service < 60) expect(!interrupted.outcome(), "LC-71 no result at the old deadline");
    }
    expect(interrupted.outcome() == retained, "LC-71 only the new deadline registers");
    move(interrupted, 3, 700);
    for (int i = 0; i < 120 && interrupted.unit_state(6)->owner == 3; ++i) take(interrupted.step(serial));
    expect(interrupted.unit_state(6)->owner == 4 && interrupted.outcome() == retained,
        "LC-71 losing the point after expiry cannot displace the registered result");

    // BA-L-04: a 30 s hold is announced at the handoff (before its first service), at 15 s and at 5 s.
    const auto notices = [&](TacticalSession& session, const std::uint64_t frames) {
        std::vector<std::pair<std::uint64_t, LandNotice>> heard;
        for (std::uint64_t i = 0; i < frames; ++i) {
            const auto frame = session.completed_tick();
            const auto step = take(session.step(serial));
            for (const auto& notice : step.land_notices) heard.emplace_back(frame, notice);
            if (step.land_notices.empty()) continue;
            platform::LiveEventLog log({8, 1024 * 1024});
            log.record(*step.snapshot, {}, {}, {}, step.land_notices);
            const auto kept = log.after(0, step.completed_tick);
            expect(kept.ticks.size() == 1 && kept.ticks.front().land_notices == step.land_notices,
                "BA-L-04 the event log keeps a tick's notices");
        }
        return heard;
    };
    const auto mark = [](const std::uint32_t seconds) { return LandNotice{LandNotice::Kind::domination_mark, 3, {}, seconds}; };
    using Heard = std::vector<std::pair<std::uint64_t, LandNotice>>;
    delayed.land.domination_services = 30 * logical_frames_per_second;
    auto spoken = take(TacticalSession::create(split, delayed));
    expect(notices(spoken, 760) == Heard{{3, mark(30)}, {452, mark(15)}, {752, mark(5)}},
        "BA-L-04 the hold is announced at 30, 15 and 5 seconds");

    // The holder leaves. Its point starts to turn neutral once, long before the change completes.
    delayed.land.domination_services = 60;
    objective.transition_seconds = whole(1);
    auto contested = take(TacticalSession::create(split, delayed));
    for (int i = 0; i < 120 && contested.unit_state(6)->owner != 3; ++i)
        expect(take(contested.step(serial)).land_notices.empty(), "BA-L-04 taking a neutral point contests nobody");
    expect(contested.unit_state(6)->owner == 3, "BA-L-04 the point is taken");
    move(contested, 1, 700);
    const auto turning = notices(contested, 300);
    expect(contested.unit_state(6)->owner == 4, "BA-L-04 the abandoned point turned neutral");
    expect(turning.size() == 1 && turning.front().second == LandNotice{LandNotice::Kind::point_contested, 3, 21, 0},
        "BA-L-04 an owned point is contested once per change");
}

void secondary_capture_contract() {
    auto field = make_field(std::vector<std::string>(48, std::string(48, '.')));
    auto initial = setup();
    initial.units.resize(2);
    initial.units[0].position = {whole(60), whole(100), {}};
    initial.units[1].owner = 2;
    initial.units[1].position = {whole(700), whole(700), {}};
    initial.players.push_back({3, 3, 3, 0});
    UnitState sensor; sensor.entity_id = 5; sensor.type_id = 20; sensor.owner = 3;
    sensor.position = {whole(300), whole(300), {}};
    initial.units.push_back(sensor);
    auto rules = content(field.terrain, 1);
    rules.fog = take(skirmish::land_fog_rules(field.terrain->width(), field.terrain->height(),
        field.terrain->spacing(), whole(15), whole(6)));
    SensorProfile reveal; reveal.type_id = 20; reveal.reveal_range = whole(500);
    rules.sensors.push_back(reveal);
    rules.land.static_objects.push_back(20);
    LandOccupation occupation; occupation.object = 5;
    rules.land.occupations.push_back(occupation);
    rules.economy.pads.neutral = 3;
    rules.economy.pads.capture = {{20, whole(50), whole(1), {1, 2}, true, false, false}};
    sim::InlineExecutor executor;
    auto session = take(TacticalSession::create(initial, rules));
    const auto visible = [&]() {
        const auto cells = session.fog_cells()->values(0);
        return std::count_if(cells.begin(), cells.end(), [](const auto value) { return value != 0; });
    };
    take(session.step(executor));
    const auto before = visible();
    expect(session.unit_state(5)->owner == 3, "secondary starts neutral");
    must(session.submit({{1, 1, 1}, {1}, MovePayload{{whole(300), whole(300), {}}}}));
    bool captured = false;
    for (int frame = 0; frame < 400 && !captured; ++frame) {
        const auto step = take(session.step(executor));
        captured = count_events(step, EventKind::pad_captured) != 0;
    }
    expect(captured && session.unit_state(5)->owner == 1,
        "LC-53: a body moving onto a secondary structure captures it");
    take(session.step(executor));
    expect(visible() > before, "LC-86: the captured secondary reveals for its new owner");
}

// TL-29 on land: a script's Enable_Behavior(24, false) leaves a walking squad's circle where it was.
void reveal_switch_contract() {
    auto field = make_field(std::vector<std::string>(48, std::string(48, '.')));
    auto initial = setup();
    initial.units.resize(2);
    initial.units[0].position = {whole(100), whole(100), {}};
    initial.units[1].owner = 2;
    initial.units[1].position = {whole(800), whole(800), {}};
    const auto rules = fogged(field.terrain, 60);
    const auto walk = [&](const bool off, const sim::PartitionExecutor& executor) {
        auto session = take(TacticalSession::create(initial, rules));
        std::vector<sim::EntityId> members;
        for (const auto& member : session.land_movement()->members())
            if (session.land_movement()->squads()[member.squad].object == 1) members.push_back(member.object);
        std::uint64_t sequence = 1;
        if (off) for (const auto member : members)
            must(session.submit({{0, 1, sequence++}, {member}, ScriptEnableBehaviorPayload{script_behavior_reveal, false}}));
        must(session.submit({{1, 1, sequence}, {1}, MovePayload{{whole(600), whole(100), {}}}}));
        for (int tick = 0; tick < 700; ++tick) take(session.step(executor));
        return std::pair{std::move(session), members};
    };
    const sim::InlineExecutor serial;
    auto [moved, members] = walk(false, serial);
    auto [held, same] = walk(true, serial);
    expect(!members.empty() && members == same, "TL-29 land fixture: the squad has members");
    if (members.empty()) return;
    const sim::math::Vec3 start{whole(100), whole(100), {}};
    const auto place = moved.unit_state(members.front())->position;
    expect(place.x > whole(250), "TL-29 land fixture: the squad walks away from its first circle");
    expect(!moved.fog_cells()->revealed(0, start) && moved.fog_cells()->revealed(0, place), "TL-29 land fixture: the circle walks along");
    expect(held.unit_state(members.front())->position == place, "TL-29: the switch does not change the walk");
    expect(held.fog_cells()->revealed(0, start) && !held.fog_cells()->revealed(0, place),
        "TL-29: a switched-off land reveal keeps its circle and marks no other");
    auto restored = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(held),
        checkpoint::tactical_identities(held.record().setup.content_identity), factory(rules), serial));
    auto& loaded = restored.session;
    expect(loaded.canonical_state_bytes() == held.canonical_state_bytes(), "TL-29: a land save keeps the counter");
    for (const auto member : members)
        must(loaded.submit({{loaded.completed_tick(), 1, 100 + member}, {member}, ScriptEnableBehaviorPayload{script_behavior_reveal, true}}));
    for (int tick = 0; tick < 2; ++tick) take(loaded.step(serial));
    expect(loaded.fog_cells()->revealed(0, loaded.unit_state(members.front())->position), "TL-29: the switch on marks where the squad stands");
    for (const std::size_t workers : {2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        expect(walk(true, threads).first.canonical_state_bytes() == held.canonical_state_bytes(), "TL-29: land state equal on 1/2/4/8 workers");
    }
}

void fog_contracts() {
    auto field = make_field(std::vector<std::string>(48, std::string(48, '.')));
    // 48 x 48 samples of 20: 960 units over 15 divides exactly into 64 square cells of 15.
    const auto rules = fogged(field.terrain, 130);
    {
        auto initial = setup();
        initial.debug_permitted = true;
        auto world = take(TacticalSession::create(initial, rules));
        LandConsole console;
        const sim::InlineExecutor executor;
        for (const auto* line : {"RevealAll p2", "fow p2 off"}) {
            console.issue(line);
            for (const auto& order : console.scheduler.take(world.completed_tick())) must(world.submit(order));
            take(world.step(executor));
            expect(world.fog_cells()->fully_revealed(2) == (world.completed_tick() == 1)
                && !world.fog_cells()->fully_revealed(1), "land reveal and restore affect only the named player");
        }
    }
    expect(rules.fog && rules.fog->cells_wide == 64 && rules.fog->cells_tall == 64 && rules.fog->cell_size == whole(15)
            && rules.fog->map_left == Fixed{} && rules.fog->map_top == whole(960),
        "the land fog grid spans the terrain from its low corner, row 0 at the top");
    const auto near_enemy = seen_enemy_members(field.terrain, 90, 130);
    const auto far_enemy = seen_enemy_members(field.terrain, 600, 130);
    expect(near_enemy.total >= 1 && near_enemy.seen == near_enemy.total,
        "enemy members inside a member's authored reveal circle are visible to its player");
    expect(far_enemy.total == near_enemy.total && far_enemy.seen == 0,
        "enemy members outside every reveal circle are fogged");
    expect(near_enemy.revealed_cells > 100 && near_enemy.revealed_cells < 64 * 64 / 2 && far_enemy.revealed_cells > 100,
        "the first tick marks a bounded circle per revealer in the player's grid");
    // A range of 0 still reveals the floor of 10 units, which is one cell; it never reveals the enemy 90 away.
    const auto floored = seen_enemy_members(field.terrain, 90, 0);
    expect(floored.seen == 0 && floored.revealed_cells > 0 && floored.revealed_cells < near_enemy.revealed_cells,
        "a reveal range below the floor still reveals a floor-sized circle");
    // No fog grid: the same session without rules keeps the previous unfogged land session.
    auto plain = content(field.terrain);
    auto without = take(TacticalSession::create(setup(), plain));
    expect(without.fog_cells() == nullptr, "a land content without fog rules has no fog cells");

    const auto fog_tables = fogged(field.terrain, 130);
    const auto initial = setup();
    const auto baseline = run(initial, fog_tables, sim::InlineExecutor{}, false);
    const auto plain_run = run(initial, content(field.terrain), sim::InlineExecutor{}, false);
    expect(baseline.state != plain_run.state, "land fog changes the canonical state hash");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        const auto result = run(initial, fog_tables, threads, true);
        expect(result.state == baseline.state && result.checkpoint == baseline.checkpoint,
            "land fog state and checkpoints equal on 1/2/4/8 workers with restore boundaries");
        test_support::ReverseOrderExecutor reverse(workers);
        const auto reversed = run(initial, fog_tables, reverse, true);
        expect(reversed.state == baseline.state && reversed.checkpoint == baseline.checkpoint,
            "reverse partition execution preserves land fog state and checkpoints");
    }
    // The revealers move with their squads: the last grid is not the first one.
    auto moving = take(TacticalSession::create(initial, fog_tables));
    commands(moving);
    const auto first_cells = std::vector<std::uint8_t>(moving.fog_cells()->values(0).begin(), moving.fog_cells()->values(0).end());
    sim::InlineExecutor serial;
    for (int tick = 0; tick < 200; ++tick) take(moving.step(serial));
    const auto later = moving.fog_cells()->values(0);
    expect(std::vector<std::uint8_t>(later.begin(), later.end()) != first_cells, "a moving revealer changes its player's grid");
}

}

// R-SEL-03..05: the light a land battle starts in.
void light_contracts() {
    const auto row = [](std::int32_t weather, bool cinematic = false) { return LandLight{weather, cinematic}; };
    const auto count = [](const std::vector<LandLight>& lights, std::optional<std::int32_t> weather = {}) {
        std::vector<int> seen(std::max<std::size_t>(lights.size(), 1));
        for (std::uint64_t seed = 0; seed < 4000; ++seed) ++seen.at(land_start_light(seed, lights, weather));
        return seen;
    };
    const auto even = [](int seen, int wanted) { return seen > wanted * 8 / 10 && seen < wanted * 12 / 10; };
    expect(count({}) == std::vector{4000} && count({row(0)}) == std::vector{4000}
        && count({row(0, true)}) == std::vector{4000}, "R-SEL-03 no light and one light are index 0, whatever the name");
    const auto two = count({row(0), row(0)});
    expect(even(two[0], 2000) && even(two[1], 2000), "R-SEL-03 two lights are drawn alike");
    const std::vector<LandLight> naboo{row(0), row(0), row(1), row(1)};
    const auto four = count(naboo);
    expect(std::all_of(four.begin(), four.end(), [&](int n) { return even(n, 1000); }), "R-SEL-03 four lights are drawn alike");
    const auto forty = count(std::vector<LandLight>(40, row(1)));
    expect(std::all_of(forty.begin(), forty.end(), [](int n) { return n > 50 && n < 160; }), "R-SEL-03 all forty lights of a mod map come up");
    const auto middle = count({row(0), row(0, true), row(0), row(0)});
    expect(middle[1] == 0 && even(middle[2], 2000) && even(middle[0], 1000), "R-SEL-03 Cinematic gives its draw to the next light");
    const auto last = count({row(0), row(0), row(0, true)});
    expect(last[2] == 0 && even(last[0], 2667) && even(last[1], 1333), "R-SEL-03 the first light follows a Cinematic at the end");
    const auto rain = count(naboo, 1);
    expect(rain[0] == 0 && rain[1] == 0 && even(rain[2], 2000) && even(rain[3], 2000), "R-SEL-05 a category draws among its own lights");
    expect(count({row(0), row(3), row(0)}, 3)[1] == 4000, "R-SEL-05 a single match is taken");
    expect(count(naboo, 2) == four && count(naboo, 5) == four && count(naboo, -1) == four,
        "R-SEL-05 no match and an unknown category are the ordinary draw");

    auto field = make_field(std::vector<std::string>(40, std::string(64, '.')));
    auto rules = content(field.terrain);
    rules.land.lights = naboo;
    std::set<std::uint32_t> starts;
    for (std::uint64_t seed = 1; seed <= 40; ++seed) {
        auto input = setup(); input.seed = seed;
        const auto session = take(TacticalSession::create(input, rules));
        expect(session.land_light() == land_start_light(seed, naboo), "the session and the view draw the same light");
        starts.insert(session.land_light());
    }
    expect(starts.size() == 4, "battles of one map start in all its lights");

    auto input = setup();
    while (land_start_light(input.seed, naboo) == 0) ++input.seed; // a drawn light that a lost field would not give
    const auto drawn = land_start_light(input.seed, naboo);
    std::optional<Bytes> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        auto session = take(TacticalSession::create(input, rules));
        auto peer = take(TacticalSession::create(input, rules)); // the other computer of a network game: same setup, own session
        commands(session); commands(peer);
        for (int tick = 0; tick < 30; ++tick) { take(session.step(threads)); take(peer.step(sim::InlineExecutor{})); }
        const auto saved = checkpoint_bytes(session);
        expect(checkpoint_bytes(peer) == saved && peer.land_light() == drawn && session.land_light() == drawn,
            "two peers hold the same light and the same state");
        const auto loaded = take(checkpoint::load_tactical_checkpoint(saved,
            checkpoint::tactical_identities(input.content_identity), factory(rules), threads));
        expect(loaded.session.land_light() == drawn && checkpoint_bytes(loaded.session) == saved, "a loaded battle keeps its light");
        auto playback = take(TacticalSession::from_replay(take(parse_replay(take(write_replay(session.record())))), rules));
        expect(playback.land_light() == drawn, "a replay starts in the recorded battle's light");
        if (!reference) reference = saved;
        expect(*reference == saved, "the light and the state agree on 1/2/4/8 workers");
    }

    // The saved index follows the section head (id, version, terrain, clear bit) and the empty Domination hold.
    auto session = take(TacticalSession::create(input, rules));
    auto bytes = take(session.save_land_checkpoint_state());
    checkpoint_detail::Writer head;
    head(std::uint16_t{}, std::uint16_t{}, std::array<std::uint8_t, 32>{}, std::uint32_t{},
        std::optional<session_detail::LandDominationHold>{});
    expect(bytes.at(head.bytes.size()) == drawn, "the land section holds the light after the Domination hold");
    bytes.at(head.bytes.size()) = 4;
    auto fresh = take(TacticalSession::create(input, rules));
    const auto refused = fresh.load_land_checkpoint_state(bytes);
    expect(!refused && refused.error().message.find("light") != std::string::npos, "a saved light the map does not have is refused");
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--installed") return installed();
        light_contracts();
        width_repair_checkpoint();
        land_quit_contracts();
        end_battle_contracts();
        land_reservation_contracts();
        domination_contracts();
        creation_ring_contract(); contracts(); live_contracts(); rebuilt_motion_contracts(); fog_contracts(); reveal_switch_contract(); secondary_capture_contract(); corner_formation_contracts(); pad_occupancy_contracts(); pad_approach_contracts(); reorder_contracts(); maze_reorder_contracts(); victory_contracts(); economy_contracts(); stress(false); stress(); return checks.finish();
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
