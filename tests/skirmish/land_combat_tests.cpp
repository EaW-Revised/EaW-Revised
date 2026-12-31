#include "land_test_support.hpp"
#include "eawr/assets/assets.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/audio/land_sfx.hpp"
#include "eawr/presentation/live/land_deployment.hpp"
#include "../../src/skirmish/land_reflect_research.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/checkpoint/tactical.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/core/tick_profile.hpp"
#include "eawr/sim/math/trig.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/presentation/space/snapshot_index.hpp"
#include "../../apps/viewer/src/land_fog_grid.hpp"
#include "eawr/skirmish/land_content.hpp"
#include "eawr/skirmish/land_fog.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "eawr/skirmish/land_surface_binding.hpp"
#include "eawr/skirmish/land_terrain.hpp"
#include "eawr/sim/tactical/damage.hpp"
#include "eawr/sim/tactical/space.hpp"
#include "eawr/scene/scene.hpp"
#include "../support/env.hpp"
#include "../support/reverse_partition_executor.hpp"
#include "../../src/sim/tactical/checkpoint_access_internal.hpp"
#include "../../src/sim/tactical/session_land_combat_internal.hpp"
#include "../../src/sim/tactical/combat_algorithms.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <filesystem>
#include <iostream>
#include <limits>
#include <set>
#include <span>
#include <stdexcept>
#include <map>
#include <optional>
#include <thread>
#include <utility>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <ctime>
#endif
#include <string>

namespace eawr::land_test {
void two_seat_orders(const skirmish::LandStart& host, const skirmish::LandStart& guest,
    std::span<const sim::tactical::UnitState> companies, bool contact, bool vehicles = false);
}

namespace {
using namespace eawr;
using namespace sim::tactical;
using sim::EntityId;
using sim::invalid_entity_id;
using namespace land_test;
using Bytes = std::vector<std::uint8_t>;
testing::Checker checks;
void expect(bool ok, const char* message) { checks.check(ok, message, std::cerr); }
template<class T> T take(core::Result<T> value) {
    if (!value) throw std::runtime_error(value.error().message);
    return std::move(value).value();
}
void must(core::Result<void> value) { if (!value) throw std::runtime_error(value.error().message); }

void surface_turns() {
    using State = LandSurfaceState;
    using Stat = LandSurfaceStat;
    const auto scalar = [](Fixed value) { return LandSurfaceScalar{State::authored, value}; };
    LandSurfaceSettings good, high, high2, slow, wet, lava, lava2, incomplete;
    good.defense_mod = scalar(whole(-1));
    good.damage_mod = scalar(whole(2));
    high.fow_reveal_range_mod = scalar(whole(1));
    high.fire_range_mod = scalar(whole(2));
    high2.fow_reveal_range_mod = scalar(whole(3));
    high2.fire_range_mod = {State::ambiguous, std::nullopt};
    slow.speed_mod = scalar(whole(-1));
    wet.speed_mod = scalar(whole(-2));
    lava.terrain_damage = scalar(whole(2));
    lava.terrain_damage_delay_seconds = scalar(whole(1));
    lava2.terrain_damage = scalar(whole(3));
    lava2.terrain_damage_delay_seconds = scalar(take(Fixed::from_ratio(3, 16))); // 5.625 frames
    incomplete.terrain_damage = scalar(whole(9));
    constexpr auto valid = State::authored;
    units::UnitTables tables;
    tables.land_surface_selectors["body"] = {true, valid, {"Blank", "A", "a", "B", "unknown", "bad"}};
    tables.land_surface_profiles = {
        {"Blank", valid, 7, valid, {}},
        {"A", valid, 42, valid, {{12, valid, good}, {13, valid, high}, {14, valid, slow},
            {4, valid, wet}, {8, valid, lava}, {15, valid, incomplete}}},
        {"B", valid, 9, valid, {{13, valid, high2}, {8, valid, lava2}}},
        {"bad", State::ambiguous, std::nullopt, valid, {{13, valid, high}}}};
    expect(skirmish::bind_land_surface(tables, 11, "Body").occurrences().empty(), "space has no land surface service");
    tables.domain = BattleDomain::land;
    const auto binding = skirmish::bind_land_surface(tables, 11, "Body");
    tables.land_surface_profiles[2].materials.back().settings.terrain_damage_delay_seconds = scalar({});
    const auto immediate = skirmish::bind_land_surface(tables, 11, "Body");
    tables.land_surface_profiles[2].materials.back().settings.terrain_damage_delay_seconds = scalar(Fixed::from_raw(-1));
    const auto negative = skirmish::bind_land_surface(tables, 11, "Body");
    tables.land_surface_selectors["body"].surface_fx = false;
    expect(skirmish::bind_land_surface(tables, 11, "Body").occurrences().empty(), "names need SURFACE_FX");
    tables.land_surface_profiles.clear();

    LandTerrainInput input;
    input.width = 8; input.height = 2; input.spacing = whole(1);
    input.heights.resize(16); input.passability.resize(16);
    input.surfaces = {12, 13, 14, 4, 6, 8, 15, 0, 12, 13, 14, 4, 6, 8, 15, 0};
    const auto terrain = take(LandTerrain::build(std::move(input)));
    LandSurfaceActor actor{17, 11, {}, {}, {}};
    const auto step = [&](int column, std::uint64_t frame, bool converted = false, bool combat = true) {
        return take(service_land_surface(binding, actor, terrain, {frame, whole(column), {}, converted, combat}));
    };
    expect(step(5, 0).empty() && actor.previous == std::vector<std::optional<std::int32_t>>(6)
        && !actor.hazard, "first due surface service creates slots without sampling lava");
    step(1, 1);
    const std::vector<LandSurfaceModifier> ranges{{42, Stat::reveal_range, whole(1)}, {42, Stat::fire_range, whole(2)},
        {42, Stat::reveal_range, whole(1)}, {42, Stat::fire_range, whole(2)}, {9, Stat::reveal_range, whole(3)}};
    expect(actor.modifiers == ranges, "ordered repeats share a source and ambiguous values add nothing");
    step(1, 2, true);
    expect(actor.modifiers == ranges, "conversion is checked only on entry");
    step(0, 3, true);
    expect(actor.modifiers.empty(), "exit removes every repeat and converted entry skips good ground");
    step(5, 5);
    expect(actor.hazard == LandSurfaceHazard{whole(3), take(Fixed::from_ratio(3, 16)), 10},
        "last positive hazard wins with truncated delay");
    expect(step(5, 10, false, false).empty(), "no combat data leaves the due hazard unspent");
    const auto saved = actor;
    const auto hits = step(5, 15);
    expect(hits == std::vector<LandSurfaceHitRequest>{{17, 15, 0, whole(3)}, {17, 15, 1, whole(3)}}
        && actor.hazard && actor.hazard->deadline == 20, "even a blank profile spends one old deadline");
    if (!hits.empty()) {
        const auto hit = hits.front().ordinary_hit(0);
        DurabilityProfile profile;
        profile.max_hull = whole(12);
        auto health = full_durability(profile);
        static_cast<void>(take(apply_hit(profile, DamageRules{}, health, hit, hits.front().frame)));
        expect(hit.kind == HitKind::ordinary && !hit.projectile && hit.source == invalid_entity_id
            && health.hull == whole(9), "an ordinary terrain request has no attacker");
    }
    actor = saved;
    expect(step(6, 15).empty() && actor.hazard == saved.hazard, "due hazard swap skips hit and replacement");
    step(3, 16);
    expect(actor.modifiers.empty() && actor.hazard == saved.hazard, "hazard exit removes new water speed");
    step(4, 17);
    expect(actor.modifiers.empty() && actor.hazard == saved.hazard, "mud adds nothing and retains the clock");
    expect(step(6, 18).empty() && actor.hazard == saved.hazard && step(6, 19).size() == 2,
        "missing delay cannot rearm and the retained clock resumes only on stay");
    expect(step(5, 20).empty() && actor.hazard && actor.hazard->deadline == 20,
        "damage ground to lava skips even a positive replacement");
    expect(step(7, 21).empty() && !actor.hazard, "ordinary exit clears the hazard even when due");
    step(2, 22);
    expect(actor.modifiers.size() == 2, "slow speed admits both repeated sources");
    step(3, 23); step(3, 24);
    expect(actor.modifiers.empty(), "slow to water removes speed without replacing it on entry or stay");
    step(0, 25);
    expect(actor.modifiers.size() == 4, "good ground admits both signed stats for each occurrence");
    step(1, 26, true);
    expect(actor.modifiers.empty(), "converted high entry skips both ranges");
    const auto before = actor;
    const auto invalid = service_land_surface(negative, actor, terrain, {27, whole(5), {}, false, true});
    expect(!invalid && invalid.error().code == sim::tactical::diagnostic_codes::invalid_setup && actor == before,
        "a negative Q24 delay cannot truncate to an immediate hit or publish an earlier arm");
    const auto last = std::numeric_limits<std::uint64_t>::max();
    const auto overflow = service_land_surface(binding, actor, terrain, {last, whole(5), {}, false, true});
    expect(!overflow && overflow.error().code == sim::math::diagnostic_codes::overflow && actor == before,
        "deadline overflow publishes no partial transition");
    actor = saved;
    actor.hazard.value().deadline = last - 5;
    const auto late = service_land_surface(binding, actor, terrain, {last, whole(5), {}, false, true});
    expect(!late && late.error().code == sim::math::diagnostic_codes::overflow && actor.hazard->deadline == last - 5,
        "overflow on the second due occurrence rolls back the first");
    actor = {17, 11, {}, {}, {}};
    const auto zero = [&](std::uint64_t frame) {
        return take(service_land_surface(immediate, actor, terrain, {frame, whole(5), {}, false, true}));
    };
    expect(zero(0).empty() && zero(1).empty() && zero(2).size() == 4 && zero(3).size() == 4
        && actor.hazard && actor.hazard->deadline == 1, "zero delay fires once per resolved occurrence on each stay");
}

struct Scenario { TacticalSetup setup; TacticalContent content; };
Scenario scenario(bool tank = false, std::size_t count = 4) {
    Scenario result;
    auto field = make_field(std::vector<std::string>(40, std::string(64, '.')));
    auto& content = result.content;
    content.domain = BattleDomain::land; content.land_terrain = field.terrain;
    content.land.clear_bit = clear; content.land.contacts = {4096, 1, Fixed::from_ratio(1, 3).value(), whole(1)};
    DamageRules rules;
    rules.shield_recharge_frames = 30; rules.damage_types = 2; rules.armor_types = 2;
    rules.armor_mods = {whole(1), Fixed::from_ratio(1, 2).value(), whole(2), whole(1)};
    content.durability.damage = rules;
    for (const TypeId body : {12U, 22U}) {
        DurabilityProfile health;
        health.type_id = body; health.max_hull = whole(body == 12 ? 12 : 48);
        health.armor_type = body == 12 ? 0 : 1; health.allow_diminishing_firepower = false;
        content.durability.profiles.push_back(health);
        CombatProfile gun;
        gun.type_id = body; gun.category_bits = body == 12 ? 1 : 2;
        gun.max_attack_distance = whole(150); gun.living_projectile_collision = true;
        gun.collision = CollisionBox{{whole(-2), whole(-2), whole(-2)}, {whole(2), whole(2), whole(4)}};
        WeaponProfile weapon;
        weapon.range = whole(150); weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 100;
        weapon.pulse_count = 3; weapon.pulse_delay_frames = 8;
        ShotProfile shot;
        shot.damage = whole(body == 12 ? 4 : 8); shot.damage_type = body == 12 ? 0 : 1;
        shot.speed = whole(4); shot.max_travel = whole(500);
        weapon.shot = shot; gun.weapons.push_back(weapon);
        content.combat.profiles.push_back(gun);
        content.combat.footprints.push_back({body, whole(2), whole(2), whole(2)});
        LandCompanyBinding company;
        company.type = body - 1; company.company.id = body == 12 ? "synthetic-infantry" : "synthetic-tank";
        company.company.team_max_speed = whole(40); company.effective_team_max_speed = whole(40);
        if (body == 12) company.company.team_collision_class = units::LandCollisionGroup::infantry; // WLPA-82: the container's class
        const auto number = body == 22 ? 1U : count;
        company.company.max_squad_size = static_cast<std::uint32_t>(number);
        company.formation_spacing = Fixed::from_ratio(1, 5).value();
        for (std::size_t i = 0; i < number; ++i) {
            units::LandCompanyMember member;
            member.type = body == 12 ? "synthetic-infantry-member" : "synthetic-tank-member";
            member.kind = body == 12 ? units::LandObjectKind::infantry : units::LandObjectKind::vehicle;
            member.create_team = true; member.movement_class = "walker"; member.max_speed = whole(40);
            member.locomotor = "synthetic-walking";
            company.company.members.push_back(member);
            company.members.push_back({body, {whole(40), whole(120), whole(150), whole(2), whole(1), false,
                body == 12 ? units::LandCollisionGroup::infantry : units::LandCollisionGroup::none}, 0, {}, {}, {}});
        }
        content.land.companies.push_back(std::move(company));
    }
    auto& setup = result.setup;
    setup.domain = BattleDomain::land; setup.seed = 49; setup.content_identity[0] = 91;
    setup.players = {{1, 1, 1, player_flag_commandable}, {2, 2, 2, player_flag_commandable}};
    UnitState first; first.entity_id = 1; first.type_id = tank ? 21U : 11U; first.owner = 1;
    first.position = {whole(100), whole(100), {}};
    UnitState second = first; second.entity_id = 2; second.type_id = 11; second.owner = 2;
    second.position.x = whole(190);
    setup.units = {first, second};
    return result;
}

Bytes save(const TacticalSession& session) {
    return take(checkpoint::save_tactical_checkpoint(session, session.pending_commands(),
        checkpoint::default_seats(session.record().setup), checkpoint::tactical_identities(session.record().setup.content_identity)));
}
TacticalSession restore(const TacticalSession& session, const TacticalContent& content, const sim::PartitionExecutor& executor) {
    const auto bytes = save(session);
    auto loaded = take(checkpoint::load_tactical_checkpoint(bytes,
        checkpoint::tactical_identities(session.record().setup.content_identity),
        [&content](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, content); }, executor));
    expect(loaded.work.resimulated_ticks == 0 && save(loaded.session) == bytes, "combat checkpoint restores directly and re-encodes identically");
    expect(loaded.session.land_movement()->checkpoint() == session.land_movement()->checkpoint(),
        "surviving members and wrappers retain their grids after roster compaction");
    return std::move(loaded.session);
}

// LR7-09/13/15/16. One possible opening, then a mandatory draw.
void melee_clash() {
    auto input = scenario(true, 1);
    LandDuelRule rule;
    rule.types = {22, 12};
    rule.range = whole(100);
    rule.spacing = whole(18);
    rule.percentage = Fixed::from_raw(Fixed::scale / 4);
    rule.names[0] = {"WIN", "LOSE"};
    rule.names[2] = {"DRAW", "DRAW"};
    rule.multipliers = {whole(1), whole(1)};
    rule.weights = {Fixed::from_raw(Fixed::scale - 1), Fixed{}, Fixed::from_raw(1)};
    for (auto& pair : rule.exchanges) pair.push_back({10, whole(30)});
    input.content.land.duels.push_back(rule);
    const auto run = [&](const sim::PartitionExecutor& executor, bool resume) {
        auto session = take(TacticalSession::create(input.setup, input.content));
        const auto victim = session.land_movement()->members().back().object;
        int first = -1;
        for (int tick = 0; tick < 180; ++tick) {
            if (tick == 1) must(session.submit({{1, 1, 1}, {1}, StopPayload{}}));
            const auto frame = take(session.step(executor));
            if (resume && tick == 2) session = restore(session, input.content, executor);
            expect(frame.snapshot->projectiles().empty(), "a duel suspends ordinary weapons");
            expect(frame.duel_wins.empty(), "a running duel has no winner");
            const auto pose = session.land_duel_pose(victim);
            if (pose && first < 0) first = tick;
            if (first < 0) continue;
            const auto elapsed = tick - first;
            if (elapsed == 0) {
                const auto bodies = session.land_movement()->members();
                expect(bodies[0].position.x == whole(136) && bodies[1].position.x == whole(154),
                    "duelists face one another across the midpoint");
            }
            if (resume && (elapsed == 7 || elapsed == 8)) session = restore(session, input.content, executor);
            const auto hp = session.durability_state(victim);
            expect(hp && hp->hull == whole(elapsed < 8 ? 12 : 9), "one hit at 80 percent");
            if (elapsed == 10) expect(pose && pose->name == "DRAW", "the previous winner is excluded");
            if (elapsed == 19) break;
        }
        expect(first >= 0 && first + 19 < 180, "an eligible pair reaches fighting");
        return save(session);
    };
    sim::InlineExecutor serial;
    test_support::ReverseOrderExecutor reverse(4);
    expect(run(serial, false) == run(reverse, true), "duel resumes across the hit latch");
    // LR1-01/02, LR7-02. An order for a different type reaches the target
    // service before a new pair can take the movement and targeting locks.
    {
        auto field = input;
        auto third = field.setup.units.front();
        third.entity_id = 3;
        third.owner = 2;
        third.position.y = whole(190);
        field.setup.units.push_back(third);
        auto session = take(TacticalSession::create(field.setup, field.content));
        must(session.submit({{0, 1, 1}, {1}, AttackPayload{3}}));
        const auto frame = take(session.step(serial));
        expect(frame.diagnostics.empty() && session.unit_state(1)->order.target == 3,
            "a different target on the admission frame prevents the clash");
    }
    // LR7-33/35. Make the higher body ID the first hero. An opening draw
    // lasts exactly its clip, and a single move during it stays discarded.
    {
        auto field = input;
        auto& opening = field.content.land.duels.front();
        opening.types = {12, 22};
        opening.weights = {Fixed::from_raw(1), Fixed{}, Fixed::from_raw(Fixed::scale - 1)};
        opening.percentage = whole(1);
        auto session = take(TacticalSession::create(field.setup, field.content));
        const auto hero = session.land_movement()->members().back().object;
        const auto foe = session.land_movement()->members().front().object;
        for (int tick = 0; tick <= 45; ++tick) {
            if (tick == 22) must(session.submit({{22, 2, 1}, {2}, MovePayload{{whole(260), whole(100), {}}}}));
            take(session.step(serial));
            if (tick == 28) {
                const auto pose = session.land_duel_pose(hero);
                expect(pose && pose->name == "DRAW" && pose->elapsed == 9, "the draw shows its last frame");
                session = restore(session, field.content, serial);
            }
            if (tick == 29) {
                const auto pose = session.land_duel_pose(hero);
                expect(pose && pose->name == "WIN" && pose->elapsed == 0, "configured first hero leads the exchange");
            }
            if (tick == 36) expect(session.unit_state(foe).has_value(), "the hit waits for four fifths of the win");
            if (tick >= 37) expect(!session.unit_state(foe) && session.unit_state(hero)
                && session.land_movement()->members().front().position.x == whole(154),
                "the isolated move does not resume after release");
        }
    }
    // LDU-04. The first death ends the duel even if the other hero
    // dies later in the same journal. Exercise both destruction orders.
    for (const std::size_t lost : {0U, 1U}) {
        auto session = take(TacticalSession::create(input.setup, input.content));
        take(session.step(serial));
        const auto bodies = session.land_movement()->members();
        const auto first_dead = bodies[lost].object;
        const auto second_dead = bodies[1 - lost].object;
        must(session.submit({{1, 1, 1}, {first_dead}, DamagePayload{whole(1000)}}));
        must(session.submit({{1, 1, 2}, {second_dead}, DamagePayload{whole(1000)}}));
        const auto frame = take(session.step(reverse));
        const std::vector<LandDuelWin> expected{{second_dead, first_dead, rule.types[1 - lost], rule.types[lost]}};
        expect(!session.unit_state(first_dead) && !session.unit_state(second_dead) && frame.duel_wins == expected,
            "the first destruction awards the duel once in journal order");
    }
    input.content.land.duels.front().percentage = whole(1);
    auto lethal = take(TacticalSession::create(input.setup, input.content));
    const auto winner = lethal.land_movement()->members().front().object;
    const auto loser = lethal.land_movement()->members().back().object;
    for (std::uint64_t tick = 0; tick < 180; ++tick) {
        const auto frame = take(lethal.step(serial));
        if (lethal.unit_state(loser)) {
            expect(frame.duel_wins.empty(), "no winner while both live");
            continue;
        }
        // LDU-04: named once, on the kill frame, and kept by the presentation log.
        const std::vector<LandDuelWin> expected{{winner, loser, 22, 12}};
        expect(frame.duel_wins == expected, "the survivor wins the clash");
        eawr::platform::LiveEventLog log({8, 1024 * 1024});
        log.record(*frame.snapshot, {}, {}, {}, {}, frame.duel_wins);
        const auto kept = log.after(0, frame.completed_tick);
        expect(kept.ticks.size() == 1 && kept.ticks.front().duel_wins == expected, "the event log keeps the winner");
        expect(!lethal.land_duel_pose(winner) && frame.snapshot->projectiles().empty(),
            "the survivor is released on the kill frame");
        const auto before = lethal.land_movement()->members().front().position;
        must(lethal.submit({{tick + 1, 1, 1}, {1}, MovePayload{{whole(260), whole(100), {}}}}));
        expect(take(lethal.step(serial)).duel_wins.empty(), "the winner is named once");
        take(lethal.step(serial));
        expect(lethal.land_movement()->members().front().position != before,
            "the surviving member can walk two frames after a kill");
        return;
    }
    expect(false, "lethal exchange removes the loser");
}

// LR7-30..32. Replay the measured approach geometries on a clear field.
// A 1000-point synthetic hull makes both percentages integral before difficulty.
void captured_duel() {
    const auto decimal = [](const char* text) { return take(Fixed::from_decimal(text)); };
    const auto run = [&](int gap, const sim::PartitionExecutor& executor, bool resume) {
        const bool close = gap < 18;
        const bool easy = close;
        auto input = scenario(true, 1);
        auto& units = input.setup.units;
        units[0].position = {whole(120), whole(120), {}};
        // Relative offsets at pairing in the oblique and crowded captures.
        units[1].position = close ? sim::math::Vec3{decimal("118.91"), decimal("113.46"), {}}
            : gap != 31 ? sim::math::Vec3{whole(120 - gap), whole(120), {}}
            : sim::math::Vec3{decimal("101.43"), decimal("94.78"), {}};
        for (auto& company : input.content.land.companies) {
            auto& profile = company.members.front().locomotion;
            profile.maximum_speed = decimal("46.8");
            profile.acceleration = decimal("140.4");
            profile.deceleration = company.type == 21 ? decimal("140.4") : whole(351);
            company.effective_team_max_speed = profile.maximum_speed;
        }
        for (auto& health : input.content.durability.profiles) health.max_hull = whole(1000);
        if (easy) input.content.durability.difficulty.push_back({2, whole(1), whole(1), decimal("0.6")});
        LandDuelRule rule;
        rule.types = {22, 12};
        rule.range = whole(100);
        rule.spacing = decimal("17.65");
        rule.percentage = decimal("0.15");
        rule.multipliers = {decimal("2.5"), whole(1)};
        rule.weights[easy ? 1 : 0] = Fixed::from_raw(Fixed::scale - 1);
        rule.weights[2] = Fixed::from_raw(1);
        rule.names[0] = {"WIN", "LOSE"};
        rule.names[1] = {"LOSE", "WIN"};
        rule.names[2] = {"DRAW", "DRAW"};
        for (auto& pair : rule.exchanges) pair.push_back({100, whole(30)});
        input.content.land.duels.push_back(rule);
        auto session = take(TacticalSession::create(input.setup, input.content));
        const auto bodies = session.land_movement()->members();
        const auto first = bodies[0].object, second = bodies[1].object;
        const auto victim = easy ? first : second;
        const auto initial = bodies[0].position;
        auto stopped = initial;
        int moved = -1, arrived = -1, hit = -1, draw = -1, again = -1;
        bool still = true;
        for (int tick = 0; tick < 330; ++tick) {
            if (tick > 0) must(session.submit({{static_cast<std::uint64_t>(tick), 1, static_cast<std::uint32_t>(tick)},
                {1}, MovePayload{{whole(250), whole(120), {}}}}));
            take(session.step(executor));
            const auto pose = session.land_duel_pose(first);
            const auto other = session.land_duel_pose(second);
            const auto members = session.land_movement()->members();
            if (members.size() != 2) break;
            if (moved < 0 && members[0].position != initial) moved = tick;
            if ((gap == 80 || gap == 100) && tick == 2) {
                const auto travel = take(Fixed::from_ratio(whole(gap).raw() - rule.spacing.raw(), 2 * Fixed::scale));
                const auto first_step = initial.x.raw() - members[0].position.x.raw();
                expect(std::abs(first_step * duel_walk_steps - travel.raw()) <= travel.raw() / 1000,
                    "LR7-33: a clear approach starts at its full stride, without a ramp from rest");
            }
            if (close) {
                if (tick == 16) {
                    stopped = members[0].position;
                    expect(stopped.x > whole(126) && members[0].speed > Fixed{}, "close duel walks before correction");
                }
                if (tick == 17 || tick == 18)
                    expect(members[0].position == stopped && members[0].speed == Fixed{}, "both walk and slide wait for the stop");
                if (tick == 19)
                    expect(members[0].position != stopped && members[0].speed == Fixed{}, "slide begins without a walking pose");
            }
            const auto dx = members[0].position.x.raw() - members[1].position.x.raw();
            const auto aligned = std::abs(dx - rule.spacing.raw()) <= 1 && members[0].position.y == members[1].position.y;
            if (arrived < 0 && aligned) arrived = tick;
            if (arrived >= 0) still &= aligned;
            if (pose && pose->name == "DRAW" && draw < 0) draw = tick;
            if (pose && pose->name != "DRAW" && draw >= 0 && again < 0) again = tick;
            if (pose && (!other || other->elapsed != pose->elapsed || other->variant != pose->variant)) still = false;
            const auto hp = session.durability_state(victim);
            if (hp && hp->hull < whole(1000) && hit < 0) {
                hit = tick;
                expect(std::abs(hp->hull.raw() - whole(easy ? 910 : 625).raw()) < Fixed::scale / 1000,
                    "exchange applies admission health, winner multiplier and difficulty");
            }
            if (resume && (tick == 6 || tick == 18 || tick == 29 || tick == arrived + 82 || tick == hit)) session = restore(session, input.content, executor);
            if (again >= 0) break;
        }
        std::cout << "duel gap=" << gap << " moved=" << moved << " aligned=" << arrived
                  << " hit=" << hit << " draw=" << draw << " repeat=" << again << '\n';
        expect(moved == 2 && (close ? arrived >= 46 && arrived <= 47 : arrived - moved == 14),
            "LR7-30 approach and correction durations");
        expect(hit >= 0 && hit - arrived == 83 && again - draw >= 100 && again - draw <= 101,
            "LR7-31 first damage and recurrence");
        expect(still && draw >= 0, "LR7-32 repeated moves cannot separate the pair");
        return save(session);
    };
    sim::InlineExecutor serial;
    for (int gap : {31, 80, 100, 7}) {
        const auto expected = run(gap, serial, false);
        for (std::size_t count : {1U, 2U, 4U, 8U}) {
            test_support::ReverseOrderExecutor reverse(count);
            expect(run(gap, reverse, true) == expected, "captured duel restores in reversed partition order");
        }
    }
}

struct Fight { std::vector<std::string> hashes; Bytes final; std::size_t fired{}, hits{}, deaths{}; bool midflight{}; };
Fight fight(const Scenario& input, const sim::PartitionExecutor& executor, bool resumes) {
    auto session = take(TacticalSession::create(input.setup, input.content));
    must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    must(session.submit({{0, 2, 1}, {2}, AttackPayload{1}}));
    Fight result;
    for (int tick = 0; tick < 220; ++tick) {
        const auto output = take(session.step(executor));
        expect(output.diagnostics.empty(), "in-range land attacks have no diagnostics");
        result.hashes.push_back(output.state_sha256);
        for (const auto& event : output.snapshot->combat_events()) {
            result.fired += event.kind == CombatEventKind::weapon_fired;
            result.hits += event.kind == CombatEventKind::projectile_hit;
        }
        const auto previous_deaths = result.deaths;
        for (const auto& event : output.snapshot->events()) if (event.kind == EventKind::unit_destroyed) {
            ++result.deaths;
            expect(!session.unit_state(event.unit), "destroyed land object leaves the live state immediately");
            expect(std::none_of(session.land_movement()->members().begin(), session.land_movement()->members().end(),
                [&](const auto& member) { return member.object == event.unit; }), "destroyed member leaves movement and its contact index");
            expect(std::none_of(session.land_occupancy()->occupations().begin(), session.land_occupancy()->occupations().end(),
                [&](const auto& occupation) { return occupation.object == event.unit; }), "destroyed member frees its occupation immediately");
        }
        bool pulse = false;
        for (const auto& member : session.land_movement()->members()) if (const auto state = session.combat_state(member.object))
            for (const auto& weapon : state->weapons) pulse |= weapon.pulses_left > 0 && weapon.pulses_left < 3;
        if (!result.midflight && !output.snapshot->projectiles().empty() && pulse) {
            result.midflight = true;
            if (resumes) session = restore(session, input.content, executor);
        }
        if (resumes && (tick == 120 || (!previous_deaths && result.deaths))) session = restore(session, input.content, executor);
    }
    result.final = save(session);
    expect(session.land_movement()->squads().size() < 2, "an empty squad root is removed after its last member dies");
    auto playback = take(TacticalSession::from_replay(take(parse_replay(take(write_replay(session.record())))), input.content));
    for (const auto& hash : result.hashes) expect(take(playback.step(executor)).state_sha256 == hash,
        "land combat command recording reproduces the digest at every tick");
    expect(save(playback) == result.final, "combat replay reproduces the final complete checkpoint");
    expect(result.fired > 0 && result.hits > 0 && result.deaths > 0, "land fight launches, hits, damages and kills");
    expect(result.midflight, "checkpoint witness contains a live projectile and a pending pulse");
    return result;
}

void deterministic() {
    sim::InlineExecutor serial;
    for (const bool tank : {false, true}) {
        auto input = scenario(tank);
        for (auto& company : input.content.land.companies) {
            company.company.container_occupation_width = 1;
            for (auto& member : company.members) member.locomotion.occupation_width = 2;
        }
        const auto baseline = fight(input, serial, false);
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter executor(workers);
            test_support::ReverseOrderExecutor reverse(workers);
            for (const auto* runner : std::array<const sim::PartitionExecutor*, 2>{&executor, &reverse}) {
                const auto candidate = fight(input, *runner, true);
                expect(candidate.hashes == baseline.hashes && candidate.final == baseline.final,
                    "infantry and tank fights are equal on 1/2/4/8 workers and reverse partitions, including restored flight/pulse state");
            }
        }
    }
}

// WLEN-12, WLEN-16..19, WLEN-21: snow shortens the sight and widens the scatter of everyone but the owner of a held
// Weatherproof card.
void weather_effects() {
    auto input = scenario(false, 1);
    auto& content = input.content;
    for (auto& health : content.durability.profiles) health.max_hull = whole(100000);
    auto& shot = *content.combat.profiles.front().weapons.front().shot;
    shot.category = ShotCategory::rocket;
    shot.inaccuracy = {{1, whole(1)}};
    SensorProfile sensor;
    sensor.type_id = 12; sensor.reveal_range = whole(100);
    content.sensors = {sensor};
    content.fog = take(skirmish::land_fog_rules(content.land_terrain->width(), content.land_terrain->height(),
        content.land_terrain->spacing(), whole(16), whole(6)));
    UnitState producer;
    producer.entity_id = 3; producer.owner = 1; producer.type_id = 31;
    producer.position = {whole(400), whole(300), {}};
    input.setup.units.push_back(producer);
    content.land.point_objects = {producer.type_id};
    content.economy.players = {{1, whole(1000), 0}, {2, whole(1000), 0}};
    StationMenu menu;
    menu.station = producer.type_id; menu.faction = 1;
    BuildOption option;
    option.type = 41; option.kind = BuildKind::upgrade; option.queue = BuildQueue::upgrades;
    option.price = whole(100); option.available = true; option.build_frames = option.ai_build_frames = 1;
    menu.options.push_back(option);
    content.economy.menus.push_back(menu);
    UpgradeProfile card;
    card.type = option.type; card.weatherproof = true;
    content.economy.upgrades.push_back(card);

    const auto tenths = [](std::int64_t value) { return Fixed::from_ratio(value, 10).value(); };
    LandWeatherPattern calm, snow;
    calm.type = LandWeatherType::snow; calm.intensity = tenths(5); // the gate is closed at one half
    calm.duration = whole(1); calm.ease_out = {};
    snow = calm; snow.intensity = whole(1); snow.duration = whole(500);
    content.land.environments = {{"Snow", 2, "SNOW"}};
    content.land.weather = {{"Snow", "", {snow}}};
    LandWeatherSight sight{12};
    sight.factors[static_cast<std::size_t>(LandWeatherType::snow)] = tenths(4);
    content.land.weather_effects.sight = {sight};
    content.land.weather_effects.accuracy[static_cast<std::size_t>(ShotCategory::rocket)]
        [static_cast<std::size_t>(LandWeatherType::snow)] = whole(-6);

    struct Result { std::vector<std::string> hashes; std::array<std::vector<sim::math::Vec3>, 2> steps; std::array<Fixed, 2> range; };
    const auto run = [&](const Scenario& scene, const bool buys, const sim::PartitionExecutor& executor, const bool resumes) {
        Result result;
        auto session = take(TacticalSession::create(scene.setup, scene.content));
        if (buys) must(session.submit({{0, 1, 2}, {3}, BuyPayload{41}}));
        std::set<std::uint64_t> known;
        for (std::uint32_t tick = 0; tick < 160; ++tick) {
            if (tick == 20) {
                must(session.submit({{20, 1, 3}, {1}, AttackPayload{2}}));
                must(session.submit({{20, 2, 1}, {2}, AttackPayload{1}}));
            }
            const auto frame = take(session.step(executor));
            expect(frame.diagnostics.empty(), "the weather battle has no diagnostics");
            result.hashes.push_back(frame.state_sha256);
            for (const auto& bolt : frame.snapshot->projectiles())
                if (known.insert(bolt.id).second) result.steps[bolt.owner - 1].push_back(bolt.step);
            if (tick == 10) for (const auto& unit : frame.snapshot->instances()) if (unit.type_id == 12) {
                result.range[unit.owner - 1] = unit.reveal_range.value_or(Fixed{});
            }
            if (resumes && tick == 60) session = restore(session, scene.content, executor);
        }
        return result;
    };
    sim::InlineExecutor serial;
    auto clear_input = input;
    clear_input.content.land.weather.front().patterns = {calm};
    const auto calm_run = run(clear_input, false, serial, false);
    const auto snowed = run(input, false, serial, false);
    const auto proofed = run(input, true, serial, false);
    // The shorter sight delays the first shot, and every shot draws its own miss: compare misses with the sight left alone.
    auto aim_input = input;
    aim_input.content.land.weather_effects.sight.clear();
    const auto aimed = run(aim_input, false, serial, false);
    expect(!aimed.steps[0].empty() && aimed.steps != calm_run.steps, "snow changes where shots with an authored spread go");
    // |2 - (-6)|: a fixed radius of one in snow is a radius of eight in calm weather.
    const auto fixed_radius = [&](Scenario scene, const std::int64_t radius) {
        scene.content.combat.profiles.front().fire_inaccuracy_fixed_radius = whole(radius);
        return run(scene, false, serial, false);
    };
    const auto narrow = fixed_radius(aim_input, 1), eightfold = fixed_radius(clear_input, 8);
    expect(narrow.steps[0].size() >= 4 && narrow.steps[1].size() >= 4 && narrow.steps == eightfold.steps,
        "a modifier of -6 misses by eight times as much");
    expect(calm_run.range[0] == whole(100) && calm_run.range[1] == whole(100), "a strength of one half changes nothing");
    const auto close_to = [](Fixed value, std::int64_t units) { return std::abs(value.raw() - units * Fixed::scale) <= 256; };
    expect(close_to(snowed.range[0], 40) && close_to(snowed.range[1], 40), "snow scales the reveal range");
    expect(proofed.range[0] == whole(100) && close_to(proofed.range[1], 40), "the card protects its owner alone");
    for (const std::size_t side : {0U, 1U}) {
        const auto& like = (side == 0 ? calm_run : snowed).steps[side];
        const auto count = std::min({like.size(), proofed.steps[side].size(), std::size_t{4}});
        expect(count == 4 && std::equal(like.begin(), like.begin() + 4, proofed.steps[side].begin()),
            "the owner of the card shoots as in calm weather, the enemy as in snow");
    }
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) for (const bool reverse : {false, true}) {
        platform::ThreadWorkerAdapter forward(workers);
        test_support::ReverseOrderExecutor backward(workers);
        const auto& executor = reverse ? static_cast<const sim::PartitionExecutor&>(backward) : forward;
        expect(run(input, true, executor, true).hashes == proofed.hashes, "1/2/4/8 workers, reverse order and a restore agree in snow");
    }

    // WLEN-12: a standing unit marks its smaller circle on the notification, not only once it moves.
    auto turning = input;
    turning.content.land.weather.front().patterns = {calm, snow};
    auto session = take(TacticalSession::create(turning.setup, turning.content));
    const auto held = [&] {
        std::size_t cells = 0;
        for (const auto& row : session.fog_cells()->value_rows(0)) cells += static_cast<std::size_t>(std::count(row->begin(), row->end(), std::uint8_t{255}));
        return cells;
    };
    take(session.step(serial));
    const auto wide = held();
    for (int tick = 0; tick < 60; ++tick) take(session.step(serial));
    expect(held() > 0 && held() * 3 < wide, "the circle shrinks when the snow begins");

    auto broken = input;
    broken.content.land.weather_effects.sight.push_back(sight);
    expect(!TacticalSession::create(broken.setup, broken.content), "sight rows must be ascending");
}

// WPR-51 / WHE-55 / EUS-16: measure actual impacts on either side of
// completion, including shots already in flight when the purchase finishes.
void research_impacts() {
    auto input = scenario(false, 1);
    input.content.durability.profiles.front().max_hull = whole(1000);
    UnitState producer;
    producer.entity_id = 3; producer.owner = 1; producer.type_id = 31;
    producer.position = {whole(400), whole(400), {}};
    input.setup.units.push_back(producer);
    input.content.land.point_objects = {producer.type_id};
    auto& economy = input.content.economy;
    economy.players = {{1, whole(1000), 0}, {2, whole(1000), 0}};
    StationMenu menu;
    menu.station = producer.type_id; menu.faction = 1;
    BuildOption option;
    option.type = 41; option.kind = BuildKind::upgrade; option.queue = BuildQueue::upgrades;
    option.price = whole(100); option.available = true;
    menu.options.push_back(option);
    economy.menus.push_back(menu);
    UpgradeProfile upgrade;
    upgrade.type = option.type;
    UpgradeBonus bonus;
    bonus.applicable = {12}; bonus.stacking_category = 3;
    bonus.percentages[1] = Fixed::from_ratio(1, 4).value();
    bonus.percentages[4] = Fixed::from_ratio(1, 2).value();
    upgrade.bonuses.push_back(bonus);
    bonus.stacking_category = 4;
    bonus.percentages[1] = {}; // two half-defense sources cap at three quarters
    upgrade.bonuses.push_back(bonus);
    economy.upgrades.push_back(upgrade);
    sim::InlineExecutor executor;
    const auto observe = [&](std::uint32_t duration, bool resume) {
        auto& product = economy.menus.front().options.front();
        product.build_frames = product.ai_build_frames = duration;
        auto session = take(TacticalSession::create(input.setup, input.content));
        const auto buyer = session.land_movement()->members().front().object;
        const auto enemy = session.land_movement()->members().back().object;
        must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        must(session.submit({{0, 1, 2}, {producer.entity_id}, BuyPayload{product.type}}));
        must(session.submit({{0, 2, 1}, {2}, AttackPayload{1}}));
        std::uint32_t first_hit = 0;
        bool dealt = false, resisted = false;
        for (std::uint32_t tick = 0; tick < 100; ++tick) {
            const auto before = session.durability_state(buyer)->hull;
            const auto other = session.durability_state(enemy)->hull;
            const auto frame = take(session.step(executor));
            expect(frame.diagnostics.empty(), "the station accepts the research purchase during combat");
            if (tick == duration) {
                expect(session.ledgers().front().completed.size() == 1, "the completion tick creates one held source");
                if (resume) session = restore(session, input.content, executor);
            }
            // LC-57: impacts precede the economy on the completion tick.
            const auto outgoing = other.raw() - session.durability_state(enemy)->hull.raw();
            const auto incoming = before.raw() - session.durability_state(buyer)->hull.raw();
            if (outgoing > 0) {
                if (!first_hit) first_hit = tick;
                expect(outgoing == whole(tick > duration ? 5 : 4).raw(), "the retained shooter gains damage only after completion");
                dealt = dealt || tick > duration;
            }
            if (incoming > 0) {
                expect(incoming == whole(tick > duration ? 1 : 4).raw(), "the buyer gains capped defense and the enemy gets no bonus");
                resisted = resisted || tick > duration;
            }
        }
        expect(dealt && resisted, "both directions see post-research impacts");
        return first_hit;
    };
    const auto impact = observe(1, false);
    expect(impact > 1, "the first shot spends time in flight");
    if (impact > 1) expect(observe(impact, true) == impact, "an impact on the completion frame uses the old damage");

    // LR4-24: isolate one producer in range. A second, distant producer can
    // inherit the same object. Losing the last one withdraws the source.
    input.setup.units[0].position = {whole(500), whole(400), {}};
    input.setup.units[2].position = {whole(100), whole(100), {}};
    auto building = input.content.combat.profiles.front();
    building.type_id = producer.type_id; building.weapons.clear();
    input.content.combat.profiles.push_back(building);
    input.content.combat.footprints.push_back({producer.type_id, whole(2), whole(2), whole(2)});
    auto structure = input.content.durability.profiles.front();
    structure.type_id = producer.type_id; structure.max_hull = whole(4);
    input.content.durability.profiles.push_back(structure);
    auto& research = economy.menus.front().options.front();
    research.build_frames = research.ai_build_frames = 1;
    economy.upgrades.front().bonuses.front().percentages[0] = Fixed::from_ratio(1, 4).value();
    for (const bool alternate : {false, true}) {
        if (alternate) {
            producer.entity_id = 4;
            input.setup.units.push_back(producer);
        }
        auto session = take(TacticalSession::create(input.setup, input.content));
        const auto buyer = session.land_movement()->members().front().object;
        must(session.submit({{0, 1, 1}, {3}, BuyPayload{research.type}}));
        must(session.submit({{0, 2, 1}, {2}, AttackPayload{3}}));
        EntityId held{};
        for (int tick = 0; tick < 100 && session.unit_state(3); ++tick) {
            take(session.step(executor));
            const auto sources = session.ledgers().front().completed;
            if (tick == 1 && sources.size() == 1) held = sources.front().object;
        }
        const auto& account = session.ledgers().front();
        expect(held && !session.unit_state(3) && account.lifetime.at(research.type) == 1,
            "a bought source exists before the holder dies and its lifetime count survives");
        expect(alternate ? account.completed.size() == 1 && account.completed.front().station == 4
            && account.completed.front().object == held : account.completed.empty(),
            "the same research moves to an eligible producer or disappears without one");
        expect(session.durability_state(buyer)->hull == whole(alternate ? 1250 : 1000),
            "reassignment does not reapply the health gain and losing the only holder clamps hull");
    }
}

void battle_switches() {
    using Kind = BattleCheatKind;
    auto input = scenario(true, 1);
    input.setup.debug_permitted = true;
    input.content.durability.profiles[0].max_hull = whole(100);
    input.content.combat.profiles[0].weapons.clear();
    const sim::InlineExecutor serial;
    const auto start = [&] {
        auto session = take(TacticalSession::create(input.setup, input.content));
        must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        return session;
    };
    const auto saw = [](const TacticalTick& frame, CombatEventKind kind) {
        const auto events = frame.snapshot->combat_events();
        return std::any_of(events.begin(), events.end(), [kind](const auto& event) { return event.kind == kind; });
    };
    // Measure both boundaries on an unheld copy. The initial weapon countdown is seeded.
    auto control = start();
    const auto victim = control.land_movement()->members()[1].object;
    const auto full = control.durability_state(victim).value().hull;
    std::optional<std::uint64_t> launch, impact;
    for (std::uint64_t tick = 0; tick < 140 && !impact; ++tick) {
        const auto frame = take(control.step(serial));
        if (!launch && saw(frame, CombatEventKind::weapon_fired)) launch = tick;
        if (saw(frame, CombatEventKind::projectile_hit)) impact = tick;
    }
    const auto damaged = control.durability_state(victim).value().hull;
    if (!launch || !impact || *impact <= *launch + 2 || damaged >= full)
        throw std::runtime_error("land switch control needs a damaging shot with time in flight");

    // Hold on the launch tick. For the same projectile, stop damage at contact, resume at
    // contact, or resume the tick before contact. Only the second case should spend it harmlessly.
    enum class Timing { stop_at_hit, resume_at_hit, resume_before_hit };
    for (const auto timing : {Timing::stop_at_hit, Timing::resume_at_hit, Timing::resume_before_hit}) {
        auto session = start();
        std::uint64_t sequence = 2;
        const auto issue = [&](std::uint64_t tick, Kind kind, std::uint32_t value) {
            PlayerCommand command{{tick, 1, sequence++}, {}, BattleCheatPayload{kind, value, 0}};
            command.debug = true;
            must(session.submit(command));
        };
        issue(*launch, Kind::cease_fire, 1);
        if (timing == Timing::stop_at_hit) {
            issue(*impact, Kind::objects_damaged, 0);
        } else {
            issue(*launch + 1, Kind::objects_damaged, 0);
            issue(timing == Timing::resume_at_hit ? *impact : *impact - 1, Kind::objects_damaged, 1);
        }
        const auto release = *impact + 2;
        issue(release, Kind::cease_fire, 0);
        std::vector<std::string> hashes;
        bool resumed = false;
        for (std::uint64_t tick = 0; tick <= release + 45; ++tick) {
            const auto frame = take(session.step(serial));
            hashes.push_back(frame.state_sha256);
            const bool shot = saw(frame, CombatEventKind::weapon_fired);
            if (tick == *launch)
                expect(shot && frame.snapshot->projectiles().size() == 1 && session.debug_use().cease_fire,
                    "the command tick fires before ceasefire takes effect");
            if (tick > *launch && tick <= release) expect(!shot, "no further burst pulse through the release tick");
            if (tick > release) resumed |= shot;
            if (tick == *impact) {
                const bool blocked = timing == Timing::resume_at_hit;
                expect(saw(frame, CombatEventKind::projectile_hit) == !blocked && frame.snapshot->projectiles().empty()
                    && session.durability_state(victim).value().hull == (blocked ? full : damaged),
                    "the existing shot is consumed once using the damage switch from the preceding tick");
            }
            if (tick == release && timing == Timing::resume_at_hit)
                expect(session.durability_state(victim).value().hull == full, "restoring damage never redelivers a blocked hit");
        }
        expect(resumed && !session.debug_use().cease_fire, "fire resumes even with damage disabled");
        if (timing != Timing::resume_at_hit) continue;
        const auto replay = take(parse_replay(take(write_replay(session.record()))));
        const auto final = save(session);
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter parallel(workers);
            test_support::ReverseOrderExecutor reverse(workers);
            for (const auto* runner : std::array<const sim::PartitionExecutor*, 2>{&parallel, &reverse}) {
                auto other = take(TacticalSession::from_replay(replay, input.content));
                for (std::size_t tick = 0; tick < hashes.size(); ++tick) {
                    if (tick == *launch || tick == *impact) {
                        const auto flags = other.debug_use();
                        other = restore(other, input.content, *runner);
                        expect(other.debug_use() == flags && flags.cease_fire == (tick == *impact)
                            && flags.objects_off == (tick == *impact), "checkpoint folds executed switches only");
                    }
                    expect(take(other.step(*runner)).state_sha256 == hashes[tick], "replayed switch tick matches serial");
                }
                expect(save(other) == final, "restored switches agree on 1/2/4/8 workers and reverse partitions");
            }
        }
    }
}

Scenario reflect_duel() {
    auto field = scenario(true, 1);
    auto& content = field.content;
    content.combat.profiles.front().weapons.front().shot->redirect_blockable = true;
    content.combat.profiles.back().weapons.clear(); // only a replacement can leave the defender
    UnitState factory;
    factory.entity_id = 3; factory.owner = 1; factory.type_id = 31;
    factory.position = {whole(400), whole(400), {}};
    field.setup.units.push_back(factory);
    content.land.point_objects = {factory.type_id};
    content.economy.players = {{1, whole(1000), 0}, {2, whole(1000), 0}};
    StationMenu menu;
    menu.station = factory.type_id; menu.faction = 1;
    BuildOption option;
    option.type = 41; option.kind = BuildKind::upgrade; option.queue = BuildQueue::upgrades;
    option.price = whole(100); option.available = true;
    option.requirements.current_allies = 1;
    option.build_frames = option.ai_build_frames = 1;
    menu.options.push_back(option);
    content.economy.menus.push_back(menu);
    UpgradeProfile upgrade;
    upgrade.type = option.type;
    upgrade.ability_enables.push_back({"plate", {22}, true});
    content.economy.upgrades.push_back(upgrade);
    UnitAbilityProfile receiver;
    receiver.type_id = 22;
    SpecialAbilityProfile handler;
    handler.name = "Plate"; handler.kind = SpecialAbilityKind::redirect_blaster;
    handler.initially_enabled = false; handler.filter.applicable_categories = 1;
    handler.block_chance = whole(1); handler.reaction_arc = whole(360);
    handler.max_redirect_angle = whole(10);
    receiver.special.push_back(handler);
    content.abilities.profiles.push_back(receiver);

    return field;
}

void reflect_admission(const Scenario& field, const auto& check_unmatched_hit) {
    const auto& content = field.content;
    const auto& option = content.economy.menus.front().options.front();
    const auto& upgrade = content.economy.upgrades.front();
    const auto& handler = content.abilities.profiles.front().special.front();
    sim::InlineExecutor serial;
    const auto admission = [&](const Scenario& input, bool supported) {
        skirmish::LandStart start;
        start.start.setup = input.setup;
        start.content = input.content;
        skirmish::detail::bind_land_reflectors(start);
        const auto& rules = start.content.economy;
        const auto& card = rules.menus.front().options.front();
        expect(card.available == supported && card.disabled_reason.empty() == supported
            && rules.upgrades.front().ability_enables.front().applicable.empty() != supported,
            "only a bound defender and opposing direct projectile qualify the card");
        auto session = take(TacticalSession::create(start.start.setup, start.content));
        expect(session.build_allowed(1, 3, 41) == supported, "the owner sees the same gate as the menu");
        must(session.submit({{0, 1, 1}, {3}, BuyPayload{41}}));
        take(session.step(serial));
        const auto& account = session.ledgers().front();
        expect(account.credits == whole(supported ? 900 : 1000) && account.queues[1].empty() != supported,
            "a rejected direct order never charges or queues");
    };
    admission(field, true);
    {
        auto factory = field;
        factory.setup.players.push_back({3, 3, 3, 0});
        auto& rules = factory.content.economy;
        rules.pads.neutral = 3;
        rules.pads.capture.push_back({31, whole(50), whole(2), {1, 2}, true, false, false});
        // WBP-33: an ordinary factory can itself be capturable. It needs no
        // second point for its vehicle research, unlike a capture modifier.
        admission(factory, true);
        CommandBonusProfile capture;
        capture.type = option.type;
        capture.battlefield = true;
        capture.capture_delta = Fixed::from_ratio(-1, 2).value();
        rules.command_bonuses.push_back(capture);
        auto session = take(TacticalSession::create(factory.setup, factory.content));
        expect(!session.build_allowed(1, 3, option.type), "a mixed capture and block card cannot use either route");
        must(session.submit({{0, 1, 1}, {3}, BuyPayload{option.type}}));
        take(session.step(serial));
        const auto& account = session.ledgers().front();
        expect(account.credits == whole(1000) && account.queues[1].empty() && account.completed.empty(),
            "a direct mixed order at a capturable factory has no cost or effect");
    }
    auto missing = field;
    missing.content.abilities.profiles.clear();
    admission(missing, false);
    auto category = field;
    category.content.combat.profiles.front().category_bits = 0;
    auto excluded = field;
    excluded.content.combat.profiles.front().weapons.front().shot->redirect_blockable = false;
    auto wrapper = field;
    wrapper.content.economy.upgrades.front().ability_enables.front().applicable = {21};
    auto unrelated = field;
    unrelated.content.abilities.profiles.front().special.front().name = "Another plate";
    for (const auto* negative : {&category, &excluded, &wrapper, &unrelated}) {
        admission(*negative, false);
        check_unmatched_hit(*negative);
    }
    auto ambiguous = field;
    ambiguous.content.abilities.profiles.front().special.push_back(handler);
    admission(ambiguous, false);
    auto restricted = field;
    restricted.content.combat.profiles.front().weapons.front().category_restrictions = 2;
    admission(restricted, false);
    auto delayed = field;
    delayed.content.combat.profiles.front().weapons.front().shot->damage_delay = whole(1);
    admission(delayed, false);
    auto immune = field;
    immune.content.durability.damage->armor_mods[1] = {};
    admission(immune, false);
    {
        auto purchase = field;
        purchase.setup.queue_identities = true;
        auto& rules = purchase.content.economy;
        rules.menus.front().options.front().build_frames = 4;
        auto session = take(TacticalSession::create(purchase.setup, purchase.content));
        must(session.submit({{0, 1, 1}, {3}, BuyPayload{41}}));
        take(session.step(serial));
        session = restore(session, purchase.content, serial);
        const auto ledgers_rows = session.ledgers(); // named: clang -Wdangling-gsl
        const auto& paid = ledgers_rows.front().queues[1];
        testing::require(paid.size() == 1 && paid.front().paid == whole(100) && paid.front().entry_id,
            "a paid vehicle block keeps its entry identity across restore");
        must(session.submit({{1, 1, 2}, {}, CancelPayload{1, 0, paid.front().entry_id}}));
        take(session.step(serial));
        const auto& refunded = session.ledgers().front();
        expect(refunded.queues[1].empty() && refunded.completed.empty() && refunded.credits == whole(1000)
            && session.build_allowed(1, 3, 41), "cancellation releases the limit and refunds only the paid amount");
        rules.menus.front().options.front().price = whole(1001);
        auto shortfall = take(TacticalSession::create(purchase.setup, purchase.content));
        must(shortfall.submit({{0, 1, 1}, {3}, BuyPayload{41}}));
        const auto refused = take(shortfall.step(serial));
        const auto& account = shortfall.ledgers().front();
        expect(account.credits == whole(1000) && account.completed.empty() && account.queues[1].empty()
            && std::any_of(refused.snapshot->events().begin(), refused.snapshot->events().end(), [](const auto& event) {
                return event.kind == EventKind::order_rejected && event.reason == RejectReason::insufficient_credits;
            }), "an unfunded vehicle block creates no payment, queue or held switch");
    }

    // Different product IDs can switch on exactly the same allied handler.
    for (const TypeId first : {41U, 42U}) {
        skirmish::LandStart start;
        start.start.setup = field.setup;
        start.content = content;
        auto& rules = start.content.economy;
        auto alias = option;
        alias.type = 42;
        rules.menus.front().options.push_back(alias);
        auto copy = upgrade;
        copy.type = alias.type;
        rules.upgrades.push_back(copy);
        start.start.setup.players.push_back({3, 1, 1, player_flag_commandable});
        rules.players.push_back({3, whole(1000), 0});
        auto allied_factory = start.start.setup.units.back();
        allied_factory.entity_id = 4;
        allied_factory.owner = 3;
        allied_factory.position.x = whole(300);
        start.start.setup.units.push_back(allied_factory);
        auto allied_tank = start.start.setup.units.front();
        allied_tank.entity_id = 5;
        allied_tank.owner = 3;
        allied_tank.position.y = whole(250);
        start.start.setup.units.push_back(allied_tank);
        skirmish::detail::bind_land_reflectors(start);
        auto session = take(TacticalSession::create(start.start.setup, start.content));
        const TypeId other = first == 41 ? 42 : 41;
        const std::array pending{first};
        expect(session.build_allowed(1, 3, first) && session.build_allowed(1, 3, other)
            && session.build_allowed(3, 4, other) && !session.build_allowed(1, 3, other, pending),
            "either card can reserve the block before handoff");
        must(session.submit({{0, 1, 1}, {3}, BuyPayload{first}}));
        must(session.submit({{0, 1, 2}, {3}, BuyPayload{other}}));
        take(session.step(serial));
        const auto ledgers_rows = session.ledgers(); // named: clang -Wdangling-gsl
        const auto& queue = ledgers_rows.front().queues[1];
        expect(queue.size() == 1 && queue.front().type == first && session.ledgers().front().credits == whole(900)
            && !session.build_allowed(1, 3, other) && !session.build_allowed(3, 4, other),
            "a staged or queued block prevents a second debit by another card");
        take(session.step(serial));
        session = restore(session, start.content, serial);
        expect(!session.build_allowed(1, 3, other) && !session.build_allowed(3, 4, other),
            "the restored allied holding still covers the other product");
        must(session.submit({{2, 1, 3}, {3}, BuyPayload{other}}));
        take(session.step(serial));
        const auto& account = session.ledgers().front();
        expect(account.completed.size() == 1 && account.completed.front().type == first
            && account.queues[1].empty() && account.credits == whole(900), "a held block cannot be bought under another name");
    }

    // The lower level is held before trying the upper one. A rejected
    // replacement must neither spend credits nor withdraw that lower level.
    for (const bool improves : {false, true}) {
        skirmish::LandStart start;
        start.start.setup = field.setup;
        start.content = content;
        auto& rules = start.content.economy;
        auto upper = option;
        upper.type = 42;
        upper.requirements.prerequisites = {41};
        rules.menus.front().options.push_back(upper);
        auto level = upgrade;
        level.type = 42;
        level.removes_previous = 41;
        level.ability_enables.front().ability_name = "second";
        rules.upgrades.push_back(level);
        auto alternate = option;
        alternate.type = 43;
        rules.menus.front().options.push_back(alternate);
        auto alternate_level = upgrade;
        alternate_level.type = alternate.type;
        rules.upgrades.push_back(alternate_level);
        auto& handlers = start.content.abilities.profiles.front().special;
        if (improves) handlers.front().block_chance = Fixed::from_ratio(1, 2).value();
        handlers.push_back(handler);
        handlers.back().name = "Second";
        skirmish::detail::bind_land_reflectors(start);
        {
            auto reverse = take(TacticalSession::create(start.start.setup, start.content));
            must(reverse.submit({{0, 1, 1}, {3}, BuyPayload{43}}));
            take(reverse.step(serial));
            take(reverse.step(serial));
            reverse = restore(reverse, start.content, serial);
            expect(reverse.ledgers().front().credits == whole(900) && !reverse.build_allowed(1, 3, 42)
                && reverse.build_allowed(1, 3, 41) == improves && !reverse.build_allowed(1, 3, 43),
                "an alias cannot satisfy the named prerequisite or justify a useless lower tier");
            must(reverse.submit({{2, 1, 2}, {3}, BuyPayload{41}}));
            must(reverse.submit({{2, 1, 3}, {3}, BuyPayload{41}}));
            take(reverse.step(serial));
            expect(!reverse.build_allowed(1, 3, 41) && !reverse.build_allowed(1, 3, 42),
                "a queued prerequisite cannot be repeated or used before completion");
            take(reverse.step(serial));
            reverse = restore(reverse, start.content, serial);
            expect(reverse.ledgers().front().credits == whole(improves ? 800 : 900)
                && !reverse.build_allowed(1, 3, 41) && reverse.build_allowed(1, 3, 42) == improves,
                "only the paid and completed lower object unlocks the improving replacement");
            must(reverse.submit({{4, 1, 4}, {3}, BuyPayload{42}}));
            take(reverse.step(serial));
            take(reverse.step(serial));
            reverse = restore(reverse, start.content, serial);
            must(reverse.submit({{6, 1, 5}, {3}, BuyPayload{41}}));
            must(reverse.submit({{6, 1, 6}, {3}, BuyPayload{43}}));
            take(reverse.step(serial));
            const auto& result = reverse.ledgers().front();
            expect(result.credits == whole(improves ? 700 : 900) && result.queues[1].empty()
                && result.completed.size() == (improves ? 2U : 1U)
                && std::any_of(result.completed.begin(), result.completed.end(), [](const auto& held) { return held.type == 43; })
                && std::any_of(result.completed.begin(), result.completed.end(), [](const auto& held) { return held.type == 42; }) == improves
                && !reverse.build_allowed(1, 3, 41) && !reverse.build_allowed(1, 3, 43),
                "the replacement retires only its prerequisite and neither lower card can charge again");
        }
        auto session = take(TacticalSession::create(start.start.setup, start.content));
        must(session.submit({{0, 1, 1}, {3}, BuyPayload{41}}));
        must(session.submit({{0, 1, 2}, {3}, BuyPayload{41}}));
        take(session.step(serial));
        take(session.step(serial));
        expect(!session.build_allowed(1, 3, 43), "a second product for the held lower switch is redundant");
        expect(session.build_allowed(1, 3, 42) == improves, "only an improving block can replace L1");
        must(session.submit({{2, 1, 3}, {3}, BuyPayload{42}}));
        take(session.step(serial));
        take(session.step(serial));
        session = restore(session, start.content, serial);
        const auto& account = session.ledgers().front();
        expect(account.completed.size() == 1 && account.completed.front().type == (improves ? 42U : 41U)
            && account.queues[1].empty() && account.credits == whole(improves ? 800 : 900)
            && !session.build_allowed(1, 3, 41) && !session.build_allowed(1, 3, 43),
            "one charge per effective tier and no retired rebuy through either product after restore");
    }
}

void reflect_holder_loss(const Scenario& field) {
    const auto& factory = field.setup.units.back();
    sim::InlineExecutor serial;
    // LR4-24. Destroy the active seller with a real hit, restore and shoot
    // the vehicle. Only a surviving seller can retain the original object.
    for (const bool alternate : {false, true}) {
        auto loss = field;
        auto& data = loss.content;
        loss.setup.units.back().position = {whole(190), whole(165), {}};
        auto building = data.combat.profiles.back();
        building.type_id = factory.type_id;
        data.combat.profiles.push_back(building);
        data.combat.footprints.push_back({factory.type_id, whole(2), whole(2), whole(2)});
        auto health = data.durability.profiles.front();
        health.type_id = factory.type_id;
        health.max_hull = whole(4);
        data.durability.profiles.push_back(health);
        if (alternate) {
            auto spare = factory;
            spare.entity_id = 4;
            loss.setup.units.push_back(spare);
        }
        auto session = take(TacticalSession::create(loss.setup, data));
        const auto defender = session.land_movement()->members().front().object;
        must(session.submit({{0, 1, 1}, {3}, BuyPayload{41}}));
        must(session.submit({{0, 2, 1}, {2}, AttackPayload{3}}));
        take(session.step(serial));
        take(session.step(serial));
        testing::require(session.ledgers().front().completed.size() == 1, "the factory holds a paid vehicle block");
        const auto object = session.ledgers().front().completed.front().object;
        for (int i = 0; i < 100 && session.unit_state(3); ++i) take(session.step(serial));
        testing::require(!session.unit_state(3), "the first factory was destroyed");
        session = restore(session, data, serial);
        const auto ledgers_rows = session.ledgers(); // named: clang -Wdangling-gsl
        const auto& held = ledgers_rows.front().completed;
        expect(alternate ? held.size() == 1 && held.front().station == 4 && held.front().object == object : held.empty(),
            "a vehicle block transfers intact or is withdrawn on holder loss");
        must(session.submit({{session.completed_tick(), 2, 2}, {2}, AttackPayload{1}}));
        bool hit = false;
        for (int i = 0; i < 120 && !hit; ++i) {
            const auto before_hit = session.durability_state(defender)->hull;
            const auto frame = take(session.step(serial));
            for (const auto& event : frame.snapshot->combat_events()) {
                if (event.kind != CombatEventKind::projectile_hit || event.target != defender) continue;
                hit = true;
                expect(((event.outcome & hit_outcome_redirected) != 0) == alternate
                    && (session.durability_state(defender)->hull == before_hit) == alternate,
                    "the next contact reads the surviving held source");
            }
        }
        expect(hit, "the restored defender takes a real contact after factory loss");
    }
}

// WRB-01/03/05, LC-108. A building authors the same disabled block. A capture point elsewhere sells the card, and
// the building never moves, so a block always stops the hit.
void reflect_building() {
    constexpr TypeId building = 31, seller = 32, site = 33, pad = 34, plain = 35;
    auto field = reflect_duel();
    auto& data = field.content;
    const auto handler = data.abilities.profiles.front().special.front();
    data.abilities.profiles.clear();
    UnitAbilityProfile sealed;
    sealed.type_id = building;
    sealed.special.push_back(handler);
    data.abilities.profiles.push_back(sealed);
    // A switch can also list a building that lacks the handler.
    data.economy.upgrades.front().ability_enables.front().applicable = {building, plain};
    for (const TypeId type : {building, plain}) {
        auto gun = data.combat.profiles.back();
        gun.type_id = type;
        data.combat.profiles.push_back(gun);
        data.combat.footprints.push_back({type, whole(2), whole(2), whole(2)});
        auto health = data.durability.profiles.front();
        health.type_id = type;
        health.max_hull = whole(400);
        data.durability.profiles.push_back(health);
    }
    field.setup.units.back().position = {whole(190), whole(165), {}};
    UnitState outfitter;
    outfitter.entity_id = 4; outfitter.owner = 1; outfitter.type_id = seller;
    outfitter.position = {whole(400), whole(400), {}};
    field.setup.units.push_back(outfitter);
    field.setup.players.push_back({3, 3, 3, 0});
    data.land.point_objects = {building, seller};
    data.economy.menus.front().station = seller;
    data.economy.pads.neutral = 3;
    data.economy.pads.capture.push_back({seller, whole(50), whole(2), {1, 2}, true, false, false});

    const auto bind = [](const Scenario& input) {
        skirmish::LandStart start;
        start.start.setup = input.setup;
        start.content = input.content;
        skirmish::detail::bind_land_reflectors(start);
        return start;
    };
    const auto start = bind(field);
    const auto& rules = start.content.economy;
    expect(rules.menus.front().options.front().available
        && rules.upgrades.front().ability_enables.front().applicable == std::vector<TypeId>{building},
        "a standing building with the handler qualifies the card and a plain one is not listed");
    {
        // Nothing stands yet: the pad's result qualifies, through the unfinished type its menu names.
        auto planned = field;
        std::erase_if(planned.setup.units, [](const auto& unit) { return unit.type_id == building; });
        expect(!bind(planned).content.economy.menus.front().options.front().available, "no building, no sale");
        StationMenu choices;
        choices.station = pad; choices.faction = 1; choices.station_producer = false;
        BuildOption choice;
        choice.type = site; choice.kind = BuildKind::structure; choice.available = true;
        choices.options.push_back(choice);
        planned.content.economy.menus.push_back(choices);
        ConstructionProfile child;
        child.type = site; child.constructed = building;
        planned.content.economy.pads.construction.push_back(child);
        expect(bind(planned).content.economy.menus.front().options.front().available,
            "a building its owner can still build qualifies the card");
        planned.content.economy.menus.back().options.front().available = false;
        expect(!bind(planned).content.economy.menus.front().options.front().available,
            "a building the battle cannot build does not");
    }

    struct Outcome { bool redirected{}; bool damaged{}; Fixed credits; std::vector<std::string> hashes; Bytes checkpoint; };
    const auto shoot = [&](const bool buy, const sim::PartitionExecutor& executor) {
        auto session = take(TacticalSession::create(start.start.setup, start.content));
        if (buy) must(session.submit({{0, 1, 1}, {4}, BuyPayload{41}}));
        must(session.submit({{0, 2, 1}, {2}, AttackPayload{3}}));
        Outcome result;
        for (int tick = 0; tick < 200; ++tick) {
            const auto before = session.durability_state(3)->hull;
            const auto frame = take(session.step(executor));
            result.hashes.push_back(frame.state_sha256);
            for (const auto& event : frame.snapshot->combat_events()) {
                if (event.kind != CombatEventKind::projectile_hit || event.target != 3) continue;
                result.redirected = (event.outcome & hit_outcome_redirected) != 0;
                result.damaged = session.durability_state(3)->hull < before;
                const auto shots = session.projectiles();
                expect((std::count_if(shots.begin(), shots.end(), [](const auto& shot) {
                    return shot.reflected && shot.shooter == 3 && shot.owner == 1;
                }) == 1) == buy, "a block returns one shot from the building for its owner");
                session = restore(session, start.content, executor);
                result.hashes.push_back(take(session.step(executor)).state_sha256);
                result.credits = session.ledgers().front().credits;
                result.checkpoint = save(session);
                return result;
            }
        }
        throw std::runtime_error("no shot reached the building");
    };
    const sim::InlineExecutor serial;
    const auto open = shoot(false, serial);
    const auto blocked = shoot(true, serial);
    expect(!open.redirected && open.damaged && open.credits == whole(1000), "without the card the building takes the hit");
    expect(blocked.redirected && !blocked.damaged && blocked.credits == whole(900),
        "the card bought at a capture point stops the shot at the building");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter parallel(workers);
        const auto candidate = shoot(true, parallel);
        expect(candidate.hashes == blocked.hashes && candidate.checkpoint == blocked.checkpoint,
            "a blocked building hit agrees on 1/2/4/8 workers");
    }
}

// WRB-03/05/06/09..11. A certain synthetic block isolates admission and the
// impact boundary. The installed combat contract checks the authored odds.
void land_reflect_impacts(const TacticalContent* stock = nullptr) {
    const auto field = reflect_duel();
    sim::InlineExecutor serial;
    enum class Variant { stationary, replacement, walking };
    struct Result {
        std::uint32_t contact{};
        std::vector<std::string> hashes;
        Bytes checkpoint;
    };
    const auto run = [&](const Scenario& input, std::uint32_t duration, bool block,
                         const sim::PartitionExecutor& executor, bool resume, Variant variant = Variant::stationary) {
        const bool replace = variant == Variant::replacement;
        const bool walking = variant == Variant::walking;
        auto rules = input.content;
        TypeId lower = 0, upper = 0;
        for (auto& product : rules.economy.menus.front().options) {
            if (duration) product.build_frames = product.ai_build_frames = duration;
            if (rules.economy.upgrade(product.type)->removes_previous) upper = product.type;
            else lower = product.type;
        }
        auto session = take(TacticalSession::create(input.setup, rules));
        const auto defender = session.land_movement()->members().front().object;
        const auto shooter = session.land_movement()->members().back().object;
        expect(session.unit_state(defender)->type_id == rules.land.companies.back().members.front().type
            && session.unit_state(shooter)->type_id == rules.land.companies.front().members.front().type,
            "the victim and attacker are expanded land members");
        if (duration) must(session.submit({{0, 1, 1}, {3}, BuyPayload{lower}}));
        if (walking) must(session.submit({{0, 1, duration ? 2U : 1U}, {1}, MovePayload{{whole(300), whole(100), {}}}}));
        must(session.submit({{0, 2, 1}, {2}, AttackPayload{1}}));
        Result result;
        std::optional<Projectile> incoming;
        for (std::uint32_t tick = 0; tick < 100; ++tick) {
            if (replace && tick == duration + 1) must(session.submit({{tick, 1, 2}, {3}, BuyPayload{upper}}));
            const auto before = session.durability_state(defender)->hull;
            const auto frame = take(session.step(executor));
            result.hashes.push_back(frame.state_sha256);
            if (duration && (tick == duration || (replace && tick == 2 * duration + 1))) {
                const auto ledgers_rows = session.ledgers(); // named: clang -Wdangling-gsl
                const auto& held = ledgers_rows.front().completed;
                expect(held.size() == 1 && held.front().type == (tick == duration ? lower : upper),
                    "research enters the ledger after combat and replaces the previous level");
            }
            for (const auto& event : frame.snapshot->combat_events()) {
                if (event.kind != CombatEventKind::projectile_hit || event.target != defender || event.shooter != shooter) continue;
                result.contact = tick;
                const auto after = session.durability_state(defender)->hull;
                const auto& member = session.land_movement()->members().front();
                expect(member.object == defender && (member.state == LandWalkState::moving) == walking,
                    "the physical recipient has the requested movement state at impact");
                const bool cancelled = block && !walking;
                expect(incoming && ((event.outcome & hit_outcome_redirected) != 0) == cancelled
                    && (cancelled ? after == before : after < before), "only a stationary block cancels direct damage");
                const auto shots = session.projectiles();
                const auto back = std::find_if(shots.begin(), shots.end(), [](const auto& shot) { return shot.reflected; });
                expect(std::count_if(shots.begin(), shots.end(), [](const auto& shot) { return shot.reflected; })
                    == (block ? 1 : 0), "a successful roll emits exactly one return even while walking");
                expect(block ? back != shots.end() && incoming && back->id > incoming->id
                        && back->owner == session.unit_state(defender)->owner && !back->internal_damage_misc
                        && back->shooter == defender && back->target == invalid_entity_id && back->profile_key
                        && back->profile_key == incoming->profile_key && back->damage == incoming->damage
                        && back->damage_type == incoming->damage_type && back->speed == incoming->speed
                        && back->step.x.raw() > 0 && back->pitch >= whole(-60) && back->pitch <= whole(30)
                    : back == shots.end(), "a block emits one untargeted return with the original launch binding");
                if (block && back != shots.end() && incoming) {
                    // This duel fires an ordinary straight shot. Check the keyed
                    // direction independently from the success roll and launch.
                    const auto& active = rules.abilities.profiles.front().special[replace ? 1 : 0];
                    CombatRandom direction(input.setup.seed, tick, incoming->id, redirect_blaster_direction_slot);
                    const auto spread = direction.symmetric_raw(active.max_redirect_angle.raw());
                    const auto heading = take(sim::math::atan2_turn(incoming->step.y, incoming->step.x));
                    const auto yaw = (heading.raw() * 360 + whole(540).raw() + spread) % whole(360).raw();
                    const auto pitch = direction.uniform(0, static_cast<std::uint32_t>(Fixed::scale - 1)) < Fixed::scale / 2
                        ? whole(-60).raw() + direction.uniform(0, static_cast<std::uint32_t>(whole(90).raw())) : 0;
                    expect(back->yaw.raw() == yaw && back->pitch.raw() == pitch, "the return uses the held angle and keyed scatter");
                }
                if (resume) session = restore(session, rules, executor);
                result.hashes.push_back(take(session.step(executor)).state_sha256);
                result.checkpoint = save(session);
                if (!stock && block && !resume) {
                    auto replay = take(TacticalSession::from_replay(take(parse_replay(take(write_replay(session.record())))), rules));
                    for (const auto& hash : result.hashes)
                        expect(take(replay.step(executor)).state_sha256 == hash, "land block replays at the same tick");
                    expect(save(replay) == result.checkpoint, "replay preserves the reflected shot");
                }
                return result;
            }
            if (!incoming && !session.projectiles().empty()) {
                incoming = session.projectiles().front();
                if (resume) session = restore(session, rules, executor);
            }
        }
        throw std::runtime_error("no incoming land impact");
    };
    if (stock) {
        // Use the installed rule, both handlers and the attacking member's
        // category and shot eligibility in the same one-way, flat-range duel.
        // Only the harness supplies geometry, timing, price and the two guns' roles.
        const auto tank = skirmish::type_id("T2B_Tank");
        const auto* gun = stock->combat.find(tank);
        testing::require(gun != nullptr, "the stock T2-B supplies an attacking body");
        const auto blaster = std::find_if(gun->weapons.begin(), gun->weapons.end(), [](const auto& weapon) {
            return weapon.shot && weapon.shot->redirect_blockable && !weapon.shot->damage_delay.raw()
                && weapon.shot->damage.raw() > 0 && weapon.shot->hitpoint_damage && !weapon.requires_manual_target;
        });
        testing::require(blaster != gun->weapons.end(), "the stock T2-B supplies an eligible direct shot");
        const auto by_type = [](const auto& a, const auto& b) { return a.type_id < b.type_id; };
        for (const bool heavy : {false, true}) {
            const auto body = skirmish::type_id(heavy ? "M1_Repulsor_Tank" : "AT_ST_Walker");
            const auto* abilities = stock->abilities.find(body);
            testing::require(abilities && abilities->special.size() == 2, "the stock vehicle binds just its two blocks");
            auto duel = field;
            auto& data = duel.content;
            data.land.companies.front().members.front().type = tank;
            data.land.companies.back().members.front().type = body;
            data.combat.profiles.front().category_bits = gun->category_bits;
            data.combat.profiles.front().weapons.front().shot->redirect_blockable = blaster->shot->redirect_blockable;
            const auto rebind = [&](auto& rows) {
                rows.front().type_id = tank;
                rows.back().type_id = body;
                std::sort(rows.begin(), rows.end(), by_type);
            };
            rebind(data.combat.profiles);
            rebind(data.combat.footprints);
            rebind(data.durability.profiles);
            data.abilities.profiles.front().type_id = body;
            data.abilities.profiles.front().special = abilities->special;
            const std::string prefix = heavy ? "EL_Heavy_" : "EL_Light_";
            data.economy.upgrades.clear();
            auto& cards = data.economy.menus.front().options;
            cards.clear();
            for (const bool upper : {false, true}) {
                const auto type = skirmish::type_id(prefix + (upper ? "Reflective_Armor_L2_Upgrade" : "Reflective_Armor_L1_Upgrade"));
                const auto* level = stock->economy.upgrade(type);
                testing::require(level && level->ability_enables.size() == 1, "the installed upgrade has one switch");
                const auto& rule = level->ability_enables.front();
                const auto& plate = abilities->special[upper ? 1 : 0];
                testing::require(rule.all_allies && std::binary_search(rule.applicable.begin(), rule.applicable.end(), body)
                    && core::iequals(plate.name, rule.ability_name) && plate.initially_enabled == false
                    && plate.kind == SpecialAbilityKind::redirect_blaster && plate.redirect_chance == Fixed{}
                    && plate.block_chance == take(Fixed::from_decimal(upper ? "0.30" : "0.15"))
                    && plate.reaction_arc == whole(360) && plate.max_redirect_angle == whole(heavy ? 30 : 10)
                    && special_type_matches(plate.filter, tank, gun->category_bits), "stock member and handler match the held tier");
                auto card = field.content.economy.menus.front().options.front();
                card.type = type;
                if (upper) {
                    testing::require(level->removes_previous == cards.front().type, "L2 retires its own L1");
                    card.requirements.prerequisites = {level->removes_previous};
                }
                data.economy.upgrades.push_back(*level);
                cards.push_back(card);
            }
            const auto by_card = [](const auto& a, const auto& b) { return a.type < b.type; };
            std::sort(cards.begin(), cards.end(), by_card);
            std::sort(data.economy.upgrades.begin(), data.economy.upgrades.end(), by_card);
            bool lower_block = false, upper_only = false;
            for (std::uint64_t seed = 1; seed <= 128 && !(lower_block && upper_only); ++seed) {
                duel.setup.seed = seed;
                const auto contact = run(duel, 0, false, serial, false).contact;
                testing::require(contact > 3, "the hit follows both possible completion ticks");
                CombatRandom draws(seed, contact, 1, redirect_blaster_slot); // single gun, first projectile
                constexpr auto limit = static_cast<std::uint32_t>(Fixed::scale - 1);
                static_cast<void>(draws.uniform(0, limit)); // zero redirect still consumes the first draw
                const auto roll = draws.uniform(0, limit);
                const bool low = roll < abilities->special.front().block_chance.raw();
                if (roll >= abilities->special.back().block_chance.raw() || (low ? lower_block : upper_only)) continue;
                expect(run(duel, 1, low, serial, true).contact == contact, "L1 uses only its own block roll");
                expect(run(duel, 1, true, serial, true, Variant::replacement).contact == contact, "L2 blocks on the same eligible hit");
                (low ? lower_block : upper_only) = true;
            }
            expect(lower_block && upper_only, "both stock chances have a deterministic distinguishing hit");
        }
        return;
    }
    // WRB-05: an authored passive works from the first shot without buying a switch.
    auto passive = field;
    auto& handler = passive.content.abilities.profiles.front().special.front();
    handler.initially_enabled.reset();
    static_cast<void>(run(passive, 0, true, serial, true));
    handler.filter.applicable_categories = 2;
    static_cast<void>(run(passive, 0, false, serial, false));

    // WLAB-59: absorb cancels consecutive eligible hits at full health without a return or recharge.
    handler = {};
    handler.name = "Recover";
    handler.kind = SpecialAbilityKind::absorb_blaster;
    handler.filter.applicable_types = {12};
    handler.absorb_chance = whole(1);
    handler.absorb_amount = whole(3);
    auto& shot = *passive.content.combat.profiles.front().weapons.front().shot;
    shot.absorb_damage = shot.damage;
    for (const bool eligible : {false, true}) {
        shot.absorbable = eligible;
        auto duel = take(TacticalSession::create(passive.setup, passive.content));
        const auto victim = duel.land_movement()->members().front().object;
        must(duel.submit({{0, 2, 1}, {2}, AttackPayload{1}}));
        unsigned contacts = 0;
        for (unsigned tick = 0; tick < 100 && contacts < 2; ++tick) {
            const auto before_hit = duel.durability_state(victim)->hull;
            const auto frame = take(duel.step(serial));
            for (const auto& event : frame.snapshot->combat_events()) {
                if (event.kind != CombatEventKind::projectile_hit || event.target != victim) continue;
                ++contacts;
                const auto after_hit = duel.durability_state(victim)->hull;
                const auto shots = duel.projectiles();
                expect(((event.outcome & hit_outcome_redirected) != 0) == eligible
                    && (eligible ? after_hit == before_hit : after_hit < before_hit)
                    && std::none_of(shots.begin(), shots.end(), [](const auto& p) { return p.reflected; }),
                    "absorption cancels only eligible projectiles and emits no return");
            }
        }
        expect(contacts >= 2, "the passive is tested twice in one burst");
    }
    const auto control = run(field, 0, false, serial, false);
    if (control.contact <= 1) throw std::runtime_error("land block needs a multi-frame shot");
    const auto before = control.contact - 1;
    const auto baseline = run(field, before, true, serial, false);
    auto allied = field;
    allied.setup.players.push_back({3, 1, 1, player_flag_commandable});
    allied.content.economy.players.push_back({3, whole(1000), 0});
    allied.setup.units.front().owner = 3;
    static_cast<void>(run(allied, 1, true, serial, true));
    allied.content.economy.upgrades.front().ability_enables.front().all_allies = false;
    static_cast<void>(run(allied, 1, false, serial, true));
    expect(baseline.contact == control.contact && run(field, control.contact, false, serial, true).contact == control.contact,
        "an in-flight shot sees a prior completion but never one on its impact tick");
    reflect_holder_loss(field);
    reflect_admission(field, [&](const Scenario& negative) {
        // Deliberately retain a held switch to exercise the consumer independently of admission.
        expect(run(negative, before, false, serial, false).contact == control.contact,
            "the wrong shooter category, shot class, recipient or handler cannot cancel the hit");
    });
    // Walk along the incoming line so the same shot can hit without lateral tracking.
    const auto unresearched = run(field, 0, false, serial, false, Variant::walking);
    if (unresearched.contact <= 1) throw std::runtime_error("moving hit must follow research completion");
    const auto walking = run(field, 1, true, serial, false, Variant::walking);
    expect(walking.contact == unresearched.contact, "the held switch leaves moving contact timing unchanged");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter parallel(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        for (const auto* runner : std::array<const sim::PartitionExecutor*, 2>{&parallel, &reverse}) {
            const auto candidate = run(field, before, true, *runner, true);
            expect(candidate.hashes == baseline.hashes && candidate.checkpoint == baseline.checkpoint,
                "incoming and reflected projectile restores agree on 1/2/4/8 and reversed partitions");
            const auto moving = run(field, 1, true, *runner, true, Variant::walking);
            expect(moving.contact == walking.contact && moving.hashes == walking.hashes
                && moving.checkpoint == walking.checkpoint, "moving damage and return survive restore and partition order");
        }
    }
}

// WLAB-29, WLAB-38: exercise both defences against the same incoming missile.
void land_projectile_defences() {
    sim::InlineExecutor serial;
    for (const bool laser : {false, true}) {
        auto field = scenario(true, 1);
        auto& content = field.content;
        auto& shot = *content.combat.profiles.front().weapons.front().shot;
        shot.homing = true;
        shot.turn_rate = whole(90);
        content.combat.profiles.back().weapons.clear();
        content.land.ability_effects = make_land_ability_effects();
        auto& actor = content.abilities.profiles.emplace_back();
        actor.type_id = 22;
        auto& row = actor.abilities.emplace_back();
        row.kind = laser ? AbilityKind::laser_defense : AbilityKind::missile_shield;
        row.team = ability_kind_flags(row.kind).team;
        row.expiration_frames = 60;
        row.recharge_frames = 90;
        row.disable_movement = !laser;
        row.effective_radius = whole(140);
        if (laser) {
            auto& handler = actor.special.emplace_back();
            handler.kind = SpecialAbilityKind::laser_defense;
            handler.style = SpecialActivationStyle::user_input;
            handler.name = "Interceptor";
            handler.defence_radius = whole(140);
            handler.defence_duration_frames = row.expiration_frames;
            handler.defence_categories = defence_category_missile;
            handler.defence_beam_frames = 2;
            handler.defence_min_travel = whole(1);
            row.gui_activated_ability_name = handler.name;
            row.recharge_at_activation = true;
        }
        auto duel = take(TacticalSession::create(field.setup, content));
        const auto victim = duel.land_movement()->members().front().object;
        must(duel.submit({{0, 1, 1}, {1}, AbilityPayload{row.kind, AbilityAction::activate}}));
        must(duel.submit({{0, 2, 1}, {2}, AttackPayload{1}}));
        if (!laser) must(duel.submit({{1, 1, 2}, {1}, MovePayload{{whole(300), whole(100), {}}}}));
        bool zapped = false, turned = false;
        for (unsigned tick = 0; tick <= 60; ++tick) {
            const auto frame = take(duel.step(serial));
            const auto state = duel.ability_state(victim);
            testing::require(state && !state->slots.empty(), "the defender has a switch");
            expect(state->slots.front().active == (tick < 60), "the defence runs for its specified window");
            if (!laser && tick == 1) expect(duel.unit_state(1)->order.kind == OrderKind::stop, "the shield locks movement");
            for (const auto& event : frame.snapshot->combat_events())
                if (event.kind == CombatEventKind::point_defence_zap && event.shooter == victim) zapped = true;
            for (const auto& missile : duel.projectiles())
                if (missile.step.x.raw() > 0) turned = true;
        }
        expect(laser ? zapped : (turned && !zapped), "laser destroys an incoming missile while a shield turns it away");
        expect(duel.ability_state(victim)->slots.front().ready_tick == (laser ? 90U : 150U),
            "laser recharges from activation and shield from expiry");
    }
}

void land_permanent_swap_fire() {
    sim::InlineExecutor serial;
    for (const bool swapped : {false, true}) {
        auto field = scenario(true, 1);
        auto& content = field.content;
        auto& gun = content.combat.profiles.front().weapons.front();
        gun.ability_shot = gun.shot;
        gun.ability_shot->damage = whole(9);
        content.combat.profiles.back().weapons.clear();
        content.land.weapon_swaps.push_back({12, static_cast<std::uint8_t>(swapped)});
        auto duel = take(TacticalSession::create(field.setup, content));
        must(duel.submit({{0, 2, 1}, {2}, AttackPayload{1}}));
        for (unsigned tick = 0; tick < 100 && duel.projectiles().empty(); ++tick) take(duel.step(serial));
        const auto shots = duel.projectiles();
        testing::require(!shots.empty(), "the automatic swap carrier fires");
        expect(shots.front().damage == whole(swapped ? 9 : 4) && shots.front().profile_key
            && shots.front().profile_key->kind == (swapped ? ProjectileProfileKind::ability : ProjectileProfileKind::ordinary),
            "WLAB-71 selects the authored projectile for the first shot without a command or cooldown");
    }
}

// WDP-09, WLAB-71: no rig, no order and no single-body turn permission. Only one barrel can bear.
void swapped_squad_muzzles() {
    sim::InlineExecutor serial;
    for (const bool active_level : {false, true}) {
        auto field = scenario(false, 2);
        auto& content = field.content;
        content.durability.profiles.front().max_hull = whole(1000); // Keep the first target alive through the burst.
        content.land.weapon_swaps.push_back({12, std::uint8_t{1}});
        auto& profile = content.combat.profiles.front();
        profile.projectile_selects_muzzle = true;
        auto& gun = profile.weapons.front();
        gun.ability_shot = gun.shot;
        gun.muzzles = {{{}, {}, whole(active_level ? 30 : 0)}, {{}, {}, whole(active_level ? 0 : 30)}};
        gun.cone_width = whole(180);
        gun.cone_height = whole(5);
        auto session = take(TacticalSession::create(field.setup, content));
        const auto leader = session.land_movement()->members().front().object;
        EntityId held = invalid_entity_id;
        bool fired = false;
        for (int tick = 0; tick < 60; ++tick) {
            const auto frame = take(session.step(serial));
            const auto target = session.combat_state(leader)->attack_target;
            if (held == invalid_entity_id) held = target;
            else expect(target == held, "the active barrel keeps the stationary target in cone");
            for (const auto& event : frame.snapshot->combat_events()) {
                if (event.kind != CombatEventKind::weapon_fired || event.shooter != leader) continue;
                expect(event.presentation_muzzle == 1U && event.origin.z == session.unit_state(leader)->position.z,
                    "the squad leader fires from the level second barrel");
                fired = true;
            }
        }
        expect((held != invalid_entity_id) == active_level && fired == active_level,
            "only the active barrel decides both squad acquisition and fire");
    }
}

// LC-29/32, WDP-09, WPJ-43. The squad is 90 away, the active muzzle
// about 115. A grenade at speed 10 reaches 100 on level ground, at 12 it reaches 144.
void swapped_squad_lobs() {
    enum class Case { longer, short_muzzle, short_squad, turret, new_lob, direct };
    sim::InlineExecutor serial;
    for (const auto sample : {Case::longer, Case::short_muzzle, Case::short_squad, Case::turret, Case::new_lob, Case::direct}) {
        const bool shorter = sample == Case::short_muzzle || sample == Case::short_squad;
        auto field = scenario(false, 2);
        auto& content = field.content;
        content.durability.profiles.front().max_hull = whole(1000);
        content.land.weapon_swaps.push_back({12, std::uint8_t{1}});
        auto& profile = content.combat.profiles.front();
        profile.projectile_selects_muzzle = true;
        auto& gun = profile.weapons.front();
        gun.muzzles = {{}, {whole(-25), {}, {}}};
        if (sample == Case::short_squad) {
            // Invert the two origins. The muzzle reaches but the squad cannot.
            field.setup.units.back().position.x = whole(215);
            gun.muzzles.back().x = whole(25);
        }
        gun.cone_width = whole(180);
        gun.cone_height = whole(5);
        gun.shot->speed = whole(shorter ? 12 : 10);
        gun.shot->max_travel = whole(130);
        auto& first = gun.shot->flight.emplace();
        first.kind = FlightKind::grenade;
        first.curve_distance = whole(1);
        auto& second = gun.ability_shot.emplace();
        second.speed = whole(shorter ? 10 : 12);
        second.max_travel = whole(400);
        second.damage = whole(7);
        second.damage_type = 1;
        if (sample != Case::direct) second.flight = first;
        if (sample == Case::turret || sample == Case::new_lob || sample == Case::direct) {
            // Distinguish gravity and both directions of a flight-kind swap.
            first.curve_distance = whole(2);
            if (sample == Case::new_lob) gun.shot->flight.reset();
            gun.shot->energy_per_shot = whole(1);
            gun.muzzles.front().z = whole(30);
            gun.object_turret_required = true;
            auto& turret = gun.object_turret.emplace();
            turret.pivot = gun.muzzles.back(); // pitch changes no launch coordinates
            turret.speed = whole(90);
            turret.yaw_extent = whole(180);
            turret.pitch_extent = whole(70);
            turret.axes = {sim::math::Vec3{whole(1), {}, {}}, sim::math::Vec3{{}, whole(1), {}},
                sim::math::Vec3{{}, {}, whole(1)}};
        }
        auto session = take(TacticalSession::create(field.setup, content));
        const auto leader = session.land_movement()->members().front().object;
        bool acquired = false, fired = false;
        for (int tick = 0; tick < 60 && !fired; ++tick) {
            const auto frame = take(session.step(serial));
            const auto combat = session.combat_state(leader);
            acquired |= combat->attack_target != invalid_entity_id;
            for (const auto& event : frame.snapshot->combat_events()) {
                if (event.kind != CombatEventKind::weapon_fired || event.shooter != leader) continue;
                fired = true;
                expect(event.presentation_muzzle == 1U && (event.outcome & fired_ability_shot)
                    && event.origin.x < session.unit_state(leader)->position.x
                    && event.origin.z == session.unit_state(leader)->position.z,
                    "the squad fires the second projectile from the rear level marker");
                const auto& turret = combat->weapons.front().turret;
                if (sample == Case::turret || sample == Case::new_lob)
                    expect(turret && turret->ready && turret->pitch < whole(-60) && turret->pitch > whole(-67),
                        "the turret points up the active 115-unit lob");
                if (sample == Case::direct)
                    expect(turret && turret->ready && turret->pitch == Fixed{} && event.launch.z == Fixed{},
                        "a direct second projectile drops the first slot's grenade pitch");
                else expect(event.launch.z > Fixed::from_raw(Fixed::scale * 4 / 5),
                    "the active grenade leaves on the steep arc");
                const auto shots = session.projectiles();
                expect(std::any_of(shots.begin(), shots.end(), [&](const auto& shot) {
                    return shot.shooter == leader && shot.profile_key && shot.profile_key->kind == ProjectileProfileKind::ability
                        && shot.damage == second.damage && shot.max_travel >= second.max_travel
                        && shot.speed > whole(11) && shot.speed < whole(13)
                        && (second.flight ? shot.flight && shot.flight->profile == *second.flight : !shot.flight);
                }), "the launched projectile keeps the selected speed, travel, damage and flight");
            }
        }
        expect(acquired == !shorter && fired == acquired,
            "the active projectile must reach from both the squad and its own muzzle");
    }
}

void land_flare_discharge() {
    sim::InlineExecutor serial;
    for (const bool within : {false, true}) {
        auto field = scenario(true, 1);
        auto& content = field.content;
        content.durability.profiles.front().max_shields = whole(10);
        for (auto& gun : content.combat.profiles) gun.weapons.clear();
        content.land.ability_effects = make_land_ability_effects();
        auto& actor = content.abilities.profiles.emplace_back();
        actor.type_id = 12;
        auto& row = actor.abilities.emplace_back();
        row.kind = AbilityKind::shield_flare;
        row.gui_activated_ability_name = "pulse";
        row.shield_flare = ShieldFlareProfile{whole(within ? 120 : 40), whole(9), {}};
        row.expiration_frames = 3;
        row.recharge_at_activation = true;
        row.recharge_frames = 20;
        auto duel = take(TacticalSession::create(field.setup, content));
        const auto victim = duel.land_movement()->members().front().object;
        const auto shooter = duel.land_movement()->members().back().object;
        must(duel.submit({{0, 2, 1}, {2}, AbilityPayload{row.kind}}));
        for (unsigned tick = 0; tick < 3; ++tick) take(duel.step(serial));
        expect(duel.durability_state(shooter)->shields == whole(10) && duel.durability_state(victim)->hull == whole(48),
            "flare delays shield drain and damage");
        duel = restore(duel, content, serial);
        take(duel.step(serial));
        const auto held = duel.ability_state(shooter)->slots.front();
        expect(!held.active && held.ready_tick == 20 && duel.durability_state(shooter)->shields == Fixed{}
            && duel.durability_state(victim)->hull == whole(within ? 39 : 48),
            "flare recharges at activation and discharges only inside the radius");
    }
}

// WLAB-11 with DG-08, DG-13, DG-15: a flare empties the shield as damage does. The shield is held at the depletion cap
// until the disable time has passed, then recharges at its own rate. A flare during the effect does not restart it.
void land_flare_depletion() {
    sim::InlineExecutor serial;
    platform::ThreadWorkerAdapter four(4);
    const auto cap = Fixed::from_ratio(1, 4).value();
    constexpr int discharge = 3, turn = 30, delay = 150, second = 60;
    for (const bool again : {false, true}) {
        auto field = scenario(true, 1);
        auto& content = field.content;
        auto& rules = *content.durability.damage;
        rules.shield_recharge_frames = turn;
        rules.depleted_disable_seconds = whole(5); rules.depleted_regen_cap = cap;
        auto& body = content.durability.profiles.front();
        body.max_shields = whole(40); body.shield_refresh = whole(2);
        for (auto& gun : content.combat.profiles) gun.weapons.clear();
        content.land.ability_effects = make_land_ability_effects();
        auto& actor = content.abilities.profiles.emplace_back();
        actor.type_id = 12;
        auto& row = actor.abilities.emplace_back();
        row.kind = AbilityKind::shield_flare;
        row.gui_activated_ability_name = "pulse";
        row.shield_flare = ShieldFlareProfile{whole(40), whole(9), {}};
        row.expiration_frames = discharge;
        row.recharge_at_activation = true;
        row.recharge_frames = 20;
        struct Run { std::vector<std::pair<int, Fixed>> gains; int emptied{}; Bytes saved; };
        const auto run = [&](const sim::PartitionExecutor& workers, const int resume) {
            auto duel = take(TacticalSession::create(field.setup, content));
            const auto shooter = duel.land_movement()->members().back().object;
            must(duel.submit({{0, 2, 1}, {2}, AbilityPayload{AbilityKind::shield_flare}}));
            Run result;
            Fixed before = whole(40);
            for (int tick = 0; tick < 300; ++tick) {
                if (tick == second && again) must(duel.submit({{second, 2, 2}, {2}, AbilityPayload{AbilityKind::shield_flare}}));
                if (tick == resume) duel = restore(duel, content, workers);
                take(duel.step(workers));
                if (tick == 0) {
                    const auto heard = duel.snapshot()->land_cues();
                    expect(heard.size() == 1 && heard.front().moment == LandAbilityCue::Moment::activated && heard.front().object == shooter
                        && heard.front().kind == AbilityKind::shield_flare, "WLAB-85: the flare sounds on its carrier as the charge starts");
                }
                const auto state = duel.durability_state(shooter);
                if (state->shields > before) result.gains.emplace_back(tick, Fixed::from_raw(state->shields.raw() - before.raw()));
                if (state->shields < before) {
                    ++result.emptied;
                    expect(state->shields == Fixed{} && state->depleted_frame == std::optional<std::uint64_t>(discharge),
                        "DG-08: the first flare starts the depletion effect and a second one keeps its start");
                }
                before = state->shields;
            }
            result.saved = save(duel);
            return result;
        };
        const auto flared = run(serial, -1);
        expect(flared.emptied == (again ? 2 : 1), "each flare empties the shield once");
        std::vector<int> held, full;
        for (const auto& [tick, gain] : flared.gains) {
            const bool waiting = tick < discharge + delay;
            expect(gain == (waiting ? cap : whole(2)),
                waiting ? "DG-15: a flared shield comes back only to the depletion cap while the effect runs"
                        : "DG-13: after the depletion delay it gains its authored refresh");
            (waiting ? held : full).push_back(tick);
        }
        expect(held.size() == (again ? 2U : 1U), "the cap is reached once after each flare");
        expect(full.size() >= 4 && full.front() < discharge + delay + turn, "the first full gain is the first turn after the delay");
        for (std::size_t i = 1; i < full.size(); ++i)
            expect(full[i] - full[i - 1] == turn, "and later gains keep the unit's own schedule");
        expect(run(serial, 100).saved == flared.saved, "a save during the depletion effect keeps its end");
        expect(run(four, -1).saved == flared.saved, "a flared shield recharges the same on four workers");
    }
}

// WLAB-11 with DG-08: the shield is emptied while the flare charges. The discharge still sets it to zero, which starts a
// new depletion effect only when the first one has ended, and deals no damage.
void land_flare_empty_shield() {
    sim::InlineExecutor serial;
    constexpr int emptied = 5, discharge = 40;
    for (const int delay : {15, 60}) {
        auto field = scenario(true, 1);
        auto& content = field.content;
        auto& rules = *content.durability.damage;
        rules.shield_recharge_frames = 100000; // a recharge turn also sets the shield, so keep it out of the charge
        rules.depleted_disable_seconds = Fixed::from_ratio(delay, 30).value();
        content.durability.profiles.front().max_shields = whole(40);
        for (auto& gun : content.combat.profiles) gun.weapons.clear();
        content.land.ability_effects = make_land_ability_effects();
        auto& actor = content.abilities.profiles.emplace_back();
        actor.type_id = 12;
        auto& row = actor.abilities.emplace_back();
        row.kind = AbilityKind::shield_flare;
        row.gui_activated_ability_name = "pulse";
        row.shield_flare = ShieldFlareProfile{whole(120), whole(9), {}};
        row.expiration_frames = discharge;
        row.recharge_at_activation = true;
        row.recharge_frames = 20;
        auto duel = take(TacticalSession::create(field.setup, content));
        const auto victim = duel.land_movement()->members().front().object;
        const auto shooter = duel.land_movement()->members().back().object;
        must(duel.submit({{0, 2, 1}, {2}, AbilityPayload{AbilityKind::shield_flare}}));
        for (int tick = 0; tick <= discharge; ++tick) {
            if (tick == emptied) must(duel.submit({{emptied, 2, 2}, {shooter}, DamagePayload{whole(40)}}));
            take(duel.step(serial));
            if (tick < emptied) continue;
            const auto state = duel.durability_state(shooter);
            const auto start = static_cast<std::uint64_t>(tick == discharge && delay == 15 ? discharge : emptied);
            expect(state->shields == Fixed{} && state->depleted_frame == std::optional<std::uint64_t>(start),
                "DG-08: a flare on an empty shield starts a new depletion effect only after the old one has ended");
        }
        expect(!duel.ability_state(shooter)->slots.front().active && duel.durability_state(victim)->hull == whole(48),
            "WLAB-11: a flare with no shield left deals no damage");
    }
}

// `squad`: the mode names a handler with a target filter, and the order names the victim's squad.
void land_targeted_fire(const bool area, const bool squad = false) {
    sim::InlineExecutor serial;
    auto field = scenario(true, 1);
    auto& content = field.content;
    auto& gun = content.combat.profiles.front().weapons.front();
    // The scenario otherwise starts with up to 30 frames of random spawn delay.
    // These ten-frame modes exercise a ready gun, including the first pulse.
    gun.min_recharge_hundredths = gun.max_recharge_hundredths = 0;
    gun.maximum_firepower_shot = gun.shot;
    gun.maximum_firepower_shot->damage = whole(7);
    gun.barrage_shot = gun.shot;
    gun.barrage_shot->damage = whole(9);
    content.combat.profiles.back().weapons.clear();
    content.land.ability_effects = make_land_ability_effects();
    auto& actor = content.abilities.profiles.emplace_back();
    actor.type_id = 12;
    actor.abilities.resize(2);
    auto& focus = actor.abilities[0];
    focus.kind = AbilityKind::maximum_firepower;
    focus.modifiers.weapon_delay = {};
    focus.modifiers.allow_target_diminishing_firepower = false;
    if (!area) content.durability.profiles.front().allow_diminishing_firepower = true;
    if (squad) {
        focus.gui_activated_ability_name = "Focus";
        SpecialAbilityProfile handler;
        handler.name = "Focus";
        handler.kind = SpecialAbilityKind::maximum_firepower;
        handler.filter.applicable_categories = ~0ULL;
        actor.special.push_back(handler);
    }
    actor.abilities[1].kind = AbilityKind::barrage;
    actor.abilities[1].barrage_target_type = 33;
    for (auto& mode : actor.abilities) {
        mode.expiration_frames = 10;
        mode.recharge_frames = 20;
    }
    const auto active = area ? 1U : 0U;
    const auto& row = actor.abilities[active];
    auto duel = take(TacticalSession::create(field.setup, content));
    const auto victim = duel.land_movement()->members().front().object;
    const auto shooter = duel.land_movement()->members().back().object;
    const auto point = duel.unit_state(victim)->position;
    if (area) must(duel.submit({{0, 2, 1}, {2}, AreaAbilityPayload{row.kind, point}}));
    else must(duel.submit({{0, 2, 1}, {2}, AbilityPayload{row.kind, AbilityAction::activate, squad ? EntityId{1} : victim}}));
    const auto check_shots = [&] {
        bool found = false;
        for (const auto& shot : duel.projectiles()) {
            if (shot.shooter != shooter) continue;
            expect(shot.damage == whole(area ? 9 : 7) && shot.target == (area ? invalid_entity_id : victim)
                    && !shot.allow_diminishing_firepower && shot.profile_key
                    && shot.profile_key->kind == (area ? ProjectileProfileKind::barrage : ProjectileProfileKind::maximum_firepower),
                "only the active mode selects the projectile and its retained key");
            found = true;
        }
        return found;
    };
    bool restored = false;
    for (unsigned tick = 0; tick <= 10; ++tick) {
        take(duel.step(serial));
        if (tick < 10 && check_shots() && !restored) {
            duel = restore(duel, content, serial);
            const auto held = duel.ability_state(shooter)->slots[active];
            expect(held.active && (area ? held.position == point : held.target == (squad ? EntityId{1} : victim)), "active aim survives a checkpoint");
            expect(check_shots(), "the active mode's shot survives a checkpoint");
            restored = true;
        }
    }
    const auto state = duel.ability_state(shooter);
    expect(restored, area ? "barrage fires its override at the point" : "maximum firepower fires its override at the victim");
    expect(state && !state->slots[active].active && state->slots[active].ready_tick == 30
        && state->slots[active].target == invalid_entity_id && !state->slots[active].position,
        area ? "barrage releases its point and recharges" : "maximum firepower releases its target and recharges");
}

// WLAB-37: the mode keeps the squad the order names, so it goes on to the next member when one dies.
void maximum_firepower_follows_squad() {
    sim::InlineExecutor serial;
    auto field = scenario(false, 2);
    auto& content = field.content;
    auto& gun = content.combat.profiles.front().weapons.front();
    gun.min_recharge_hundredths = gun.max_recharge_hundredths = 0;
    gun.maximum_firepower_shot = gun.shot;
    gun.maximum_firepower_shot->damage = whole(7);
    gun.shot->damage = Fixed::from_ratio(1, 100).value(); // the victims' return fire kills nobody
    field.setup.units.back().position.y = whole(150);      // both shooters are nearest to the same victim
    content.land.ability_effects = make_land_ability_effects();
    auto& actor = content.abilities.profiles.emplace_back();
    actor.type_id = 12;
    auto& focus = actor.abilities.emplace_back();
    focus.kind = AbilityKind::maximum_firepower;
    focus.expiration_frames = 300;
    focus.recharge_frames = 20;
    focus.gui_activated_ability_name = "Focus";
    SpecialAbilityProfile handler;
    handler.name = "Focus";
    handler.kind = SpecialAbilityKind::maximum_firepower;
    handler.filter.applicable_categories = ~0ULL;
    actor.special.push_back(handler);
    auto duel = take(TacticalSession::create(field.setup, content));
    must(duel.submit({{0, 2, 1}, {2}, AbilityPayload{focus.kind, AbilityAction::activate, 1}}));
    std::map<sim::EntityId, std::set<sim::EntityId>> aimed; // by shooter
    bool followed = false;
    for (unsigned tick = 0; tick < 300 && !followed; ++tick) {
        take(duel.step(serial));
        for (const auto& shot : duel.projectiles())
            if (shot.profile_key && shot.profile_key->kind == ProjectileProfileKind::maximum_firepower
                && duel.unit_state(shot.shooter) && duel.unit_state(shot.shooter)->owner == 2) {
                auto& targets = aimed[shot.shooter];
                targets.insert(shot.target);
                followed |= targets.size() == 2;
            }
        if (tick == 0) expect(duel.ability_state(duel.land_movement()->members().back().object)->slots.front().target == 1,
            "WLAB-37: the slot keeps the squad the order names");
    }
    expect(followed, "WLAB-37: one shooter's special shots go on to the second member after the first dies");
}

enum class BarrageSpread { ability, unit, projectile, absent };

void land_barrage_pulses(BarrageSpread spread, bool partly_spent) {
    sim::InlineExecutor serial;
    auto field = scenario(true, 1);
    auto& content = field.content;
    auto& tank = content.combat.profiles.back();
    auto& gun = tank.weapons.front();
    gun.min_recharge_hundredths = gun.max_recharge_hundredths = 200;
    gun.pulse_count = 4;
    gun.pulse_delay_frames = 6;
    gun.barrage_shot = gun.shot;
    content.combat.profiles.front().weapons.clear();
    content.land.ability_effects = make_land_ability_effects();
    auto& actor = content.abilities.profiles.emplace_back();
    actor.type_id = 22;
    auto& mode = actor.abilities.emplace_back();
    mode.kind = AbilityKind::barrage;
    mode.barrage_target_type = 12;
    mode.modifiers.fire_rate = Fixed::from_ratio(5, 2).value();
    mode.expiration_frames = 300;
    mode.recharge_frames = 20;
    if (spread == BarrageSpread::ability) mode.fixed_inaccuracy = whole(75);
    if (spread == BarrageSpread::unit) tank.fire_inaccuracy_fixed_radius = whole(12);
    if (spread == BarrageSpread::projectile) gun.barrage_shot->inaccuracy.push_back({1, whole(12)});
    const auto point = sim::math::Vec3{whole(250), whole(100), {}};
    auto duel = take(TacticalSession::create(field.setup, content));
    const auto shooter = duel.land_movement()->members().front().object;
    unsigned tick = 0;
    if (partly_spent) {
        must(duel.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        while (tick < 70 && duel.combat_state(shooter)->weapons.front().pulses_left == 4) {
            take(duel.step(serial));
            ++tick;
        }
        expect(duel.combat_state(shooter)->weapons.front().pulses_left == 3, "one ordinary pulse spent");
    }
    must(duel.submit({{tick, 1, 2}, {1}, AreaAbilityPayload{mode.kind, point}}));
    std::vector<unsigned> launches;
    bool scattered = false;
    const auto opening = partly_spent ? 3U : 4U;
    for (; tick < 160 && launches.size() < opening + 10; ++tick) {
        const auto step = take(duel.step(serial));
        for (const auto& event : step.snapshot->combat_events()) {
            if (event.kind != CombatEventKind::weapon_fired || event.shooter != shooter
                || !(event.outcome & fired_barrage_shot)) continue;
            launches.push_back(tick);
            const auto dx = std::abs(event.aim.x.raw() - point.x.raw());
            const auto dy = std::abs(event.aim.y.raw() - point.y.raw());
            const auto bound = whole(spread == BarrageSpread::ability ? 75 : spread == BarrageSpread::absent ? 0 : 12);
            expect(event.aim.z == point.z && dx <= bound.raw() && dy <= bound.raw(),
                "land barrage samples one planar radius, including unit and projectile fallbacks");
            expect(dy <= event.aim.x.raw() - whole(100).raw(), "150-unit barrage heading stays within 45 degrees");
            scattered |= dx != 0 || dy != 0;
            const auto weapon = duel.combat_state(shooter)->weapons.front();
            if (launches.size() == opening)
                expect(weapon.pulses_left == 10 && weapon.countdown >= 24 && weapon.countdown <= 28,
                    "the last opening pulse schedules a scaled recharge and ten pulses");
            else if (launches.size() < opening)
                expect(weapon.countdown == 2, "the opening pulse uses the barrage rate immediately");
        }
        if (launches.empty()) expect(!duel.ability_state(shooter)->slots.front().active, "no countdown before launch");
    }
    expect(scattered == (spread != BarrageSpread::absent), "a matching row scatters, absent radii leave exact aim");
    expect(launches.size() == opening + 10, "opening and one full sustained barrage group");
    for (std::size_t i = 1; i < launches.size(); ++i) {
        const auto gap = launches[i] - launches[i - 1];
        expect(i == opening ? gap >= 24 && gap <= 28 : gap == 2, "barrage launch spacing from first pulse");
    }
}

Scenario barrage_walker() {
    auto field = scenario(true, 1);
    auto& content = field.content;
    auto& gun = content.combat.profiles.back().weapons.front();
    gun.min_recharge_hundredths = gun.max_recharge_hundredths = 50;
    gun.barrage_shot = gun.shot;
    content.combat.profiles.front().weapons.clear();
    content.land.ability_effects = make_land_ability_effects();
    auto& actor = content.abilities.profiles.emplace_back();
    actor.type_id = 22;
    auto& mode = actor.abilities.emplace_back();
    mode.kind = AbilityKind::barrage;
    mode.barrage_target_type = 33;
    mode.fixed_inaccuracy = whole(12);
    mode.expiration_frames = 60;
    mode.recharge_frames = 20;
    gun.pulse_count = 4;
    gun.pulse_delay_frames = 6;
    mode.modifiers.fire_rate = Fixed::from_ratio(5, 2).value();
    auto& company = content.land.companies.back();
    company.company.members.front().create_team = false;
    company.company.members.front().locomotor = "WALK_LOCOMOTOR";
    auto& motion = company.members.front().walker;
    motion.pivot_rate = Fixed::from_ratio(5, 8).value();
    motion.pivot_ticks = {5, 18, 9, 9, 5, 5, 18, 9, 9, 5};
    gun.object_turret_required = true;
    auto& turret = gun.object_turret.emplace();
    turret.speed = whole(3);
    turret.yaw_extent = whole(90);
    turret.pitch_extent = whole(40);
    turret.pivot.z = whole(10);
    turret.axes = {sim::math::Vec3{whole(1), {}, {}}, sim::math::Vec3{{}, whole(1), {}}, sim::math::Vec3{{}, {}, whole(1)}};
    gun.muzzles = {{whole(8), {}, whole(10)}};
    return field;
}

enum class BarrageStart { engaged, first_step, full_speed, out_of_range };

void land_barrage_redirect(BarrageStart start_mode) {
    sim::InlineExecutor serial;
    auto field = barrage_walker();
    const bool walking = start_mode != BarrageStart::engaged;
    // Use the ten-second AT-ST window. A crossing shot may spend the
    // remaining pulses out of alignment before the next burst recharges.
    auto& mode = field.content.abilities.profiles.back().abilities.front();
    mode.expiration_frames = 300;
    auto& walker = field.content.land.companies.back().members.front();
    // LR13-17: ramp the single body's squad with it. Otherwise the squad
    // runs ahead and lag correction can keep the walker below its limit
    // until the rearward point has left weapon range.
    if (start_mode == BarrageStart::full_speed)
        walker.locomotion.walk_transition = walker.locomotion.start_clock = true;
    auto& motion = walker.walker;
    motion.frames = {30, 30, 30, 30, 0};
    motion.steps = {whole(1), whole(1), whole(1), whole(1), {}};
    // Keep the opposing squad alive through an ordinary burst and the redirect.
    field.content.durability.profiles.front().max_hull = whole(500);
    auto duel = take(TacticalSession::create(field.setup, field.content));
    const auto body = [&] { return duel.land_movement()->members().front(); };
    const auto shooter = body().object;
    const auto enemy = duel.land_movement()->members().back().object;
    const auto start = body().position;
    if (walking) must(duel.submit({{0, 1, 1}, {1}, MovePayload{{whole(300), whole(100), {}}}}));
    else must(duel.submit({{0, 1, 1}, {1}, AttackPayload{2}}));

    unsigned tick = 0;
    bool engaged = false;
    const auto ready = [&] {
        if (!walking) return engaged;
        if (start_mode == BarrageStart::out_of_range) return tick == 60;
        return body().position != start && body().speed > Fixed{}
            && (start_mode != BarrageStart::full_speed || body().speed == body().speed_limit());
    };
    while (tick < 60 && !ready()) {
        const auto step = take(duel.step(serial));
        ++tick;
        for (const auto& event : step.snapshot->combat_events())
            if (event.kind == CombatEventKind::weapon_fired && event.shooter == shooter && event.target == enemy)
                engaged = true;
    }
    testing::require(ready(),
        "issue the point order during translation or after firing at the visible enemy");
    const sim::math::Vec3 point{whole(10), whole(94), {}};
    const auto at_order = body().position;
    must(duel.submit({{tick, 1, 2}, {1}, AreaAbilityPayload{AbilityKind::barrage, point}}));
    if (start_mode == BarrageStart::out_of_range) {
        const auto reach = field.content.combat.profiles.back().max_attack_distance.value();
        const auto in_range = [&] { return within_range({body().position.x, body().position.y, {}}, point, reach, RangeMetric::planar); };
        testing::require(!in_range(), "the late point starts outside the scout's reach");
        for (unsigned elapsed = 0; elapsed < 300; ++elapsed, ++tick) {
            const auto step = take(duel.step(serial));
            const auto slot = duel.ability_state(shooter)->slots.front();
            expect(step.diagnostics.empty() && slot.position == point, "the late order keeps its original mark");
            if (slot.active) {
                expect(slot.started_tick == tick && in_range() && body().position.x < at_order.x && body().speed == Fixed{},
                    "the scout reverses and plants within range before the first launch");
                return;
            }
            if (!elapsed) {
                duel = restore(duel, field.content, serial);
                auto stopped = restore(duel, field.content, serial);
                must(stopped.submit({{tick + 1, 1, 3}, {1}, StopPayload{}}));
                take(stopped.step(serial));
                const auto pending = stopped.ability_state(shooter)->slots.front();
                expect(pending.position == point && !pending.active && !pending.started_tick
                    && stopped.land_movement()->squads().front().order != LandMoveOrder::following,
                    "WLAB-35: Stop cancels the approach while the ability stays pending");
            }
        }
        expect(false, "the late point must fire after the approach");
        return;
    }
    unsigned shots = 0;
    bool pivoted = false;
    std::uint64_t expiry = 0;
    for (unsigned elapsed = 0; elapsed < 150 + mode.expiration_frames; ++elapsed, ++tick) {
        const auto step = take(duel.step(serial));
        const auto member = body();
        const auto slot = duel.ability_state(shooter)->slots.front();
        if (expiry && tick == expiry) {
            expect(!slot.active && !slot.position && slot.ready_tick > tick, "expiry releases the point and starts recharge");
            break;
        }
        expect(slot.position == point, "the rearward point survives braking, pivot and enemy acquisition");
        expect(duel.land_movement()->squads()[member.squad].position == member.position,
            "the old move leaves no forward slot to steer toward after the pivot");
        if (!elapsed) expect(step.diagnostics.empty(), "the in-range barrage order is accepted");
        if (start_mode == BarrageStart::full_speed && !elapsed) expect(member.position.x > at_order.x && !member.walker.variant,
            "a point order between footfalls keeps translating on the outgoing stride");
        const bool planted = member.speed == Fixed{} && !member.walker.variant;
        if (member.walker.pivot.clip) {
            expect(planted, "the walker plants before starting the point pivot");
            pivoted = true;
        }
        for (const auto& event : step.snapshot->combat_events()) {
            if (event.kind != CombatEventKind::weapon_fired || event.shooter != shooter) continue;
            expect(planted && pivoted && (event.outcome & fired_barrage_shot) && event.target == invalid_entity_id
                && std::abs(event.aim.x.raw() - point.x.raw()) <= whole(12).raw()
                && std::abs(event.aim.y.raw() - point.y.raw()) <= whole(12).raw(),
                "only planted barrage shots at the ordered point can follow the redirect");
            if (++shots == 1) {
                expiry = tick + mode.expiration_frames;
                expect(slot.started_tick == tick && slot.expires_tick == expiry, "the first redirected shot starts the timer");
            }
        }
        expect(slot.active == (shots != 0), "the pending order spends no duration before firing");
        if (!elapsed) duel = restore(duel, field.content, serial);
    }
    expect(expiry && tick == expiry && shots >= 4, walking
        ? "a walking order sustains point fire through expiry"
        : "an engaged walker sustains point fire through expiry");
}

void land_barrage_turret_crossing() {
    sim::InlineExecutor serial;
    auto field = barrage_walker();
    auto& content = field.content;
    auto duel = take(TacticalSession::create(field.setup, content));
    const auto body = [&] { return duel.land_movement()->members().front(); };
    const auto initial = body();
    const auto shooter = initial.object;
    const sim::math::Vec3 point{whole(10), whole(94), {}};
    must(duel.submit({{0, 1, 1}, {1}, AreaAbilityPayload{AbilityKind::barrage, point}}));
    unsigned launches = 0;
    unsigned first = 0;
    for (unsigned tick = 0; tick < 36; ++tick) {
        const auto step = take(duel.step(serial));
        const auto weapon = duel.combat_state(shooter)->weapons.front();
        expect(body().position == initial.position, "a rearward point never translates the walker");
        if (tick < 2) expect(!body().walker.pivot.clip, "a new point admits the planted walker before its opening");
        if (tick == 2) expect(body().walker.pivot.clip != 0, "turn admission releases the opening");
        for (const auto& event : step.snapshot->combat_events()) {
            if (event.kind != CombatEventKind::weapon_fired || event.shooter != shooter) continue;
            if (++launches == 1) first = tick;
            expect(weapon.turret && weapon.turret->ready && body().walker.pivot.clip,
                "a traversing turret fires on alignment before its legs finish");
            expect(weapon.pulses_left == 3 && weapon.countdown == 2,
                "a crossing shot starts a real burst instead of skipping its untried pulses");
        }
        if (!launches) {
            expect(!weapon.turret || !weapon.turret->ready || weapon.countdown != 0,
                "a loaded gun does not wait past its first lock");
            expect(!duel.ability_state(shooter)->slots.front().active, "pivot time does not consume the barrage");
        } else if (tick == first + 2) {
            expect(weapon.pulses_left == 2 && weapon.turret && !weapon.turret->ready,
                "the next pulse is spent while the turret has lost alignment");
            duel = restore(duel, content, serial);
        }
    }
    expect(launches == 1, "one isolated shot while crossing the rear bearing");
    // Command zero is processed by the first step. Count completed samples,
    // just as the capture counts them from the click to the projectile.
    expect(first + 1 == 28 || first + 1 == 29, "a rearward turret opens in 28 to 29 samples");
}

// WLEN-19, DG-24: without weather a land shot scatters within the authored radius, not twice it as in space.
void land_scatter_uses_authored_inaccuracy() {
    sim::InlineExecutor serial;
    struct Shot { sim::math::Vec3 muzzle, aim; };
    const auto first_shot = [&](const std::uint64_t seed, const bool fixed, const bool scattered) {
        auto field = scenario(true, 1);
        field.setup.seed = seed;
        auto& tank = field.content.combat.profiles.back();
        if (scattered && fixed) tank.fire_inaccuracy_fixed_radius = whole(12);
        if (scattered && !fixed) tank.weapons.front().shot->inaccuracy.push_back({1, whole(12)});
        field.content.combat.profiles.front().weapons.clear();
        auto duel = take(TacticalSession::create(field.setup, field.content));
        const auto shooter = duel.land_movement()->members().front().object;
        must(duel.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        for (unsigned tick = 0; tick < 120; ++tick)
            for (const auto& event : take(duel.step(serial)).snapshot->combat_events())
                if (event.kind == CombatEventKind::weapon_fired && event.shooter == shooter)
                    return std::optional{Shot{event.origin, event.aim}};
        return std::optional<Shot>{};
    };
    const auto real = [](const Fixed value) { return static_cast<double>(value.raw()) / Fixed::scale; };
    for (const bool fixed : {true, false}) {
        double widest = 0;
        bool within = true, fired = true;
        for (std::uint64_t seed = 1; seed <= 8; ++seed) {
            const auto exact = first_shot(seed, fixed, false);
            const auto shot = first_shot(seed, fixed, true);
            if (!exact || !shot) { fired = false; continue; }
            const auto dx = real(exact->aim.x) - real(exact->muzzle.x);
            const auto dy = real(exact->aim.y) - real(exact->muzzle.y);
            const auto dz = real(exact->aim.z) - real(exact->muzzle.z);
            const auto radius = fixed ? 12.0 : std::sqrt(dx * dx + dy * dy + dz * dz) * 12 / 150;
            for (const auto offset : {real(shot->aim.x) - real(exact->aim.x), real(shot->aim.y) - real(exact->aim.y),
                     real(shot->aim.z) - real(exact->aim.z)}) {
                within &= std::abs(offset) <= radius + 1e-6;
                widest = std::max(widest, std::abs(offset) / radius);
            }
        }
        expect(fired, "every seed fires a first shot");
        expect(within, fixed ? "a land fixed radius scatters within the authored radius"
                             : "a land inaccuracy row scatters within distance x authored distance / range");
        expect(widest > 0.5, "the land shot still scatters across the authored radius");
    }
}

void land_barrage_pivot(bool walker = false, bool aligned = false) {
    sim::InlineExecutor serial;
    auto field = scenario(true, 1);
    auto& content = field.content;
    auto& gun = content.combat.profiles.back().weapons.front();
    gun.min_recharge_hundredths = gun.max_recharge_hundredths = walker && !aligned ? 70 : 0;
    gun.barrage_shot = gun.shot;
    content.combat.profiles.front().weapons.clear();
    content.land.ability_effects = make_land_ability_effects();
    auto& actor = content.abilities.profiles.emplace_back();
    actor.type_id = 22;
    auto& mode = actor.abilities.emplace_back();
    mode.kind = AbilityKind::barrage;
    mode.barrage_target_type = 33;
    mode.fixed_inaccuracy = whole(12);
    mode.expiration_frames = 60;
    mode.recharge_frames = 20;
    if (walker) {
        gun.pulse_count = 4;
        gun.pulse_delay_frames = 6;
        mode.modifiers.fire_rate = Fixed::from_ratio(5, 2).value();
        auto& company = content.land.companies.back();
        company.company.members.front().create_team = false;
        company.company.members.front().locomotor = "WALK_LOCOMOTOR";
        auto& motion = company.members.front().walker;
        motion.pivot_rate = Fixed::from_ratio(1, 2).value();
        motion.pivot_ticks = {3, 16, 16, 16, 4, 3, 16, 16, 16, 4};
    }
    auto duel = take(TacticalSession::create(field.setup, content));
    const auto body = [&] { return duel.land_movement()->members().front(); };
    const auto initial = body();
    const auto shooter = initial.object;
    const auto recharge = duel.combat_state(shooter)->weapons.front().countdown;
    const auto point = aligned ? sim::math::Vec3{whole(200), whole(101), {}}
        : walker ? sim::math::Vec3{whole(100), whole(200), {}} : sim::math::Vec3{whole(40), whole(160), {}};
    must(duel.submit({{0, 1, 1}, {1}, AreaAbilityPayload{mode.kind, point}}));
    bool fired = false;
    for (unsigned tick = 0; tick < 25; ++tick) {
        const auto step = take(duel.step(serial));
        if (walker && aligned && tick == 0)
            expect(!body().walker.pivot.clip, "a bearing inside one turn increment needs no opening or exit clip");
        if (walker && !aligned && tick < 23) {
            const auto remaining = recharge > tick ? recharge - tick - 1 : 0;
            expect(duel.combat_state(shooter)->weapons.front().countdown == remaining,
                "recharge advances while the walker aims");
            const auto part = tick < 3 ? 1 : tick < 19 ? 2 : 5;
            expect(body().walker.pivot.clip == part && body().position == initial.position,
                "the stationary barrage uses the walker's opening, step and exit");
            expect(!duel.ability_state(shooter)->slots.front().active, "no barrage timer during the leg exit");
        }
        if (tick == 0 && !aligned) {
            if (!walker) expect(body().facing > initial.facing && body().position == initial.position,
                "barrage takes the short left pivot");
            expect(!duel.ability_state(shooter)->slots.front().active, "pivot precedes barrage countdown");
            bool marked = false;
            for (const auto& unit : step.snapshot->instances()) if (unit.entity_id == shooter)
                for (const auto& status : unit.abilities)
                    if (status.kind == AbilityKind::barrage) marked = status.active && status.total_frames == 0;
            expect(marked, "a pending barrage is marked and cancellable without a countdown");
        }
        for (const auto& event : step.snapshot->combat_events()) {
            if (event.kind != CombatEventKind::weapon_fired || event.shooter != shooter) continue;
            if (!walker) expect(body().facing == Fixed::from_ratio(3, 8).value(), "no shot until facing the point");
            else expect(!body().walker.pivot.clip && (aligned ? fired || tick <= 1 : tick >= 23),
                "a walker releases fire only after the authored exit, with no delay on an aligned order");
            if (walker && !fired) {
                const auto weapon = duel.combat_state(shooter)->weapons.front();
                if (aligned) expect(weapon.pulses_left == 3 && weapon.countdown == 2,
                    "an aligned walker fires the ordinary opening train");
                else expect(weapon.pulses_left == 3 && weapon.countdown == 2,
                    "a fixed gun that waited for the exit still has its other opening pulses");
            }
            if (!fired) expect(duel.ability_state(shooter)->slots.front().started_tick == tick,
                "the first successful shot starts the countdown");
            expect(event.aim.z == point.z, "land barrage spread stays on the target plane");
            fired = true;
        }
        if (tick == 1 || (walker && !aligned && tick == 20)) duel = restore(duel, content, serial);
    }
    expect(fired && body().position == initial.position, "barrage fires after pivot without walking");
    must(duel.submit({{25, 1, 2}, {1}, MovePayload{{whole(300), whole(100), {}}}}));
    take(duel.step(serial));
    const auto ended = duel.ability_state(shooter)->slots.front();
    expect(!ended.active && !ended.position && ended.ready_tick > 25 && ended.ready_tick < 45, "accepted move immediately cancels barrage");
}

void land_muzzle_origins() {
    auto input = scenario(true, 1);
    auto& weapon = input.content.combat.profiles.back().weapons.front();
    weapon.muzzles = {{{}, {}, whole(6)}, {{}, {}, whole(7)}};
    auto session = take(TacticalSession::create(input.setup, input.content));
    const auto shooter = session.land_movement()->members().front().object;
    must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    sim::InlineExecutor executor;
    std::size_t fired = 0;
    for (int tick = 0; tick < 100 && fired < 2; ++tick) {
        const auto frame = take(session.step(executor));
        for (const auto& event : frame.snapshot->combat_events()) {
            if (event.kind != CombatEventKind::weapon_fired || event.shooter != shooter) continue;
            const auto body = session.unit_state(shooter);
            expect(body && event.origin.z.raw() - body->position.z.raw() == weapon.muzzles[fired % 2].z.raw(),
                "the land object's shots leave its two authored muzzles in order");
            expect(event.presentation_muzzle == fired % 2, "the view receives the same barrel the simulation selected");
            ++fired;
        }
    }
    expect(fired >= 2, "the land muzzle witness fired both barrels");

    weapon.muzzles.clear();
    input.content.combat.profiles.back().ranged_target_z_adjust = whole(9);
    auto unmarked = take(TacticalSession::create(input.setup, input.content));
    must(unmarked.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    for (int tick = 0; tick < 100; ++tick) {
        const auto frame = take(unmarked.step(executor));
        for (const auto& event : frame.snapshot->combat_events()) {
            if (event.kind != CombatEventKind::weapon_fired || event.shooter != shooter) continue;
            const auto body = unmarked.unit_state(shooter);
            expect(body && !event.presentation_muzzle && event.origin.z.raw() - body->position.z.raw() == whole(9).raw(),
                "a missing muzzle uses the shooter's ranged target height");
            return;
        }
    }
    expect(false, "the unmarked gun fired");
}

void land_marker_frames() {
    using Rig = LandWeaponAnimation;
    using sim::math::Vec3;
    const auto key = [](int x, int z = 0) {
        return Rig::Key{{whole(x), {}, whole(z)}, {whole(1), whole(1), whole(1)}, sim::math::identity_quat()};
    };
    auto rig = std::make_shared<Rig>();
    rig->root = sim::math::identity_matrix();
    rig->scale = whole(1);
    rig->parents = {2, 2, Rig::absent};
    rig->muzzles = {0, 1};
    rig->turret = 2;
    rig->mounts.resize(2);
    rig->mounts[0].a = 0;
    rig->mounts[0].b = 1;
    auto& attached = rig->mounts[1];
    attached.socket = 2;
    attached.bind = sim::math::identity_matrix();
    attached.bind.rows[0][3] = whole(4);
    auto& idle = rig->clips[Rig::idle];
    idle.frames = 1;
    idle.fps = whole(30);
    idle.tracks.resize(3);
    idle.tracks[0].keys = {key(1)};
    idle.tracks[1].keys = {key(2)};
    idle.tracks[2].keys = {key(2)};
    auto& move = rig->clips[Rig::move];
    move = idle;
    move.tracks[2].keys = {key(10)};
    rig->overlay = true;
    auto& layer = rig->clips[Rig::attack];
    layer = idle;
    layer.frames = 8;
    layer.tracks[0].keys = {key(1), key(1, 1), key(1, 2), key(1, 3), key(1, 4), key(1, 5), key(1, 6), key(1, 7)};
    layer.tracks[2].base = true;
    CombatProfile profile;
    profile.land_rig.data = std::move(rig);
    CombatState state;
    detail::CombatWorld world;
    detail::CombatUnit body;
    body.profile = &profile;
    body.combat = &state;
    LandWeaponClock clock;
    clock.clip = Rig::move;
    clock.blend = Fixed::from_ratio(1, 4).value();
    body.weapon_clock = &clock;
    detail::combat_detail::UnitCombat gun(world, body);
    WeaponProfile weapon;
    weapon.hardpoint = 0;
    expect(gun.land_weapon_point(weapon, 0, false, {}, {}, {}) == Vec3{{}, whole(9), {}}
        && gun.land_weapon_point(weapon, 0, true, {}, {}, {}) == Vec3{{}, whole(10), {}},
        "hardpoint endpoints share the locally blended chassis");
    weapon.hardpoint = 1;
    expect(gun.land_weapon_point(weapon, 0, false, {{}, whole(5), {}}, {}, {}) == Vec3{{}, whole(9), {}},
        "attached gun offset follows the animated socket once");
    weapon.hardpoint = object_weapon;
    const auto turned = gun.land_weapon_point(weapon, 0, false, {}, whole(90), {});
    expect(std::abs(turned.x.raw() + Fixed::scale) < 32 && std::abs(turned.y.raw() - 8 * Fixed::scale) < 32,
        "the turret turns the selected muzzle about its animated pivot");
    world.frame = clock.last_shot = 7;
    expect(gun.land_weapon_point(weapon, 0, false, {}, {}, {}) == Vec3{{}, whole(9), whole(3)},
        "the previous shot supplies layer frame three and preserves the marked parent");
    ++world.frame;
    expect(gun.land_weapon_point(weapon, 0, false, {}, {}, {}) == Vec3{{}, whole(9), whole(6)},
        "a two-tick burst samples frame six before recoil restarts");
    ++world.frame;
    clock.roll = whole(90);
    const auto banked = gun.land_weapon_point(weapon, 0, false, {}, {}, {});
    expect(std::abs(banked.y.raw()) < 128 && std::abs(banked.z.raw() - 9 * Fixed::scale) < 128,
        "flight bank rotates the live shot after the firing layer expires");
}

// Compare the land scan, opportunity scan and actual weapon service on the
// same frozen input. No movement snapping or soft radius at these boundaries.
void posed_land_admission() {
    using Rig = LandWeaponAnimation;
    using detail::combat_detail::UnitCombat;
    auto input = scenario(true, 1);
    auto& host = input.content.combat.profiles.back();
    auto& weapon = host.weapons.front();
    const std::array<SnapshotPlayer, 2> players{{{1, 1, false, false}, {2, 2, false, false}}};
    detail::CombatWorld world;
    world.relationships = players;
    world.table = &input.content.combat;
    auto& target = world.units.emplace_back();
    target.id = 2;
    target.owner = 2;
    target.team = 2;
    target.visible_to = 1;
    target.profile = &input.content.combat.profiles.front();
    target.transform = sim::math::identity_matrix();
    CombatState state;
    state.attack_target = target.id;
    state.weapons.resize(1);
    state.weapons.front().pulses_left = weapon.pulse_count;
    detail::CombatUnit body;
    body.id = 1;
    body.owner = 1;
    body.team = 1;
    body.profile = &host;
    body.combat = &state;
    body.target_prepared = true;
    body.transform = sim::math::identity_matrix();
    const auto fires = [&]() {
        target.previous_position = target.position;
        const auto step = take(detail::step_combat(world, body, BattleDomain::land));
        return std::any_of(step.events.begin(), step.events.end(),
            [](const auto& event) { return event.kind == CombatEventKind::weapon_fired; });
    };
    weapon.shot->speed = whole(10);
    auto& grenade = weapon.shot->flight.emplace();
    grenade.kind = FlightKind::grenade;
    grenade.curve_distance = whole(1);

    // LC-32, WPJ-43. The squad is 90 away. The active barrel is 115 away at
    // zero yaw and 65 away when turned. Only the inactive shot can span 115.
    const auto plain = weapon;
    world.squad_reach = true;
    host.projectile_selects_muzzle = true;
    body.alternate_projectile = true;
    weapon.muzzles = {{}, {whole(25), {}, {}}};
    weapon.ability_shot = weapon.shot;
    weapon.shot->speed = whole(12);
    weapon.object_turret_required = true;
    auto& turret = weapon.object_turret.emplace();
    turret.axes = {sim::math::Vec3{whole(1), {}, {}}, sim::math::Vec3{{}, whole(1), {}},
        sim::math::Vec3{{}, {}, whole(1)}};
    turret.xy_only = true;
    turret.speed = whole(90);
    turret.yaw_extent = whole(180);
    CombatState empty;
    auto stateless = body;
    stateless.combat = &empty;
    target.position.x = whole(90);
    expect(UnitCombat(world, stateless).land_can_engage(target),
        "a scan without weapon state starts with the barrel facing forward");
    target.position.x = whole(-90);
    expect(!UnitCombat(world, stateless).land_can_engage(target),
        "a scan without weapon state cannot start the rear lob");
    auto& live = state.weapons.front().turret.emplace();
    expect(!UnitCombat(world, body).land_can_engage(target) && !fires(),
        "a forward barrel cannot start the lob behind it");
    live.yaw = whole(-180);
    expect(fires(), "the turned barrel can fire at the prepared target");
    expect(UnitCombat(world, body).land_can_engage(target), "the turned barrel can retain the same target");

    // Both targets are within 94 of the sideways barrel. Aligning it with
    // either one would put the other out of reach.
    live.yaw = whole(-90);
    UnitCombat preview(world, body);
    expect(preview.land_can_engage(target), "the sideways barrel can turn toward the rear");
    target.position.x = whole(90);
    expect(preview.land_can_engage(target), "the first preview leaves the barrel sideways for the next candidate");

    target.position.x = whole(-90);
    live.yaw = whole(-180);
    turret.xy_only = false;
    turret.pitch_extent = whole(90);
    expect(UnitCombat(world, body).land_can_engage(target), "the level barrel can elevate for the rear lob");
    live.pitch = whole(90);
    expect(!UnitCombat(world, body).land_can_engage(target) && !fires(),
        "a barrel pointing down cannot clear the 25-unit rise over 90 units");
    state.weapons.front().turret.reset();
    weapon = plain;
    body.alternate_projectile = false;
    host.projectile_selects_muzzle = false;
    world.squad_reach = false;

    host.ranged_target_z_adjust = whole(-10);
    target.position.x = whole(95);
    expect(!UnitCombat(world, body).land_can_engage(target) && !fires(),
        "a markerless grenade cannot clear the rise from the adjusted shooter height");
    body.fires_from_garrison = true;
    expect(UnitCombat(world, body).land_can_engage(target) && fires(),
        "the host supplies the garrison launch height");
    body.fires_from_garrison = false;
    target.position.x = whole(89);
    expect(UnitCombat(world, body).land_can_engage(target) && fires(),
        "inside the adjusted arc the markerless grenade both acquires and fires");

    weapon.shot->flight.reset();
    target.position.x = whole(50);
    weapon.cone_width = whole(90);
    weapon.cone_height = whole(5);
    host.ranged_target_z_adjust = whole(10);
    auto& victim = input.content.combat.profiles.front();
    victim.ranged_target_z_adjust = whole(10);
    expect(UnitCombat(world, body).land_can_engage(target) && fires(),
        "a markerless gun opens its cone at the adjusted launch height for both acquisition and fire");
    victim.ranged_target_z_adjust = {};
    expect(!UnitCombat(world, body).land_can_engage(target) && !fires(),
        "a target level with the hull is below the markerless gun's cone");
    body.fires_from_garrison = true;
    expect(UnitCombat(world, body).land_can_engage(target) && fires(),
        "a garrison opens the cone at its host without the occupant's adjustment");
    body.fires_from_garrison = false;

    host.ranged_target_z_adjust = {};
    weapon.hardpoint = 0;
    weapon.has_fire_b = true;
    weapon.range = whole(100);
    weapon.cone_width = whole(360);
    weapon.cone_height = whole(180);
    LandWeaponClock clock;
    body.weapon_clock = &clock;
    auto rig = std::make_shared<Rig>();
    rig->root = sim::math::identity_matrix();
    rig->scale = whole(1);
    rig->parents = {Rig::absent, Rig::absent};
    rig->mounts.resize(1);
    rig->mounts.front().a = 0;
    rig->mounts.front().b = 1;
    host.land_rig.data = rig;
    auto& idle = rig->clips[Rig::idle];
    idle.frames = 2;
    idle.fps = whole(30);
    const auto key = [](int x) {
        return Rig::Key{{{}, whole(-x), {}}, {whole(1), whole(1), whole(1)}, sim::math::identity_quat()};
    };
    idle.tracks.resize(2);
    idle.tracks[0].keys = {key(1), key(-1)};
    idle.tracks[1].keys = {key(19), key(-19)};
    for (const bool forward : {true, false}) {
        clock.cursor = forward ? Fixed{} : whole(1);
        target.position.x = whole(forward ? 105 : 95);
        UnitCombat scan(world, body);
        CombatRandom random(1, 0, body.id, 0);
        UnitCombat::Opportunity opportunity(scan, 0, random);
        OpportunityCandidate candidate;
        candidate.id = target.id;
        expect(scan.land_can_engage(target) == forward && opportunity.aim_acceptable(candidate) == forward
            && random.draws() == 0 && fires() == forward,
            "both scans and the shot measure range from the animated midpoint without a barrel draw");
    }
}

void negative_weapon_blends() {
    using Rig = LandWeaponAnimation;
    auto input = scenario(true, 1);
    input.setup.units.back().position.x = whole(600);
    auto& profile = input.content.combat.profiles.back();
    profile.land_walk_cutoff = take(Fixed::from_ratio(1, 2));
    profile.land_blend_ticks = whole(-15);
    profile.land_move_blend_ticks = whole(-15);
    auto rig = std::make_shared<Rig>();
    for (const auto kind : {Rig::idle, Rig::walk, Rig::move}) {
        rig->clips[kind].frames = 8;
        rig->clips[kind].fps = whole(30);
    }
    profile.land_rig.data = std::move(rig);
    auto session = take(TacticalSession::create(input.setup, input.content));
    const auto shooter = session.land_movement()->members().front().object;
    sim::InlineExecutor executor;
    take(session.step(executor));
    must(session.submit({{1, 1, 1}, {1}, MovePayload{{whole(300), whole(100), {}}}}));
    // Acceleration carries the member through WALKMOVE to MOVE on the same order.
    const auto checkpoint_transition = [&](Rig::Clip from, Rig::Clip to) {
        for (int tick = 0; tick < 60; ++tick) {
            take(session.step(executor));
            const auto& land = *checkpoint_detail::Access::state_for_testing(session).land;
            const auto& clock = land.combat_state.weapon_clocks.at(shooter);
            if (clock.clip != to) continue;
            expect(clock.outgoing == from && clock.blend_ticks == Fixed{} && clock.blend == Fixed{},
                "negative blend times switch immediately and save zero duration");
            session = restore(session, input.content, executor);
            return true;
        }
        return false;
    };
    expect(checkpoint_transition(Rig::idle, Rig::walk), "checkpoint the negative IdleWalkBlendTime transition");
    expect(checkpoint_transition(Rig::walk, Rig::move), "checkpoint the negative MoveBlendTime transition");
}

void standing_weapon_stance() {
    using Rig = LandWeaponAnimation;
    auto input = scenario(true, 1);
    input.content.combat.profiles.front().weapons.clear();
    auto& profile = input.content.combat.profiles.back();
    profile.weapons.front().muzzles.push_back({{}, {}, whole(1)});
    auto rig = std::make_shared<Rig>();
    rig->root = sim::math::identity_matrix();
    rig->scale = whole(1);
    rig->parents = {Rig::absent};
    rig->muzzles = {0};
    for (const auto kind : {Rig::idle, Rig::attack_idle}) {
        auto& clip = rig->clips[kind];
        clip.frames = 4;
        clip.fps = whole(30);
        clip.tracks.resize(1);
        clip.tracks.front().keys.push_back({{{}, {}, whole(kind == Rig::idle ? 1 : 9)},
            {whole(1), whole(1), whole(1)}, sim::math::identity_quat()});
    }
    profile.land_rig.data = rig;
    auto session = take(TacticalSession::create(input.setup, input.content));
    const auto shooter = session.land_movement()->members().front().object;
    must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    sim::InlineExecutor executor;
    bool fired = false;
    for (int tick = 0; tick < 100 && !fired; ++tick) {
        const auto frame = take(session.step(executor));
        for (const auto& event : frame.snapshot->combat_events()) {
            if (event.kind != CombatEventKind::weapon_fired || event.shooter != shooter) continue;
            const auto body = session.unit_state(shooter);
            expect(body && tick >= 6 && event.origin.z.raw() - body->position.z.raw() == whole(9).raw(),
                "first fire waits for the targeted stance even with no previous shot");
            fired = true;
        }
        if (tick == 4) session = restore(session, input.content, executor);
    }
    expect(fired, "a ready gun fires after the stance blend");
    LandWeaponClock clock;
    const auto advance = [&](std::uint64_t tick, bool tracking) {
        clock = session_detail::advance_weapon_clock(profile, nullptr, &clock, tick, 49, shooter, tracking);
    };
    for (std::uint64_t tick = 0; tick < 160; ++tick) advance(tick, true);
    const auto hold = clock.relax_frames;
    expect(clock.clip == Rig::attack_idle && hold >= 90 && hold <= 120 && !clock.last_shot,
        "target tracking keeps stance during a long initial cooldown");
    for (std::uint32_t i = 1; i < hold; ++i) advance(159 + i, false);
    expect(clock.clip == Rig::attack_idle && clock.relax_frames == 1, "target loss runs out the last drawn hold");
    for (std::uint32_t i = 0; i < 4; ++i) advance(159 + hold + i, false);
    expect(clock.clip == Rig::idle && clock.relax_frames == 0 && clock.blend_ticks == whole(12),
        "release at the end of the stance clip blends back to idle");
}

void land_attached_turret_frame() {
    using Rig = LandWeaponAnimation;
    using sim::math::Vec3;
    auto rig = std::make_shared<Rig>();
    rig->root = sim::math::identity_matrix();
    rig->scale = whole(2);
    rig->parents = {1, Rig::absent, Rig::absent};
    rig->turret = 1;
    rig->local_bind.assign(3, sim::math::identity_matrix());
    rig->local_bind[0].rows[1][3] = whole(-2);
    rig->local_bind[2] = rig->local_bind[0];
    rig->mounts.resize(2);
    rig->mounts[0].socket = 0;
    rig->mounts[1].socket = 2;
    for (auto& mount : rig->mounts) mount.bind = rig->local_bind[0];
    // The parent translates five asset units. Its independent quarter turn
    // also swings the child's two-unit offset from local +X to +Y.
    auto& clip = rig->clips[Rig::move];
    clip.frames = 1;
    clip.tracks.resize(3);
    const Vec3 scale{whole(1), whole(1), whole(1)};
    clip.tracks[0].keys = {Rig::Key{{{}, whole(-2), {}}, scale, sim::math::identity_quat()}};
    clip.tracks[1].keys = {Rig::Key{{whole(5), {}, {}}, scale, sim::math::identity_quat()}};
    clip.tracks[2] = clip.tracks[0];
    CombatProfile profile;
    profile.land_rig.data = std::move(rig);
    profile.weapons.resize(1);
    profile.weapons.front().object_turret.emplace();
    CombatState state;
    state.weapons.resize(1);
    state.weapons.front().turret.emplace().yaw = whole(90);
    detail::CombatWorld world;
    detail::CombatUnit body;
    body.transform = sim::math::identity_matrix();
    body.profile = &profile;
    body.combat = &state;
    LandWeaponClock clock;
    clock.clip = Rig::move;
    body.weapon_clock = &clock;
    detail::combat_detail::UnitCombat gun(world, body);
    WeaponProfile child;
    child.hardpoint = 0;
    child.cone_width = whole(5);
    child.manual_turret_required = true;
    auto& mount = child.manual_turret.emplace();
    mount.pivot = mount.coordinate_pivot = {whole(4), {}, {}};
    mount.axes = {Vec3{whole(1), {}, {}}, Vec3{{}, whole(1), {}}, Vec3{{}, {}, whole(1)}};
    mount.coordinate_axes = {mount.axes[1], Vec3{whole(-1), {}, {}}, mount.axes[2]};
    mount.yaw_extent = whole(10);
    detail::CombatUnit target;
    target.position = {{}, whole(114), {}};
    const auto desired = gun.manual_angles(child, target.position);
    expect(std::abs(desired.z.raw()) < Fixed::scale / 100 && gun.pointable(child, {}, target.position)
        && gun.hardpoint_turret_fire(child, {}, target), "a gun on an aligned parent needs no second turn");
    target.position = {whole(100), whole(14), {}};
    expect(!gun.pointable(child, {}, target.position) && !gun.hardpoint_turret_fire(child, {}, target),
        "the old bind direction is outside the moving gun's arc and firing cone");
    child.fire_a = {whole(6), {}, {}};
    child.fire_b = {whole(8), {}, {}};
    child.has_fire_b = true;
    ManualWeaponState pose;
    const auto points = gun.fire_points(child, nullptr, &pose);
    expect(std::abs(points.a.x.raw()) < 128 && std::abs(points.a.y.raw() - whole(16).raw()) < 128
        && std::abs(points.b.y.raw() - whole(18).raw()) < 128 && std::abs(points.middle.y.raw() - whole(17).raw()) < 128,
        "both muzzle endpoints and their midpoint share the turned socket exactly once");
    child.hardpoint = 1;
    expect(gun.land_attachment_point(child, mount.pivot) == mount.pivot,
        "a sibling socket outside the turning chain stays on the body");
    clock.clip = Rig::idle;
    detail::combat_detail::UnitCombat resting(world, body);
    child.hardpoint = 0;
    const auto idle = resting.land_attachment_point(child, mount.pivot);
    expect(std::abs(idle.x.raw()) < 128 && std::abs(idle.y.raw() - whole(4).raw()) < 128,
        "the parent still turns its mount without an idle clip");
    state.weapons.front().turret->pitch = whole(90);
    const auto axis = detail::combat_detail::UnitCombat(world, body).land_attachment_point(child, mount.axes[1], true);
    expect(std::abs(axis.z.raw() + Fixed::scale) < 128, "the owner pitches its local X axis before yaw");
    profile.weapons.front().object_turret->xy_only = true;
    const auto flat = detail::combat_detail::UnitCombat(world, body).land_attachment_point(child, mount.axes[1], true);
    expect(std::abs(flat.x.raw() + Fixed::scale) < 128 && flat.z == Fixed{}, "an XY-only parent applies yaw alone");
}

void animated_land_muzzles() {
    using Rig = LandWeaponAnimation;
    for (const bool indexed : {false, true}) {
        auto input = scenario(true, 1);
        auto& profile = input.content.combat.profiles.back();
        profile.projectile_selects_muzzle = indexed;
        profile.weapons.front().muzzles = {{{}, {}, whole(100)}, {{}, {}, whole(200)}};
        auto rig = std::make_shared<Rig>();
        rig->root = sim::math::identity_matrix();
        rig->scale = whole(2);
        rig->parents = {2, 2, Rig::absent};
        rig->muzzles = {0, 1};
        auto& idle = rig->clips[Rig::idle];
        idle.frames = 3;
        idle.fps = whole(30);
        idle.tracks.resize(3);
        const auto key = [](int z) {
            return Rig::Key{{{}, {}, whole(z)}, {whole(1), whole(1), whole(1)}, sim::math::identity_quat()};
        };
        idle.tracks[0].keys = {key(1)};
        idle.tracks[1].keys = {key(2)};
        idle.tracks[2].keys = {key(3), key(4), key(5)};
        profile.land_rig.data = std::move(rig);
        auto session = take(TacticalSession::create(input.setup, input.content));
        const auto shooter = session.land_movement()->members().front().object;
        must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        sim::InlineExecutor executor;
        int fired = 0;
        for (int tick = 0; tick < 100 && fired < 2; ++tick) {
            const auto frame = take(session.step(executor));
            const auto before = fired;
            for (const auto& event : frame.snapshot->combat_events()) {
                if (event.kind != CombatEventKind::weapon_fired || event.shooter != shooter) continue;
                const auto barrel = indexed ? 0 : fired % 2;
                expect(event.presentation_muzzle == static_cast<std::uint32_t>(barrel),
                    "an active projectile slot overrides cyclic barrel selection");
                const auto body = session.unit_state(shooter);
                const auto height = whole(2 * (1 + barrel + 3 + tick % 3));
                expect(body && event.origin.z.raw() - body->position.z.raw() == height.raw(),
                    "a shot samples its animated parent on the launch tick and applies model scale once");
                ++fired;
            }
            if (!before && fired) session = restore(session, input.content, executor);
        }
        expect(fired >= 2, "the running weapon pose survives a checkpoint between shots");
    }
}

// A stationary shooter facing +X. Use the same small field, command roots and target
// locomotion for synthetic and installed profiles. Only the moving case orders an attack.
void turret_contact(Scenario input, bool building, bool moving) {
    auto& land = input.content.land;
    const auto type = land.companies.back().members.front().type;
    const auto victim_type = land.companies.front().members.front().type;
    for (auto& profile : input.content.combat.profiles)
        if (profile.type_id == victim_type) profile.weapons.clear();
    input.setup.units[0].position = {whole(200), whole(300), {}};
    input.setup.units[1].position = {whole(300), whole(210), {}};
    const auto* profile = input.content.combat.find(type);
    testing::require(profile && !profile->weapons.empty(), "turret shooter needs a weapon");
    if (building) {
        land.companies.pop_back();
        input.setup.units[0].type_id = type;
        land.static_objects.push_back(type);
        LandOccupation occupation;
        occupation.object = 1;
        land.occupations.push_back(occupation);
    }
    if (!moving && profile->min_attack_distance > whole(15)) {
        // A nearer, equally ranked enemy inside minimum range must not monopolize the scan.
        auto close = input.setup.units[1];
        close.entity_id = 3;
        close.position = {whole(215), whole(300), {}};
        input.setup.units.push_back(close);
    }
    const auto& gun = profile->weapons.back();
    testing::require(gun.hardpoint == object_weapon && gun.object_turret_required && gun.object_turret
        && gun.shot && !gun.muzzles.empty(), "body weapon needs a turret, a shot and a muzzle");
    auto session = take(TacticalSession::create(input.setup, input.content));
    const auto members = session.land_movement()->members();
    testing::require(members.size() == input.setup.units.size() - (building ? 1U : 0U), "one body per test company");
    const auto shooter = building ? EntityId{1} : members.front().object;
    const auto victim = members[building ? 0 : 1].object;
    if (moving) {
        must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        must(session.submit({{0, 2, 1}, {2}, MovePayload{{whole(300), whole(450), {}}}}));
    }
    const auto pose = [shooter](const TacticalSession& live) -> std::optional<WeaponState::TurretState> {
        for (const auto& unit : live.snapshot()->instances())
            if (unit.entity_id == shooter) return unit.object_turret;
        return std::nullopt;
    };
    sim::InlineExecutor executor;
    std::optional<TacticalSession> resumed;
    bool fired = false;
    for (int tick = 0; tick < 140 && !fired; ++tick) {
        const auto before = session.unit_state(victim);
        const auto previous = pose(session);
        const auto frame = take(session.step(executor));
        const auto after = session.unit_state(victim);
        const auto turret = pose(session);
        testing::require(frame.diagnostics.empty() && before && after && turret, "turret contact stays live");
        if (resumed) {
            const auto other = take(resumed->step(executor));
            expect(frame.state_sha256 == other.state_sha256 && pose(*resumed) == turret,
                "direct restore tracks the same hostile with the same angles and shot state");
        } else if (turret->target == victim && !turret->ready && turret->yaw != Fixed{}) {
            expect(turret->yaw == Fixed::from_raw(-gun.object_turret->speed.raw())
                && turret->desired_yaw < turret->yaw, "first turn takes one negative yaw step toward the hostile");
            resumed.emplace(restore(session, input.content, executor));
            expect(pose(*resumed) == turret, "checkpoint publishes the unfinished turn before another step");
        }
        for (const auto& event : frame.snapshot->combat_events()) {
            if (event.kind != CombatEventKind::weapon_fired || event.shooter != shooter) continue;
            testing::require(event.weapon == object_weapon && event.target == victim && turret->target == victim
                && turret->ready && turret->yaw == turret->desired_yaw && turret->pitch == turret->desired_pitch
                && event.presentation_muzzle && *event.presentation_muzzle < gun.muzzles.size(),
                "only the aligned body gun fires at the reachable hostile from a valid muzzle");
            if (moving != (before->position != after->position)) continue;
            const auto body = session.unit_state(shooter).value();
            const auto transform = take(sim::math::to_matrix(body.rotation, body.position));
            const auto unposed = take(sim::math::transform_point(transform, gun.muzzles[*event.presentation_muzzle]));
            fired = turret->yaw != Fixed{} && event.origin != unposed && event.origin != body.position
                && (!moving || (previous && previous->desired_yaw != turret->desired_yaw));
        }
    }
    expect(resumed && fired, "a land turret acquires, turns, restores and fires from its rotated muzzle");
}

void turret_move_stop(Scenario input) {
    input.content.combat.profiles.front().weapons.clear();
    input.setup.units[1].position = {whole(190), whole(190), {}};
    auto session = take(TacticalSession::create(input.setup, input.content));
    const auto members = session.land_movement()->members();
    const auto shooter = members.front().object, victim = members.back().object;
    sim::InlineExecutor executor;
    take(session.step(executor));
    const auto due = session.combat_state(shooter)->next_scan_frame;
    testing::require(due >= logical_frames_per_second && session.combat_state(shooter)->attack_target == victim,
        "the first opportunity scan acquires the enemy and sets a deadline");
    const MovePayload move{{whole(260), whole(100), {}}};
    must(session.submit({{3, 1, 1}, {1}, move}));
    must(session.submit({{due - 1, 1, 2}, {1}, move}));
    must(session.submit({{due + 3, 1, 3}, {1}, StopPayload{}}));
    Fixed previous{};
    for (std::uint64_t tick = 1; tick < due + logical_frames_per_second; ++tick) {
        const auto frame = take(session.step(executor));
        testing::require(frame.diagnostics.empty(), "turret Move and Stop orders are accepted");
        for (const auto& unit : frame.snapshot->instances()) {
            if (unit.entity_id != shooter) continue;
            const auto& turret = unit.object_turret;
            const bool waiting = tick >= 3 && tick < due;
            testing::require(turret && turret->target == (waiting ? invalid_entity_id : victim),
                "Move releases the target until the original scan, Stop keeps it");
            if (waiting) expect(session.combat_state(shooter)->next_scan_frame == due, "Move preserves the scan deadline");
            if (tick == 3) expect(turret->yaw == previous, "the first idle turn holds yaw");
            if (tick >= due && tick <= due + 4)
                expect(turret->yaw > previous, "yaw advances on reacquisition and through Stop");
            previous = turret->yaw;
        }
        for (const auto& event : frame.snapshot->combat_events()) {
            if (event.kind != CombatEventKind::weapon_fired || event.shooter != shooter) continue;
            expect(tick > due + 3 && event.target == victim, "the first aligned shot follows Stop on the same enemy");
            return;
        }
    }
    expect(false, "neither repeated Move nor Stop should impose another scan interval");
}

void synthetic_turret_contact() {
    auto input = scenario(true, 1);
    auto& shooter = input.content.combat.profiles.back();
    shooter.min_attack_distance = whole(30);
    auto& gun = shooter.weapons.front();
    gun.min_recharge_hundredths = gun.max_recharge_hundredths = 0;
    gun.object_turret_required = true;
    auto& pivot = gun.object_turret.emplace();
    pivot.speed = whole(3);
    pivot.yaw_extent = whole(90);
    pivot.pitch_extent = whole(40);
    pivot.pivot.z = whole(10);
    pivot.axes = {sim::math::Vec3{whole(1), {}, {}}, sim::math::Vec3{{}, whole(1), {}}, sim::math::Vec3{{}, {}, whole(1)}};
    gun.muzzles = {{whole(8), {}, whole(10)}};
    input.content.durability.profiles.front().max_hull = whole(10000);
    turret_contact(input, false, false);
    turret_contact(input, false, true);
    turret_contact(input, true, false);
    turret_move_stop(input);
    auto armed = take(TacticalSession::create(input.setup, input.content));
    gun.object_turret.reset();
    gun.object_turret_required = false;
    auto fixed = take(TacticalSession::create(input.setup, input.content));
    const auto bytes = take(fixed.save_checkpoint_state());
    expect(!armed.load_checkpoint_state(bytes), "a land checkpoint cannot silently lose the turret with the same gun count");
}

// A directed hit goes to the XML slot, even when it is neither the nearest part nor
// at the same index in the sparse target and gun lists.
Bytes hardpoint_contact(const sim::PartitionExecutor& executor, bool resume, bool structure) {
    auto input = scenario(true, 1);
    auto& host = input.content.combat.profiles.front();
    auto& health = input.content.durability.profiles.front();
    health.max_shields = whole(100);
    health.destroyed_with_hardpoints = !structure;
    health.hardpoints.resize(5);
    for (const auto slot : {0U, 2U, 4U}) {
        auto& part = health.hardpoints[slot];
        part.role = slot == 2 ? HardpointRole::weapon : HardpointRole::shield_generator;
        part.destroyable = true;
        part.max_health = whole(5);
        host.hardpoints.push_back({slot, {{}, {}, whole(slot == 0 ? 0 : 1)}, true});
    }
    health.hardpoints[1].role = HardpointRole::weapon;
    auto mount = host.weapons.front();
    mount.min_recharge_hundredths = mount.max_recharge_hundredths = 0;
    mount.pulse_count = 1;
    mount.cone_width = whole(360);
    mount.cone_height = whole(180);
    mount.hardpoint = 1;
    host.weapons.insert(host.weapons.begin(), mount);
    mount.hardpoint = 2;
    host.weapons.insert(host.weapons.begin() + 1, mount);
    input.content.durability.profiles.back().max_hull = whole(10000);
    auto& gun = input.content.combat.profiles.back().weapons.front();
    gun.shot->shield_damage = false; // a live pool witnesses the last generator's loss
    gun.shot->speed = whole(10);
    gun.min_recharge_hundredths = gun.max_recharge_hundredths = 0;
    gun.pulse_count = 1;
    gun.object_turret_required = true;
    auto& pivot = gun.object_turret.emplace();
    pivot.speed = whole(30);
    pivot.yaw_extent = whole(180);
    pivot.pitch_extent = whole(90);
    pivot.axes = {sim::math::Vec3{whole(1), {}, {}}, sim::math::Vec3{{}, whole(1), {}}, sim::math::Vec3{{}, {}, whole(1)}};
    gun.muzzles = {{whole(1), {}, whole(1)}};
    if (structure) {
        input.setup.units[1].type_id = host.type_id;
        input.content.land.static_objects.push_back(host.type_id);
        LandOccupation occupation;
        occupation.object = 2;
        input.content.land.occupations.push_back(occupation);
    }
    auto session = take(TacticalSession::create(input.setup, input.content));
    const auto members = session.land_movement()->members();
    testing::require(members.size() == (structure ? 1U : 2U), "hardpoint contact hosts are present");
    const auto shooter = members.front().object;
    const auto victim = structure ? EntityId{2} : members.back().object;
    if (!structure) must(session.submit({{0, 2, 1}, {2}, AttackPayload{shooter}}));
    std::uint32_t sequence = 0;
    const auto attack = [&](EntityId id, std::uint32_t slot) {
        must(session.submit({{session.completed_tick(), 1, ++sequence}, {1}, AttackPayload{id, slot}}));
    };
    attack(victim, 2);
    attack(victim, 1); // ordinary mount
    attack(victim, 3); // hole
    attack(victim, 5); // outside the table
    if (!structure) attack(2, 2); // team wrapper
    const std::array order{2U, 4U, 0U};
    std::size_t lost = 0;
    bool aimed = false, returned_fire = false, ordinary_after_loss = false, saved_flight = false;
    bool refused_dead = false, member_death = false, wrapper_death = false;
    for (int tick = 0; tick < 160 && lost < order.size(); ++tick) {
        const auto frame = take(session.step(executor));
        if (tick == 0) {
            expect(frame.diagnostics.size() == (structure ? 3U : 4U)
                && session.unit_state(1)->order.hardpoint == 2 && session.unit_state(shooter)->order.hardpoint == 2
                && session.combat_state(shooter)->attack_hardpoint == 2,
                "#10881: invalid selectors preserve the directed host and gun slot");
        } else if (refused_dead) {
            expect(frame.diagnostics.size() == 1 && session.unit_state(1)->order.hardpoint == order[lost],
                "#10881: a destroyed part cannot displace the next valid selector");
            refused_dead = false;
        }
        for (const auto& event : frame.snapshot->combat_events()) {
            if (event.kind != CombatEventKind::weapon_fired) continue;
            if (event.shooter == shooter && event.target == victim) {
                expect(event.weapon == object_weapon && event.target_hardpoint == order[lost],
                    "#10881: aimed body gun retains the directed part");
                aimed = true;
            }
            if (event.shooter != victim) continue;
            if (event.weapon == 2) {
                expect(lost == 0, "#10881: the destroyed gun cannot fire again");
                returned_fire = true;
            }
            if (event.weapon == 1 && lost != 0) ordinary_after_loss = true;
        }
        if (!saved_flight && aimed && !frame.snapshot->projectiles().empty()) {
            if (resume) session = restore(session, input.content, executor);
            saved_flight = true;
        }
        for (const auto& event : frame.snapshot->events()) {
            if (event.kind == EventKind::unit_destroyed) {
                if (event.unit == victim) member_death = lost == order.size();
                if (event.unit == 2) wrapper_death = member_death;
            }
            if (event.kind != EventKind::hardpoint_destroyed) continue;
            testing::require(lost < order.size() && event.unit == victim && event.hardpoint == order[lost],
                "#10881: one ordered destruction record per part");
            ++lost;
            if (lost == order.size() && !structure) continue;
            const auto state = session.durability_state(victim);
            testing::require(state && state->hardpoints.size() == 5 && state->hardpoints[event.hardpoint] == Fixed{},
                "#10881: the published slot is destroyed");
            expect(state->hull == health.max_hull && state->shields == (lost == 3 ? Fixed{} : health.max_shields),
                "#10881: bypassing shots leave hull and shields intact until the last generator drops the shield");
            if (resume) session = restore(session, input.content, executor);
            const auto view = session.snapshot();
            const auto instances = view->instances();
            const auto host_view = std::find_if(instances.begin(), instances.end(),
                [victim](const auto& unit) { return unit.entity_id == victim; });
            expect(host_view != instances.end() && host_view->durability && host_view->durability->hardpoints.size() == 5
                && host_view->durability->hardpoints[1].enabled && !host_view->durability->hardpoints[2].enabled
                && host_view->durability->hardpoints[event.hardpoint].state == HardpointState::destroyed
                && host_view->durability->shields_online == (lost != 3),
                "#10881: publication preserves slot disablement and generator state across restore");
            if (lost < order.size()) {
                attack(victim, order[lost]);
                attack(victim, event.hardpoint);
                refused_dead = true;
            }
        }
    }
    expect(aimed && saved_flight && lost == 3, "#10881: direct fire removes all three selected parts");
    if (structure) {
        expect(session.unit_state(victim).has_value(), "#10881: a structure can survive loss of all its parts");
    } else {
        expect(returned_fire && ordinary_after_loss && member_death && wrapper_death
            && !session.unit_state(victim) && !session.unit_state(2),
            "#10881: only the destroyed mount falls silent before the last part kills the member and wrapper");
    }
    return save(session);
}

// #13537: the console's `heal` brings a land vehicle's destroyed hardpoints back, named by its squad, live, in the replay and
// after a save, on 1, 2, 4 and 8 workers and with reversed partitions.
void heal_restores_hardpoints() {
    auto input = scenario(true, 1);
    input.setup.debug_permitted = true;
    for (auto& profile : input.content.combat.profiles) profile.weapons.clear(); // nobody else does damage
    auto& health = input.content.durability.profiles.back();
    health.max_shields = whole(100);
    for (const auto role : {HardpointRole::weapon, HardpointRole::shield_generator, HardpointRole::engine, HardpointRole::other}) {
        HardpointProfile part;
        part.role = role; part.destroyable = true; part.max_health = whole(5);
        health.hardpoints.push_back(part);
    }
    const auto full = full_durability(health);
    const sim::InlineExecutor serial;
    auto session = take(TacticalSession::create(input.setup, input.content));
    const auto tank = session.land_movement()->members().front().object;
    const auto parts = [&](const TacticalSession& battle, HardpointState wanted) {
        const auto view = battle.snapshot();
        const auto instances = view->instances();
        const auto host = std::find_if(instances.begin(), instances.end(), [&](const auto& unit) { return unit.entity_id == tank; });
        if (host == instances.end() || !host->durability || host->durability->hardpoints.size() != 4) return false;
        const auto& seen = *host->durability;
        const bool works = wanted != HardpointState::destroyed;
        return std::all_of(seen.hardpoints.begin(), seen.hardpoints.begin() + 3, [&](const auto& part) {
                   return part.state == wanted && part.enabled == works; })
            && seen.engines_online == works && seen.shields_online == works;
    };
    const auto whole_again = [&](const TacticalSession& battle) {
        const auto state = battle.durability_state(tank);
        return state && state->hull == full.hull && state->shields == full.shields && state->hardpoints == full.hardpoints
            && parts(battle, HardpointState::intact);
    };
    constexpr std::uint64_t wreck_tick = 1, heal_tick = 4, last_tick = 12;
    // More than the shield and one part together; what a part cannot lose is dropped.
    for (std::uint32_t slot = 0; slot < 3; ++slot) must(session.submit({{wreck_tick, 1, slot + 1}, {tank}, DamagePayload{whole(200), slot}}));
    PlayerCommand heal{{heal_tick, 1, 4}, {1}, BattleCheatPayload{BattleCheatKind::heal, 0, 0}};
    heal.debug = true;
    must(session.submit(heal));
    std::vector<std::string> hashes;
    while (session.completed_tick() < last_tick) {
        hashes.push_back(take(session.step(serial)).state_sha256);
        if (session.completed_tick() == heal_tick)
            expect(parts(session, HardpointState::destroyed), "#13537: three parts of the vehicle are destroyed before the heal");
        if (session.completed_tick() == heal_tick + 1)
            expect(whole_again(session), "#13537: heal brings back the vehicle's gun, shield generator and engine");
    }
    expect(whole_again(session) && session.debug_use_records(0).back().verb == "heal" && session.debug_use_records(0).back().accepted,
        "#13537: the vehicle stays whole and the heal is announced");
    const auto replay = take(parse_replay(take(write_replay(session.record()))));
    const auto final = save(session);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter parallel(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        for (const auto* runner : std::array<const sim::PartitionExecutor*, 2>{&parallel, &reverse}) for (const bool resume : {false, true}) {
            auto other = take(TacticalSession::from_replay(replay, input.content));
            for (std::size_t tick = 0; tick < hashes.size(); ++tick) {
                // The restore helper also checks that a loaded save writes the same bytes.
                if (resume && (tick == heal_tick || tick == heal_tick + 1)) other = restore(other, input.content, *runner);
                expect(take(other.step(*runner)).state_sha256 == hashes[tick], "#13537: the healed land battle replays tick for tick");
            }
            expect(whole_again(other) && save(other) == final, "#13537: live == replay == restore for a healed vehicle");
        }
    }
}

void commands_and_armor() {
    sim::InlineExecutor inline_runner;
    test_support::ReverseOrderExecutor reverse(4);
    for (const bool structure : {false, true}) {
        const auto direct = hardpoint_contact(inline_runner, false, structure);
        expect(hardpoint_contact(reverse, true, structure) == direct,
            "#10881: direct restore and reverse partitions preserve the order and destruction journal");
    }
    auto input = scenario(false, 1);
    // Give the one target an explicit half-damage armor row and no gun.
    input.content.durability.profiles[0].max_hull = whole(100);
    input.content.durability.profiles[0].armor_type = 1;
    auto session = take(TacticalSession::create(input.setup, input.content));
    const auto members = session.land_movement()->members();
    const auto attacker = members[0].object, victim = members[1].object;
    sim::InlineExecutor executor;
    must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    take(session.step(executor));
    expect(session.unit_state(1)->order.target == 2 && session.unit_state(attacker)->order.target == 2
        && session.combat_state(attacker)->direct && session.combat_state(attacker)->attack_target == victim,
        "attack is owned by the root, fans out to members, and fires at the ordered hostile squad");
    must(session.submit({{1, 1, 2}, {1}, StopPayload{}}));
    take(session.step(executor));
    expect(session.unit_state(attacker)->order.kind == OrderKind::stop && !session.combat_state(attacker)->direct
        && session.unit_state(attacker)->order.target == invalid_entity_id
        && session.combat_state(attacker)->attack_target == victim,
        "Stop clears the explicit order but the due scan can still acquire the same enemy");
    const auto order = session.unit_state(1)->order;
    must(session.submit({{2, 1, 3}, {1}, AttackPayload{99999}}));
    const auto refused = take(session.step(executor));
    expect(refused.diagnostics.size() == 1 && session.unit_state(1)->order == order, "invalid target reports a diagnostic and preserves the accepted order");
    expect(!session.submit({{3, 1, 4}, {1}, AttackMovePayload{}}), "land attack-move is explicitly rejected");
    expect(!session.submit({{3, 1, 5}, {1}, GuardPayload{}}), "land guard is explicitly rejected");
    // Idle acquisition resumes at the named cadence; the first hit uses authored damage x armor.
    bool hit = false;
    for (int i = 0; i < 100 && !hit; ++i) {
        const auto output = take(session.step(executor));
        for (const auto& event : output.snapshot->combat_events()) if (event.kind == CombatEventKind::projectile_hit && event.target == victim) {
            expect(session.durability_state(victim)->hull == whole(98), "authored projectile damage 4 times armor 0.5 removes exactly 2 hull");
            hit = true;
        }
    }
    expect(hit, "idle land members acquire and fire without an attack order");
    auto invalid = scenario(true, 1);
    invalid.content.combat.profiles[0].valid_target = false;
    auto invalid_session = take(TacticalSession::create(invalid.setup, invalid.content));
    must(invalid_session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    expect(take(invalid_session.step(executor)).diagnostics.size() == 1
        && invalid_session.unit_state(1)->order.kind == OrderKind::none,
        "an enemy squad with no targetable living members rejects attack without changing the order");
}

void terrain_contacts() {
    auto field = make_field(std::vector<std::string>(4, std::string(4, '.')));
    sim::tactical::detail::ProjectileStep flight;
    flight.from = {whole(10), whole(10), whole(10)};
    flight.projectile.position = {whole(30), whole(10), whole(-10)};
    auto ground = take(sim::tactical::session_detail::land_projectile_contact(*field.terrain, flight));
    expect(ground.expired && !ground.hit && ground.expiry_reason == ProjectileExpiryReason::ground_contact
        && ground.projectile.position == sim::math::Vec3{whole(20), whole(10), whole(0)}, "ground terminal is at the exact segment contact");
    flight.hit = 99; flight.contact = {whole(20), whole(10), whole(0)};
    auto tie = take(sim::tactical::session_detail::land_projectile_contact(*field.terrain, flight));
    expect(tie.hit == 99 && !tie.expired, "LR2-02 object contact wins an exact terrain tie");
    flight.contact = {whole(25), whole(10), whole(-5)};
    ground = take(sim::tactical::session_detail::land_projectile_contact(*field.terrain, flight));
    // The two-thirds crossing is rounded to the fixed grid, so the ground height is zero to within a few dozen raw units.
    const auto ground_error = ground.projectile.position.z.raw() < 0 ? -ground.projectile.position.z.raw() : ground.projectile.position.z.raw();
    expect(!ground.hit && ground.expired && ground_error <= 64 && ground.expiry_reason == ProjectileExpiryReason::ground_contact,
        "terrain before an object spends the shot at ground");
}

// LC-31: direct session content bypasses the skirmish binding step.
void deployment_permissions() {
    enum class Case { ordinary, squad, timed, short_clip, builder };
    const sim::InlineExecutor serial;
    for (const auto kind : {Case::ordinary, Case::squad, Case::timed, Case::short_clip, Case::builder}) {
        auto input = scenario(true, 1);
        auto& content = input.content;
        content.combat.profiles.front().weapons.clear();
        content.durability.profiles.front().max_hull = whole(10000);
        auto& host = content.combat.profiles.back();
        content.land.companies.back().company.members.front().create_team = kind == Case::squad;
        content.land.ability_effects = make_land_ability_effects();
        auto& actor = content.abilities.profiles.emplace_back();
        actor.type_id = host.type_id;
        auto& slot = actor.abilities.emplace_back();
        slot.kind = AbilityKind::deploy;
        slot.team = ability_kind_flags(slot.kind).team;
        if (kind == Case::timed) slot.expiration_frames = 10;
        if (kind != Case::ordinary) {
            auto mount = host.weapons.front();
            mount.hardpoint = 1;
            mount.cone_width = whole(360);
            mount.cone_height = whole(180);
            host.weapons.insert(host.weapons.begin(), mount);
            auto& policy = content.land.fire_deployments[host.type_id];
            policy.body = {false, true};
            policy.mounts = {{}, {true, false}};
            const LandDeploymentClip entry{10, whole(15), 6, 8}, pack{11, whole(24), 5, 6};
            if (kind == Case::builder) {
                content.land.builders[host.type_id] = {entry, pack, whole(2), {whole(1), whole(2), whole(3)}};
            } else {
                policy.clocks = LandFireDeployment::Clocks{entry, pack, whole(2)};
                if (kind == Case::short_clip) policy.clocks->deploy = {1, whole(15), 0, 0};
            }
        }
        auto session = take(TacticalSession::create(input.setup, content));
        const auto shooter = session.land_movement()->members().front().object;
        if (kind != Case::ordinary) {
            must(session.submit({{0, 1, 1}, {1}, AbilityPayload{AbilityKind::deploy, AbilityAction::activate}}));
            const auto first = take(session.step(serial));
            const bool unsupported = kind == Case::timed || kind == Case::short_clip;
            expect(first.diagnostics.empty() == !unsupported
                    && session.ability_state(shooter).value().slots.front().active == !unsupported,
                "LC-31: an unsupported clock refuses only the independent deployment switch");
        }
        if (kind == Case::builder) {
            for (int tick = 0; tick < 8; ++tick) take(session.step(serial));
            expect(session.land_builder_attachment(shooter).has_value(),
                "WLAB-17: armed builders keep the construction clock and held attachment");
            static_cast<void>(restore(session, content, serial));
            continue;
        }
        must(session.submit({{session.completed_tick(), 1, 2}, {1}, AttackPayload{2}}));
        bool fired = false;
        for (int tick = 0; tick < 90; ++tick) {
            const auto frame = take(session.step(serial));
            for (const auto& event : frame.snapshot->combat_events()) {
                if (event.kind != CombatEventKind::weapon_fired || event.shooter != shooter) continue;
                expect(event.weapon == (kind == Case::ordinary ? object_weapon : 1U),
                    "LC-31: a modal request alone never grants the deployed body weapon");
                fired = true;
            }
        }
        expect(fired, "LC-31: ordinary guns and permitted mobile mounts keep firing");
    }
}

// LC-27/29/31-33: a mobile escort gun and a longer-range artillery turret.
// The target in the gap has the same priority as the reachable one.
void mixed_weapon_targets() {
    auto input = scenario(true, 1);
    input.content.combat.profiles.front().weapons.clear();
    input.content.durability.profiles.front().max_hull = whole(10000);
    auto& host = input.content.combat.profiles.back();
    host.min_attack_distance = whole(100);
    auto mount = host.weapons.front();
    mount.hardpoint = 1;
    mount.range = whole(60);
    mount.min_range = whole(20);
    mount.cone_width = whole(360);
    mount.cone_height = whole(180);
    host.weapons.insert(host.weapons.begin(), mount);
    auto& body = host.weapons.back();
    body.object_turret_required = true;
    auto& pivot = body.object_turret.emplace();
    pivot.speed = whole(5);
    pivot.yaw_extent = whole(180);
    pivot.pitch_extent = whole(40);
    pivot.axes = {sim::math::Vec3{whole(1), {}, {}}, sim::math::Vec3{{}, whole(1), {}}, sim::math::Vec3{{}, {}, whole(1)}};

    // Test the same admission used by the session at exact boundaries, without movement snapping.
    detail::CombatWorld world;
    CombatState state;
    detail::CombatUnit scanner;
    auto& target = world.units.emplace_back();
    target.id = 2;
    scanner.profile = &host;
    scanner.combat = &state;
    scanner.transform = sim::math::identity_matrix();
    target.profile = &input.content.combat.profiles.front();
    target.footprint = &input.content.combat.footprints.front();
    LandFireDeployment policy;
    policy.body = {false, true};
    policy.mounts = {{}, {true, false}};
    scanner.deployment = &policy;
    using Form = detail::CombatUnit::FireForm;
    const auto accepts = [&](int x, int y = 0) {
        target.position = {whole(x), whole(y), {}};
        return detail::combat_detail::UnitCombat(world, scanner).land_can_engage(target);
    };
    auto& escort = host.weapons.front();
    expect(!accepts(19) && accepts(20) && accepts(62) && !accepts(63) && !accepts(120),
        "LC-31: only the mobile gun counts, with radius at maximum only");
    escort.category_restrictions = 1;
    expect(!accepts(40), "LC-27: an inactive gun cannot lend its category to a restricted mount");
    escort.category_restrictions = 0;
    escort.fire_in_normal_mode = false;
    expect(!accepts(40), "a rocket-only mount cannot keep a normal-mode target");
    scanner.rocket_attack = true;
    expect(accepts(40), "switching to rocket mode admits the mount");
    escort.fire_in_turbo_mode = false;
    scanner.mode_ability[1] = AbilityKind::turbo;
    expect(!accepts(40), "a second active ability can still close the mount");
    scanner.mode_ability[1] = AbilityKind::none;
    scanner.rocket_attack = false;
    escort.fire_in_normal_mode = true;
    escort.cone_width = whole(60);
    expect(accepts(40) && !accepts(0, 40), "the fixed mount must point at the target");
    escort.manual_turret_required = true;
    auto& swivel = escort.manual_turret.emplace();
    swivel.coordinate_axes = pivot.axes;
    swivel.axes = {sim::math::Vec3{{}, whole(-1), {}}, pivot.axes[0], pivot.axes[2]};
    swivel.speed = whole(5);
    swivel.yaw_extent = whole(90);
    swivel.pitch_extent = whole(90);
    expect(accepts(40) && !accepts(0, 40), "HPT-02: wait for a reachable yaw but reject a point outside the traverse");
    escort.manual_turret_required = false;
    escort.manual_turret.reset();
    escort.cone_width = whole(360);
    DurabilityProfile parts;
    parts.hardpoints.resize(2);
    parts.hardpoints[1].role = HardpointRole::weapon;
    parts.hardpoints[1].destroyable = true;
    DurabilityState health;
    health.hardpoints = {{}, whole(1)};
    scanner.durability_profile = &parts;
    scanner.durability = &health;
    expect(accepts(40), "a live gun uses its original slot after an inert attachment");
    health.disabled = {false, true};
    expect(!accepts(40), "a disabled gun cannot hold the target");
    health.disabled[1] = false;
    health.hardpoints[1] = {};
    expect(!accepts(40), "a destroyed gun cannot hold the target");
    scanner.durability_profile = nullptr;
    scanner.durability = nullptr;
    scanner.fire_form = Form::changing;
    expect(!accepts(40) && !accepts(120), "neither gun can hold a target during deployment");
    scanner.fire_form = Form::deployed;
    expect(!accepts(40) && !accepts(99) && accepts(100) && accepts(130),
        "a closed escort cannot fill the body minimum, whose boundary is inclusive");
    pivot.yaw_extent = whole(30);
    expect(!accepts(0, 120), "a deployed body cannot acquire outside its pivot arc");
    pivot.yaw_extent = whole(180);

    auto farther = input.setup.units[1];
    farther.entity_id = 3;
    farther.position = {whole(100), whole(230), {}};
    input.setup.units.push_back(farther);
    const sim::InlineExecutor serial;
    const auto run = [&](bool moving, bool ordered) {
        input.setup.units[1].position.x = whole(moving ? 140 : 190);
        auto session = take(TacticalSession::create(input.setup, input.content));
        const auto members = session.land_movement()->members();
        const auto shooter = members[0].object, close = members[1].object, distant = members[2].object;
        if (moving) must(session.submit({{60, 2, 1}, {2}, MovePayload{{whole(190), whole(100), {}}}}));
        if (ordered) must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        bool near_shot = false, far_shot = false;
        for (int tick = 0; tick < 240; ++tick) {
            const auto frame = take(session.step(serial));
            const auto held = session.combat_state(shooter);
            testing::require(held.has_value(), "mixed shooter keeps its combat state");
            if (ordered) expect(held->direct && held->attack_target == close,
                "LC-29: an explicit order inside the gap stays protected");
            else if (!moving) expect(held->attack_target != close, "no autonomous acquisition inside the gap");
            for (const auto& event : frame.snapshot->combat_events()) {
                if (event.kind != CombatEventKind::weapon_fired || event.shooter != shooter) continue;
                near_shot |= event.target == close && event.weapon == 1;
                far_shot |= event.target == distant && event.weapon == object_weapon;
                // An ordered tank walks out of the gap: from the minimum on its turret may fire at the close target too.
                const auto from = session.unit_state(shooter)->position, at = session.unit_state(close)->position;
                const bool outside = ordered && std::hypot(static_cast<double>(from.x.raw() - at.x.raw()),
                    static_cast<double>(from.y.raw() - at.y.raw())) >= static_cast<double>(whole(100).raw());
                expect((event.target == close && (event.weapon == 1 || outside)) || (event.target == distant && event.weapon == object_weapon),
                    "the turret never fires below minimum and the mount never reaches the distant target");
            }
        }
        expect(near_shot == moving && far_shot == !ordered,
            "LC-29: replace a priority-one hold when it leaves mount range, while protecting a direct order");
    };
    run(false, false);
    run(true, false);
    run(false, true);

    // Both weapons are active. A refusal at the body pivot must not clear the mount's target.
    input.setup.units.resize(2);
    input.setup.units[1].position = {whole(100), whole(220), {}};
    pivot.yaw_extent = whole(30);
    escort.range = whole(130);
    auto session = take(TacticalSession::create(input.setup, input.content));
    const auto shooter = session.land_movement()->members().front().object;
    bool fired = false;
    for (int tick = 0; tick < 90 && !fired; ++tick) {
        const auto frame = take(session.step(serial));
        for (const auto& event : frame.snapshot->combat_events())
            if (event.kind == CombatEventKind::weapon_fired && event.shooter == shooter && event.weapon == 1)
                fired = true;
    }
    expect(fired, "LC-32: a body arc refusal does not suppress the escort gun");
}

void attack_chase(Scenario input);
void deep_target();
void squad_fire();
void mounted_guns();
void building_walk();
EntityId member_of(const TacticalSession& session, const EntityId root);
void crush_contact();
void crusher_scatter_session();
void limited_arc();
void fixed_gun();
void vehicle_turns_after_move();
void attack_order_outlives_target();
void walker_returns_after_barrage();
void walker_turn_orders();
void barrage_stop_during_pivot();
void walled_walk_out();
void large_target();
void energy_refill();
void base_power();
void shield_recharge();
void range_policy() {
    mixed_weapon_targets();
    deployment_permissions();
    synthetic_turret_contact();
    auto input = scenario(false, 1);
    input.setup.units[1].position.x = whole(251); // 151 from a 150-range weapon, inside target extent 2.
    auto session = take(TacticalSession::create(input.setup, input.content));
    sim::InlineExecutor executor;
    must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    bool fired = false;
    for (int i = 0; i < 60; ++i) {
        const auto output = take(session.step(executor));
        expect(output.diagnostics.empty(), "target radius extends the authored planar attack range");
        for (const auto& event : output.snapshot->combat_events()) fired |= event.kind == CombatEventKind::weapon_fired;
    }
    expect(fired, "a target just beyond centre range is still fired on inside its authored footprint");
    LandTerrainInput raised;
    raised.width = 64; raised.height = 40; raised.spacing = whole(20);
    raised.heights.resize(64 * 40); raised.surfaces.resize(64 * 40); raised.passability.assign(64 * 40, clear);
    raised.movement_masks = {{"walker", walker}};
    for (std::size_t row = 0; row < 40; ++row) for (std::size_t column = 12; column < 64; ++column)
        raised.heights[row * 64 + column] = whole(500);
    auto hill = input;
    hill.content.land_terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(raised))));
    auto elevated = take(TacticalSession::create(hill.setup, hill.content));
    bool planar = false;
    for (int i = 0; i < 60; ++i) for (const auto& event : take(elevated.step(executor)).snapshot->combat_events())
        planar |= event.kind == CombatEventKind::weapon_fired;
    expect(planar, "idle acquisition uses planar range even when terrain height exceeds the weapon range");
    attack_chase(input);
    attack_chase(scenario(true, 1));
    deep_target();
    squad_fire();
    mounted_guns();
    building_walk();
    crush_contact();
    crusher_scatter_session();
    limited_arc();
    fixed_gun();
    vehicle_turns_after_move();
    attack_order_outlives_target();
    walker_returns_after_barrage();
    walker_turn_orders();
    barrage_stop_during_pivot();
    walled_walk_out();
    large_target();
    energy_refill();
    base_power();
    shield_recharge();
}

// LC-29: an attack order on a target beyond the weapons' reach walks the squad into reach, where it holds and fires;
// a target already in reach is fired on from where the squad stands.
void attack_chase(Scenario input) {
    sim::InlineExecutor executor;
    const auto squad_position = [](const TacticalSession& session) -> std::optional<sim::math::Vec2> {
        for (const auto& squad : session.land_movement()->squads()) if (squad.object == 1) return squad.position;
        return std::nullopt;
    };
    // Hulls that outlast the exchange: a squad that dies has no position to compare.
    for (auto& health : input.content.durability.profiles) health.max_hull = whole(100000);
    input.setup.units[1].position.x = whole(600);
    auto distant = take(TacticalSession::create(input.setup, input.content));
    const auto start = *squad_position(distant);
    must(distant.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    std::optional<sim::math::Vec2> at_fire;
    std::size_t first_fire = 0, silent = 0;
    for (std::size_t tick = 0; tick < 1200 && !at_fire; ++tick) {
        const auto output = take(distant.step(executor));
        silent += output.diagnostics.size();
        for (const auto& event : output.snapshot->combat_events())
            if (event.kind == CombatEventKind::weapon_fired && !at_fire) { at_fire = squad_position(distant); first_fire = tick; }
    }
    expect(silent == 0, "an attack order out of reach is walked, not diagnosed as retained");
    expect(at_fire && at_fire->x.raw() > start.x.raw() + whole(300).raw(),
        "an attack order on a target beyond the weapons' reach moves the squad towards it before it fires");
    expect(at_fire && whole(600).raw() - at_fire->x.raw() <= whole(150 + 10).raw(),
        "the squad fires from inside the weapon's reach (150 plus the 10 for a target squad)");
    expect(distant.unit_state(1)->order.kind == OrderKind::attack && distant.unit_state(1)->order.target == 2,
        "the order stays an attack on the same target while the squad walks");
    // The walk ends at the plain attack distance, where the squad holds.
    for (int i = 0; i < 60; ++i) static_cast<void>(take(distant.step(executor)));
    const auto held = squad_position(distant);
    for (int i = 0; i < 30; ++i) static_cast<void>(take(distant.step(executor)));
    expect(first_fire > 0 && held && squad_position(distant) == held, "the squad holds still while it is in reach");
    expect(held && whole(600).raw() - held->x.raw() <= whole(150).raw() && whole(600).raw() - held->x.raw() > whole(140).raw(),
        "the walk ends at the attack distance, without the margin");

    // In reach already (151 from a 150-range weapon, inside the target's radius): no walking.
    input.setup.units[1].position.x = whole(251);
    auto close_by = take(TacticalSession::create(input.setup, input.content));
    const auto near_start = *squad_position(close_by);
    must(close_by.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    bool shot = false;
    for (int i = 0; i < 90; ++i) for (const auto& event : take(close_by.step(executor)).snapshot->combat_events())
        shot |= event.kind == CombatEventKind::weapon_fired && close_by.unit_state(event.shooter)->owner == 1;
    const auto stood = squad_position(close_by);
    expect(shot && stood, "a target already in reach is fired on by a squad that survives the exchange");
    expect(stood && stood->x == near_start.x && stood->y == near_start.y, "a target already in reach is fired on without a step");
}

// LC-29: a target squad that moves in formation is in reach within the range plus 10 of the squad's own position, however
// near its closest member stands.
void deep_target() {
    sim::InlineExecutor executor;
    auto input = scenario(true, 9); // one tank against nine infantry, whose rear rows face it
    for (auto& health : input.content.durability.profiles) health.max_hull = whole(100000);
    input.content.land.companies.front().formation_spacing = whole(2);
    const auto units = [](const sim::math::Fixed value) { return static_cast<double>(value.raw()) / Fixed::scale; };
    const auto at = [&](const TacticalSession& session, const sim::EntityId id) {
        for (const auto& squad : session.land_movement()->squads())
            if (squad.object == id) return std::pair{units(squad.position.x), units(squad.position.y)};
        throw std::runtime_error("missing squad");
    };
    const auto gap = [](const std::pair<double, double> a, const std::pair<double, double> b) {
        return std::hypot(a.first - b.first, a.second - b.second);
    };
    const auto nearest = [&](const TacticalSession& session, const std::pair<double, double> from, const bool farthest) {
        std::pair<double, double> best = at(session, 2);
        for (const auto& member : session.land_movement()->members()) {
            if (session.land_movement()->squads()[member.squad].object != 2) continue;
            const std::pair body{units(member.position.x), units(member.position.y)};
            if ((gap(from, body) < gap(from, best)) != farthest) best = body;
        }
        return best;
    };
    // The squad's position is that of one member; the tank stands on the side of the member farthest from it.
    input.setup.units[0].position = {whole(600), whole(400), {}};
    input.setup.units[1].position = {whole(250), whole(250), {}};
    const auto probe = take(TacticalSession::create(input.setup, input.content));
    const auto middle = at(probe, 2);
    const auto deepest = nearest(probe, middle, true);
    const auto depth = gap(middle, deepest);
    testing::require(depth > 30.0, "the target squad is deeper than the margin");
    for (const int distance : {155, 172}) {
        const auto place = [&](const double tank, const double deep, const double squad) {
            return whole(std::lround(tank - (deep - squad) / depth * distance - (squad - 250.0)));
        };
        input.setup.units[1].position = {place(600.0, deepest.first, middle.first), place(400.0, deepest.second, middle.second), {}};
        auto session = take(TacticalSession::create(input.setup, input.content));
        const auto start = at(session, 1);
        const auto target = at(session, 2);
        const auto closest = gap(start, nearest(session, start, false));
        const auto before = gap(start, target);
        testing::require(closest < 149.0 && (distance == 155 ? before > 150.5 && before < 160.0 : before > 162.0),
            "the squad's own position and its nearest member lie on the wanted sides of the range: " + std::to_string(before)
                + ", " + std::to_string(closest));
        must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        double travel = 0;
        for (int i = 0; i < 300; ++i) {
            static_cast<void>(take(session.step(executor)));
            for (const auto& shot : session.projectiles()) if (shot.owner == 1) travel = std::max(travel, units(shot.max_travel));
        }
        const auto after = gap(at(session, 1), at(session, 2));
        // WWP-27: 500 authored, 2 for the soldier and at least half the depth for its squad's box.
        if (distance == 155) expect(travel >= 502.0 + depth / 2, "a shot flies on by the target squad's radius");
        if (distance == 155) expect(at(session, 1) == start, "a squad within the range plus 10 of the target squad's position holds");
        else expect(after <= 150.0 && after > 140.0, "a squad farther out walks until it is within the plain range, and no closer");
    }
}

// LC-29: reach is one answer for the whole squad, from the squad's position. Its soldiers fire on it wherever they
// stand: also when the front row died on the way in, and also from the rear rows of a widely spaced squad.
void squad_fire() {
    sim::InlineExecutor executor;
    const auto units = [](const Fixed value) { return static_cast<double>(value.raw()) / Fixed::scale; };
    struct Case { bool front_dies; int fifths; };
    for (const auto [front_dies, fifths] : {Case{true, 1}, Case{true, 5}, Case{true, 10}, Case{false, 5}, Case{false, 10}}) {
        const auto name = std::string(front_dies ? "front row dies" : "nobody dies") + ", spacing " + std::to_string(fifths) + "/5";
        auto input = scenario(false, 9);
        input.setup.units[0].position = {whole(100), whole(400), {}};
        input.setup.units[1].type_id = 21; // a tank that outranges the infantry
        input.setup.units[1].position = {whole(700), whole(400), {}};
        input.content.land.companies.front().formation_spacing = Fixed::from_ratio(fifths, 5).value();
        for (auto& health : input.content.durability.profiles)
            health.max_hull = whole(front_dies && health.type_id == 12 ? 4 : 100000);
        auto& tank = input.content.combat.profiles[1];
        tank.max_attack_distance = whole(650);
        auto& gun = tank.weapons.front();
        gun.range = whole(650); gun.pulse_count = 1; gun.min_recharge_hundredths = gun.max_recharge_hundredths = 300;
        gun.shot->speed = whole(60); gun.shot->max_travel = whole(1500); gun.shot->damage = whole(100);
        auto session = take(TacticalSession::create(input.setup, input.content));
        const auto victim = [&] {
            const auto movement = session.land_movement();
            for (const auto& member : movement->members()) if (movement->squads()[member.squad].object == 2) return member.object;
            throw std::runtime_error("missing target");
        }();
        must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        std::set<sim::EntityId> shooters;
        double nearest_at_fire = 0;
        for (int tick = 0; tick < 1500; ++tick) {
            const auto output = take(session.step(executor));
            std::map<sim::EntityId, double> alive;
            for (const auto& member : session.land_movement()->members())
                if (session.land_movement()->squads()[member.squad].object == 1)
                    alive[member.object] = std::hypot(700.0 - units(member.position.x), 400.0 - units(member.position.y));
            if (alive.empty()) break;
            for (const auto& event : output.snapshot->combat_events()) {
                if (event.kind != CombatEventKind::weapon_fired || !alive.contains(event.shooter)) continue;
                if (shooters.empty()) for (const auto& [id, distance] : alive)
                    nearest_at_fire = nearest_at_fire == 0 ? distance : std::min(nearest_at_fire, distance);
                shooters.insert(event.shooter);
            }
        }
        if (front_dies) {
            expect(!shooters.empty(), (name + ": the survivors fire once the squad has reached its range").c_str());
            expect(shooters.empty() || nearest_at_fire > 152.0,
                (name + ": every survivor stands beyond its own range at the first shot: " + std::to_string(nearest_at_fire)).c_str());
        } else {
            expect(shooters.size() == 9, (name + ": all nine soldiers fire, not " + std::to_string(shooters.size())).c_str());
        }
        if (fifths == 1) expect(session.durability_state(victim)->hull < whole(100000), (name + ": the survivors hit").c_str());
    }
}

// LC-29: a hardpoint gun tests its own range at the shot. With a range equal to the attack distance it fires only if the
// walk goes on to that distance instead of stopping at the outer edge of the squad's reach.
void mounted_guns() {
    sim::InlineExecutor executor;
    const auto units = [](const Fixed value) { return static_cast<double>(value.raw()) / Fixed::scale; };
    for (const bool tank : {true, false}) {
        const auto name = std::string(tank ? "a tank" : "an infantry squad") + " with hardpoint guns only";
        auto input = scenario(tank, 9);
        input.setup.units[0].position = {whole(100), whole(400), {}};
        input.setup.units[1].position = {whole(500), whole(400), {}};
        for (auto& health : input.content.durability.profiles) health.max_hull = whole(1000000);
        for (auto& profile : input.content.combat.profiles) {
            auto& gun = profile.weapons.front();
            gun.hardpoint = 1; gun.range = whole(150); gun.cone_width = whole(360); gun.cone_height = whole(180);
        }
        auto session = take(TacticalSession::create(input.setup, input.content));
        must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        std::size_t shots = 0;
        for (int tick = 0; tick < 700; ++tick)
            for (const auto& event : take(session.step(executor)).snapshot->combat_events())
                shots += event.kind == CombatEventKind::weapon_fired && session.unit_state(event.shooter)->owner == 1;
        double gap = 0;
        for (const auto& squad : session.land_movement()->squads())
            gap += (squad.object == 1 ? -1 : 1) * units(squad.position.x);
        expect(shots > 0, (name + " fires after its walk").c_str());
        expect(gap <= 150.0 && gap > 140.0, (name + " walks to its attack distance, not to " + std::to_string(gap)).c_str());
    }
}

// LC-29: a building is reached at its wall. A walk ends 10 inside that edge, neither at the edge (where a hardpoint gun of
// the same range stays silent) nor at the attack distance from the building's centre.
void building_walk() {
    sim::InlineExecutor executor;
    constexpr TypeId type = 32;
    constexpr int extent = 100;
    for (const bool tank : {true, false}) for (const bool mounted : {false, true}) {
        const auto name = std::string(tank ? "a tank" : "an infantry squad") + (mounted ? " with hardpoint guns only" : "");
        auto input = scenario(tank, 9);
        auto building = input.content.combat.profiles.front();
        building.type_id = type; building.weapons.clear();
        input.content.combat.profiles.push_back(building);
        input.content.combat.footprints.push_back({type, whole(extent), whole(extent), whole(extent)});
        auto health = input.content.durability.profiles.front();
        health.type_id = type;
        input.content.durability.profiles.push_back(health);
        for (auto& row : input.content.durability.profiles) row.max_hull = whole(1000000);
        if (mounted) for (auto& profile : input.content.combat.profiles) for (auto& gun : profile.weapons) {
            gun.hardpoint = 1; gun.cone_width = whole(360); gun.cone_height = whole(180);
        }
        input.setup.units[0].position = {whole(100), whole(400), {}};
        input.setup.units[1].position = {whole(600), whole(400), {}};
        input.setup.units[1].type_id = type;
        input.content.land.static_objects.push_back(type);
        LandOccupation occupation;
        occupation.object = 2;
        input.content.land.occupations.push_back(occupation);
        auto session = take(TacticalSession::create(input.setup, input.content));
        must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        std::size_t shots = 0;
        for (int tick = 0; tick < 600; ++tick)
            for (const auto& event : take(session.step(executor)).snapshot->combat_events())
                shots += event.kind == CombatEventKind::weapon_fired && session.unit_state(event.shooter)->owner == 1;
        double gap = 0;
        for (const auto& squad : session.land_movement()->squads())
            if (squad.object == 1) gap = 600.0 - static_cast<double>(squad.position.x.raw()) / Fixed::scale;
        expect(shots > 0, (name + " fires at a building after its walk").c_str());
        expect(gap <= 150.0 + extent - 10 && gap > 150.0 + extent - 20,
            (name + " stops 10 inside the reach of the building's wall, not at " + std::to_string(gap)).c_str());
    }
}

// LC-31: a tank whose gun turns 55 degrees either way, against a harmless target that outlasts the test.
Scenario limited_arc_scenario() {
    auto input = scenario(true, 1);
    input.content.combat.profiles.front().weapons.clear();
    for (auto& health : input.content.durability.profiles) health.max_hull = whole(100000);
    auto& gun = input.content.combat.profiles.back().weapons.front();
    gun.min_recharge_hundredths = gun.max_recharge_hundredths = 0;
    gun.object_turret_required = true;
    auto& pivot = gun.object_turret.emplace();
    pivot.speed = whole(3); pivot.yaw_extent = whole(55); pivot.pitch_extent = whole(60);
    pivot.pivot.z = whole(10);
    pivot.axes = {sim::math::Vec3{whole(1), {}, {}}, sim::math::Vec3{{}, whole(1), {}}, sim::math::Vec3{{}, {}, whole(1)}};
    gun.muzzles = {{whole(8), {}, whole(10)}};
    auto& tank = input.content.land.companies.back();
    tank.company.members.front().create_team = false; // a stock vehicle is its own body, without a squad container
    tank.members.front().locomotion.turn_rate = Fixed::from_ratio(1, 4).value();
    return input;
}

struct ArcRun { int first{-1}; std::size_t shots{}; LandMovingMember body; LandMoveOrder order{}; Bytes saved; };
ArcRun arc_run(const Scenario& input, const sim::PartitionExecutor& executor, const bool ordered, const int ticks, const bool resume = false) {
    auto session = take(TacticalSession::create(input.setup, input.content));
    if (ordered) must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    ArcRun result;
    for (int tick = 0; tick < ticks; ++tick) {
        if (resume && tick == 15) session = restore(session, input.content, executor);
        for (const auto& event : take(session.step(executor)).snapshot->combat_events()) {
            if (event.kind != CombatEventKind::weapon_fired) continue;
            if (result.first < 0) result.first = tick;
            ++result.shots;
        }
    }
    for (const auto& member : session.land_movement()->members()) {
        const auto& squad = session.land_movement()->squads()[member.squad];
        if (squad.object == 1) { result.body = member; result.order = squad.order; }
    }
    result.saved = save(session);
    return result;
}

// LC-31: a body turns on the spot until its limited turret can point at the target it was ordered onto, and walks out of
// its own minimum range. Neither happens to a body that never moved for a target it only found itself.
void limited_arc() {
    sim::InlineExecutor executor;
    auto input = limited_arc_scenario();
    input.setup.units[1].position.x = whole(10); // straight behind the tank, 90 of 150 away
    const auto start = input.setup.units[0].position;
    const auto turned = arc_run(input, executor, true, 300);
    expect(turned.first > 15 && turned.shots > 3, "an ordered target behind a limited turret is fired on once the body has turned");
    expect(turned.body.position.x == start.x && turned.body.position.y == start.y, "the body turns on the spot");
    expect(std::llabs(turned.body.facing.raw()) >= Fixed::scale / 2 - Fixed::scale / 360, "the turn ends facing the target");
    expect(turned.body.state == LandWalkState::stopped && turned.order != LandMoveOrder::following, "the turn ends at rest");
    expect(arc_run(input, executor, true, 300, true).saved == turned.saved, "a save taken in the middle of the turn continues it");
    platform::ThreadWorkerAdapter workers(4);
    expect(arc_run(input, workers, true, 300).saved == turned.saved, "the turn is the same on four workers");
    const auto found = arc_run(input, executor, false, 300);
    expect(found.shots == 0 && found.body.facing == Fixed{}, "a target nobody ordered does not turn a body that never moved");
    auto stubborn = input;
    stubborn.content.combat.profiles.front().turns_limited_turrets = false;
    const auto ignored = arc_run(stubborn, executor, true, 300);
    expect(ignored.shots == 0 && ignored.body.facing == Fixed{}, "a target type with Should_Cause_Limited_Turrets_To_Turn off does not either");

    input.content.combat.profiles.back().min_attack_distance = whole(60);
    input.setup.units[1].position.x = whole(130); // 30 away: walks until it is more than 62 away (60 and the target's 2), then turns
    const auto backed = arc_run(input, executor, true, 600);
    const auto gap = whole(130).raw() - backed.body.position.x.raw();
    expect(gap > whole(62).raw() && gap <= whole(85).raw(), "a squad ordered onto a target inside its minimum range walks out");
    expect(backed.shots > 3 && backed.body.state == LandWalkState::stopped, "and fires from there");
    const auto idle = arc_run(input, executor, false, 600);
    expect(idle.shots == 0 && idle.body.position.x == start.x, "without an order it stays where it is");
}

// LC-31, WWP-54: a stock MZ-8 has no turret. Its body turns one degree a frame, its gun admits ten degrees either way and
// its shot appears 30 frames after the charge starts.
Scenario fixed_gun_scenario() {
    auto input = limited_arc_scenario();
    auto& gun = input.content.combat.profiles.back().weapons.front();
    gun.object_turret.reset(); gun.object_turret_required = false;
    gun.cone_width = whole(10); gun.cone_height = whole(45);
    gun.min_recharge_hundredths = gun.max_recharge_hundredths = 530; gun.pulse_count = 1;
    gun.muzzle_delays = {30};
    gun.holds_fire_moving = true;
    input.content.land.companies.back().members.front().locomotion.turn_rate = Fixed::from_ratio(1, 12).value();
    return input;
}

// LC-31, WLPA-102: a stock swamp speeder turns 18 degrees a frame, its visible hull half as fast. The gun follows the body's
// own heading: it fires on the tenth frame of a half turn, while the hull is only halfway.
void fixed_gun_hull() {
    sim::InlineExecutor executor;
    constexpr double degrees = 360.0 / Fixed::scale;
    const auto apart = [](const Fixed a, const Fixed b) {
        return std::abs(static_cast<double>(sim::math::wrap_turn(Fixed::from_raw(a.raw() - b.raw())).raw())) * degrees;
    };
    auto input = fixed_gun_scenario();
    input.setup.units[1].position.x = whole(10); // straight behind the speeder
    auto& gun = input.content.combat.profiles.back().weapons.front();
    gun.cone_width = gun.cone_height = whole(30);
    gun.muzzle_delays.clear();
    // FC-11: a new gun first counts down a random part of its recharge. Without a recharge only the turn delays the first shot.
    const auto recharge = gun.max_recharge_hundredths;
    gun.min_recharge_hundredths = gun.max_recharge_hundredths = 0;
    auto& motion = input.content.land.companies.back().members.front().locomotion;
    motion.turn_rate = Fixed::from_ratio(3, 2).value();
    motion.secondary_angle = Fixed::from_ratio(1, 4).value();
    motion.secondary_min = Fixed::from_ratio(1, 5).value();
    motion.secondary_max = Fixed::from_ratio(7, 10).value();
    motion.secondary_in_place = Fixed::from_ratio(1, 2).value();

    auto session = take(TacticalSession::create(input.setup, input.content));
    must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    const auto body = [](const TacticalSession& run) { return run.land_movement()->members().front(); };
    const auto behind = Fixed::from_ratio(1, 2).value();
    int first = -1;
    for (int tick = 0; tick < 60 && first < 0; ++tick)
        for (const auto& event : take(session.step(executor)).snapshot->combat_events())
            if (event.kind == CombatEventKind::weapon_fired && first < 0) first = tick;
    const auto shot = body(session);
    std::cout << "a swamp speeder with its target behind it: fires at " << first << ", body " << apart(shot.facing, behind)
              << " and hull " << apart(shot.hull_facing(), behind) << " degrees off\n";
    expect(first >= 7 && first <= 12, "a gun on a body with a second heading fires after a half turn at the full rate");
    expect(apart(shot.facing, behind) <= 9.01, "the body itself faces the target at the shot");
    expect(apart(shot.hull_facing(), behind) > 60, "the gun does not wait for the visible hull");
    // With its recharge the same gun waits for the later of the two: here the countdown it was created with.
    auto loading = input;
    auto& slow = loading.content.combat.profiles.back();
    slow.weapons.front().min_recharge_hundredths = slow.weapons.front().max_recharge_hundredths = recharge;
    const auto countdown = initial_combat(slow, loading.setup.seed, 0, shot.object).weapons.front().countdown;
    testing::require(countdown > 12, "the drawn countdown outlasts the turn");
    expect(arc_run(loading, executor, true, static_cast<int>(countdown) + 1).first == static_cast<int>(countdown) - 1,
        "FC-11: a gun that faces its target still waits for its first countdown");
    const auto whole_run = arc_run(input, executor, true, 60);
    expect(apart(whole_run.body.facing, behind) < 0.01 && whole_run.body.hull_facing() == whole_run.body.facing,
        "the visible hull ends on the target as well");
    expect(arc_run(input, executor, true, 60, true).saved == whole_run.saved, "a save taken while the hull trails continues it");
    for (const unsigned count : {2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter workers(count);
        expect(arc_run(input, workers, true, 60).saved == whole_run.saved, "the trailing hull is the same on 2, 4 and 8 workers");
    }

    // The first shot kills the target long before a much slower hull is round. The hull still finishes its turn.
    auto orphan = input;
    orphan.content.land.companies.back().members.front().locomotion.secondary_in_place = Fixed::from_ratio(1, 20).value();
    for (auto& health : orphan.content.durability.profiles) if (health.type_id == 12) health.max_hull = whole(4);
    auto distant = orphan.setup.units[1];
    distant.entity_id = 3; distant.position = {whole(600), whole(100), {}}; // out of reach, so the battle goes on
    orphan.setup.units.push_back(distant);
    auto run = take(TacticalSession::create(orphan.setup, orphan.content));
    must(run.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    const auto alive = [&] {
        const auto squads = run.land_movement()->squads();
        return std::ranges::find(squads, EntityId{2}, &LandMovingSquad::object) != squads.end();
    };
    bool dead = false;
    double left = 0;
    for (int tick = 0; tick < 400; ++tick) {
        take(run.step(executor));
        if (!dead && !alive()) { dead = true; left = apart(body(run).hull_facing(), body(run).facing); }
    }
    expect(dead && left > 45, "the target dies while the visible hull is still turning");
    expect(body(run).hull_facing() == body(run).facing && apart(body(run).facing, behind) < 0.01, "the visible hull finishes the turn without a target");
}

void fixed_gun() {
    sim::InlineExecutor executor;
    constexpr double degrees = 360.0 / Fixed::scale;
    auto input = fixed_gun_scenario();
    input.setup.units[1].position.x = whole(10); // straight behind the tank, 90 of 150 away
    const auto start = input.setup.units[0].position;
    const auto turned = arc_run(input, executor, true, 300);
    expect(turned.first >= 176 && turned.first <= 182, "an ordered target behind a fixed gun is fired on when the body faces it, not ten degrees early");
    expect(turned.body.position.x == start.x && turned.body.position.y == start.y, "the body turns on the spot");
    expect(std::abs(std::abs(static_cast<double>(turned.body.facing.raw()) * degrees) - 180.0) < 0.01, "the turn ends exactly on the target");
    expect(arc_run(input, executor, true, 300, true).saved == turned.saved, "a save taken in the middle of the turn continues it");
    for (const unsigned count : {2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter workers(count);
        expect(arc_run(input, workers, true, 300).saved == turned.saved, "the turn is the same on 2, 4 and 8 workers");
    }
    const auto found = arc_run(input, executor, false, 300);
    expect(found.shots > 0 && found.first <= turned.first + 48, "a target the body found itself turns it as well, before any order or move");
    auto stubborn = input;
    stubborn.content.combat.profiles.front().turns_limited_turrets = false;
    expect(arc_run(stubborn, executor, true, 300).first == turned.first, "Should_Cause_Limited_Turrets_To_Turn is only about turrets");

    // The shot waits hidden at its muzzle, then flies.
    auto ahead = fixed_gun_scenario();
    auto session = take(TacticalSession::create(ahead.setup, ahead.content));
    must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    std::uint64_t fired = 0, moved = 0, hit = 0;
    sim::math::Vec3 muzzle;
    for (std::uint64_t tick = 1; tick <= 120 && !hit; ++tick) {
        const auto frame = take(session.step(executor));
        for (const auto& event : frame.snapshot->combat_events()) {
            if (event.kind == CombatEventKind::weapon_fired && !fired) { fired = tick; muzzle = event.origin; }
            if (event.kind == CombatEventKind::projectile_hit) hit = tick;
        }
        for (const auto& bolt : frame.snapshot->projectiles()) {
            expect(bolt.muzzle_delay_until + 1 == fired + 30, "the shot carries its muzzle's delay");
            if (!moved && bolt.position != muzzle) moved = tick;
        }
    }
    expect(fired > 0 && moved == fired + 31 && hit > moved, "the shot leaves its muzzle 31 frames after the charge starts and then hits");

    // On the move the gun is quiet, although its target lies straight ahead.
    const auto drive = [&](const bool holds) {
        auto field = fixed_gun_scenario();
        auto& gun = field.content.combat.profiles.back().weapons.front();
        gun.holds_fire_moving = holds;
        gun.min_recharge_hundredths = gun.max_recharge_hundredths = 0;
        auto run = take(TacticalSession::create(field.setup, field.content));
        must(run.submit({{0, 1, 1}, {1}, MovePayload{{whole(160), whole(100), {}}}}));
        std::pair<int, int> shots;
        for (int tick = 0; tick < 200; ++tick) {
            const auto frame = take(run.step(executor));
            const bool moving = run.land_movement()->members().front().speed > Fixed{};
            for (const auto& event : frame.snapshot->combat_events())
                if (event.kind == CombatEventKind::weapon_fired) ++(moving ? shots.first : shots.second);
        }
        return shots;
    };
    const auto quiet = drive(true), loud = drive(false);
    expect(quiet.first == 0 && quiet.second > 0, "a gun with an ATTACK clip waits until the body stands");
    expect(loud.first > 0, "one without the clip fires on the move");

    // The owner's case: an attack order in the middle of a move's turn. The body goes back to the target, not on to the old heading.
    auto redirect = take(TacticalSession::create(ahead.setup, ahead.content));
    must(redirect.submit({{0, 1, 1}, {1}, MovePayload{{whole(100), whole(300), {}}}}));
    const auto facing = [&] { return static_cast<double>(redirect.land_movement()->members().front().facing.raw()) * degrees; };
    for (int tick = 0; tick < 35; ++tick) take(redirect.step(executor));
    const auto turning = facing();
    expect(turning > 25, "the move turns the body away from the target");
    must(redirect.submit({{35, 1, 2}, {1}, AttackPayload{2}}));
    double farthest = 0;
    int answer = -1;
    for (int tick = 0; tick < 120; ++tick) {
        for (const auto& event : take(redirect.step(executor)).snapshot->combat_events())
            if (event.kind == CombatEventKind::weapon_fired && answer < 0) answer = tick;
        farthest = std::max(farthest, facing());
    }
    expect(farthest < turning + 3, "the attack order ends the old turn");
    expect(answer >= 0 && std::abs(facing()) < 0.01, "the body turns back, faces the target and fires");
    fixed_gun_hull();
}

// LC-31, the original's AT-ST and AT-AT (debug build, 2026-12-26): a vehicle walks past an enemy without turning back, and
// turns to it on the spot once it stands. A walker's last step may leave it up to ten degrees short.
// One that has not moved since it was created only turns when it holds an attack order, even one whose target is gone.
struct PassedRun {
    std::uint64_t held{}, stopped{}, shot{};
    bool strayed{};
    double off{};
    EntityId target{};
    LandMovingMember body;
    Bytes saved;
};
PassedRun passed_run(const Scenario& field, const sim::PartitionExecutor& executor, const bool resume = false) {
    constexpr double degrees = 360.0 / Fixed::scale;
    auto session = take(TacticalSession::create(field.setup, field.content));
    const auto body = [&] { return session.land_movement()->members().front(); };
    const auto shooter = body().object;
    must(session.submit({{0, 1, 1}, {1}, MovePayload{{whole(260), whole(100), {}}}}));
    PassedRun result;
    bool moved = false;
    auto last = body();
    for (std::uint64_t tick = 1; tick <= 420; ++tick) {
        const auto step = take(session.step(executor));
        const auto now = body();
        if (now.position != last.position) { moved = true; result.stopped = 0; }
        else if (moved && !result.stopped) result.stopped = tick;
        if (!result.stopped && std::llabs(now.facing.raw()) * degrees > 15) result.strayed = true;
        const auto target = session.combat_state(shooter)->attack_target;
        if (result.stopped && !result.held && target != invalid_entity_id) { result.held = tick; result.target = target; }
        for (const auto& event : step.snapshot->combat_events())
            if (result.stopped && !result.shot && event.kind == CombatEventKind::weapon_fired && event.shooter == shooter) result.shot = tick;
        if (resume && result.held && tick == result.held + 12) session = restore(session, field.content, executor);
        last = now;
    }
    result.body = last;
    const auto& enemy = field.setup.units[1].position;
    const auto bearing = std::atan2(static_cast<double>(enemy.y.raw() - last.position.y.raw()),
        static_cast<double>(enemy.x.raw() - last.position.x.raw())) * 180.0 / 3.14159265358979323846;
    result.off = std::remainder(bearing - static_cast<double>(last.facing.raw()) * degrees, 360.0);
    result.saved = save(session);
    return result;
}

Scenario passing_walker() {
    auto field = barrage_walker();
    for (auto& health : field.content.durability.profiles) health.max_hull = whole(100000);
    auto& motion = field.content.land.companies.back().members.front().walker;
    motion.frames = {30, 30, 30, 30, 0};
    motion.steps = {whole(1), whole(1), whole(1), whole(1), {}};
    return field;
}

void vehicle_turns_after_move() {
    sim::InlineExecutor serial;
    for (const bool walker : {true, false}) {
        auto field = walker ? passing_walker() : limited_arc_scenario();
        field.setup.units[1].position = {whole(160), whole(150), {}};
        const auto name = std::string(walker ? "a walker" : "a tank with a limited turret");
        const auto first = passed_run(field, serial);
        std::cout << name << " past an enemy: stops " << first.stopped << ", holds it " << first.held << ", fires " << first.shot
                  << ", ends " << first.off << " degrees off\n";
        expect(first.stopped > 60 && first.body.position.x > whole(230), (name + " finishes its move past the enemy").c_str());
        expect(!first.strayed, (name + " does not turn back while it walks").c_str());
        expect(first.held >= first.stopped && first.held <= first.stopped + 46,
            (name + " takes the enemy behind it on its first scan at rest").c_str());
        expect(first.shot >= first.held + 10 && first.shot <= first.held + 120, (name + " fires once its turret bears").c_str());
        expect(std::abs(first.off) <= (walker ? 10.01 : 1.0), (name + " ends facing the enemy").c_str());
        expect(first.body.state == LandWalkState::stopped && !first.body.walker.pivot.clip, (name + " stands still afterwards").c_str());
        expect(passed_run(field, serial, true).saved == first.saved, (name + " continues its turn from a save").c_str());
        for (const unsigned count : {2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter pool(count);
            expect(passed_run(field, pool).saved == first.saved, (name + " turns the same on 2, 4 and 8 workers").c_str());
        }
        auto stubborn = field;
        stubborn.content.combat.profiles.front().turns_limited_turrets = false;
        const auto ignored = passed_run(stubborn, serial);
        expect(!ignored.shot && std::abs(ignored.off) > 90,
            (name + " does not turn to a type with Should_Cause_Limited_Turrets_To_Turn off").c_str());
        // LC-29: at equal priority the enemy the turret already points at wins from a nearer one behind.
        auto pair = field;
        auto ahead = pair.setup.units[1];
        ahead.entity_id = 3; ahead.position = {whole(390), whole(100), {}};
        pair.setup.units.push_back(ahead);
        const auto chosen = passed_run(pair, serial);
        expect(chosen.shot && std::abs(chosen.off) > 90, (name + " prefers an enemy its turret points at to a nearer one behind it").c_str());
    }
}

void attack_order_outlives_target() {
    sim::InlineExecutor serial;
    for (const bool ordered : {true, false}) {
        auto field = passing_walker();
        auto behind = field.setup.units[1];
        behind.entity_id = 3; behind.position = {whole(10), whole(100), {}};
        field.setup.units.push_back(behind);
        // The scan prefers the enemy ahead, which dies: a single soldier with a few points of health.
        for (auto& health : field.content.durability.profiles) if (health.type_id == 12) health.max_hull = whole(12);
        auto session = take(TacticalSession::create(field.setup, field.content));
        const auto body = [&] { return session.land_movement()->members().front(); };
        const auto start = body().position;
        if (ordered) must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        bool ahead = true, turned = false;
        for (int tick = 0; tick < 600; ++tick) {
            take(session.step(serial));
            const auto squads = session.land_movement()->squads();
            ahead = std::ranges::find(squads, EntityId{2}, &LandMovingSquad::object) != squads.end();
            if (body().walker.pivot.clip) { expect(!ahead, "the walker keeps to the enemy ahead while it lives"); turned = true; }
        }
        expect(!ahead && body().position == start, "the enemy ahead dies and the walker stays where it is");
        expect(turned == ordered, ordered ? "a walker whose ordered target is gone turns to the enemy behind it"
            : "a walker that neither moved nor held an order does not turn to the enemy behind it");
    }
}

// LC-31/WLAB-35: when a Barrage behind it expires, the walker turns back to the enemy it can see. The original starts that
// turn 5 to 7 ticks after the expiry and fires 30 to 39 after it.
void walker_returns_after_barrage() {
    sim::InlineExecutor serial;
    auto field = passing_walker();
    auto session = take(TacticalSession::create(field.setup, field.content));
    const auto body = [&] { return session.land_movement()->members().front(); };
    const auto shooter = body().object;
    must(session.submit({{0, 1, 1}, {1}, MovePayload{{whole(130), whole(100), {}}}}));
    std::uint64_t tick = 0;
    for (; tick < 150; ++tick) take(session.step(serial));
    expect(body().position.x > whole(110) && body().state == LandWalkState::stopped, "the walker has moved and stands");
    const sim::math::Vec3 point{whole(30), whole(100), {}};
    must(session.submit({{tick, 1, 2}, {1}, AreaAbilityPayload{AbilityKind::barrage, point}}));
    std::uint64_t expiry = 0, turned = 0, shot = 0;
    for (const auto end = tick + 400; tick < end && !shot; ++tick) {
        const auto step = take(session.step(serial));
        const auto slot = session.ability_state(shooter)->slots.front();
        if (!expiry) { if (!slot.active && !slot.position) expiry = tick; continue; }
        if (!turned && body().walker.pivot.clip) turned = tick;
        for (const auto& event : step.snapshot->combat_events())
            if (event.kind == CombatEventKind::weapon_fired && event.shooter == shooter && event.target != invalid_entity_id) shot = tick;
    }
    std::cout << "a walker after a barrage: expires " << expiry << ", turns " << turned << ", fires " << shot << '\n';
    expect(expiry && turned >= expiry && turned <= expiry + 3, "the end of a Barrage turns the walker back at once");
    expect(shot >= expiry + 15 && shot <= expiry + 90, "it fires at the visible enemy again");
}

// LC-31: bring a new enemy into range behind the planted walker only after the first order is over.
// The Barrage cases start without any movement. Only the rear point requires an initial pivot.
void walker_turn_orders() {
    sim::InlineExecutor serial;
    enum class Start { move, attack, rear, forward, cancelled, early };
    for (const auto start : {Start::move, Start::attack, Start::rear, Start::forward, Start::cancelled, Start::early}) {
        const bool cancelled = start == Start::cancelled || start == Start::early;
        const bool reversed = start == Start::attack || start == Start::rear || start == Start::cancelled;
        auto field = passing_walker();
        field.setup.units[0].position.x = whole(300);
        field.setup.units[1].position.x = whole(reversed ? 560 : 40);
        if (start == Start::attack) {
            auto victim = field.setup.units[1];
            victim.entity_id = 3;
            victim.position.x = whole(210);
            field.setup.units.push_back(victim);
        }
        auto session = take(TacticalSession::create(field.setup, field.content));
        const auto shooter = member_of(session, 1);
        const auto target = member_of(session, 2);
        if (start == Start::move) must(session.submit({{5, 1, 1}, {1}, MovePayload{{whole(350), whole(100), {}}}}));
        else if (start == Start::attack) must(session.submit({{5, 1, 1}, {1}, AttackPayload{3}}));
        else {
            const sim::math::Vec3 mark{whole(start == Start::forward ? 390 : 210), whole(100), {}};
            must(session.submit({{5, 1, 1}, {1}, AreaAbilityPayload{AbilityKind::barrage, mark}}));
            if (cancelled) {
                const std::uint64_t cancel_tick = start == Start::early ? 6 : 15;
                must(session.submit({{cancel_tick, 1, 2}, {1}, AbilityPayload{AbilityKind::barrage, AbilityAction::deactivate}}));
            }
        }
        for (int tick = 0; tick < 200; ++tick) take(session.step(serial));
        const auto planted = session.land_movement()->members().front();
        expect(start == Start::move ? planted.position.x > whole(320) : planted.position.x == whole(300),
            "only the move trial translated the walker");
        expect((std::llabs(planted.facing.raw()) > Fixed::scale / 4) == reversed, "the walker finished its first turn");
        if (start == Start::rear || start == Start::forward) {
            const auto slot = session.ability_state(shooter)->slots.front();
            expect(slot.started_tick && !slot.active && !slot.position, "the stationary Barrage fired and expired");
        } else if (cancelled) {
            const auto slot = session.ability_state(shooter)->slots.front();
            expect(!slot.started_tick && !slot.active && !slot.position && !slot.ready_tick,
                "cancelling the mark during a pivot starts neither the Barrage nor its recharge");
        }
        for (const bool stop : {false, true}) {
            auto trial = restore(session, field.content, serial);
            if (stop) must(trial.submit({{200, 1, 3}, {1}, StopPayload{}}));
            if (start == Start::attack)
                must(trial.submit({{205, 2, 1}, {member_of(trial, 3)}, DamagePayload{whole(1000000)}}));
            must(trial.submit({{210, 2, 2}, {2}, MovePayload{{whole(reversed ? 390 : 230), whole(100), {}}}}));
            bool pivot = false, shot = false;
            for (int tick = 200; tick < 570; ++tick) {
                const auto step = take(trial.step(serial));
                const auto& body = trial.land_movement()->members().front();
                pivot |= body.walker.pivot.clip != 0;
                for (const auto& event : step.snapshot->combat_events())
                    if (event.kind == CombatEventKind::weapon_fired && event.shooter == shooter && event.target == target)
                        shot = true;
            }
            expect(trial.land_movement()->members().front().position == planted.position, "the walker stays planted");
            const auto name = start == Start::move ? "Move" : start == Start::attack ? "Attack"
                : start == Start::rear ? "rear Barrage" : start == Start::early ? "Barrage cancelled before pivot"
                : start == Start::cancelled ? "Barrage cancelled during pivot" : "forward Barrage";
            expect(pivot == !stop && shot == !stop, (std::string(name) + (stop ? " then Stop holds the bearing"
                : " allows turning and firing at the new enemy")).c_str());
        }
    }
}

// WLAB-35: before the first leg step Stop releases the gun. During the step the volley still fires.
void barrage_stop_during_pivot() {
    constexpr std::uint64_t marked = 5;
    const sim::math::Vec3 mark{whole(210), whole(100), {}};
    auto field = passing_walker();
    field.setup.units[0].position.x = whole(300);
    field.setup.units[1].position.x = whole(560);
    struct Run { std::uint64_t first{}, last{}; unsigned shots{}; bool turned_back{}; Bytes saved; };
    const auto run = [&](const std::uint64_t delay, const sim::PartitionExecutor& executor, const bool resume) {
        const bool late = delay == 22;
        auto setup = field.setup;
        if (!late) setup.units[1].position.x = whole(40);
        auto session = take(TacticalSession::create(setup, field.content));
        const auto body = [&] { return session.land_movement()->members().front(); };
        const auto shooter = member_of(session, 1);
        const auto slot = [&] { return session.ability_state(shooter)->slots.front(); };
        must(session.submit({{marked, 1, 1}, {1}, AreaAbilityPayload{AbilityKind::barrage, mark}}));
        must(session.submit({{marked + delay, 1, 2}, {1}, StopPayload{}}));
        Run result;
        for (std::uint64_t tick = 0; tick < 200; ++tick) {
            const auto step = take(session.step(executor));
            for (const auto& event : step.snapshot->combat_events()) {
                if (event.kind != CombatEventKind::weapon_fired || event.shooter != shooter) continue;
                expect((event.outcome & fired_barrage_shot) && event.target == invalid_entity_id, "only the mark is fired at");
                if (!result.shots++) result.first = tick;
                result.last = tick;
            }
            if (tick < marked + delay) continue;
            if (tick == marked + delay) {
                expect(step.diagnostics.empty() && slot().position == mark && !slot().active && !slot().started_tick,
                    "Stop before the first shot leaves the ability pending and starts no countdown");
                if (late) expect(body().walker.pivot.rate > Fixed{}, "the committed step is still turning at Stop");
                if (resume) session = restore(session, field.content, executor);
            }
            if (late) continue;
            expect(body().facing == Fixed{}, "a Stop before the first pivot step holds the bearing");
            const auto clip = body().walker.pivot.clip;
            const auto sample = tick + 1 - marked;
            if (delay == 5 && sample < 8)
                expect(clip == 1 || clip == 6, "Stop lets the opening finish");
            else if (delay == 5 && sample < 13)
                expect(clip == 5 || clip == 10, "the opening hands straight to the exit");
            else expect(!clip, "the walker rests before admission or after the exit");
            bool on = false;
            for (const auto& unit : step.snapshot->instances()) if (unit.entity_id == shooter)
                for (const auto& status : unit.abilities) on |= status.kind == AbilityKind::barrage && status.active;
            expect(on, "the stopped Barrage is still reported as on");
        }
        expect(body().position.x == whole(300) && !body().walker.pivot.clip, "the walker stands where it was");
        if (!late) {
            auto cancelled = restore(session, field.content, executor);
            must(cancelled.submit({{200, 1, 3}, {1}, AbilityPayload{AbilityKind::barrage, AbilityAction::deactivate}}));
            take(cancelled.step(executor));
            expect(!cancelled.ability_state(shooter)->slots.front().position, "a stopped Barrage can still be cancelled");
            auto moved = restore(session, field.content, executor);
            must(moved.submit({{200, 1, 3}, {1}, MovePayload{{whole(350), whole(100), {}}}}));
            take(moved.step(executor));
            expect(!moved.ability_state(shooter)->slots.front().position, "a move ends a stopped Barrage");
            // A rear contact can be picked on successive scans without being held between them.
            const auto enemy = member_of(session, 2);
            must(session.submit({{200, 2, 1}, {2}, MovePayload{{whole(210), whole(105), {}}}}));
            unsigned contacts = 0;
            bool held = false;
            for (unsigned tick = 200; tick < 570; ++tick) {
                const auto step = take(session.step(executor));
                const bool picked = session.combat_state(shooter)->attack_target == enemy;
                if (picked && !held) ++contacts;
                held = picked;
                expect(body().facing == Fixed{} && slot().position == mark && !slot().started_tick,
                    "a rear contact cannot restart the pivot or volley or cancel the pending ability");
                for (const auto& event : step.snapshot->combat_events())
                    expect(event.kind != CombatEventKind::weapon_fired || event.shooter != shooter,
                        "the rear contact stays outside the arc");
            }
            expect(contacts > 1, "the stopped walker scans and releases a tank behind it");
            // Exercise the gun independently of the scan. Only observe the turn, before alignment.
            must(session.submit({{570, 2, 2}, {2}, MovePayload{{whole(365), whole(185), {}}}}));
            bool tracked = false;
            for (unsigned tick = 570; tick < 820 && !tracked; ++tick) {
                take(session.step(executor));
                const auto turret = session.combat_state(shooter)->weapons.front().turret;
                tracked = turret && turret->target == enemy && turret->yaw != Fixed{};
            }
            expect(tracked && slot().position == mark && !slot().started_tick,
                "the gun is free to track an enemy while Barrage remains pending");
        } else {
            const auto planted = body().facing;
            expect(std::llabs(planted.raw()) > Fixed::from_ratio(3, 8).value().raw()
                    && std::llabs(planted.raw()) < Fixed::from_ratio(5, 12).value().raw(),
                "the walker plants at the end of the step that was under way");
            expect(slot().started_tick == result.first && !slot().active && !slot().position && slot().ready_tick,
                "the Barrage ran for its duration from the first shot");
            must(session.submit({{210, 2, 1}, {2}, MovePayload{{whole(390), whole(100), {}}}}));
            for (std::uint64_t tick = 200; tick < 570; ++tick) {
                const auto step = take(session.step(executor));
                result.turned_back |= body().facing != planted;
                for (const auto& event : step.snapshot->combat_events())
                    result.turned_back |= event.kind == CombatEventKind::weapon_fired && event.shooter == shooter;
            }
        }
        result.saved = save(session);
        return result;
    };
    sim::InlineExecutor serial;
    for (const std::uint64_t delay : {1U, 5U, 22U}) {
        const auto out = run(delay, serial, false);
        std::cout << "Barrage stopped after " << delay << ": " << out.shots << " shots, first " << out.first << ", last " << out.last << '\n';
        if (delay < 22) expect(!out.shots, "a gun that cannot bear on the mark stays silent");
        else {
            // The original's first projectile appeared 31 and 32 frames after the mark.
            const auto first = out.first + 1 - marked;
            expect(first >= 30 && first <= 32, "the turret opens fire once it bears from the planted hull");
            const auto duration = field.content.abilities.profiles.back().abilities.front().expiration_frames;
            expect(out.shots >= 4 && out.last <= out.first + duration && out.last + 30 >= out.first + duration,
                "the stopped walker fires for the whole duration");
            expect(!out.turned_back, "the Stop still withholds the turn to a new enemy after expiry");
        }
        expect(run(delay, serial, true).saved == out.saved, "a save taken at the Stop continues it");
        for (const unsigned count : {2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter pool(count);
            expect(run(delay, pool, false).saved == out.saved, "the Stop is the same on 2, 4 and 8 workers");
        }
    }
}

// LC-31: a wall right behind the squad does not keep it inside its minimum range; it walks around it.
void walled_walk_out() {
    auto input = scenario(true, 1);
    auto& content = input.content;
    content.combat.profiles.front().weapons.clear();
    for (auto& health : content.durability.profiles) health.max_hull = whole(100000);
    auto& tank = content.land.companies.back();
    tank.company.members.front().create_team = false;
    tank.members.front().hard_x = tank.members.front().hard_y = whole(9);
    auto& gun = content.combat.profiles.back();
    gun.min_attack_distance = whole(60); gun.max_attack_distance = gun.weapons.front().range = whole(400);
    input.setup.units[0].position = {whole(500), whole(400), {}};
    input.setup.units[1].position = {whole(530), whole(400), {}}; // 30 away, on the side without the wall
    sim::InlineExecutor executor;
    platform::ThreadWorkerAdapter workers(4);
    // Blocks of ground 20 to 80 behind it: 100 wide, and 260 wide.
    for (const std::size_t reach : {2U, 6U}) {
        std::vector<std::string> rows(40, std::string(64, '.'));
        for (auto row = 20 - reach; row <= 20 + reach; ++row) for (std::size_t column = 21; column <= 23; ++column) rows[row][column] = '#';
        content.land_terrain = make_field(rows).terrain;
        const auto out = arc_run(input, executor, true, 1200);
        const auto gap = std::hypot(static_cast<double>(whole(530).raw() - out.body.position.x.raw()),
            static_cast<double>(whole(400).raw() - out.body.position.y.raw())) / Fixed::scale;
        std::cout << "walk-out around a wall " << reach << ": ends " << gap << " away, " << out.shots << " shots\n";
        expect(gap > 62 && gap < 90 && out.body.state == LandWalkState::stopped, "a squad with a wall behind it walks out around the wall");
        expect(out.shots > 3, "and fires from there");
        expect(arc_run(input, executor, true, 1200, true).saved == out.saved, "a save taken on the way continues it");
        expect(arc_run(input, workers, true, 1200).saved == out.saved, "the way around is the same on four workers");
    }
}

// LC-31: a target larger than the fifth between the minimum and the attack distance. A building blocks the ground and counts
// from its centre, without its size; a body that does not block it counts with its half size, and the walk goes beyond that.
void large_target() {
    platform::ThreadWorkerAdapter workers(4);
    sim::InlineExecutor executor;
    constexpr TypeId type = 32;
    // The front half size of a vehicle counts from any place that is not exactly side on (the original's test).
    enum class Target { vehicle, starting, raised }; // a building raised during the battle has no ground row
    struct Case { const char* name; Target kind; int front, side, start, aside; double nearest, farthest; };
    for (const auto& run : {Case{"beyond the minimum from a building's centre", Target::starting, 100, 100, 90, 0, 89.9, 90.1},
             Case{"within the minimum from a building's centre", Target::starting, 100, 100, 30, 0, 60, 80},
             Case{"beyond the minimum from the centre of a building raised in the battle", Target::raised, 100, 100, 90, 0, 89.9, 90.1},
             Case{"within the minimum from the centre of a building raised in the battle", Target::raised, 100, 100, 30, 0, 60, 80},
             Case{"beside a vehicle with half sizes of 60", Target::vehicle, 60, 60, 90, 0, 120, 140},
             Case{"exactly side on to a long vehicle", Target::vehicle, 40, 10, 50, 0, 70, 80},
             Case{"a little off the side of a long vehicle", Target::vehicle, 40, 10, 50, 5, 100, 112}}) {
        auto input = limited_arc_scenario();
        auto& content = input.content;
        for (auto& row : content.combat.profiles) if (!row.weapons.empty()) row.min_attack_distance = whole(60);
        // Straight behind the tank, out of its gun's arc: it can only fire once it has turned.
        input.setup.units[0].position = {whole(500), whole(400), {}};
        input.setup.units[1].position = {whole(500 - run.start), whole(400 + run.aside), {}};
        const auto target = input.setup.units[1].position;
        if (run.kind != Target::vehicle) {
            auto large = content.combat.profiles.front();
            large.type_id = type; large.weapons.clear();
            content.combat.profiles.push_back(large);
            content.combat.footprints.push_back({type, whole(run.front), whole(run.front), whole(run.side)});
            auto health = content.durability.profiles.front();
            health.type_id = type;
            content.durability.profiles.push_back(health);
            content.land.obstacle_types = {type};
            if (run.kind == Target::starting) {
                content.land.static_objects.push_back(type);
                LandOccupation occupation;
                occupation.object = 2;
                content.land.occupations.push_back(occupation);
            } else {
                content.land.point_objects.push_back(type);
            }
            input.setup.units[1].type_id = type;
        } else {
            const auto body = content.combat.profiles.front().type_id;
            const auto row = std::ranges::find(content.combat.footprints, body, &TargetFootprint::type_id);
            testing::require(row != content.combat.footprints.end(), "the target vehicle has a footprint");
            row->x_extent = whole(run.front); row->y_extent = whole(run.side);
            const auto half = Fixed::from_ratio(7071068, 10000000).value();
            input.setup.units[1].rotation = {{}, {}, half, half};
        }
        const auto out = arc_run(input, executor, true, 1500);
        const auto gap = std::hypot(static_cast<double>(out.body.position.x.raw() - target.x.raw()),
            static_cast<double>(out.body.position.y.raw() - target.y.raw())) / Fixed::scale;
        std::cout << "large target, " << run.name << ": from " << run.start << " to " << gap << ", " << out.shots << " shots\n";
        expect(gap >= run.nearest && gap <= run.farthest, (std::string("the squad ends where it may fire, ") + run.name).c_str());
        expect(out.shots > 3 && out.body.state == LandWalkState::stopped, (std::string("it stands and fires, ") + run.name).c_str());
        expect(arc_run(input, executor, true, 1500, true).saved == out.saved, "a save taken on the way continues it");
        expect(arc_run(input, workers, true, 1500).saved == out.saved, "the same on four workers");
    }
}

// LC-23..25. Duplicate local boxes still yield one typed hit. A miss in height must stay a miss even
// when the bodies share an XY position. Stop on the first hit so repeat damage on later frames is independent.
void crush_contact() {
    auto field = limited_arc_scenario();
    field.setup.units[1].position.x = whole(130);
    auto& crusher = field.content.combat.profiles.back();
    auto& target = field.content.combat.profiles.front();
    crusher.min_attack_distance = whole(60);
    crusher.squash_damage_type = 1;
    target.squashable = true;
    const CollisionBox foot{{whole(-4), whole(-4), whole(-2)}, {whole(6), whole(4), whole(2)}};
    crusher.crusher_boxes = {foot, foot};
    field.content.durability.damage->armor_mods[2] = Fixed::from_ratio(1, 16).value();
    sim::InlineExecutor serial;
    DamageKind death_kind{};
    const auto run = [&](const sim::PartitionExecutor& executor, bool resume = false, bool mode = false,
        bool walks = false) {
        death_kind = DamageKind::unspecified;
        auto session = take(TacticalSession::create(field.setup, field.content));
        const auto victim = member_of(session, 2);
        must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        if (mode) must(session.submit({{0, 2, 1}, {2}, AbilityPayload{AbilityKind::missile_shield, AbilityAction::activate}}));
        if (walks) must(session.submit({{0, 2, 1}, {2}, MovePayload{{whole(300), whole(100), {}}}}));
        for (int tick = 0; tick < 100; ++tick) {
            if (resume && tick == 10) session = restore(session, field.content, executor);
            const auto step = take(session.step(executor));
            for (const auto& event : step.snapshot->events())
                if (event.kind == EventKind::unit_destroyed && event.unit == victim) death_kind = event.damage_kind;
            const auto health = session.durability_state(victim);
            if (!health) return Fixed{};
            if (health->hull != whole(100000)) return health->hull;
        }
        return whole(100000);
    };
    expect(run(serial) == whole(37500), "one million crush damage through 1/16 armor once per victim");
    platform::ThreadWorkerAdapter parallel(4);
    expect(run(parallel, true) == whole(37500), "crush resumes through a checkpoint on four workers");
    field.content.durability.damage->armor_mods[2] = whole(1);
    crusher.squash_damage_kind = DamageKind::crush;
    expect(run(serial) == Fixed{} && death_kind == DamageKind::crush, "a lethal crush selects the crush death");
    crusher.squash_damage_kind = DamageKind::fire;
    expect(run(parallel) == Fixed{} && death_kind == DamageKind::fire, "a crusher can author another death kind");
    field.content.durability.damage->armor_mods[2] = Fixed::from_ratio(1, 16).value();
    crusher.squash_damage_kind = DamageKind::crush;
    // A slower victim that walks on is run down: the crusher follows it instead of stopping whenever it has moved.
    auto& prey = field.content.land.companies.front();
    const auto pace = prey;
    prey.company.team_max_speed = prey.effective_team_max_speed = whole(10);
    prey.company.members.front().max_speed = prey.members.front().locomotion.maximum_speed = whole(10);
    expect(run(serial, false, false, true) == whole(37500), "a crusher follows a victim that walks on");
    prey = pace;
    crusher.crusher_boxes = {{{whole(-4), whole(-4), whole(20)}, {whole(6), whole(4), whole(24)}}};
    expect(run(serial) == whole(100000), "a high crusher volume misses infantry");
    crusher.crusher_boxes = {foot};
    target.squashable = false;
    target.squashable_by_supercrusher = true;
    expect(!crusher.can_crush(target), "ordinary crusher cannot squash a supercrusher-only target");
    crusher.supercrusher = true;
    expect(run(serial) == whole(37500), "supercrusher admits the second target category");
    field.content.durability.profiles.front().scenario_invulnerable = true;
    expect(run(serial) == whole(100000), "crush honors invulnerability");
    field.content.durability.profiles.front().scenario_invulnerable = false;
    target.squashable = true;
    field.content.land.ability_effects = make_land_ability_effects();
    auto& actor = field.content.abilities.profiles.emplace_back();
    actor.type_id = 12;
    auto& row = actor.abilities.emplace_back();
    row.kind = AbilityKind::missile_shield;
    row.team = ability_kind_flags(row.kind).team;
    row.expiration_frames = 120;
    row.recharge_frames = 180;
    row.effective_radius = whole(140);
    row.modifiers.can_be_squashed = false;
    crusher.supercrusher = false;
    expect(run(serial, false, true) == whole(100000), "active mode vetoes normal crushing");
    crusher.supercrusher = true;
    expect(run(serial, false, true) == whole(37500), "supercrusher bypasses mode veto");
}

// LC-110..112 through a session: the owner's faction decides, and a save in the middle of the run continues it.
struct ScatterEnd { Bytes saved; bool alive{}; Fixed beside{}; Fixed ahead{}; };
ScatterEnd scatter_session(const Scenario& field, const sim::PartitionExecutor& executor, const std::int64_t end, const int ticks,
    const bool resume = false) {
    auto session = take(TacticalSession::create(field.setup, field.content));
    const auto victim = member_of(session, 2);
    const auto from = session.unit_state(victim)->position;
    must(session.submit({{0, 1, 1}, {1}, MovePayload{{whole(end), field.setup.units[0].position.y, {}}}}));
    for (int tick = 0; tick < ticks; ++tick) {
        if (resume && tick % 15 == 10) session = restore(session, field.content, executor);
        take(session.step(executor));
    }
    ScatterEnd result;
    result.saved = save(session);
    const auto unit = session.unit_state(victim);
    result.alive = unit && session.durability_state(victim);
    if (unit) {
        result.beside = Fixed::from_raw(unit->position.y.raw() - from.y.raw());
        result.ahead = Fixed::from_raw(unit->position.x.raw() - from.x.raw());
    }
    return result;
}

// A build that does not know a contact state refuses the save with an ordinary error. The state after the newest known one
// stands for what a build from before LC-110 finds in a save made while infantry runs: the check and its error are the same.
void unknown_contact_state(const Scenario& field) {
    sim::InlineExecutor serial;
    auto session = take(TacticalSession::create(field.setup, field.content));
    must(session.submit({{0, 1, 1}, {1}, MovePayload{{whole(400), whole(100), {}}}}));
    const LandContact* row = nullptr;
    for (int tick = 0; tick < 300 && row == nullptr; ++tick) {
        take(session.step(serial));
        for (const auto& contact : session.land_movement()->contacts())
            if (contact.state == LandContactState::fleeing) row = &contact;
    }
    testing::require(row != nullptr, "the infantry runs at some tick");
    checkpoint_detail::Writer head;
    head(row->first, row->second, row->primary, row->route_actor, row->recorded_member, row->kind, row->state);
    const auto good = take(session.save_land_checkpoint_state());
    const auto found = std::search(good.begin(), good.end(), head.bytes.begin(), head.bytes.end());
    testing::require(found != good.end(), "the saved land state holds the contact row");
    auto newer = good;
    auto& state = newer[static_cast<std::size_t>(found - good.begin()) + head.bytes.size() - 1U];
    state = static_cast<std::uint8_t>(state + 1U);
    auto loaded = restore(session, field.content, serial);
    expect(static_cast<bool>(loaded.load_land_checkpoint_state(good)), "a save made during the run loads");
    const auto before = save(loaded);
    const auto refused = loaded.load_land_checkpoint_state(newer);
    expect(!refused && refused.error().message.find("contacts") != std::string::npos,
        "an unknown contact state is refused with an error that names the contacts");
    expect(save(loaded) == before, "the refused load changes nothing");
}

// The same for formation squads: every soldier of player 2, and the squad that carries the setup's own id.
struct SquadScatter {
    Bytes saved;
    std::size_t soldiers{}, alive{}, running_saves{}; // running_saves: restores made while the squad ran
    double beside{}, room{}, nearest{1e9};            // the squad's end and its room by LC-111; the living soldier next to the line
};
SquadScatter squad_scatter(const Scenario& field, const sim::PartitionExecutor& executor, const Fixed half_width, const std::int64_t end,
    const int ticks, const bool resume = false) {
    const auto units = [](Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); };
    auto session = take(TacticalSession::create(field.setup, field.content));
    const auto line = field.setup.units[0].position.y;
    std::vector<EntityId> soldiers;
    double low_x = 1e9, high_x = -1e9, low_y = 1e9, high_y = -1e9;
    for (const auto& member : session.land_movement()->members()) {
        const auto unit = session.unit_state(member.object);
        if (!unit || unit->owner != 2) continue;
        soldiers.push_back(member.object);
        if (session.land_movement()->squads()[member.squad].object != 2) continue;
        // WLPA-95: the box of a container spans its soldiers' slots and their hard extents.
        low_x = std::min(low_x, units(member.slot.x) - units(member.hard_x)); high_x = std::max(high_x, units(member.slot.x) + units(member.hard_x));
        low_y = std::min(low_y, units(member.slot.y) - units(member.hard_y)); high_y = std::max(high_y, units(member.slot.y) + units(member.hard_y));
    }
    SquadScatter result;
    result.soldiers = soldiers.size();
    result.room = units(half_width) + std::hypot((high_x - low_x) / 2, (high_y - low_y) / 2) + 4;
    must(session.submit({{0, 1, 1}, {1}, MovePayload{{whole(end), line, {}}}}));
    for (int tick = 0; tick < ticks; ++tick) {
        if (resume && tick % 15 == 10) {
            const auto rows = session.land_movement()->contacts();
            result.running_saves += std::any_of(rows.begin(), rows.end(), [](const auto& row) { return row.state == LandContactState::fleeing; });
            session = restore(session, field.content, executor);
        }
        take(session.step(executor));
    }
    result.saved = save(session);
    for (const auto& squad : session.land_movement()->squads())
        if (squad.object == 2) result.beside = units(squad.position.y) - units(line);
    for (const auto id : soldiers) {
        const auto unit = session.unit_state(id);
        if (!unit || !session.durability_state(id)) continue;
        ++result.alive;
        result.nearest = std::min(result.nearest, std::abs(units(unit->position.y) - units(line)));
    }
    return result;
}
void show_squad(const std::string& name, const SquadScatter& run, const SquadScatter& stoic) {
    std::cout << name << ": alive " << run.alive << " of " << run.soldiers << ", squad ends " << run.beside << " beside (room " << run.room
              << "), nearest soldier " << run.nearest << "; without scatter alive " << stoic.alive << '\n';
}

Scenario scatter_field(const std::size_t count) {
    auto field = scenario(true, count);
    field.setup.units[1].position.x = whole(250);
    for (auto& profile : field.content.combat.profiles) profile.weapons.clear();
    auto& crusher = field.content.combat.profiles.back();
    crusher.squash_damage_type = 1;
    crusher.crusher_boxes = {CollisionBox{{whole(-4), whole(-4), whole(-2)}, {whole(6), whole(4), whole(2)}}};
    field.content.combat.profiles.front().squashable = true;
    auto& company = field.content.land.companies.back();
    company.company.members.front().create_team = false;
    company.members.front().locomotion.collision_class = units::LandCollisionGroup::vehicle;
    company.members.front().hard_x = company.members.front().hard_y = whole(9);
    field.content.land.crusher_prediction_distance = whole(60);
    field.content.land.fleeing_speed = whole(2);
    return field;
}

// A squad of five is one body: it needs room for its whole box, and its soldiers follow it at the raised limit.
void crusher_scatter_squad() {
    auto field = scatter_field(5);
    for (auto& unit : field.setup.units) unit.position.y = whole(400);
    auto& squad = field.content.land.companies.front();
    squad.company.team_type_authored = true;
    squad.company.team_locomotor = "LAND_TEAM_CONTAINER_LOCOMOTOR";
    for (auto& body : squad.members) body.hard_x = body.hard_y = whole(1);
    sim::InlineExecutor serial;
    const auto stoic = squad_scatter(field, serial, whole(9), 400, 400);
    field.content.combat.land_scattering_factions = {2};
    const auto runs = squad_scatter(field, serial, whole(9), 400, 400);
    show_squad("session squad scatter", runs, stoic);
    expect(stoic.soldiers == 5 && stoic.alive < 5, "LC-110: a squad that does not scatter loses soldiers");
    expect(runs.alive == 5, "LC-110: a squad of a scattering faction loses nobody");
    // The rings of a body this large lie up to 10 apart, so the 45 degree ray passes the room by at most 7.1.
    expect(runs.beside < 0 && -runs.beside > runs.room - 0.5 && -runs.beside < runs.room + 7.6, "LC-111: it makes room for its whole box, to the right");
    expect(runs.nearest > 9, "LC-111: no soldier is left in the crusher's lane");
    const auto resumed = squad_scatter(field, serial, whole(9), 400, 400, true);
    expect(resumed.running_saves > 0 && resumed.saved == runs.saved, "LC-112: a save while the squad runs continues it");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(squad_scatter(field, executor, whole(9), 400, 400, true).saved == runs.saved, "the squad scatter equals at 1/2/4/8 workers");
    }
    test_support::ReverseOrderExecutor reverse(4);
    expect(squad_scatter(field, reverse, whole(9), 400, 400).saved == runs.saved, "the squad scatter equals with reverse partitions");
}

void crusher_scatter_session() {
    auto field = scatter_field(1);
    sim::InlineExecutor serial;
    const auto stoic = scatter_session(field, serial, 400, 400);
    expect(!stoic.alive, "LC-110: infantry whose owner's faction does not scatter is run down");
    field.content.combat.land_scattering_factions = {1};
    expect(!scatter_session(field, serial, 400, 400).alive, "LC-110: the crusher's own faction does not count");
    field.content.combat.land_scattering_factions = {2};
    const auto runs = scatter_session(field, serial, 400, 400);
    // The room is half the crusher's width 9, the soldier's own 1.41 and 4: 14.41. The rings of a soldier this small lie 2.12
    // apart, so the 45 degree ray passes the room at most 1.5 further out.
    const auto units = [](Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); };
    std::cout << "session scatter: alive " << runs.alive << ", ends " << units(runs.ahead) << " ahead and " << units(runs.beside) << " beside\n";
    expect(runs.alive && units(runs.beside) < -14.41 && units(runs.beside) > -16, "LC-110/111: infantry of a scattering faction runs clear, to the right");
    expect(scatter_session(field, serial, 400, 400, true).saved == runs.saved, "a scatter resumes through checkpoints");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(scatter_session(field, executor, 400, 400, true).saved == runs.saved, "the scatter session equals at 1/2/4/8 workers");
    }
    test_support::ReverseOrderExecutor reverse(4);
    expect(scatter_session(field, reverse, 400, 400).saved == runs.saved, "the scatter session equals with reverse partitions");
    unknown_contact_state(field);
    crusher_scatter_squad();
}

// EN-02: the pool a land object gun pays from refills, so the gun does not fall silent for good after its first pool.
void energy_refill() {
    auto input = limited_arc_scenario();
    input.content.durability.damage->energy_recharge_frames = 30;
    input.content.durability.damage->energy_to_shield = whole(5);
    auto& health = input.content.durability.profiles.back();
    health.powered = true; health.max_energy = whole(20); health.energy_refresh = whole(20);
    input.content.combat.profiles.back().weapons.front().shot->energy_per_shot = whole(10);
    sim::InlineExecutor executor;
    const auto fed = arc_run(input, executor, true, 600);
    health.energy_refresh = {};
    const auto starved = arc_run(input, executor, true, 600);
    expect(starved.shots == 2, "a pool of 20 without a refill pays for two shots of 10");
    expect(fed.shots > 10, "a refilled pool keeps the land object gun firing");
}

// BP-01, EN-02: a land object that needs base power neither fires nor keeps its pool without a living allied bearer.
void base_power() {
    auto input = limited_arc_scenario();
    input.content.durability.damage->energy_recharge_frames = 30;
    input.content.durability.damage->energy_to_shield = whole(5);
    auto& tower = input.content.durability.profiles.back();
    tower.powered = true; tower.max_energy = whole(20); tower.energy_refresh = whole(20); tower.requires_base_power = true;
    input.content.combat.profiles.back().weapons.front().shot->energy_per_shot = whole(10);
    input.content.durability.profiles.front().provides_base_power = true; // the target's own type: an enemy bearer
    const auto pool = [](const Scenario& field, const std::uint64_t ticks) {
        auto session = take(TacticalSession::create(field.setup, field.content));
        sim::InlineExecutor executor;
        for (std::uint64_t tick = 0; tick < ticks; ++tick) take(session.step(executor));
        return session.durability_state(member_of(session, 1))->energy;
    };
    sim::InlineExecutor executor;
    expect(arc_run(input, executor, true, 200).shots == 0, "a tower without base power does not fire, whatever power the enemy has");
    expect(pool(input, 60) == Fixed{}, "and loses its pool on its next recharge");
    // Beside the body, so that the gun has to turn to it.
    const auto aimed = [](Scenario field, const bool ordered) {
        field.setup.units[1].position = {whole(170), whole(130), {}};
        auto session = take(TacticalSession::create(field.setup, field.content));
        sim::InlineExecutor executor;
        if (ordered) must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        for (int tick = 0; tick < 60; ++tick) take(session.step(executor));
        const auto state = session.combat_state(member_of(session, 1));
        return std::pair{state->attack_target, state->weapons.front().turret->yaw};
    };
    const std::pair idle{invalid_entity_id, Fixed{}};
    expect(aimed(input, true) == idle && aimed(input, false) == idle, "it has no target, ordered or found, and its gun does not turn");
    auto friendly = input.setup.units[1];
    friendly.entity_id = 3; friendly.owner = 1; friendly.position = {whole(100), whole(300), {}};
    input.setup.units.push_back(friendly);
    const auto powered = arc_run(input, executor, true, 200);
    expect(powered.shots > 4, "a living allied bearer powers it");
    const auto tracking = aimed(input, true);
    expect(tracking.first != invalid_entity_id && tracking.second > Fixed{}, "with power it aims at the same target");
    platform::ThreadWorkerAdapter workers(4);
    expect(arc_run(input, workers, true, 200).saved == powered.saved, "base power is the same on four workers");
    // UA-05: the snapshot says when the power goes, for the tower's power-down clip. A script kills the bearer.
    {
        auto session = take(TacticalSession::create(input.setup, input.content));
        const auto off = [&] {
            const auto snapshot = session.snapshot();
            const auto found = std::ranges::find(snapshot->instances(), member_of(session, 1), &TacticalInstance::entity_id);
            expect(found != snapshot->instances().end() && found->object_turret, "the tower stands with its turret");
            return found != snapshot->instances().end() && found->unpowered;
        };
        for (int tick = 0; tick < 5; ++tick) take(session.step(executor));
        expect(!off(), "a powered tower is published as powered");
        const auto generator = member_of(session, 3);
        must(session.submit({{5, 1, 1}, {generator}, DamagePayload{whole(1000000)}}));
        for (int tick = 0; tick < 5; ++tick) take(session.step(executor));
        expect(!session.durability_state(generator) && off(), "without its last bearer it is published as unpowered");
    }
    tower.requires_base_power = false;
    input.setup.units.pop_back();
    expect(arc_run(input, executor, true, 200).shots == powered.shots, "a type that does not need it fires the same without");
}

// DG-13, DG-15, EN-04, AB-22 on land: a shield gains its refresh on the unit's own frames, pays for it from the pool, stays
// under the cap while the depletion effect runs, and an active mode scales it.
void shield_recharge() {
    sim::InlineExecutor executor;
    auto input = scenario(true, 1);
    for (auto& gun : input.content.combat.profiles) gun.weapons.clear();
    auto& rules = *input.content.durability.damage;
    rules.shield_recharge_frames = 90; rules.energy_recharge_frames = 150; rules.energy_to_shield = whole(5);
    rules.depleted_disable_seconds = whole(5); rules.depleted_regen_cap = Fixed::from_ratio(1, 4).value();
    auto& tank = input.content.durability.profiles.back();
    tank.max_shields = whole(150); tank.shield_refresh = whole(8);
    tank.powered = true; tank.max_energy = whole(999); tank.energy_refresh = whole(999);
    const auto tank_of = [](const TacticalSession& session) {
        for (const auto& member : session.land_movement()->members())
            if (session.land_movement()->squads()[member.squad].object == 1) return member.object;
        return EntityId{};
    };
    struct Run { std::vector<std::pair<int, Fixed>> gains; Fixed last{}; Bytes saved; };
    const auto run = [&](const Scenario& world, const Fixed damage, const int ticks, const sim::PartitionExecutor& workers, const int resume = -1) {
        auto session = take(TacticalSession::create(world.setup, world.content));
        const auto id = tank_of(session);
        must(session.submit({{0, 1, 1}, {id}, DamagePayload{damage}}));
        Run result;
        std::optional<Fixed> before;
        for (int tick = 0; tick < ticks; ++tick) {
            if (tick == resume) session = restore(session, world.content, workers);
            take(session.step(workers));
            const auto now = session.durability_state(id)->shields;
            if (before && now != *before) result.gains.emplace_back(tick, Fixed::from_raw(now.raw() - before->raw()));
            before = now;
        }
        result.last = *before; result.saved = save(session);
        return result;
    };
    const auto hurt = run(input, whole(30), 500, executor);
    expect(hurt.gains.size() == 4 && hurt.last == whole(150), "a damaged land shield recharges to its maximum and stops there");
    for (std::size_t i = 0; i < hurt.gains.size(); ++i) {
        expect(hurt.gains[i].second == whole(i < 3 ? 8 : 6), "each land recharge adds Shield_Refresh_Rate up to the maximum");
        expect(i == 0 ? hurt.gains[i].first <= 90 : hurt.gains[i].first - hurt.gains[i - 1].first == 90,
            "a land shield recharges every ShieldRechargeIntervalInSecs on the unit's own phase");
    }
    expect(run(input, whole(30), 500, executor, 200).saved == hurt.saved, "a save between two land recharges keeps the phase");
    platform::ThreadWorkerAdapter four(4);
    expect(run(input, whole(30), 500, four).saved == hurt.saved, "land recharges are the same on four workers");

    const auto emptied = run(input, whole(160), 500, executor);
    expect(!emptied.gains.empty() && emptied.gains.front().second == Fixed::from_ratio(1, 4).value(),
        "an emptied land shield comes back only to the depletion cap while the effect runs");
    expect(emptied.last > whole(16), "and recharges at the full rate after it");

    auto poor = input;
    poor.content.durability.profiles.back().max_energy = whole(80); // two recharges of 8 at 5 a point
    poor.content.durability.profiles.back().energy_refresh = {};
    const auto unpaid = run(poor, whole(30), 500, executor);
    expect(unpaid.gains.size() == 2 && unpaid.last == whole(136), "a land shield stops recharging when the pool cannot pay");

    auto unpowered = input; // BP-01, EN-02: without base power the pool is empty from its first turn on
    unpowered.content.durability.profiles.back().requires_base_power = true;
    unpowered.content.durability.damage->energy_recharge_frames = 1;
    expect(run(unpowered, whole(30), 500, executor).gains.empty(), "and gains nothing without base power, which empties the pool");
}

void ground_blast_once() {
    auto input = scenario(true, 1);
    input.content.durability.profiles[0].max_hull = whole(100);
    input.content.combat.profiles[0].weapons.clear();
    auto& weapon = input.content.combat.profiles[1].weapons[0];
    weapon.pulse_count = 1; weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 1000;
    weapon.shot->damage = {}; weapon.shot->blast.damage = whole(6); weapon.shot->blast.radius = whole(100);
    weapon.shot->blast.max_delay = {};
    LandTerrainInput terrain;
    terrain.width = 32; terrain.height = 16; terrain.spacing = whole(20);
    terrain.heights.resize(32 * 16); terrain.surfaces.resize(32 * 16); terrain.passability.assign(32 * 16, clear);
    terrain.movement_masks = {{"walker", walker}};
    for (std::size_t row = 0; row < 16; ++row) terrain.heights[row * 32 + 7] = whole(30);
    input.content.land_terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(terrain))));
    auto session = take(TacticalSession::create(input.setup, input.content));
    const auto members = session.land_movement()->members();
    const auto victim = members[1].object;
    must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    sim::InlineExecutor executor;
    bool terminal = false;
    for (int i = 0; i < 400 && !terminal; ++i) {
        const auto output = take(session.step(executor));
        for (const auto& event : output.snapshot->combat_events())
            terminal |= event.kind == CombatEventKind::projectile_expired
                && event.outcome == static_cast<std::uint32_t>(ProjectileExpiryReason::ground_contact);
    }
    expect(terminal && session.durability_state(victim)->hull == whole(88),
        "a ridge terminal delivers one authored splash through shared armor damage");
    take(session.step(executor));
    expect(session.durability_state(victim)->hull == whole(88), "a spent ground shot has no second lifetime blast");
}

// LR2-14: a DEFAULT shot passes the hill between it and its target. Every other shot, and one whose target is gone, meets it.
void default_shots_pass_ground() {
    auto input = scenario(true, 1);
    input.setup.units[1].position.y = whole(110); // no axis of the way is exactly zero
    auto& victim_profile = input.content.combat.profiles[0];
    victim_profile.weapons.clear(); victim_profile.ranged_target_z_adjust = whole(2);
    input.content.durability.profiles[0].max_hull = whole(100);
    auto& weapon = input.content.combat.profiles[1].weapons[0];
    weapon.pulse_count = 1; weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 1000;
    LandTerrainInput terrain;
    terrain.width = 32; terrain.height = 16; terrain.spacing = whole(20);
    terrain.heights.resize(32 * 16); terrain.surfaces.resize(32 * 16); terrain.passability.assign(32 * 16, clear);
    terrain.movement_masks = {{"walker", walker}};
    for (std::size_t row = 0; row < 16; ++row) terrain.heights[row * 32 + 7] = whole(30);
    input.content.land_terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(terrain))));
    struct Result { bool hit{}, ground{}; Bytes saved; };
    const auto run = [&](const bool default_category, const bool lose_target, const sim::PartitionExecutor& executor) {
        auto content = input.content;
        content.combat.profiles[1].weapons[0].shot->default_category = default_category;
        auto session = take(TacticalSession::create(input.setup, content));
        const auto victim = session.land_movement()->members()[1].object;
        must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        Result result;
        bool removed = false;
        for (std::uint64_t tick = 0; tick < 200 && !result.hit && !result.ground; ++tick) {
            const auto output = take(session.step(executor));
            for (const auto& event : output.snapshot->combat_events()) {
                result.hit |= event.kind == CombatEventKind::projectile_hit && event.target == victim;
                result.ground |= event.kind == CombatEventKind::projectile_expired
                    && event.outcome == static_cast<std::uint32_t>(ProjectileExpiryReason::ground_contact);
            }
            if (lose_target && !removed && !output.snapshot->projectiles().empty()) {
                must(session.submit({{tick + 1, 1, 2}, {victim}, DamagePayload{whole(1000)}}));
                removed = true;
            }
        }
        result.saved = save(session);
        return result;
    };
    const sim::InlineExecutor serial;
    const auto passed = run(true, false, serial);
    expect(passed.hit && !passed.ground, "LR2-14: a DEFAULT shot on its way to its target passes the ridge and hits");
    const auto stopped = run(false, false, serial);
    expect(stopped.ground && !stopped.hit, "LR2-14: any other shot ends in the ridge, and the unit fires all the same (LR2-17)");
    const auto lost = run(true, true, serial);
    expect(lost.ground && !lost.hit, "LR2-14: without its target a DEFAULT shot meets the ground");
    const test_support::ReverseOrderExecutor reverse(4);
    expect(run(true, false, reverse).saved == passed.saved, "LR2-14: the ground test does not depend on the partitions");
}

void retained_contact_death() {
    const auto input = scenario(false, 2);
    auto session = take(TacticalSession::create(input.setup, input.content));
    auto saved = session.land_movement()->checkpoint();
    // WLPA-82: a contact names squad bodies; the casualties are soldiers of the blocking squad.
    const auto first = saved.squads[0].object, blocker_squad = saved.squads[1].object;
    const auto blocker = saved.members[2].object;
    const auto survivor = saved.members[3];
    LandContact contact;
    contact.first = first; contact.second = blocker_squad; contact.kind = LandContactKind::stopped_stopped;
    saved.contacts.push_back(contact);
    auto detached_movement = LandMovement::from_checkpoint(saved);
    expect(detached_movement.has_value(), "containment fixture starts with a valid movement roster");
    if (detached_movement) {
        auto detached = detached_movement->detach_squad(blocker_squad);
        expect(detached && detached->members.size() == 2 && detached_movement->squads().size() == 1
            && detached_movement->contacts().empty(), "detaching removes a whole squad and its contacts");
        if (detached) {
            const auto initial = detached->squad.position;
            const sim::math::Vec2 destination{Fixed::from_raw(initial.x.raw() + whole(20).raw()), initial.y};
            expect(detached_movement->restore_squad(std::move(*detached), destination)
                && detached_movement->squads().size() == 2 && detached_movement->members().size() == 4
                && LandMovement::from_checkpoint(detached_movement->checkpoint()).has_value(),
                "restoring a detached squad recovers its roster and valid movement state");
            expect(detached_movement->squads().back().position == destination,
                "restoring a detached squad moves its root to the chosen exit position");
        }
    }
    auto movement = LandMovement::from_checkpoint(std::move(saved));
    expect(movement.has_value(), "death fixture retains a valid stopped-pair blocker contact");
    if (!movement) return;
    expect(movement->remove_member(blocker) && movement->contacts().size() == 1,
        "a dead soldier does not end its squad's retained contact: the squad is the body");
    const auto remaining = std::find_if(movement->members().begin(), movement->members().end(),
        [&](const auto& row) { return row.object == survivor.object; });
    expect(remaining != movement->members().end() && remaining->slot == survivor.slot,
        "a casualty preserves the other member's formation slot");
    expect(movement->remove_member(survivor.object) && movement->squads().size() == 1 && movement->contacts().empty(),
        "the final member removes its squad, its body and the retained contact, and compacts the remaining squad bindings");
    expect(LandMovement::from_checkpoint(movement->checkpoint()).has_value(), "the casualty-compacted movement state remains restorable");
}

// LC-28/LC-29 (#5895): which squad member an idle attacker holds, for priority sets and each target comparison
// branch. Entity 1 is the attacker (infantry, player 1). Entity 2 is an enemy infantry squad, entity 3 an enemy
// tank squad that may walk in; both can shoot back, so their hulls are large unless the case needs a death.
// The scan judges candidates in ascending ID and the comparator is not transitive (a worse-ranked but nearer
// candidate beats the best so far), so a candidate wins on rank only when it comes after the held one: the
// walking squad is the tank, which has the higher ID.
struct Replacement {
    std::optional<Fixed> infantry_priority, tank_priority; // nullopt: the set excludes the type
    std::int64_t infantry_x{230};       // the enemy infantry stands at (infantry_x, 100): 130 from the attacker
    std::int64_t tank_start_y{500};     // the enemy tank starts at (100, tank_start_y)
    std::int64_t tank_y{190};           // and ends at (100, tank_y); the same value means it stands still
    std::int64_t leave_tick{};          // at this tick the infantry walks on to x = 1000 (0: never)
    bool infantry_unhittable{};         // the attacker's first weapon cannot hit infantry (its second can)
    bool attack_infantry{};             // an attack order on the infantry squad
    bool fragile_tank{};                // the tank dies to a few hits
};
Fixed half_steps(const std::int64_t halves) { return Fixed::from_ratio(halves, 2).value(); }

Scenario replacement_scenario(const Replacement& plan) {
    auto result = scenario(false, 1);
    auto& content = result.content;
    for (auto& health : content.durability.profiles) health.max_hull = whole(10000);
    if (plan.fragile_tank) content.durability.profiles[1].max_hull = whole(8);
    PrioritySet set;
    set.unlisted = whole(100);
    set.rows = {{12, plan.infantry_priority}, {22, plan.tank_priority}};
    content.combat.priority_sets.push_back(set);
    content.combat.profiles[0].priority_set = 0;
    if (plan.infantry_unhittable) {
        // Two object weapons: the first cannot hit the infantry category, the second can, so the infantry stays
        // suitable and only the comparator's hit test tells it from the tank.
        auto& weapons = content.combat.profiles[0].weapons;
        weapons.push_back(weapons[0]);
        weapons[0].category_restrictions = 1;
    }
    auto& units = result.setup.units;
    units.resize(3);
    units[0].entity_id = 1; units[0].type_id = 11; units[0].owner = 1;
    units[0].position = {whole(100), whole(100), {}};
    units[1] = units[0]; units[1].entity_id = 2; units[1].owner = 2;
    units[1].position = {whole(plan.infantry_x), whole(100), {}};
    units[2] = units[0]; units[2].entity_id = 3; units[2].type_id = 21; units[2].owner = 2;
    units[2].position = {whole(100), whole(plan.tank_start_y), {}};
    return result;
}

EntityId member_of(const TacticalSession& session, const EntityId root) {
    for (const auto& member : session.land_movement()->members())
        if (session.land_movement()->squads()[member.squad].object == root) return member.object;
    return invalid_entity_id;
}

void material_cover() {
    const auto half = Fixed::from_ratio(1, 2).value();
    const auto quarter = Fixed::from_ratio(1, 4).value();
    const auto amplified = Fixed::from_ratio(5, 4).value();
    auto input = scenario(true, 1);
    auto& content = input.content;
    for (auto& profile : content.durability.profiles) profile.max_hull = whole(200);
    content.combat.profiles[0].weapons.clear();
    auto& weapon = content.combat.profiles[1].weapons.front();
    weapon.pulse_count = 1;
    weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 1000;
    content.land.cover_damage_factors = {{12, half}, {22, quarter}};

    // LC-22: 128 x 1.25 x (1 - 0.5) gives 80 before cover and protection.
    auto profile = content.durability.profiles.front();
    profile.max_shields = whole(10);
    profile.shield_armor_type = 0;
    const auto remaining = [&](Fixed factor, bool projectile) {
        DurabilityState state;
        state.hull = profile.max_hull;
        state.shields = profile.max_shields;
        Hit hit;
        hit.amount = whole(128);
        hit.damage_type = 0;
        hit.projectile = projectile;
        hit.allow_diminishing_firepower = false;
        hit.defense = half;
        hit.cause_damage_multiplier = amplified;
        const auto result = take(apply_hit(profile, *content.durability.damage, state, hit, 1, factor));
        expect(result.absorbed == whole(10), "LC-21: shields take the covered amount first");
        return state.hull;
    };
    expect(remaining(half, true) == whole(170) && remaining(whole(1), true) == whole(130)
        && remaining(amplified, true) == whole(110) && remaining(half, false) == whole(50),
        "LC-21: cover stacks once after defense, accepts factors above unity and leaves scripted damage alone");
    {
        // Q24 ties round to even. Five raw units become two after defense, then two
        // after cover. Applying cover first would give six followed by three.
        DurabilityState state;
        state.hull = profile.max_hull;
        state.shields = profile.max_shields;
        Hit hit;
        hit.amount = Fixed::from_raw(5);
        hit.damage_type = 0;
        hit.projectile = true;
        hit.allow_diminishing_firepower = false;
        hit.defense = half;
        expect(take(apply_hit(profile, *content.durability.damage, state, hit, 1, amplified)).absorbed == Fixed::from_raw(2),
            "LC-22: defense rounds before material cover");
        hit.take_damage_multiplier = {};
        expect(take(apply_hit(profile, *content.durability.damage, state, hit, 2, amplified)).absorbed == Fixed{},
            "LC-21: cover leaves a blocked damage mode at zero");
    }

    LandTerrainInput field;
    field.width = 32; field.height = 16; field.spacing = whole(20);
    field.heights.resize(32 * 16); field.surfaces.assign(32 * 16, 1); field.passability.assign(32 * 16, clear);
    field.movement_masks = {{"walker", walker}};
    const sim::InlineExecutor serial;
    {
        // The shot lands in forest. The other infantry body stands on ordinary grass,
        // and a second tank in shrubbery takes its own factor and armor from the same blast.
        auto scene = input;
        auto& blast = scene.content.combat.profiles[1].weapons.front().shot->blast;
        blast.damage = whole(8); blast.radius = whole(100); blast.max_delay = {};
        auto other = scene.setup.units.back();
        other.entity_id = 3; other.position.y = whole(160);
        scene.setup.units.push_back(other);
        other.entity_id = 4; other.type_id = 21; other.position.y = whole(60);
        scene.setup.units.push_back(other);
        auto terrain = field;
        for (const auto column : {9U, 10U}) {
            terrain.surfaces[5 * 32 + column] = 9;
            terrain.surfaces[3 * 32 + column] = 10;
        }
        scene.content.land_terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(terrain))));
        auto session = take(TacticalSession::create(scene.setup, scene.content));
        const auto direct = member_of(session, 2), grass = member_of(session, 3), shrub = member_of(session, 4);
        must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        for (int tick = 0; tick < 400 && session.durability_state(direct)->hull == whole(200); ++tick)
            take(session.step(serial));
        expect(session.durability_state(direct)->hull == whole(192) && session.durability_state(grass)->hull == whole(184)
            && session.durability_state(shrub)->hull == whole(198),
            "LC-21: direct and two blast recipients use their own material, type and armor");
    }

    // Delayed damage is queued on grass. Only a recipient that walks past x=210
    // before delivery reaches tall grass. The original shooter remains in the open.
    for (std::size_t i = 0; i < field.surfaces.size(); ++i) if (i % 32 >= 11) field.surfaces[i] = 11;
    content.land_terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(field))));
    weapon.shot->damage_delay = whole(8);
    auto live = take(TacticalSession::create(input.setup, content));
    const auto victim = member_of(live, 2);
    must(live.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    bool queued = false;
    for (std::uint64_t tick = 0; tick < 400 && !queued; ++tick) {
        const auto frame = take(live.step(serial));
        for (const auto& event : frame.snapshot->combat_events())
            if (event.kind == CombatEventKind::projectile_hit && event.target == victim) queued = true;
        if (queued) must(live.submit({{tick + 1, 2, 1}, {2}, MovePayload{{whole(350), whole(100), {}}}}));
    }
    expect(queued && live.durability_state(victim)->hull == whole(200), "LC-21: contact defers the hit");
    if (!queued) return;
    test_support::ReverseOrderExecutor reverse(4);
    auto resumed = restore(live, content, reverse);
    for (int tick = 0; tick < 250 && live.durability_state(victim)->hull == whole(200); ++tick)
        expect(take(live.step(serial)).state_sha256 == take(resumed.step(reverse)).state_sha256,
            "LC-21: pending impact and walk agree across restore and reverse partitions");
    expect(live.unit_state(victim)->position.x >= whole(210) && live.durability_state(victim)->hull == whole(192)
        && resumed.durability_state(victim)->hull == whole(192), "LC-21: delayed hit samples tall grass at delivery");
}

// The attacker's held targets in order of acquisition, repeats and gaps dropped; the last tick's target is
// returned apart.
std::vector<EntityId> hold_trace(const Replacement& plan, const sim::PartitionExecutor& executor, const int ticks,
    Fight* record = nullptr, const bool resumes = false, EntityId* final_target = nullptr) {
    auto input = replacement_scenario(plan);
    auto session = take(TacticalSession::create(input.setup, input.content));
    const auto attacker = member_of(session, 1), infantry_id = member_of(session, 2), tank = member_of(session, 3);
    expect(attacker != invalid_entity_id && infantry_id != invalid_entity_id && tank != invalid_entity_id,
        "the replacement fixture has one member per squad");
    std::uint64_t sequence = 1;
    const bool tank_walks = plan.tank_start_y != plan.tank_y;
    if (tank_walks) must(session.submit({{0, 2, sequence++}, {3}, MovePayload{{whole(100), whole(plan.tank_y), {}}}}));
    if (plan.attack_infantry) must(session.submit({{0, 1, sequence++}, {1}, AttackPayload{2}}));
    if (plan.leave_tick > 0)
        must(session.submit({{static_cast<std::uint64_t>(plan.leave_tick), 2, sequence++}, {2},
            MovePayload{{whole(1000), whole(100), {}}}}));
    const auto root_position = [&session](const EntityId root) {
        for (const auto& squad : session.land_movement()->squads()) if (squad.object == root) return squad.position;
        return sim::math::Vec2{};
    };
    const auto tank_before = root_position(3), infantry_before = root_position(2);
    std::vector<EntityId> trace;
    for (int tick = 0; tick < ticks; ++tick) {
        const auto output = take(session.step(executor));
        expect(output.diagnostics.empty(), "idle land targeting has no diagnostics");
        if (record != nullptr) record->hashes.push_back(output.state_sha256);
        if (resumes && tick == 160) session = restore(session, input.content, executor);
        const auto state = session.combat_state(attacker);
        const EntityId held = state ? state->attack_target : invalid_entity_id;
        if (final_target != nullptr) *final_target = held;
        // Only the targets held, in order; the ticks with none between two of them are not recorded.
        if (held != invalid_entity_id && (trace.empty() || trace.back() != held)) trace.push_back(held);
    }
    if (tank_walks && tank != invalid_entity_id) expect(root_position(3) != tank_before, "the walking enemy tank squad moved");
    if (plan.leave_tick > 0 && infantry_id != invalid_entity_id)
        expect(root_position(2) != infantry_before, "the leaving enemy infantry squad moved");
    if (record != nullptr) record->final = save(session);
    return trace;
}

// The shared comparator on hand-built units, for the health and stickiness rules that need damage a session cannot
// stage (the land session accepts no scripted damage): a scanner at the origin, a held target and a candidate.
void comparator_health_and_stickiness() {
    using detail::combat_detail::UnitCombat;
    DurabilityRules rules;
    rules.damaged_fraction = Fixed::from_ratio(33, 100).value();
    CombatTable table;
    detail::CombatWorld world;
    world.table = &table; world.rules = &rules;
    CombatProfile scanner_profile;
    scanner_profile.type_id = 1; scanner_profile.stickiness = whole(30);
    CombatState scanner_state;
    detail::CombatUnit scanner;
    scanner.id = 1; scanner.owner = 1; scanner.profile = &scanner_profile; scanner.combat = &scanner_state;
    CombatProfile target_profile;
    target_profile.type_id = 2;
    DurabilityProfile health;
    health.type_id = 2; health.max_hull = whole(100); health.damage_tracking = true;
    DurabilityState full, low, tracked;
    full.hull = whole(100); low.hull = whole(20);
    tracked.hull = whole(100); tracked.damage_rate = whole(5); // 20 seconds to live
    const auto unit = [&](const EntityId id, const std::int64_t x, const DurabilityState& state) {
        detail::CombatUnit target;
        target.id = id; target.owner = 2; target.profile = &target_profile;
        target.durability_profile = &health; target.durability = &state;
        target.position = {whole(x), {}, {}};
        return target;
    };
    UnitCombat judge(world, scanner);
    judge.land_release_direct();
    const auto near_healthy = unit(2, 50, full), far_healthy = unit(3, 90, full);
    const auto far_low = unit(4, 90, low), near_low = unit(5, 50, low);
    const auto better = [&judge](const detail::CombatUnit& candidate, const Fixed candidate_rank,
        const detail::CombatUnit& held, const Fixed held_rank) { return judge.better(candidate, candidate_rank, &held, held_rank); };
    const Fixed good = whole(1), poor = whole(3);
    expect(better(far_low, poor, near_healthy, good),
        "LC-29: a low-health candidate beats a healthy held target on worse rank and distance");
    expect(!better(near_healthy, good, far_low, poor),
        "LC-29: a healthy candidate of better rank and distance does not replace a low-health held target");
    expect(better(near_low, good, far_low, poor) && !better(far_low, poor, near_low, good),
        "LC-29: with equal health the rank and then the distance decide");
    expect(better(near_low, poor, far_low, poor) && !better(far_low, poor, near_low, poor),
        "LC-29: with equal health and rank the strictly nearer candidate wins");
    expect(!better(near_low, poor, near_low, poor), "LC-29: equal distance keeps the held target");
    expect(!judge.better(near_healthy, std::nullopt, &far_healthy, good), "LC-29: a candidate with no rank is never chosen");
    expect(judge.better(near_healthy, poor, &far_healthy, std::nullopt) && judge.better(near_healthy, poor, nullptr, good),
        "LC-29: any ranked candidate beats a held target with no rank or none at all");
    const auto dying = unit(6, 50, tracked), healthy = unit(7, 50, full);
    expect(judge.sticky(dying), "WCC-15: a damage-tracked target that dies within the threshold is sticky");
    scanner_profile.stickiness = whole(10);
    expect(!judge.sticky(dying), "WCC-15: not when it outlives the threshold");
    scanner_profile.stickiness = whole(30);
    expect(!judge.sticky(healthy), "WCC-15: a target taking no damage is never sticky");
    health.damage_tracking = false;
    expect(!judge.sticky(dying), "WCC-15: a target that is not damage-tracked is never sticky");
}

void target_priorities_and_replacement() {
    sim::InlineExecutor executor;
    const auto run = [&executor](const Replacement& tried, const int ticks = 420) { return hold_trace(tried, executor, ticks); };
    using Trace = std::vector<EntityId>;
    Replacement plan;
    plan.infantry_x = 190; plan.tank_start_y = plan.tank_y = 230; // infantry 90 away, tank 130 away, both there at once
    const auto session_ids = [&plan]() {
        auto input = replacement_scenario(plan);
        auto session = take(TacticalSession::create(input.setup, input.content));
        return std::pair<EntityId, EntityId>{member_of(session, 2), member_of(session, 3)};
    };
    const auto ids = session_ids();
    const EntityId infantry_id = ids.first, tank = ids.second;
    // LC-28 at a scan with no held target: the set's rank decides before distance; an exclusion is no target.
    plan.infantry_priority = half_steps(4); plan.tank_priority = half_steps(3);
    expect(run(plan, 120) == Trace{tank}, "LC-28: a better-ranked tank 130 away beats a worse-ranked infantry 90 away");
    plan.infantry_priority = plan.tank_priority = half_steps(4);
    expect(run(plan, 120) == Trace{infantry_id}, "LC-29: equal rank falls to the strictly nearer candidate");
    plan.tank_priority.reset(); plan.tank_start_y = plan.tank_y = 160; // excluded, and nearer than the infantry
    expect(run(plan, 120) == Trace{infantry_id}, "LC-28: a candidate the set excludes is never chosen");
    plan.infantry_priority.reset();
    expect(run(plan, 120).empty(), "LC-28: with every candidate excluded there is no target");

    // The infantry is held at rank 1.5, 130 away; the enemy tank then walks into range.
    Replacement walk;
    walk.infantry_priority = half_steps(3); walk.tank_priority = half_steps(4);
    expect(run(walk) == Trace{infantry_id, tank}, "LC-29: a worse-ranked candidate that ends strictly nearer replaces the held target");
    walk.tank_y = 245; // 145 away
    expect(run(walk) == Trace{infantry_id}, "LC-29: a worse-ranked candidate that is not nearer leaves the held target");
    walk.infantry_priority = half_steps(4); walk.tank_priority = half_steps(2);
    expect(run(walk) == Trace{infantry_id, tank}, "LC-29: a strictly better-ranked candidate replaces the held target, though farther");
    walk.infantry_priority = half_steps(3); walk.tank_priority = half_steps(4);
    walk.infantry_unhittable = true;
    expect(run(walk) == Trace{infantry_id, tank}, "LC-29: a candidate the weapon can hit replaces one it cannot, though worse and farther");
    walk.infantry_unhittable = false; walk.attack_infantry = true; walk.tank_priority = half_steps(2); walk.tank_y = 190;
    expect(run(walk) == Trace{infantry_id}, "LC-29: an ordered target is protected from a better-ranked, nearer candidate");
    // WCC-14: a held target at rank exactly 1.0 is kept without any scan.
    walk.attack_infantry = false; walk.infantry_priority = half_steps(2); walk.tank_priority = half_steps(1);
    expect(run(walk) == Trace{infantry_id}, "WCC-14: a held target at rank exactly 1.0 is not replaced");

    // A held target that leaves attack range is dropped, as before this slice (range stands in for the chase and the
    // fog clear that are not hosted): a rank 1.0 infantry walks away while the rank 2.0 tank stands in range.
    Replacement leave;
    leave.infantry_x = 190; leave.tank_start_y = leave.tank_y = 230; leave.leave_tick = 60;
    leave.infantry_priority = half_steps(2); leave.tank_priority = half_steps(4);
    EntityId last = invalid_entity_id;
    expect(hold_trace(leave, executor, 420, nullptr, false, &last) == Trace{infantry_id, tank} && last == tank,
        "LC-29: a held target that walks out of range is dropped and the squad turns to the target in range");
    // A held target that dies is replaced by whatever is in range, whatever its rank; with nothing in range the squad
    // holds nothing.
    Replacement dies;
    dies.infantry_x = 190; dies.tank_start_y = dies.tank_y = 230; dies.fragile_tank = true;
    dies.infantry_priority = half_steps(4); dies.tank_priority = half_steps(3);
    last = tank;
    expect(hold_trace(dies, executor, 300, nullptr, false, &last) == Trace{tank, infantry_id} && last == infantry_id,
        "LC-29: a held target that dies is replaced by the candidate in range, though it ranks worse");
    dies.infantry_x = 400;
    expect(hold_trace(dies, executor, 300, nullptr, false, &last) == Trace{tank} && last == invalid_entity_id,
        "LC-29: a held target that dies with nothing else in range leaves the squad without a target");
    comparator_health_and_stickiness();
}

void replacement_deterministic() {
    Replacement plan;
    plan.infantry_priority = half_steps(3); plan.tank_priority = half_steps(4);
    sim::InlineExecutor serial;
    Fight baseline;
    const auto expected = hold_trace(plan, serial, 300, &baseline);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        for (const auto* runner : std::array<const sim::PartitionExecutor*, 2>{&executor, &reverse}) {
            Fight candidate;
            const auto trace = hold_trace(plan, *runner, 300, &candidate, true);
            expect(trace == expected && candidate.hashes == baseline.hashes && candidate.final == baseline.final,
                "LC-29 replacement is equal on 1/2/4/8 workers and reverse partitions, including a checkpoint restore");
        }
    }
}

void direct_body_wrapper() {
    auto input = scenario(false, 1);
    input.content.land.companies[0].type = 12;
    input.content.land.companies[0].company.members[0].create_team = false;
    for (auto& root : input.setup.units) root.type_id = 12;
    auto session = take(TacticalSession::create(input.setup, input.content));
    expect(!session.combat_state(1) && !session.combat_state(2)
        && !session.durability_state(1) && !session.durability_state(2),
        "a direct object's command wrapper does not duplicate its body's health or gun");
    must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    sim::InlineExecutor executor;
    std::size_t fired{}, hits{};
    for (int i = 0; i < 100; ++i) {
        const auto output = take(session.step(executor));
        for (const auto& event : output.snapshot->combat_events()) {
            if (event.kind == CombatEventKind::weapon_fired) {
                ++fired; expect(event.shooter > 2, "only direct object bodies launch shots");
            }
            if (event.kind == CombatEventKind::projectile_hit) {
                ++hits; expect(event.target > 2, "a same-type command wrapper cannot absorb a projectile");
            }
        }
    }
    expect(fired > 0 && hits > 0, "direct ground objects still exchange physical combat through their command wrappers");
}

// LC-90/LC-91 (legacy #5898, fog PR B): land targeting honours the fog. A tank (player 1, body 22) reveals a circle of
// the planned range; the infantry (player 2, body 12) has no sensor row, so it sees only what a shot of the tank
// shows it. Hulls are large so nothing dies; the fog alone decides who may fire.
struct FogPlan {
    std::int64_t reveal{130};
    bool endless{}; // the tank fires every second at range 300 instead of every 15 seconds at range 150
};
Scenario fog_scenario(const FogPlan& plan) {
    auto input = scenario(true, 1);
    const auto field = make_field(std::vector<std::string>(64, std::string(64, '.')));
    auto& content = input.content;
    content.land_terrain = field.terrain;
    content.fog = take(skirmish::land_fog_rules(field.terrain->width(), field.terrain->height(), field.terrain->spacing(),
        whole(15), whole(6)));
    SensorProfile sensor;
    sensor.type_id = 22; sensor.reveal_range = whole(plan.reveal); sensor.flash_radius = whole(30);
    content.sensors.push_back(sensor);
    for (auto& health : content.durability.profiles) health.max_hull = whole(100000);
    auto& tank = content.combat.profiles[1];
    auto& weapon = tank.weapons[0];
    weapon.pulse_count = 1;
    if (plan.endless) {
        tank.max_attack_distance = whole(300); weapon.range = whole(300);
        weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 100;
    } else {
        // A new weapon waits a random part of its recharge before the first shot, so a slow weapon fires first at
        // some tick in [0, 480] and then every 480 ticks: long gaps in which no reveal of a shot may remain.
        weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 1500;
    }
    return input;
}

double planar_distance(const UnitState& a, const UnitState& b) {
    const auto dx = static_cast<double>(a.position.x.raw() - b.position.x.raw()) / static_cast<double>(Fixed::scale);
    const auto dy = static_cast<double>(a.position.y.raw() - b.position.y.raw()) / static_cast<double>(Fixed::scale);
    return std::sqrt(dx * dx + dy * dy);
}

struct FogRun {
    std::vector<std::string> hashes; Bytes final;
    std::vector<int> tank_shots, infantry_shots; // the tick of each shot
    std::vector<double> tank_shot_distance;      // the distance between the bodies on the tick of each tank shot
    double last_distance{};
};
FogRun fog_run(const Scenario& input, const sim::PartitionExecutor& executor, const bool resumes, const bool ordered,
    const bool retreats, const int ticks) {
    auto session = take(TacticalSession::create(input.setup, input.content));
    if (ordered) must(session.submit({{0, 2, 1}, {2}, AttackPayload{1}}));
    if (retreats) must(session.submit({{0, 2, 2}, {2}, MovePayload{{whole(300), whole(100), {}}, false, false}}));
    const auto tank = member_of(session, 1), infantry_id = member_of(session, 2);
    FogRun result;
    for (int tick = 0; tick < ticks; ++tick) {
        const auto output = take(session.step(executor));
        result.hashes.push_back(output.state_sha256);
        const auto tank_state = session.unit_state(tank), infantry_state = session.unit_state(infantry_id);
        const auto gap = tank_state && infantry_state ? planar_distance(*tank_state, *infantry_state) : 0.0;
        result.last_distance = gap;
        for (const auto& event : output.snapshot->combat_events()) {
            if (event.kind != CombatEventKind::weapon_fired) continue;
            if (event.shooter == tank) { result.tank_shots.push_back(tick); result.tank_shot_distance.push_back(gap); }
            else if (event.shooter == infantry_id) result.infantry_shots.push_back(tick);
        }
        if (resumes && tick == 120) session = restore(session, input.content, executor);
    }
    result.final = save(session);
    return result;
}

// LC-90: the suitability clause itself, apart from the weapon's own visibility gate. A tank (player 1, no sensor row)
// faces two unarmed enemies: A is nearer and fogged, B is farther and inside the reveal circle of a player 1
// spotter (infantry, range 60). Without the clause the squad picks (or keeps the order on) A and never fires,
// because the weapon refuses a fogged target; with it the squad passes A over and fires at B.
struct TwoEnemies { std::vector<EntityId> targets; std::vector<sim::math::Vec3> flight; EntityId a{}, b{}; };
TwoEnemies two_enemy_fight(const bool ordered, const sim::PartitionExecutor& executor,
    int hidden_y = 0, bool order_visible = false) {
    auto input = fog_scenario({60, true});
    input.content.sensors.clear();
    SensorProfile spotter;
    spotter.type_id = 12; spotter.reveal_range = whole(60);
    input.content.sensors.push_back(spotter);
    input.content.combat.profiles[0].weapons.clear();
    UnitState friend_spotter = input.setup.units[1];
    friend_spotter.entity_id = 3; friend_spotter.owner = 1; friend_spotter.position.x = whole(290);
    UnitState far_enemy = input.setup.units[1];
    far_enemy.entity_id = 4; far_enemy.position.x = whole(240);
    input.setup.units.push_back(friend_spotter);
    input.setup.units.push_back(far_enemy);
    if (hidden_y) {
        auto& craft = input.content.land.companies.back().company;
        craft.members.front().locomotor = "FLYING_LOCOMOTOR";
        craft.members.front().create_team = false;
        craft.locomotion.resize(1);
        craft.locomotion.front().clearance = whole(13);
        craft.locomotion.front().loiter_speed = whole(2);
        craft.locomotion.front().strafe_distance = whole(100);
        input.setup.units[1].position.y = whole(hidden_y);
    }
    auto session = take(TacticalSession::create(input.setup, input.content));
    if (ordered) must(session.submit({{0, 1, 1}, {1}, AttackPayload{order_visible ? 4U : 2U}}));
    TwoEnemies result;
    result.a = member_of(session, 2); result.b = member_of(session, 4);
    const auto attacker = member_of(session, 1);
    const auto visible = session.snapshot()->visible_entities(1);
    expect(!std::binary_search(visible.begin(), visible.end(), result.a)
        && std::binary_search(visible.begin(), visible.end(), result.b),
        "LC-27: the local observer sees only the farther hostile member");
    for (int tick = 0; tick < 100; ++tick) {
        const auto output = take(session.step(executor));
        if (hidden_y) result.flight.push_back(session.unit_state(attacker)->position);
        if (ordered && !order_visible && tick == 0) {
            const auto state = session.combat_state(attacker);
            expect(session.unit_state(1)->order.target == 2 && state && !state->direct && state->attack_target != result.a,
                "LC-90: retaining an order on a fogged squad cannot give its member a direct fire target");
        }
        for (const auto& event : output.snapshot->combat_events())
            if (event.kind == CombatEventKind::weapon_fired) result.targets.push_back(event.target);
    }
    return result;
}

// Compare the two real feeds before the combat witness pares the Naboo roster down.
void stock_land_fog(const skirmish::LandStart& built) {
    presentation::space::SnapshotIndex observer;
    presentation::godot_backend::LandFogGrid terrain;
    std::vector<std::string> hashes;
    for (const PlayerId player : {1U, 2U}) {
        const PlayerId other = player == 1 ? 2 : 1;
        platform::LiveSession::Options options;
        options.pacing = platform::LiveSession::Pacing::driven;
        options.workers = 1;
        options.fog_player = player;
        auto live = take(platform::LiveSession::start(built.start.setup, built.content, options));
        const auto zero = live->fog_at(0);
        expect(terrain.update(zero, player, 0), "Naboo publishes the requested seat's grid at tick zero");
        live->advance_to(1);
        expect(live->wait_for(1, std::chrono::seconds(30)), "Naboo advances with the live fog observer");
        live->stop();
        const auto latest = live->frame().latest;
        const auto fog = live->fog_at(1);
        if (!latest || latest->completed_tick() != 1 || !terrain.update(fog, player, 1))
            throw std::runtime_error("Naboo live fog and unit publication disagree");
        expect(!terrain.update(fog, other, 1) && !terrain.update(zero, player, 1),
            "a stale tick or another seat cannot supply the draw grid");
        const auto* grid = terrain.grids.find(player);
        if (!grid || terrain.grids.find(other)) throw std::runtime_error("Naboo draw grid is not isolated by seat");
        const auto& desc = grid->desc();
        expect(desc.origin_x_raw == fog->rules.map_left.raw()
            && desc.origin_y_raw + desc.cell_y_raw * desc.height == fog->rules.map_top.raw()
            && desc.cell_x_raw == fog->rules.cell_size.raw() && desc.cell_y_raw == desc.cell_x_raw,
            "Naboo terrain uses the installed fog extents");
        bool rows_match = true;
        for (std::uint32_t y = 0; y < desc.height; ++y) {
            const auto row = grid->cells().subspan(static_cast<std::size_t>(y) * desc.width, desc.width);
            const auto& original = *fog->values[desc.height - 1 - y];
            rows_match &= std::equal(row.begin(), row.end(), original.begin(), original.end());
        }
        expect(rows_match, "the terrain receives the local ramp values with source Y increasing");
        observer.refresh(latest, player);
        bool own = false, hidden = false;
        for (const auto& [member, root] : live->land_roster()) {
            const auto* unit = observer.instance(member);
            if (!unit || !observer.instance(root)) continue;
            const auto& transform = unit->fixed_transform.rows;
            const sim::math::Vec3 at{transform[0][3], transform[1][3], transform[2][3]};
            const bool revealed = fog_point_revealed(fog->rules, fog->values, at);
            const bool seen = std::binary_search(observer.visible().begin(), observer.visible().end(), member);
            if (unit->owner == player && revealed && seen) own = true;
            if (unit->owner == other && !revealed && !seen && !observer.point_visible(other, at, fog.get())) hidden = true;
        }
        expect(own && hidden, "each Naboo human sees its own starting members and has an unseen hostile across the map");
        if (player == 1) hashes = live->tick_hashes();
        else expect(!hashes.empty() && hashes == live->tick_hashes(), "the local fog observer does not change the battle");
    }
}

void fog_two_enemies() {
    sim::InlineExecutor serial;
    for (const bool ordered : {false, true}) {
        const auto fight_result = two_enemy_fight(ordered, serial);
        expect(!fight_result.targets.empty() && std::all_of(fight_result.targets.begin(), fight_result.targets.end(),
                [&](const EntityId target) { return target == fight_result.b; }),
            ordered ? "LC-90: an ordered target that is fogged is passed over for a visible enemy"
                    : "LC-90: a nearer fogged enemy is not held; the squad fires at the visible one");
    }
    const auto left = two_enemy_fight(true, serial, 40);
    const auto right = two_enemy_fight(true, serial, 160);
    const auto direct = two_enemy_fight(true, serial, 40, true);
    for (const auto* run : {&left, &right, &direct})
        expect(!run->targets.empty() && std::all_of(run->targets.begin(), run->targets.end(),
            [&](EntityId id) { return id == run->b; }), "LC-90: the flyer fires only at visible B");
    expect(left.flight == right.flight, "LC-90: a hidden target's bearing cannot steer an attack run");
    expect(direct.flight != left.flight && direct.flight[30].x > direct.flight.front().x,
        "LR6-18: the armed flyer approaches B when ordered to attack visible B");
}

void fog_targeting() {
    sim::InlineExecutor serial;
    // R6: an enemy inside weapon range but outside every reveal circle is not suitable, ordered or not.
    for (const bool ordered : {false, true}) {
        const auto blind = fog_run(fog_scenario({40, false}), serial, false, ordered, false, 1100);
        expect(blind.tank_shots.empty(), "LC-90: an enemy inside weapon range but outside every reveal circle is not acquired");
        expect(blind.infantry_shots.empty(), ordered
            ? "LC-90: an attack order on a fogged unit does not fire at it"
            : "LC-90: a unit that sees nothing acquires nothing");
    }
    // The same fight with the circle covering the enemy: the tank acquires and fires.
    const auto covered = fog_run(fog_scenario({130, false}), serial, false, false, false, 1100);
    expect(!covered.tank_shots.empty(), "LC-90: an enemy inside a reveal circle is acquired and fired at");
    // R9 and R7: the shot shows the tank to the infantry's owner; the infantry fires back while the reveal lasts,
    // never before it, and drops its held target once the reveal has regrown to fog.
    for (const bool ordered : {false, true}) {
        const auto seen = fog_run(fog_scenario({130, false}), serial, false, ordered, false, 1300);
        expect(!seen.tank_shots.empty(), "LC-91: the revealing tank fires");
        if (seen.tank_shots.empty()) continue;
        expect(!seen.infantry_shots.empty() && seen.infantry_shots.front() > seen.tank_shots.front(),
            ordered ? "LC-91: an ordered attacker fires at its shooter only after the shot's reveal, not before"
                    : "LC-91: a unit with no sensor acquires its shooter after the shot's reveal, not before");
        // Every infantry shot follows a tank shot by less than 300 ticks (the reveal regrows in about 210): between
        // the tank's shots the reveal is gone and the held (or ordered) target is dropped with it.
        bool shown = true;
        for (const auto tick : seen.infantry_shots) {
            bool recent = false;
            for (const auto shot : seen.tank_shots) recent = recent || (shot < tick && tick - shot < 300);
            shown = shown && recent;
        }
        expect(!seen.infantry_shots.empty() && shown,
            "LC-90: the shot reveal regrows to fog and the held (or ordered) target is dropped with it");
    }
    // R7: a held target that leaves the circle is dropped at once, although it stays inside weapon range.
    const auto retreat = fog_run(fog_scenario({130, true}), serial, false, false, true, 500);
    expect(!retreat.tank_shots.empty() && retreat.last_distance > 190,
        "LC-90: the retreating enemy ends well outside the reveal circle and inside the tank's range of 300");
    expect(std::all_of(retreat.tank_shot_distance.begin(), retreat.tank_shot_distance.end(),
            [](const double shot_gap) { return shot_gap <= 160.0; }),
        "LC-90: the tank never fires at a target beyond its reveal circle (circle cell edge included)");
    // Equal on 1/2/4/8 workers and under reverse partitions, with a checkpoint restore in the middle.
    const auto reference_shot = fog_run(fog_scenario({130, false}), serial, false, true, false, 800);
    const auto reference_retreat = fog_run(fog_scenario({130, true}), serial, false, false, true, 400);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        for (const auto* runner : std::array<const sim::PartitionExecutor*, 2>{&threads, &reverse}) {
            const auto shot = fog_run(fog_scenario({130, false}), *runner, true, true, false, 800);
            expect(shot.hashes == reference_shot.hashes && shot.final == reference_shot.final
                    && shot.infantry_shots == reference_shot.infantry_shots,
                "LC-90/91: the shot reveal fight is equal on 1/2/4/8 workers and reverse partitions, with a restore");
            const auto moving = fog_run(fog_scenario({130, true}), *runner, true, false, true, 400);
            expect(moving.hashes == reference_retreat.hashes && moving.final == reference_retreat.final
                    && moving.tank_shots == reference_retreat.tank_shots,
                "LC-90: the retreat fight is equal on 1/2/4/8 workers and reverse partitions, with a restore");
        }
    }
}

double process_cpu_ms() {
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return 0.0;
    const auto ticks = [](const FILETIME& t) { return static_cast<double>((static_cast<std::uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime); };
    return (ticks(kernel) + ticks(user)) / 10000.0;
#else
    timespec now{};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &now);
    return static_cast<double>(now.tv_sec) * 1000.0 + static_cast<double>(now.tv_nsec) / 1.0e6;
#endif
}

int stress() {
    auto input = scenario(false, 9);
    input.setup.units.clear();
    // 88 roots + 792 members = 880 objects, with two parallel opposing lines.
    for (sim::EntityId id = 1; id <= 88; ++id) {
        UnitState root;
        root.entity_id = id; root.type_id = 11; root.owner = id <= 44 ? 1U : 2U;
        root.position = {whole(root.owner == 1 ? 100 : 190), whole(40 + static_cast<std::int64_t>((id - 1) % 44) * 40), {}};
        input.setup.units.push_back(root);
    }
    input.content.land_terrain = make_field(std::vector<std::string>(112, std::string(64, '.'))).terrain;
    input.content.durability.profiles[0].max_hull = whole(10000);
    auto session = take(TacticalSession::create(input.setup, input.content));
    expect(session.land_movement()->members().size() + session.land_movement()->squads().size() == 880,
        "combat stress fixture starts at 880 live land objects");
    // Production hashes on the platform hasher thread; EAWR_STRESS_SERIAL_HASH=1 measures the in-tick hash instead.
    if (const auto serial = testing::environment("EAWR_STRESS_SERIAL_HASH"); !serial || serial->empty())
        session.set_state_hasher(std::make_shared<platform::ThreadStateHasher>());
    platform::ThreadWorkerAdapter executor(6);
    for (int i = 0; i < 12; ++i) take(session.step(executor));
    core::tick_profile::Recording recording;
    const auto cpu_start = process_cpu_ms();
    const auto start = std::chrono::steady_clock::now();
    {
        core::tick_profile::Capture capture(recording);
        for (int i = 0; i < 48; ++i) take(session.step(executor));
    }
    const auto wall_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    const auto cpu_ms = process_cpu_ms() - cpu_start;
    const auto ms = wall_ms / 48;
    const auto logical = std::max(1U, std::thread::hardware_concurrency());
    std::cout << "land combat stress objects=880 workers=6 ms/tick=" << ms << " budget=16.7\n";
    std::cout << "land combat stress cpu%=" << (wall_ms > 0 ? 100.0 * cpu_ms / (wall_ms * logical) : 0.0)
              << " logical=" << logical << " barriers ms/tick=" << recording.barriers_ms / 48 << '\n';
    // Compact per-phase summary: serial (exclusive) cost per tick, largest first, phases above 0.1 ms.
    std::map<std::string, double> phases;
    for (const auto& cost : recording.costs) if (!cost.name.empty()) phases[std::string(cost.name)] += cost.ms;
    std::vector<std::pair<std::string, double>> ordered(phases.begin(), phases.end());
    std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    for (const auto& [name, total] : ordered) if (total / 48 >= 0.1) std::cout << name << " ms/tick=" << total / 48 << '\n';
    // Timing is reported from the remote host; deterministic work/state contracts above are the merge gates.
    expect(!session.snapshot()->projectiles().empty(), "stress harness exercises active projectile combat");
    return checks.finish();
}

enum class StockStart { ordinary, contact, assault, vehicles, shielded };

// Inspect the ordinary roster before the combat witness removes its structures.
void stock_outfitter(const skirmish::LandStartInputs& inputs, const skirmish::LandStart& built) {
    const auto seller = skirmish::type_id("Secondary_Mercenary_Outfitter");
    const auto& rules = built.content.economy;
    const auto& roots = built.start.units;
    const auto matches = [&](const auto& unit) { return unit.state.type_id == seller; };
    const auto root = std::find_if(roots.begin(), roots.end(), matches);
    testing::require(std::count_if(roots.begin(), roots.end(), matches) == 1, "Naboo needs one placed Outfitter");
    const auto id = root->state.entity_id;
    const auto& placements = inputs.common.placements;
    expect(root->role == battle::UnitRole::map_object && root->map_record
        && std::any_of(placements.begin(), placements.end(), [&](const auto& row) {
            return row.record == root->record && skirmish::type_id(row.type) == seller && row.position == root->state.position;
        }), "the Outfitter preserves the map record and position");
    const auto* point = rules.pads.point(seller);
    const auto* flags = rules.pads.candidate(seller);
    const auto& occupations = built.content.land.occupations;
    expect(point && point->captures && !point->build_pad && point->ownership_sticks
        && point->radius.raw() > 0 && point->transition_seconds.raw() > 0
        && flags && flags->collidable && !flags->influences
        && std::count_if(occupations.begin(), occupations.end(), [&](const auto& row) { return row.object == id; }) == 1,
        "the Outfitter keeps its static occupation, collision and sticky timed capture profile");
    const auto* body = inputs.pad_tables.find("Secondary_Mercenary_Outfitter");
    expect(body && body->hull && body->hull->raw() > 0 && body->production.buildable.empty(),
        "WLEN-42 the Outfitter is a destructible body and sells only through its placed menu");

    auto setup = built.start.setup;
    const auto placed = std::find_if(setup.units.begin(), setup.units.end(), [&](const auto& unit) { return unit.entity_id == id; });
    std::cout << "Naboo Outfitter record=" << root->record << " entity=" << id << " owner=" << root->state.owner
        << " neutral=" << rules.pads.neutral << " admitted=" << (placed != setup.units.end()) << '\n';
    if (placed == setup.units.end()) for (const auto& note : built.notes)
        if (note.find(root->type) != std::string::npos) std::cout << note << '\n';
    testing::require(placed != setup.units.end() && *placed == root->state, "Outfitter enters the physical setup unchanged");
    const auto initial = take(TacticalSession::create(setup, built.content));
    const auto live = initial.unit_state(id);
    const auto slot = initial.pads().find(id);
    expect(live && live->type_id == seller && live->owner == rules.pads.neutral && rules.pads.neutral == placed->owner
        && slot != initial.pads().end() && slot->second == PadState{placed->owner},
        "the neutral seller starts with an empty capture slot targeting its owner");

    for (const auto* faction : {"Rebel", "Empire", "Underworld"}) {
        const auto prefix = std::string(1, faction[0]);
        const auto card = skirmish::type_id(prefix + "_Secure_Area_Upgrade");
        const auto* menu = rules.menu(seller, skirmish::faction_id(faction));
        const auto* offer = menu ? menu->find(card) : nullptr;
        const auto* effect = rules.capture_upgrade(card);
        const auto buyer = std::find_if(setup.players.begin(), setup.players.end(), [&](const auto& player) {
            return player.commandable() && player.faction_id == skirmish::faction_id(faction);
        });
        const bool seated = buyer != setup.players.end();
        std::cout << "Naboo Secure Area " << faction << " seated=" << seated << " available=" << (offer && offer->available)
            << " reason=" << (offer ? offer->disabled_reason : "missing") << '\n';
        expect(menu && menu->station_producer && menu->options.size() == 2 && offer && offer->available == seated
            && offer->disabled_reason.empty() == seated && offer->kind == BuildKind::upgrade && offer->queue == BuildQueue::upgrades
            && offer->price == whole(1000) && offer->build_frames == 25U * logical_frames_per_second
            && offer->requirements.current_allies == 1U && effect && effect->all_allies && effect->bonus.stacking_category == 3
            && effect->capture_delta == Fixed::from_decimal("-0.15").value(),
            "only the faction's Secure Area card binds and only seated factions have a matching target");
        // WRB-05: the second card switches on the 0.3 block its faction's buildings author.
        const auto seal = skirmish::type_id(prefix + "_Magnetically_Sealed_Structure_Upgrade");
        const auto* second = menu ? menu->find(seal) : nullptr;
        const auto* profile = rules.upgrade(seal);
        std::cout << "Naboo Magnetically Sealed " << faction << " available=" << (second && second->available)
            << " reason=" << (second ? second->disabled_reason : "missing") << " buildings="
            << (profile && !profile->ability_enables.empty() ? profile->ability_enables.front().applicable.size() : 0) << '\n';
        expect(second && second->available == seated && second->disabled_reason.empty() == seated
            && second->kind == BuildKind::upgrade && second->queue == BuildQueue::upgrades && second->price == whole(1200)
            && second->build_frames == 20U * logical_frames_per_second && second->requirements.current_allies == 1U
            && second->requirements.prerequisites.empty(), "the Outfitter lists the faction's sealed structure card on its own terms");
        if (seated) {
            testing::require(profile && profile->ability_enables.size() == 1, "the sealed structure card has one switch");
            const auto& rule = profile->ability_enables.front();
            const auto center = skirmish::type_id(prefix == "R" ? "Rebel_Command_Center" : "Imperial_Command_Center");
            expect(rule.all_allies && std::binary_search(rule.applicable.begin(), rule.applicable.end(), center),
                "the command center takes the block");
            for (const auto type : rule.applicable) {
                const auto* carrier = built.content.abilities.find(type);
                expect(carrier && std::count_if(carrier->special.begin(), carrier->special.end(), [&](const auto& handler) {
                    return core::iequals(handler.name, rule.ability_name) && handler.initially_enabled == false
                        && handler.block_chance == Fixed::from_decimal("0.30").value() && handler.redirect_chance == Fixed{}
                        && handler.reaction_arc == whole(360) && handler.max_redirect_angle == whole(30);
                }) == 1, "every listed building authors the block");
            }
        }
        if (seated) expect(!initial.build_allowed(buyer->player_id, id, card), "neither opponent owns the neutral seller");
    }

    // Change only ownership. Check the public offer before issuing both orders.
    constexpr PlayerId rebel = 1;
    placed->owner = rebel;
    auto owned = take(TacticalSession::create(setup, built.content));
    const auto controlled = owned.unit_state(id);
    expect(live && controlled && controlled->owner == rebel && controlled->type_id == live->type_id
        && controlled->position == live->position && controlled->rotation == live->rotation,
        "the ownership control preserves the placed seller's physical identity");
    const auto secure = skirmish::type_id("R_Secure_Area_Upgrade");
    const auto sealed = skirmish::type_id("R_Magnetically_Sealed_Structure_Upgrade");
    const auto foreign = skirmish::type_id("E_Magnetically_Sealed_Structure_Upgrade");
    const auto* offer = owned.build_option(rebel, id, secure);
    expect(offer && offer->price == whole(1000) && owned.build_allowed(rebel, id, secure)
        && owned.build_option(rebel, id, sealed) && owned.build_allowed(rebel, id, sealed)
        && !owned.build_option(rebel, id, foreign) && !owned.build_allowed(rebel, id, foreign)
        && !owned.build_allowed(rebel, id, skirmish::type_id("E_Secure_Area_Upgrade")),
        "the owned Outfitter sells both Rebel upgrades and none of another faction");
    must(owned.submit({{0, rebel, 1}, {id}, BuyPayload{foreign}}));
    must(owned.submit({{0, rebel, 2}, {id}, BuyPayload{secure}}));
    const auto purchase = take(owned.step(sim::InlineExecutor{}));
    const auto events = purchase.snapshot->events();
    expect(std::any_of(events.begin(), events.end(), [](const Event& event) {
        return event.kind == EventKind::order_rejected && event.sequence == 1 && event.reason == RejectReason::cannot_produce;
    }) && !owned.build_allowed(rebel, id, secure), "the other faction's card rejects and the paid card cannot be bought twice");
    const auto accounts = owned.ledgers();
    const auto account = std::find_if(accounts.begin(), accounts.end(), [](const auto& row) { return row.player == rebel; });
    testing::require(account != accounts.end(), "missing controlled Rebel ledger");
    const auto& queue = account->queues[1];
    std::cout << "Naboo controlled Rebel upgrades=" << queue.size()
        << " secure=" << (!queue.empty() && queue.front().type == secure) << '\n';
    expect(account->queues[0].empty() && queue.size() == 1 && queue.front().station == id
        && queue.front().type == secure && queue.front().paid == whole(1000),
        "the controlled Outfitter queues only Secure Area at its authored price");
    if (queue.empty() || !offer) return;
    const auto& ledger = checkpoint_detail::Access::state_for_testing(owned).command_ledger;
    expect(ledger.capture_adjustments.empty(), "the placed body and paid queue grant no capture benefit");
    const auto due = queue.front().complete_frame;
    testing::require(due == offer->build_frames, "Secure Area uses the paid duration from frame zero");
    while (owned.completed_tick() <= due) take(owned.step(sim::InlineExecutor{}));
    const auto after = owned.ledgers();
    const auto buyer = std::find_if(after.begin(), after.end(), [](const auto& row) { return row.player == rebel; });
    const auto* effect = rules.capture_upgrade(secure);
    expect(buyer != after.end() && buyer->queues[1].empty()
        && std::any_of(buyer->completed.begin(), buyer->completed.end(), [&](const auto& held) {
            return held.type == secure && held.station == id && held.object != invalid_entity_id;
        }) && effect && ledger.capture_adjustments.size() == 1 && ledger.capture_adjustments.front().first == rebel
        && ledger.capture_adjustments.front().second == effect->capture_delta,
        "the completed purchase on the owned Naboo Outfitter publishes its authored capture adjustment");
    // The second card follows on the same seller, alongside the held one.
    const auto now = owned.completed_tick();
    must(owned.submit({{now, rebel, 3}, {id}, BuyPayload{sealed}}));
    while (owned.completed_tick() <= now + 20U * logical_frames_per_second) take(owned.step(sim::InlineExecutor{}));
    const auto both = owned.ledgers();
    const auto holder = std::find_if(both.begin(), both.end(), [](const auto& row) { return row.player == rebel; });
    expect(holder != both.end() && holder->queues[1].empty() && holder->completed.size() == 2
        && !owned.build_allowed(rebel, id, sealed), "the Outfitter holds both cards after two purchases");
}

skirmish::LandStart stock_start(const std::filesystem::path& root, StockStart mode = StockStart::ordinary, bool check_outfitter = false) {
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, root / folder / "Data")).mount);
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));
    const auto& catalog = loaded.catalog;
    scene::VfsAssetCache cache(filesystem);
    skirmish::Fixture fixture;
    fixture.map = "data/art/maps/_mp_land_naboo.ted";
    if (mode == StockStart::vehicles)
        fixture.slots = {{1, "Empire", 0, true, {}}, {2, "Rebel", 1, true, {}}};
    else if (mode == StockStart::shielded)
        fixture.slots = {{1, "Underworld", 0, true, {}}, {2, "Rebel", 1, true, {}}};
    else fixture.slots = {{1, "Rebel", 0, true, {}}, {2, "Empire", 1, true, {}}};
    const bool vehicles = mode == StockStart::vehicles || mode == StockStart::shielded;
    // Same stock deployment as installed_walker, including the member model/clip reads.
    const auto select_forces = [mode, vehicles](skirmish::LandStartInputs& inputs) {
        if (vehicles) skirmish::set_land_vehicles_only(inputs, true);
        if (mode != StockStart::contact && mode != StockStart::assault) return;
        for (auto& faction : inputs.factions) if (faction.faction == "Empire") {
            faction.forces = {mode == StockStart::assault ? "Imperial_Heavy_Assault_Company" : "Imperial_Heavy_Scout_Squad"};
            if (mode == StockStart::assault)
                faction.forces.insert(faction.forces.end(), {"Imperial_Artillery_Corp", "HAV_Juggernaut_Company"});
            faction.forces_authored = true;
        } else if (faction.faction == "Rebel" && mode == StockStart::assault) {
            faction.forces = {"Rebel_Artillery_Brigade"};
            faction.forces_authored = true;
        }
    };
    auto discovered = take(skirmish::read_land_start_inputs(fixture, filesystem, catalog, {}));
    select_forces(discovered);
    fixture.map_sha256 = discovered.common.map_sha256;
    units::LoadInput load;
    load.domain = BattleDomain::land; load.catalog = &catalog; load.filesystem = &filesystem; load.model = cache.access().model;
    std::set<std::string> requested;
    for (const auto& faction : discovered.factions) {
        if (vehicles && faction.faction != "Rebel" && faction.faction != (mode == StockStart::vehicles ? "Empire" : "Underworld")) continue;
        requested.insert(faction.forces.begin(), faction.forces.end());
        if (vehicles)
            requested.insert(faction.vehicle_forces.begin(), faction.vehicle_forces.end());
    }
    load.types.assign(requested.begin(), requested.end());
    auto tables = take(units::load_unit_tables(load));
    for (const auto& company : tables.land_companies) for (const auto& member : company.members) requested.insert(member.type);
    load.types.assign(requested.begin(), requested.end()); tables = take(units::load_unit_tables(load));
    auto inputs = take(skirmish::read_land_start_inputs(fixture, filesystem, catalog, tables));
    select_forces(inputs);
    const auto gates = take(skirmish::authored_land_content_inputs(tables));
    // A launcher deploys only with the clips of its mounted model, as in a real match.
    skirmish::LandDeployedSellers sellers;
    auto built = take(mode == StockStart::assault ? skirmish::build_land_start(fixture, inputs, gates, load, sellers)
        : skirmish::build_land_start(fixture, inputs, gates));
    if (check_outfitter) {
        stock_outfitter(inputs, built);
        auto pair_load = load;
        pair_load.types = {"Darth_Vader", "Obi_Wan_Kenobi"};
        const auto heroes = take(units::load_unit_tables(pair_load));
        const auto paired = take(skirmish::build_land_bindings(heroes, {}, take(skirmish::authored_land_content_inputs(heroes))));
        testing::require(!paired.land.duels.empty(), "mounted melee data binds the stock pair");
        // A two-type load alone missed a lost rule when the full viewer start
        // merged its production and console bodies into the starting forces.
        auto local = fixture;
        local.slots.back().human = false;
        units::UnitTables extra;
        skirmish::LandDeployedSellers local_sellers;
        const auto expanded = take(skirmish::build_land_console_start(local, inputs,
            gates, load, extra, local_sellers));
        const auto& rules = expanded.content.land.duels;
        const auto found = std::find(rules.begin(), rules.end(), paired.land.duels.front());
        testing::require(found != rules.end() && std::count(rules.begin(), rules.end(), *found) == 1,
            "the full stock console start binds the melee pair once");
        const auto& duel = *found;
        expect(duel.range == whole(100) && duel.spacing == take(Fixed::from_decimal("17.65")),
            "the inclusive radius and authored separation match LR7-17");
        for (const auto& clips : duel.exchanges)
            expect(clips.size() == 1 && clips.front().frames == 100 && clips.front().fps == whole(30),
                "mounted stock melee clips each have 100 playable frames at 30 fps");
    }
    return built;
}

std::vector<UnitState> armed_pair(const skirmish::LandStart& built, bool contact) {
    const auto& initial = built.start.setup;
    std::vector<UnitState> pair;
    for (const auto owner : {1U, 2U}) {
        const auto company = std::find_if(initial.units.begin(), initial.units.end(), [&](const auto& unit) {
            return unit.owner == owner && std::any_of(built.content.land.companies.begin(), built.content.land.companies.end(),
                [&](const auto& row) { return row.type == unit.type_id && !row.members.empty()
                    && built.content.combat.find(row.members.front().type)
                    && (!contact || row.company.members.front().kind == (owner == 1
                        ? units::LandObjectKind::infantry : units::LandObjectKind::vehicle)); });
        });
        if (company == initial.units.end()) throw std::runtime_error("stock witness has no armed company for a side");
        pair.push_back(*company);
    }
    return pair;
}

// Find a level approach on the decoded map. Size the march from the two companies'
// own sight circles, leaving room beside the route for the rest of each formation.
void stage_approach(const TacticalContent& content, std::vector<UnitState>& pair) {
    const auto& terrain = *content.land_terrain;
    Fixed sight{};
    for (const auto& unit : pair) for (const auto& row : content.land.companies) {
        if (row.type != unit.type_id) continue;
        for (const auto& sensor : content.sensors) {
            if (sensor.type_id == row.type || std::any_of(row.members.begin(), row.members.end(),
                    [&](const auto& member) { return member.type == sensor.type_id; }))
                sight = std::max(sight, sensor.reveal_range);
        }
    }
    testing::require(sight > Fixed{}, "stock contact needs authored sight");
    const auto spacing = terrain.spacing().raw();
    constexpr std::uint32_t margin = 4;
    const auto gap = static_cast<std::uint32_t>(sight.raw() * 3 / (2 * spacing)) + 2 * margin;
    const auto axis = [spacing](std::uint32_t cell) { return Fixed::from_raw(cell * spacing); };
    std::optional<Fixed> best;
    std::vector<Fixed> heights(terrain.width());
    for (auto y = margin; y + margin < terrain.height() && (!best || *best > Fixed{}); ++y) {
        std::uint32_t run = 0;
        for (std::uint32_t x = 0; x < terrain.width(); ++x) {
            if (!terrain.admits_footprint(x, y - margin, x, y + margin, content.land.clear_bit)
                || !terrain.playable_centre(axis(x), axis(y)).value_or(true)) {
                run = 0;
                continue;
            }
            heights[x] = terrain.height_at(axis(x), axis(y)).value();
            if (terrain.water() && terrain.water()->mode && heights[x] < terrain.water()->height) {
                run = 0;
                continue;
            }
            if (++run <= gap + 2 * margin) continue;
            const auto left = x - margin - gap, right = x - margin;
            const auto [low, high] = std::minmax_element(heights.begin() + left, heights.begin() + right + 1);
            const auto relief = Fixed::from_raw(high->raw() - low->raw());
            if (best && relief >= *best) continue;
            best = relief;
            pair[0].position = {axis(left), axis(y), heights[left]};
            pair[1].position = {axis(right), axis(y), heights[right]};
            if (relief == Fixed{}) break;
        }
    }
    testing::require(best.has_value(), "no open stock approach long enough for fog contact");
    pair[0].rotation = sim::math::identity_quat();
    pair[1].rotation = {Fixed{}, Fixed{}, whole(1), Fixed{}};
}

skirmish::LandStart contact_start(const std::filesystem::path& root) {
    auto built = stock_start(root, StockStart::contact);
    auto& setup = built.start.setup;
    setup.units = armed_pair(built, true);
    stage_approach(built.content, setup.units);
    setup.free_garrisons.clear();
    built.content.land.static_objects.clear();
    built.content.land.occupations.clear();
    built.content.land.initial_pad_children.clear();
    // Keep this test deployment distinct from the original full match.
    built.start.identity.domains.push_back({"test-land-contact", 1, core::sha256(take(write_replay({setup, 0, {}})))});
    built.start.identity = sim::compute_match_identity(std::move(built.start.identity));
    setup.match_identity = built.start.identity;
    return built;
}

void installed_combat(const std::filesystem::path& root);

int installed() {
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) { std::cout << "SKIPPED: no game data\n"; return 77; }
    installed_combat(*root);
    {
        const auto host = stock_start(*root, StockStart::vehicles);
        land_reflect_impacts(&host.content);
        // Select command roots only. Both peers keep the entire home deployment.
        std::vector<UnitState> tanks;
        for (const auto* name : {"Imperial_Armor_Group", "Rebel_Light_Tank_Brigade"}) {
            const auto& units = host.start.units;
            const auto found = std::find_if(units.begin(), units.end(), [&](const auto& unit) {
                return unit.role == battle::UnitRole::free_unit && unit.type == name;
            });
            testing::require(found != units.end(), "missing stock vehicle company at home");
            tanks.push_back(found->state);
        }
        two_seat_orders(host, stock_start(*root, StockStart::vehicles), tanks, false, true);
    }
    return checks.finish();
}

// BP-01: both stock sides start a skirmish with a power generator standing on its pad, so the turbolaser towers they can
// build on the map's pads have base power until it is destroyed.
void stock_base_power(const skirmish::LandStart& built) {
    const auto& health = built.content.durability;
    const auto gives = [&](const UnitState& unit) {
        const auto* row = health.find(unit.type_id);
        return row != nullptr && row->provides_base_power;
    };
    for (const auto owner : {1U, 2U})
        expect(std::any_of(built.start.setup.units.begin(), built.start.setup.units.end(),
            [&](const UnitState& unit) { return unit.owner == owner && gives(unit); }), "a stock side starts with base power");
    for (const auto* tower : {"E_Ground_Turbolaser_Tower", "R_Ground_Turbolaser_Tower"}) {
        const auto* row = health.find(skirmish::type_id(tower));
        expect(row != nullptr && row->requires_base_power && row->powered, "a stock turbolaser tower needs base power");
    }
}

void installed_combat(const std::filesystem::path& root) {
    const auto built = stock_start(root, StockStart::ordinary, true);
    stock_base_power(built);
    auto initial = built.start.setup;
    auto pair = armed_pair(built, false);
    // Keep the full-map order test alongside the staged two-seat and single-session battles.
    two_seat_orders(built, stock_start(root), pair, false);
    {
        const auto host = contact_start(root);
        two_seat_orders(host, contact_start(root), host.start.setup.units, true);
    }
    std::sort(pair.begin(), pair.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
    auto content = built.content;
    stock_land_fog(built);
    content.land.static_objects.clear(); content.land.occupations.clear(); content.land.initial_pad_children.clear();
    // Start from authored spawn terrain; destinations are opposite sides of their midpoint.
    auto a = pair[0].position, b = pair[1].position;
    const sim::math::Vec3 midpoint{Fixed::from_raw(a.x.raw() / 2 + b.x.raw() / 2),
        Fixed::from_raw(a.y.raw() / 2 + b.y.raw() / 2), {}};
    initial.units = pair;
    initial.free_garrisons.clear(); // the witness keeps two companies only; the start's free garrison names companies that are gone
    auto session = take(TacticalSession::create(initial, content));
    const auto at_spawn = session.snapshot();
    const auto count = session.land_movement()->members().size();
    for (const auto& unit : pair) must(session.submit({{0, unit.owner, 1}, {unit.entity_id}, MovePayload{midpoint}}));
    platform::ThreadWorkerAdapter executor(4);
    std::array<bool, 2> shots{};
    bool died = false, moved = false;
    for (int i = 0; i < 3600 && !died; ++i) {
        const auto output = take(session.step(executor));
        for (const auto& event : output.snapshot->combat_events()) if (event.kind == CombatEventKind::weapon_fired) {
            const auto shooter = session.unit_state(event.shooter);
            if (shooter && shooter->owner >= 1 && shooter->owner <= 2) {
                    if (!shots[shooter->owner - 1]) {
                        const auto start_view = at_spawn->visible_entities(shooter->owner);
                        const auto now = output.snapshot->visible_entities(shooter->owner);
                        expect(!std::binary_search(start_view.begin(), start_view.end(), event.target)
                            && std::binary_search(now.begin(), now.end(), event.target),
                            "each company discovers its first target by walking into sight on Naboo");
                    }
                    shots[shooter->owner - 1] = true;
                    if (shooter->type_id == skirmish::type_id("Squad_Stormtrooper"))
                        expect(event.origin.z > shooter->position.z, "the stock stormtrooper fires above its feet");
                }
        }
        for (const auto& squad : session.land_movement()->squads()) {
            const auto before = std::find_if(pair.begin(), pair.end(), [&](const auto& row) { return row.entity_id == squad.object; });
            if (before != pair.end()) moved |= squad.position != sim::math::Vec2{before->position.x, before->position.y};
        }
        died = session.land_movement()->members().size() < count;
        // Diagnostic trace of the two bodies, so a red run shows where the walk stopped.
        if (i % 240 == 0 || i == 60 || i == 120) {
            for (const auto& squad : session.land_movement()->squads()) {
                const auto scale = static_cast<double>(Fixed::scale);
                std::cout << "stock combat tick=" << i << " squad=" << squad.object << " pos=" << static_cast<double>(squad.position.x.raw()) / scale
                          << "," << static_cast<double>(squad.position.y.raw()) / scale << " facing=" << static_cast<double>(squad.facing.raw()) / scale
                          << " speed=" << static_cast<double>(squad.speed.raw()) / scale << " order=" << static_cast<int>(squad.order)
                          << " node=" << squad.next_node << "/" << squad.path.nodes.size() << " turning=" << squad.turning
                          << " progress=" << squad.progress << " contacts=" << session.land_movement()->contacts().size()
                          << " tmp=" << squad.temporary_next << "/" << squad.temporary_path.nodes.size() << " tmp_first=" << squad.temporary_first
                          << " assigned=" << static_cast<double>(squad.assigned_speed.raw()) / scale
                          << " collision=" << static_cast<double>(squad.collision_speed.raw()) / scale
                          << " straggler_wait=" << static_cast<int>(squad.straggler_wait_remaining) << '\n';
            }
            for (const auto& member : session.land_movement()->members()) {
                const auto scale = static_cast<double>(Fixed::scale);
                std::cout << "stock combat tick=" << i << " member=" << member.object << " squad=" << member.squad << " type=" << member.source.type
                          << " state=" << static_cast<int>(member.state) << " speed=" << static_cast<double>(member.speed.raw()) / scale
                          << " walk_transition=" << member.profile.walk_transition << " clock=" << member.profile.start_clock
                          << " clip_ticks=" << member.profile.start_clip_ticks
                          << " frame=" << static_cast<double>(member.transition_frame.raw()) / scale << '\n';
            }
            for (const auto& c : session.land_movement()->contacts())
                std::cout << "stock combat tick=" << i << " contact " << c.first << "/" << c.second << " kind=" << static_cast<int>(c.kind)
                          << " state=" << static_cast<int>(c.state) << " search=" << static_cast<int>(c.search) << " route=" << static_cast<int>(c.route)
                          << " stopped=" << c.first_stopped << "/" << c.second_stopped << " installed=" << c.installed
                          << " retry=" << static_cast<int>(c.retry_remaining) << " deadlock=" << static_cast<int>(c.deadlock_remaining) << '\n';
        }
    }
    expect(moved && shots[0] && shots[1] && died, "two stock companies on Naboo walk into range, exchange authored fire and lose a member");
    std::cout << "stock combat map=" << built.start.map << " moved=" << moved << " both-fire=" << (shots[0] && shots[1]) << " death=" << died << '\n';
}
}

// LC-110..112 with the stock tags: an AT-AT and a T4B drive over the place where one Rebel trooper stands. In the original (debug
// build, Naboo) a trooper of a Rebel player ran clear and one of an Empire player stood and died. The runs, their directions and
// first stops, admit a room beside the line of 25.4 to 25.8 for the AT-AT and 26 to 27.4 for the T4B.
void installed_scatter(units::LoadInput load) {
    const std::vector<std::string> companies{"Imperial_Heavy_Assault_Company", "Rebel_Heavy_Tank_Brigade", "Rebel_Infantry_Squad"};
    load.types = companies;
    auto tables = take(units::load_unit_tables(load));
    std::set<std::string> requested(companies.begin(), companies.end());
    for (const auto& company : tables.land_companies) for (const auto& member : company.members) requested.insert(member.type);
    load.types.assign(requested.begin(), requested.end());
    tables = take(units::load_unit_tables(load));
    const auto bindings = take(skirmish::build_land_bindings(tables, companies, take(skirmish::authored_land_content_inputs(tables))));
    const auto runs = [&](const char* faction) {
        const auto& all = bindings.combat.land_scattering_factions;
        return std::binary_search(all.begin(), all.end(), skirmish::faction_id(faction));
    };
    expect(runs("Rebel") && runs("Underworld") && !runs("Empire"), "LC-110: stock Rebel and Underworld infantry scatters, Empire infantry does not");
    expect(bindings.land.fleeing_speed == whole(2), "LC-112: the stock fleeing factor is 2");
    expect(bindings.land.crusher_prediction_distance == whole(60), "LC-110: the stock look-ahead is 60");
    const auto body = [&](const char* id) -> const LandMemberBinding& {
        for (const auto& company : bindings.land.companies) for (const auto& member : company.members)
            if (member.type == skirmish::type_id(id)) return member;
        throw std::runtime_error(std::string("stock company member is missing: ") + id);
    };
    const auto units = [](Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); };
    platform::ThreadWorkerAdapter workers(4);
    sim::InlineExecutor serial;
    // The first ring at 45 degrees that is far enough lies 25.8 beside the AT-AT's line and 30.3 beside the T4B's.
    struct Measured { const char* crusher; double least, most, beside; };
    for (const auto& row : {Measured{"AT_AT_Walker", 25.4, 25.8, 25.8}, Measured{"T4B_Tank", 26, 27.4, 30.3}}) {
        auto field = scenario(true, 1);
        field.content.combat = bindings.combat;
        field.content.durability = bindings.durability;
        for (auto& profile : field.content.combat.profiles) profile.weapons.clear(); // the walk alone
        field.content.land.fleeing_speed = bindings.land.fleeing_speed;
        field.content.land.crusher_prediction_distance = bindings.land.crusher_prediction_distance;
        const auto& heavy = body(row.crusher); const auto& soldier = body("Squad_Rebel_Trooper");
        const auto put = [](LandCompanyBinding& company, const LandMemberBinding& member) {
            company.members.front() = member;
            company.company.members.front().create_team = false; // one object without a squad, as in the captures
            company.company.members.front().max_speed = member.locomotion.maximum_speed;
            company.company.team_max_speed = company.effective_team_max_speed = member.locomotion.maximum_speed;
        };
        put(field.content.land.companies.front(), soldier); put(field.content.land.companies.back(), heavy);
        for (auto& unit : field.setup.units) unit.position.y = whole(400);
        field.setup.units[1].position.x = whole(260);
        const auto* type = field.content.combat.find(skirmish::type_id(row.crusher));
        testing::require(type != nullptr, "the stock crusher has a combat profile");
        const auto room = units(heavy.hard_y) + std::hypot(units(soldier.hard_x), units(soldier.hard_y)) + 4;
        field.setup.players[1].faction_id = skirmish::faction_id("Empire");
        const auto stands = scatter_session(field, serial, 460, 900);
        field.setup.players[1].faction_id = skirmish::faction_id("Rebel");
        const auto flees = scatter_session(field, serial, 460, 900);
        std::cout << "stock scatter from " << row.crusher << ": room " << room << " (original " << row.least << " to " << row.most << "), ends " << units(flees.ahead)
                  << " ahead and " << units(flees.beside) << " beside, alive " << flees.alive << "; Empire-owned alive " << stands.alive << '\n';
        expect(room > row.least && room < row.most, "LC-111: the stock boxes give the room measured in the original");
        expect(!stands.alive, "LC-110: an Empire-owned Rebel trooper stands and is crushed");
        expect(flees.alive && std::abs(-units(flees.beside) - row.beside) < 0.5,
            "LC-110/111: a Rebel-owned trooper runs clear, on the first ring that is far enough to the right");
        expect(scatter_session(field, workers, 460, 900, true).saved == flees.saved, "the stock scatter equals on four workers and through saves");

        // The real company: 15 soldiers in three squads of five, side by side. The first one stands on the crusher's line.
        const auto stock = std::find_if(bindings.land.companies.begin(), bindings.land.companies.end(),
            [](const auto& company) { return company.type == skirmish::type_id("Rebel_Infantry_Squad"); });
        testing::require(stock != bindings.land.companies.end(), "the stock squad has a company binding");
        auto& company = field.content.land.companies.front();
        const auto bound_type = company.type;
        company = *stock;
        company.type = bound_type;
        for (auto& member : company.company.members) member.movement_class = "walker"; // the synthetic field's only ground class
        const auto squads = squad_scatter(field, serial, heavy.hard_y, 460, 900);
        field.setup.players[1].faction_id = skirmish::faction_id("Empire");
        const auto stoic = squad_scatter(field, serial, heavy.hard_y, 460, 900);
        field.setup.players[1].faction_id = skirmish::faction_id("Rebel");
        show_squad(std::string("stock squad scatter from ") + row.crusher, squads, stoic);
        expect(squads.soldiers == 15 && squads.alive == 15, "LC-110: a Rebel-owned Rebel_Infantry_Squad loses nobody to the crusher");
        expect(stoic.alive < stoic.soldiers, "LC-110: an Empire-owned one stands and loses soldiers");
        expect(std::abs(squads.beside) > squads.room - 0.5 && std::abs(squads.beside) < squads.room + 7.6, "LC-111: the squad in the lane makes room for its whole box");
        expect(squads.nearest > units(heavy.hard_y), "LC-111: no soldier is left in the crusher's lane");
        const auto resumed = squad_scatter(field, workers, heavy.hard_y, 460, 900, true);
        expect(resumed.running_saves > 0 && resumed.saved == squads.saved, "LC-112: a save while the stock squad runs continues it, on four workers");
    }
}

void installed_turret_contact(units::LoadInput load) {
    load.types = {"T2B_Tank", "T4B_Tank", "AT_ST_Walker", "Empire_Anti_Vehicle_Turret", "M1_Repulsor_Tank",
        "AT_AA_Walker", "Empire_Grenade_Mortar", "AT_AT_Walker", "Rebel_Trooper", "MZ8_Pulse_Cannon_Tank",
        "Swamp_Speeder_R"};
    const auto tables = take(units::load_unit_tables(load));
    const auto bindings = take(skirmish::build_land_bindings(tables, {}, take(skirmish::authored_land_content_inputs(tables))));
    {
        const auto* host = bindings.combat.find(skirmish::type_id("MZ8_Pulse_Cannon_Tank"));
        testing::require(host && !host->weapons.empty(), "the stock pulse cannon tank is armed");
        const auto& gun = host->weapons.back();
        expect(gun.fixed_to_body() && gun.holds_fire_moving && gun.cone_width == whole(10)
            && gun.muzzle_delays == std::vector<std::uint32_t>{30}, "the stock pulse cannon tank turns its body and charges 30 frames");
        const auto* walker = bindings.combat.find(skirmish::type_id("AT_AT_Walker"));
        expect(walker && walker->weapons.back().muzzle_delays == std::vector<std::uint32_t>({2, 1})
            && !walker->weapons.back().fixed_to_body(), "the stock AT-AT reads one delay per muzzle");
        const auto* speeder = bindings.combat.find(skirmish::type_id("Swamp_Speeder_R"));
        expect(speeder && !speeder->weapons.empty() && speeder->weapons.back().fixed_to_body()
            && speeder->weapons.back().cone_width == whole(30), "the stock swamp speeder turns its body to the target");
    }
    for (const auto* id : {"AT_AA_Walker", "Empire_Grenade_Mortar"}) {
        const auto* host = bindings.combat.find(skirmish::type_id(id));
        testing::require(host && !host->weapons.empty(), "stock pivot-only weapon is present");
        const auto& gun = host->weapons.back();
        expect(gun.object_turret && !gun.object_turret->barrel && !gun.muzzles.empty(),
            "a missing stock barrel retains the resolved pivot and muzzle list");
    }
    const auto check = [&](const char* id, std::size_t muzzles, bool tank, bool building) {
        const auto type = skirmish::type_id(id);
        const auto* host = bindings.combat.find(type);
        testing::require(host && !host->weapons.empty(), "stock turret shooter is armed");
        const auto& gun = host->weapons.back();
        testing::require(gun.object_turret && gun.object_turret->barrel && gun.muzzles.size() == muzzles
            && gun.object_turret->pivot != gun.muzzles.front(), "stock body pivot, barrel and muzzle list resolve");
        if (tank) {
            const auto* unit = tables.find(id);
            expect(unit && unit->object_turret && unit->object_turret->turret.bone == "Turret_00"
                && unit->object_turret->barrel.bone == "MuzzleA_00" && gun.object_turret->barrel_pivot == gun.muzzles.front()
                && gun.object_turret->speed == whole(3) && gun.object_turret->yaw_extent == whole(360)
                && gun.object_turret->pitch_extent == whole(40), "stock tank binds the authored pivot, first muzzle and limits");
        }
        auto input = scenario(true, 1);
        input.content.combat = bindings.combat;
        input.content.durability = bindings.durability;
        input.content.land.companies.front().members.front().type = skirmish::type_id("M1_Repulsor_Tank");
        input.content.land.companies.back().members.front().type = type;
        turret_contact(input, building, false);
        if (tank) turret_contact(input, false, true);
    };
    // LC-23..25. Keep the two physical types and their authored attack limits, isolate the walk on flat ground.
    auto crush = scenario(true, 1);
    crush.content.combat = bindings.combat;
    crush.content.durability = bindings.durability;
    crush.content.land.companies.front().members.front().type = skirmish::type_id("Rebel_Trooper");
    crush.content.land.companies.back().members.front().type = skirmish::type_id("AT_AT_Walker");
    crush.content.land.companies.back().company.members.front().create_team = false;
    crush.setup.units[1].position.x = whole(160);
    sim::InlineExecutor inline_executor;
    const auto* walker_type = bindings.combat.find(skirmish::type_id("AT_AT_Walker"));
    const auto* trooper_type = bindings.combat.find(skirmish::type_id("Rebel_Trooper"));
    testing::require(walker_type && trooper_type && walker_type->can_crush(*trooper_type)
        && !walker_type->crusher_boxes.empty(), "stock AT-AT has a crusher box and can squash a Rebel trooper");
    auto session = take(TacticalSession::create(crush.setup, crush.content));
    const auto walker = member_of(session, 1), trooper = member_of(session, 2);
    must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    int frames = 0;
    auto prey = session.unit_state(trooper)->position;
    for (; frames < 180 && session.durability_state(trooper); ++frames) {
        prey = session.unit_state(trooper)->position;
        take(session.step(inline_executor));
    }
    const auto end = session.unit_state(walker);
    const auto units = [](Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); };
    for (const auto& box : walker_type->crusher_boxes)
        std::cout << "AT-AT crusher box x " << units(box.min.x) << ".." << units(box.max.x) << " y " << units(box.min.y)
                  << ".." << units(box.max.y) << " z " << units(box.min.z) << ".." << units(box.max.z) << '\n';
    if (end) std::cout << "AT-AT x " << units(end->position.x) << " trooper x " << units(prey.x) << " at the kill\n";
    std::cout << "AT-AT ordered onto trooper from 60, frames " << frames << " alive "
              << session.durability_state(trooper).has_value() << '\n';
    expect(end && end->position.x > whole(100), "a lone AT-AT drives onto infantry within minimum range");
    expect(!session.durability_state(trooper), "the stock crusher volume kills the trooper");
    // As captured in the original: the kill does not cut the walk short, it ends where the victim stood.
    for (int frame = 0; frame < 300; ++frame) take(session.step(inline_executor));
    const auto rest = session.unit_state(walker);
    if (rest) std::cout << "AT-AT rests at x " << units(rest->position.x) << " y " << units(rest->position.y) << '\n';
    const auto beside = [](Fixed a, Fixed b) { return std::abs(a.raw() - b.raw()) < whole(10).raw(); };
    expect(rest && beside(rest->position.x, prey.x) && beside(rest->position.y, prey.y),
        "after the kill the AT-AT finishes its walk on the victim's position");
    // The AT-ST is a supercrusher's victim too; it has no minimum range itself, so it shoots infantry at its feet.
    const auto* scout = bindings.combat.find(skirmish::type_id("AT_ST_Walker"));
    expect(scout && walker_type->can_crush(*scout) && scout->can_crush(*trooper_type)
        && scout->min_attack_distance == Fixed{}, "stock AT-ST crushes infantry in passing and is crushed by an AT-AT");
    check("T2B_Tank", 4, true, false);
    check("T4B_Tank", 2, true, false);
    check("AT_ST_Walker", 2, false, false);
    check("Empire_Anti_Vehicle_Turret", 1, false, true);
}

// The duel's two stock AT-ATs, on its flat ground: a walk through a save, and a planted turn to a target behind.
void installed_walker_steps(TacticalSetup setup, const TacticalContent& content, const sim::PartitionExecutor& executor) {
    // A checkpoint retains the braking displacement of a moving walker.
    auto march_setup = setup;
    march_setup.units[1].position.x = whole(2200);
    auto march = take(TacticalSession::create(march_setup, content));
    must(march.submit({{0, 1, 1}, {1}, MovePayload{{whole(600), whole(950), {}}}}));
    for (int tick = 0; tick < 100; ++tick) take(march.step(executor));
    march = restore(march, content, executor);
    expect(march.land_movement()->members().front().walker.prior_step != sim::math::Vec2{},
        "a moving walker retains its actual prior step");

    // The target is due east. Start the attacker facing west and let the
    // session release its chase heading after the planted turn.
    setup.units[0].rotation = setup.units[1].rotation;
    auto rear = take(TacticalSession::create(setup, content));
    const auto attacker = member_of(rear, 1);
    const auto& initial = rear.land_movement()->members().front();
    expect(initial.object == attacker, "the first company owns the attacking walker");
    const auto planted = initial.position;
    must(rear.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    bool pivoted = false, fired = false, released = false, held = true;
    for (int tick = 0; tick < 600; ++tick) {
        const auto frame = take(rear.step(executor));
        const auto& member = rear.land_movement()->members().front();
        held = held && member.object == attacker && member.position == planted;
        pivoted = pivoted || member.walker.pivot.clip != 0;
        for (const auto& event : frame.snapshot->combat_events())
            if (event.kind == CombatEventKind::weapon_fired && event.shooter == attacker && pivoted) fired = true;
        released = pivoted && !member.walker.pivot.clip && !member.walker.turn_only;
        if (fired && released) break;
    }
    expect(held && fired && released,
        "an AT-AT ordered onto a target behind it pivots, fires and releases the turn without a travel step");
}

// #6145 (LR13-17): a stock walker (AT-ST, Walk_Transition) ordered from a standstill must leave its place. Nothing published
// the start-clip gate in a live session, so such a unit stood for ever after its first order. The Empire side is given the
// stock "Imperial_Heavy_Scout_Squad" (four AT-ST walkers, one object per squad); the Rebel side only supplies the witness
// the walker is sent towards.
// The owner's case: two stock AT-ATs, 300 apart, one ordered onto the other from side on. It turns, both hit the body they
// aim at (WWP-50), and both go on past the 99 shots one full pool pays for (EN-02).
void installed_duel(const std::filesystem::path& root) {
    const auto built = stock_start(root, StockStart::assault);
    auto content = built.content;
    content.land.static_objects.clear(); content.land.occupations.clear(); content.land.initial_pad_children.clear();
    content.fog.reset();
    LandTerrainInput flat;
    flat.width = 128; flat.height = 64; flat.spacing = whole(20);
    flat.heights.resize(128 * 64); flat.surfaces.resize(128 * 64); flat.passability.assign(128 * 64, content.land.clear_bit);
    const auto masks = built.content.land_terrain->movement_masks();
    flat.movement_masks.assign(masks.begin(), masks.end());
    content.land_terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(flat))));
    for (auto& health : content.durability.profiles) if (health.type_id == skirmish::type_id("AT_AT_Walker")) health.max_hull = whole(100000);
    auto setup = built.start.setup;
    setup.free_garrisons.clear();
    const auto half = Fixed::from_ratio(7071068, 10000000).value();
    UnitState shooter;
    shooter.entity_id = 1; shooter.type_id = skirmish::type_id("Imperial_Heavy_Assault_Company"); shooter.owner = 1;
    shooter.position = {whole(600), whole(640), {}}; shooter.rotation = {{}, {}, half, half};
    auto target = shooter;
    target.entity_id = 2; target.owner = 2; target.position.x = whole(900); target.rotation = {{}, {}, whole(1), {}};
    setup.units = {shooter, target};
    // #11920. Two Naboo trials, sampled once per logical tick. The first
    // click during deployment is lost, the one during pack-up survives.
    for (const int move : {100, 360}) {
        auto drop_setup = setup;
        drop_setup.units[1].position.x = whole(2200);
        auto drop = take(TacticalSession::create(drop_setup, content));
        const auto carrier = member_of(drop, 1);
        const auto start = drop.unit_state(carrier)->position;
        auto facing = drop.unit_state(carrier)->rotation;
        std::map<EntityId, sim::math::Vec3> attached, landed;
        std::set<EntityId> first_group;
        bool first_group_moved = false;
        platform::ThreadWorkerAdapter worker(1);
        for (int tick = 0; tick <= 440; ++tick) {
            if (tick == 60) must(drop.submit({{60, 1, 1}, {1},
                AbilityPayload{AbilityKind::deploy_troopers, AbilityAction::activate}}));
            if (tick == move) must(drop.submit({{drop.completed_tick(), 1, 2}, {1},
                MovePayload{{whole(600), whole(890), {}}}}));
            const auto frame = take(drop.step(worker));
            const auto troops = std::ranges::count_if(frame.snapshot->instances(), [](const auto& body) {
                return body.owner == 1 && body.type_id == skirmish::type_id("Squad_Stormtrooper");
            });
            if (tick < 181) expect(troops == 0, "no soldiers before the ropes descend");
            if (tick >= 184 && tick < 212) expect(troops == 3, "first three descend together");
            if (tick >= 216 && tick < 243) expect(troops == 6, "second three join the first");
            if (tick >= 248) expect(troops == 9, "one full squad after the third drop");
            if (tick >= 182 && tick <= 265) for (const auto& unit : frame.snapshot->instances()) {
                if (unit.owner != 1 || unit.type_id != skirmish::type_id("Squad_Stormtrooper")) continue;
                const auto point = drop.unit_state(unit.entity_id)->position;
                const auto [start_it, inserted] = attached.try_emplace(unit.entity_id, point);
                if (tick < 213) first_group.insert(unit.entity_id);
                if (inserted || tick <= 218) expect(std::abs(point.x.raw() - start.x.raw()) < whole(12).raw()
                    && std::abs(point.y.raw() - start.y.raw()) < whole(12).raw(),
                    "a new trooper starts under its rope");
                if (const auto ground = landed.find(unit.entity_id); ground != landed.end()) {
                    if (tick < 245 && first_group.contains(unit.entity_id) && point != ground->second) first_group_moved = true;
                    continue;
                }
                const int age = tick - (tick < 213 ? 182 : tick < 245 ? 213 : 245);
                if (age < 14) expect(point == start_it->second, "attached rider holds the projected socket");
                if (age == 14) {
                    const auto dx = point.x.raw() - start_it->second.x.raw();
                    const auto dy = point.y.raw() - start_it->second.y.raw();
                    const auto shift = std::hypot(static_cast<double>(dx), static_cast<double>(dy)) / Fixed::scale;
                    expect(std::abs(shift - (tick == 196 ? 0.042 : 0.017)) < 0.002,
                        "release follows frame 13 from the initial or previous held pose");
                    expect(point.z > whole(21) && point.z < whole(22), "release at frame 13 height");
                }
                if (age == 19) expect(point.z > whole(1) && point.z < whole(3), "free descent survives restore");
                if (age == 20) {
                    expect(point.z == Fixed{}, "riders touch down on the flat test map");
                    landed.emplace(unit.entity_id, point);
                }
            }
            if (tick == 265) expect(landed.size() == 9 && first_group_moved,
                "all three groups land and the first leaves its ropes before the third descent");
            if (tick >= 265 && landed.size() == 9) {
                double width = 0, gap = std::numeric_limits<double>::max();
                for (const auto& a : landed) for (const auto& b : landed) {
                    if (a.first >= b.first) continue;
                    const auto p = drop.unit_state(a.first)->position;
                    const auto q = drop.unit_state(b.first)->position;
                    const auto distance = std::hypot(static_cast<double>(p.x.raw() - q.x.raw()),
                        static_cast<double>(p.y.raw() - q.y.raw())) / Fixed::scale;
                    width = std::max(width, distance);
                    gap = std::min(gap, distance);
                }
                // Both Naboo trials share the ropes during descent. Once
                // clear they gather into three ranks on the same flank.
                expect(width <= 61, "#11999: the waves stay together during recovery");
                if (tick >= 330) expect(width >= 30 && width <= 37 && gap >= 7,
                    "#11999: the nine soldiers form up by 330 and stay separated through 440");
            }
            if (tick == 59) facing = drop.unit_state(carrier)->rotation;
            if (tick >= 60 && (tick < 395 || move == 100))
                expect(drop.unit_state(carrier)->position == start && drop.unit_state(carrier)->rotation == facing,
                    "walker neither turns nor translates during the drop");
            if (tick == 200 || tick == 370) drop = restore(drop, content, worker);
        }
        if (move == 360) expect(drop.unit_state(carrier)->position != start, "pack-up preserves a late move");
    }
    auto session = take(TacticalSession::create(setup, content));
    must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    const auto first = member_of(session, 1), second = member_of(session, 2);
    platform::ThreadWorkerAdapter executor(4);
    std::array<int, 2> shots{}, hits{};
    int opening = -1;
    for (int tick = 0; tick < 2700; ++tick) {
        const auto frame = take(session.step(executor));
        for (const auto& event : frame.snapshot->combat_events()) {
            const auto side = event.shooter == first ? 0U : event.shooter == second ? 1U : 2U;
            if (side == 2U) continue;
            if (event.kind == CombatEventKind::weapon_fired) { ++shots[side]; if (side == 0U && opening < 0) opening = tick; }
            if (event.kind == CombatEventKind::projectile_hit) ++hits[side];
        }
    }
    const auto lost = [&](const EntityId id) { return whole(100000).raw() - session.durability_state(id)->hull.raw(); };
    installed_walker_steps(setup, content, executor); // before the walk-outs below put other units in this setup
    // The original (debug build, Naboo) walked these straight back to these distances: the minimum, the target's half size on
    // that side (an AT-AT side on, a Juggernaut end on) and the MPTL's braking. The order also deploys both launchers
    // once they are out (LC-31).
    struct WalkOut { const char* company; const char* target; std::int64_t start; double original; bool deploys; };
    for (auto& health : content.durability.profiles) health.max_hull = whole(100000);
    for (auto& row : content.land.companies) {
        // The launcher alone, without its battery and spotters. AT-ATs are created at least two soft radii apart, farther
        // than this order needs, so theirs is smaller here; the search reads the hard radius.
        const auto armed = std::ranges::find_if(row.members, [&](const auto& member) {
            const auto* gun = content.combat.find(member.type);
            return (gun != nullptr && gun->min_attack_distance > Fixed{}) || member.type == skirmish::type_id("HAV_Juggernaut");
        });
        if (armed == row.members.end()) continue;
        const auto kept = armed - row.members.begin();
        row.members = {row.members[static_cast<std::size_t>(kept)]};
        row.company.members = {row.company.members[static_cast<std::size_t>(kept)]};
        if (row.members.front().type == skirmish::type_id("AT_AT_Walker")) row.members.front().locomotion.radius = whole(20);
    }
    const char* const walker = "Imperial_Heavy_Assault_Company";
    const char* const juggernaut = "HAV_Juggernaut_Company";
    for (const auto& run : {WalkOut{walker, walker, 80, 107.5, false}, WalkOut{"Imperial_Artillery_Corp", walker, 120, 237.5, true},
             WalkOut{"Rebel_Artillery_Brigade", walker, 100, 220.6, true},
             WalkOut{"Imperial_Artillery_Corp", juggernaut, 150, 250.4, true},
             WalkOut{"Rebel_Artillery_Brigade", juggernaut, 150, 232.6, true}}) {
        const bool end_on = run.target == juggernaut;
        setup.units[0].type_id = skirmish::type_id(run.company); setup.units[0].rotation = {{}, {}, {}, whole(1)};
        setup.units[1].type_id = skirmish::type_id(run.target); setup.units[1].position = {whole(600 + run.start), whole(640), {}};
        setup.units[1].rotation = end_on ? sim::math::Quat{{}, {}, {}, whole(1)} : sim::math::Quat{{}, {}, half, half};
        auto battle_out = take(TacticalSession::create(setup, content));
        const auto mover = member_of(battle_out, 1), standing = member_of(battle_out, 2);
        const auto body = [&] {
            const auto members = battle_out.land_movement()->members();
            return *std::ranges::find(members, mover, &LandMovingMember::object);
        };
        const auto away = [&] {
            const auto a = battle_out.unit_state(mover)->position, b = battle_out.unit_state(standing)->position;
            return std::pair{static_cast<double>(b.x.raw() - a.x.raw()) / Fixed::scale,
                static_cast<double>(b.y.raw() - a.y.raw()) / Fixed::scale};
        };
        const auto from = away();
        const auto real = [](const Fixed value) { return static_cast<double>(value.raw()) / Fixed::scale; };
        const auto* wall = content.combat.footprint(skirmish::type_id(end_on ? "HAV_Juggernaut" : "AT_AT_Walker"));
        testing::require(wall != nullptr, "the stock target has a footprint");
        must(battle_out.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        int ticks = 0;
        for (; ticks < 2400 && body().state != LandWalkState::deployed; ++ticks) take(battle_out.step(executor));
        const auto to = away();
        std::cout << "stock " << run.company << " walk-out from " << run.target << ": from " << from.first << " to " << to.first
                  << ", aside " << to.second
                  << ", original " << run.original << ", state " << static_cast<int>(body().state) << " after " << ticks
                  << "; half sizes " << real(body().hard_x) << 'x' << real(body().hard_y) << ", target " << real(wall->x_extent) << 'x'
                  << real(wall->y_extent) << '\n';
        expect(std::abs(from.first - static_cast<double>(run.start)) < 3, "the stock walk-out starts as close as the original's");
        expect(std::abs(to.first - run.original) < 4 && std::abs(to.second) < 3,
            "a stock unit walks straight back out of its minimum range, as far as the original");
        expect(!run.deploys || body().state == LandWalkState::deployed, "a stock launcher deploys once it is out");
    }
    // The original (debug build, Naboo, 2026-12-25) with an Empire barracks 110 behind the launcher: it goes around the
    // barracks, and stops by the AT-AT's front half size (49) although it stands more to its side.
    struct Walled { const char* company; int start; double original; };
    for (const auto& run : {Walled{"Imperial_Artillery_Corp", 120, 270.3}, Walled{"Rebel_Artillery_Brigade", 100, 251.6}}) {
        const auto* barracks = content.combat.footprint(skirmish::type_id("E_Ground_Barracks"));
        testing::require(barracks != nullptr, "the stock barracks has a footprint");
        LandTerrainInput yard;
        yard.width = 128; yard.height = 64; yard.spacing = whole(20);
        yard.heights.resize(128 * 64); yard.surfaces.resize(128 * 64); yard.passability.assign(128 * 64, content.land.clear_bit);
        yard.movement_masks.assign(masks.begin(), masks.end());
        const auto building = std::ranges::find_if(built.content.land.occupations,
            [](const auto& row) { return !row.primary_cells.empty() && row.primary_passability != 0; });
        testing::require(building != built.content.land.occupations.end(), "the stock buildings block the ground");
        const auto closed = building->primary_passability;
        for (int row = 0; row < 64; ++row) for (int column = 0; column < 128; ++column)
            if (std::abs(whole(column * 20 + 10 - 490).raw()) < barracks->x_extent.raw()
                && std::abs(whole(row * 20 + 10 - 640).raw()) < barracks->y_extent.raw())
                yard.passability[static_cast<std::size_t>(row * 128 + column)] = closed;
        auto field = content;
        field.land_terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(yard))));
        setup.units[0].type_id = skirmish::type_id(run.company); setup.units[0].rotation = {{}, {}, {}, whole(1)};
        setup.units[1].type_id = skirmish::type_id(walker); setup.units[1].rotation = {{}, {}, half, half};
        setup.units[1].position = {whole(600 + run.start), whole(640), {}};
        auto around = take(TacticalSession::create(setup, field));
        const auto mover = member_of(around, 1), standing = member_of(around, 2);
        must(around.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        const auto offset = [&] {
            const auto a = around.unit_state(mover)->position, b = around.unit_state(standing)->position;
            return std::pair{static_cast<double>(a.x.raw() - b.x.raw()) / Fixed::scale, static_cast<double>(a.y.raw() - b.y.raw()) / Fixed::scale};
        };
        const auto from = offset();
        for (int ticks = 0; ticks < 1500; ++ticks) take(around.step(executor));
        const auto to = offset();
        std::cout << "stock " << run.company << " around a barracks: from " << from.first << ',' << from.second << " to " << to.first << ','
                  << to.second << ", away " << std::hypot(to.first, to.second) << ", original " << run.original << '\n';
        expect(std::abs(std::hypot(to.first, to.second) - run.original) < 4,
            "a stock launcher walks around a barracks behind it as far as the original");
    }
    // A heavy vehicle factory blocks the ground: an MPTL (minimum 200) counts from its centre, although its half sizes are more
    // than 100. From inside the minimum it walks out first; beyond it, it deploys where it stands. One that a player raised
    // during the battle has no ground row, and counts the same.
    for (const bool raised : {false, true})
    for (const char* const factory : {"R_Ground_Heavy_Vehicle_Factory", "E_Ground_Heavy_Vehicle_Factory"}) for (const int start : {166, 250}) {
        const auto type = skirmish::type_id(factory);
        auto yard = content;
        if (raised) yard.land.point_objects = {type};
        else {
            yard.land.static_objects = {type};
            LandOccupation occupation;
            occupation.object = 2;
            yard.land.occupations = {occupation};
        }
        setup.units[0].type_id = skirmish::type_id("Rebel_Artillery_Brigade"); setup.units[0].rotation = {{}, {}, {}, whole(1)};
        setup.units[1].type_id = type; setup.units[1].position = {whole(600 + start), whole(640), {}};
        setup.units[1].rotation = {{}, {}, {}, whole(1)};
        auto siege = take(TacticalSession::create(setup, yard));
        const auto mover = member_of(siege, 1);
        const auto target = setup.units[1].position;
        const auto away = [&] {
            const auto at = siege.unit_state(mover)->position;
            return std::hypot(static_cast<double>(target.x.raw() - at.x.raw()), static_cast<double>(target.y.raw() - at.y.raw())) / Fixed::scale;
        };
        const auto from = away();
        must(siege.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
        int fired = 0;
        for (int tick = 0; tick < 1500; ++tick)
            for (const auto& event : take(siege.step(executor)).snapshot->combat_events())
                fired += event.kind == CombatEventKind::weapon_fired && event.shooter == mover;
        const auto members = siege.land_movement()->members();
        const auto state = std::ranges::find(members, mover, &LandMovingMember::object)->state;
        std::cout << "stock MPTL at " << (raised ? "a raised " : "a starting ") << factory << ": from " << from << " to " << away() << ", state " << static_cast<int>(state)
                  << ", " << fired << " shots\n";
        expect(start == 250 ? std::abs(away() - from) < 0.1 : away() > 200 && away() < 206,
            "a stock launcher counts its minimum from a building's centre");
        expect(state == LandWalkState::deployed && fired > 0, "it deploys there and fires at the building");
    }
    // LC-31: the original (debug build, Naboo, 2026-12-26) walked an AT-AT 300 past an enemy 103 to its side. It took the enemy
    // on a scan at rest, turned 153.6 degrees on the spot and fired 153 frames after it took it.
    {
        setup.units[0].type_id = setup.units[1].type_id = skirmish::type_id(walker);
        setup.units[0].rotation = setup.units[1].rotation = {{}, {}, {}, whole(1)};
        setup.units[1].position = {whole(700), whole(743), {}};
        auto passing = take(TacticalSession::create(setup, content));
        const auto mover = member_of(passing, 1), enemy = member_of(passing, 2);
        const auto body = [&] {
            const auto members = passing.land_movement()->members();
            return *std::ranges::find(members, mover, &LandMovingMember::object);
        };
        must(passing.submit({{0, 1, 1}, {1}, MovePayload{{whole(900), whole(640), {}}}}));
        int stopped = -1, held = -1, shot = -1;
        for (int tick = 0; tick < 1200; ++tick) {
            const auto before = body().position;
            const auto frame = take(passing.step(executor));
            if (body().position != before) stopped = -1;
            else if (tick > 60 && stopped < 0) stopped = tick;
            if (stopped >= 0 && held < 0 && passing.combat_state(mover)->attack_target == enemy) held = tick;
            for (const auto& event : frame.snapshot->combat_events())
                if (held >= 0 && shot < 0 && event.kind == CombatEventKind::weapon_fired && event.shooter == mover) shot = tick;
        }
        const auto at = passing.unit_state(mover)->position, to = passing.unit_state(enemy)->position;
        const auto bearing = std::atan2(static_cast<double>(to.y.raw() - at.y.raw()), static_cast<double>(to.x.raw() - at.x.raw()))
            * 180.0 / 3.14159265358979323846;
        const auto off = std::remainder(bearing - static_cast<double>(body().facing.raw()) * 360.0 / Fixed::scale, 360.0);
        std::cout << "stock AT-AT past an enemy: stops " << stopped << ", holds it " << held << ", fires " << shot << " (original +153), bearing "
                  << bearing << " (original 153.6), ends " << off << " degrees off\n";
        expect(held >= stopped && held <= stopped + 46, "a stock AT-AT takes the enemy it passed on its first scan at rest");
        expect(std::abs(shot - held - 153) <= 15, "a stock AT-AT turns back and fires as soon as the original");
        expect(std::abs(off) <= 10.01, "a stock AT-AT ends its turn facing the enemy");
    }
    std::cout << "stock AT-AT duel: shots " << shots[0] << '/' << shots[1] << " hits " << hits[0] << '/' << hits[1]
              << " first shot " << opening << " damage " << lost(second) / Fixed::scale << '/' << lost(first) / Fixed::scale << '\n';
    expect(opening > 0 && opening < 600, "a stock AT-AT ordered onto a target beside it turns and fires");
    expect(hits[0] > shots[0] / 2 && hits[1] > shots[1] / 2 && lost(first) > 0 && lost(second) > 0, "stock AT-ATs hit each other");
    expect(shots[0] > 110 && shots[1] > 110, "stock AT-ATs go on firing after their first energy pool");
}

void installed_drop_stance(const vfs::Vfs& filesystem) {
    namespace anim = presentation::animation;
    namespace clips = anim::clip_types;
    const std::string base = "data/art/models/ev_at-at";
    const auto model = take(assets::load_model(filesystem, base + ".alo"));
    std::map<std::size_t, anim::Player> players;
    for (const auto type : {clips::idle, clips::deploy, clips::rope_drop, clips::troopdrop, clips::rope_lift, clips::undeploy}) {
        const auto clip = take(assets::load_animation(filesystem, base + "_" + std::string(anim::clip_type_names[type]) + "_00.ala"));
        players.emplace(type, take(anim::Player::create(model, &clip)));
    }
    const auto stance = [&](std::size_t type, std::uint64_t frame) {
        const auto& player = players.at(type);
        const auto pose = take(player.sample_position(std::min<std::uint64_t>(frame, player.playable_frames() - 1), 1));
        std::array<std::array<float, 3>, 8> result{};
        std::size_t index = 0;
        for (const auto* bone : {"B_Foot_L01", "B_Foot_R01", "B_Foot_L02", "B_Foot_R02",
                                 "B_Leg_L01", "B_Leg_R01", "B_Leg_L02", "B_Leg_R02"}) {
            const auto m = take(player.attachment(pose, bone, anim::AttachmentSpace::model)).column_major;
            result[index++] = {m[12], -m[14], m[13]};
        }
        return result;
    };
    const auto idle = stance(clips::idle, 0), wide = stance(clips::rope_drop, 0);
    expect(wide[1][1] < idle[1][1] - 12 && wide[3][1] > idle[3][1] + 13, "right feet open at both ends");
    for (std::uint64_t tick = 0; tick < 335; ++tick) {
        const auto [type, frame] = presentation::live::land_drop_pose(tick);
        const auto actual = stance(type, frame);
        const auto expected = tick < 91 ? stance(clips::deploy, tick) : tick < 245 ? wide
            : stance(clips::undeploy, tick - 245);
        for (std::size_t bone = 0; bone < actual.size(); ++bone)
            for (std::size_t axis = 0; axis < 3; ++axis)
                expect(std::abs(actual[bone][axis] - expected[bone][axis]) < 0.02F,
                    "all four legs and feet open, hold through the waves, then return to idle");
    }
    // Original samples 396-402, height above the planted body's origin.
    const std::array heights{9.678F, 9.667F, 9.657F, 9.646F, 9.636F, 9.625F, 9.615F};
    const auto& standing = players.at(clips::idle);
    for (std::size_t tick = 0; tick < heights.size(); ++tick) {
        const auto weight = anim::land_outgoing_weight(tick, presentation::live::land_drop_idle_blend_ticks, 0);
        const auto pose = take(standing.sample_blend(tick, players.at(clips::undeploy), 89, 1, weight));
        const auto foot = take(standing.attachment(pose, "B_Foot_R01", anim::AttachmentSpace::model));
        expect(std::abs(foot.column_major[13] * 1.75F - heights[tick]) < 0.003F,
            "right front foot settles over six ticks after pack-up");
    }
}

// DG-13 on the stock data: every shielded unit and building of a real Underworld and Rebel start loses part of its shield and
// gains its authored Shield_Refresh_Rate every ShieldRechargeIntervalInSecs (3 s, 90 frames).
void installed_recharge(const std::filesystem::path& root) {
    const auto built = stock_start(root, StockStart::shielded);
    auto content = built.content;
    for (auto& gun : content.combat.profiles) gun.weapons.clear();
    auto session = take(TacticalSession::create(built.start.setup, content));
    platform::ThreadWorkerAdapter executor(4);
    struct Watched { const DurabilityProfile* health; Fixed before; std::vector<int> ticks; bool exact{true}; };
    std::map<EntityId, Watched> watched;
    std::uint32_t sequence = 1;
    const auto first = take(session.step(executor));
    for (const auto& body : first.snapshot->instances()) {
        const auto state = session.durability_state(body.entity_id);
        const auto* health = content.durability.find(body.type_id);
        if (!state || !health || health->max_shields <= Fixed{}) continue;
        watched.emplace(body.entity_id, Watched{health, {}, {}, true});
        must(session.submit({{session.completed_tick(), 1, sequence++}, {body.entity_id},
            DamagePayload{Fixed::from_raw(health->max_shields.raw() / 2)}}));
    }
    take(session.step(executor));
    for (auto& [id, row] : watched) row.before = session.durability_state(id)->shields;
    for (int tick = 0; tick < 460; ++tick) {
        take(session.step(executor));
        for (auto& [id, row] : watched) {
            const auto now = session.durability_state(id)->shields;
            if (now == row.before) continue;
            const auto due = std::min(Fixed::from_raw(row.before.raw() + row.health->shield_refresh.raw()), row.health->max_shields);
            row.exact = row.exact && now == due && (row.ticks.empty() || tick - row.ticks.back() == 90);
            row.ticks.push_back(tick);
            row.before = now;
        }
    }
    std::map<TypeId, std::pair<int, const Watched*>> types;
    bool all = true;
    for (const auto& [id, row] : watched) {
        auto& entry = types[row.health->type_id];
        ++entry.first; entry.second = &row;
        all = all && row.exact && row.ticks.size() >= 2 && row.ticks.front() < 90;
    }
    for (const auto& [type, entry] : types) std::cout << "stock shield recharge: type " << type << " x" << entry.first << " max "
        << entry.second->health->max_shields.raw() / Fixed::scale << " gain " << entry.second->health->shield_refresh.raw() / Fixed::scale
        << " recharges " << entry.second->ticks.size() << " in 460 ticks\n";
    for (const auto* name : {"T2B_Tank", "MZ8_Pulse_Cannon_Tank", "MAL_Rocket_Vehicle"})
        expect(types.contains(skirmish::type_id(name)), ("the stock start brings the shielded " + std::string(name)).c_str());
    expect(all, "every stock land shield gains its Shield_Refresh_Rate every 90 frames");
}

// WLAB-35. In the Naboo recordings the point click is followed
// by one ordinary movement sample before the new order takes effect.
void installed_walking_barrage(TacticalSetup setup, TacticalContent content, const UnitState& scout) {
    for (auto& row : content.land.companies) if (row.type == scout.type_id) {
        row.members.resize(1);
        row.company.members.resize(1);
    }
    for (auto& unit : setup.units) if (unit.entity_id == scout.entity_id) {
        unit.position = {whole(1660), whole(3457), {}};
        unit.rotation = sim::math::identity_quat();
    }
    const auto point = [&](int x) {
        const auto y = whole(3457);
        return sim::math::Vec3{whole(x), y, content.land_terrain->height_at(whole(x), y).value()};
    };
    sim::InlineExecutor serial;
    struct Trial { unsigned click, plant; double coast; };
    for (const auto& trial : {Trial{2, 2, 0.174}, Trial{8, 2, 0.696}, Trial{16, 2, 1.393}, Trial{21, 2, 1.828},
            Trial{22, 28, 32.72}, Trial{23, 27, 30.94}, Trial{24, 26, 29.15},
            Trial{30, 27, 30.94}, Trial{45, 26, 29.15}, Trial{60, 25, 27.37}}) {
        auto session = take(TacticalSession::create(setup, content));
        const auto shooter = member_of(session, scout.entity_id);
        const auto members = session.land_movement()->members();
        const auto found = std::ranges::find(members, shooter, &LandMovingMember::object);
        testing::require(found != members.end(), "the Naboo scout has a walker");
        const auto index = static_cast<std::size_t>(found - members.begin());
        const auto body = [&]() -> const LandMovingMember& { return session.land_movement()->members()[index]; };
        must(session.submit({{0, scout.owner, 1}, {scout.entity_id}, MovePayload{point(1820)}}));
        for (unsigned tick = 0; tick < trial.click; ++tick) take(session.step(serial));
        const auto origin = body().position;
        must(session.submit({{trial.click + 1, scout.owner, 2}, {scout.entity_id},
            AreaAbilityPayload{AbilityKind::barrage, point(1580)}}));
        unsigned planted = 0, pivot = 0, first = 0, shots = 0;
        auto previous = origin;
        for (unsigned elapsed = 1; elapsed <= 360; ++elapsed) {
            const auto frame = take(session.step(serial));
            const auto& member = body();
            if (!planted && member.position == previous) planted = elapsed;
            if (!pivot && member.walker.pivot.clip) pivot = elapsed;
            if (trial.plant == 2 && elapsed == 2)
                expect(member.speed == Fixed{} && !member.walker.variant && member.transition_frame == Fixed{},
                    "interrupting the start leaves no speed or clip to finish on the spot");
            if (planted) expect(member.position == previous, "the scout stays planted through the rearward barrage");
            else expect(member.position.x > previous.x && !member.walker.pivot.clip,
                "every coast sample advances before the pivot");
            previous = member.position;
            // LC-31: fork the full-speed run five frames after the mark and
            // again on the plant, before the first pivot clip opens.
            if (trial.click == 30 && (elapsed == 6 || elapsed == trial.plant)) {
                const auto& squad = session.land_movement()->squads()[member.squad];
                testing::require(squad.turning && !member.walker.pivot.clip
                        && (elapsed == 6 ? member.speed > Fixed{} : planted == elapsed),
                    "the scout still owes the rear turn when Barrage is cancelled");
                auto cancelled = restore(session, content, serial);
                must(cancelled.submit({{cancelled.completed_tick(), scout.owner, 3}, {scout.entity_id},
                    AbilityPayload{AbilityKind::barrage, AbilityAction::deactivate}}));
                for (unsigned step = 0; step < 90; ++step) {
                    const auto result = take(cancelled.step(serial));
                    const auto& scout_body = cancelled.land_movement()->members()[index];
                    if (!step) {
                        const auto state = cancelled.ability_state(shooter);
                        expect(result.diagnostics.empty() && !cancelled.land_movement()->squads()[member.squad].turning
                                && state && std::ranges::none_of(state->slots, [](const auto& slot) { return slot.position.has_value(); }),
                            "cancelling releases the point and pending turn immediately");
                    }
                    expect(!scout_body.walker.pivot.clip && scout_body.facing == member.facing,
                        "the scout never turns back to the cancelled mark");
                }
            }
            for (const auto& event : frame.snapshot->combat_events()) {
                if (event.kind != CombatEventKind::weapon_fired || event.shooter != shooter
                    || !(event.outcome & fired_barrage_shot)) continue;
                expect(planted && !member.walker.variant && member.speed == Fixed{}, "no barrage shot on a moving foot");
                if (!shots++) first = elapsed;
            }
            if (trial.click == 16 && (elapsed == 2 || elapsed == first))
                session = restore(session, content, serial);
        }
        const auto coast = std::hypot(static_cast<double>(previous.x.raw() - origin.x.raw()),
            static_cast<double>(previous.y.raw() - origin.y.raw())) / Fixed::scale;
        std::cout << "AT-ST walking Barrage +" << trial.click << " coast=" << coast << " planted=+" << planted
                  << " pivot=+" << pivot << " first=+" << first << " shots=" << shots << '\n';
        if (trial.plant == 2) expect(pivot && pivot <= 8,
            "a start interruption enters the pivot by the last observed first turn");
        expect(planted == trial.plant && std::abs(coast - trial.coast) < 0.01,
            "the scout reaches the recorded foot plant on the measured sample and within one hundredth of a unit");
        expect(first && shots > 1, "the stock scout fires a sustained barrage after planting");
    }
    // WLAB-35, W-06a. The original's standing scout: ten launches two frames apart, then 24 to 28 frames of pause (59 pauses
    // on Naboo, December 2026). Closer marks lose the launches whose scattered aim lies more than 45 degrees below the gun.
    for (const int ahead : {150, 86}) {
        auto standing = take(TacticalSession::create(setup, content));
        const auto gunner = member_of(standing, scout.entity_id);
        must(standing.submit({{0, scout.owner, 1}, {scout.entity_id}, AreaAbilityPayload{AbilityKind::barrage, point(1660 + ahead)}}));
        std::vector<std::vector<unsigned>> volleys;
        for (unsigned tick = 0; tick < 400; ++tick) {
            const auto frame = take(standing.step(serial));
            for (const auto& event : frame.snapshot->combat_events()) {
                if (event.kind != CombatEventKind::weapon_fired || event.shooter != gunner
                    || !(event.outcome & fired_barrage_shot)) continue;
                if (volleys.empty() || tick - volleys.back().back() > 12) volleys.emplace_back();
                volleys.back().push_back(tick);
            }
        }
        std::cout << "AT-ST standing Barrage " << ahead << " volleys";
        for (const auto& volley : volleys) std::cout << ' ' << volley.front() << 'x' << volley.size();
        std::cout << '\n';
        testing::require(volleys.size() >= 7, "a ten second Barrage holds seven volleys or more");
        std::size_t launched = 0;
        for (std::size_t i = 1; i + 1 < volleys.size(); ++i) {
            launched += volleys[i].size();
            if (ahead != 150) continue;
            expect(volleys[i].size() == 10 && volleys[i].back() - volleys[i].front() == 18,
                "a full volley has ten launches two frames apart");
            if (i + 2 < volleys.size()) {
                const auto pause = volleys[i + 1].front() - volleys[i].back();
                expect(pause >= 24 && pause <= 28, "the pause between two full volleys is the recorded 24 to 28 frames");
            }
        }
        const auto full = 10 * (volleys.size() - 2);
        expect(launched * 100 >= full * (ahead == 150 ? 100U : 90U), "the scout keeps nearly every launch at a mark this far ahead");
    }
    // WLAB-35: the original stopped on the way to a mark about 420 units away.
    // Use the clear forward lane so the scout is travelling when Stop arrives.
    {
        auto stopped = take(TacticalSession::create(setup, content));
        const auto shooter = member_of(stopped, scout.entity_id);
        const auto position = [&] {
            const auto members = stopped.land_movement()->members();
            const auto scout_body = std::ranges::find(members, shooter, &LandMovingMember::object);
            testing::require(scout_body != members.end(), "the stopped scout is live");
            return scout_body->position;
        };
        must(stopped.submit({{0, scout.owner, 1}, {scout.entity_id}, AreaAbilityPayload{AbilityKind::barrage, point(2080)}}));
        must(stopped.submit({{15, scout.owner, 2}, {scout.entity_id}, StopPayload{}}));
        for (int tick = 0; tick < 15; ++tick) take(stopped.step(serial));
        const auto at_stop = position();
        expect(at_stop.x > whole(1660), "the scout has started its approach");
        for (int tick = 15; tick <= 315; ++tick) {
            const auto frame = take(stopped.step(serial));
            expect(position() == at_stop, "Stop ends the approach without a later restart");
            bool on = false;
            for (const auto& unit : frame.snapshot->instances()) if (unit.entity_id == shooter)
                for (const auto& status : unit.abilities)
                    on |= status.kind == AbilityKind::barrage && status.active && !status.total_frames;
            expect(on, "the stopped approach still reports Barrage on without a countdown");
            for (const auto& event : frame.snapshot->combat_events())
                expect(event.kind != CombatEventKind::weapon_fired || event.shooter != shooter,
                    "the scout never fires at the distant point");
        }
    }
    // WLAB-35, LC-29. A visible Naboo click 274 units ahead left 239.69
    // units to the original mark at the first launch. Sample the body,
    // independent of the path anchor and the scatter of individual shots.
    const auto mark = point(1934);
    {
        // The same click as a Move runs straight through the Barrage braking region.
        auto move = take(TacticalSession::create(setup, content));
        const auto walker = member_of(move, scout.entity_id);
        must(move.submit({{0, scout.owner, 1}, {scout.entity_id}, MovePayload{mark}}));
        Fixed prior;
        for (unsigned tick = 0; tick < 53; ++tick) {
            take(move.step(serial));
            const auto members = move.land_movement()->members();
            const auto member = std::ranges::find(members, walker, &LandMovingMember::object);
            testing::require(member != members.end(), "the moving scout is live");
            expect(member->speed >= prior, "ordinary Move does not restart its acceleration at attack range");
            prior = member->speed;
        }
        expect(prior > Fixed{}, "the ordinary Move control left its start");
    }
    auto approach = take(TacticalSession::create(setup, content));
    const auto shooter = member_of(approach, scout.entity_id);
    auto previous_x = whole(1660);
    std::vector<double> steps;
    must(approach.submit({{0, scout.owner, 1}, {scout.entity_id}, AreaAbilityPayload{AbilityKind::barrage, mark}}));
    for (unsigned elapsed = 0; elapsed < 180; ++elapsed) {
        const auto frame = take(approach.step(serial));
        if (!elapsed) expect(frame.diagnostics.empty(), "the stock scout accepts a distant mark");
        const auto members = approach.land_movement()->members();
        const auto member = std::ranges::find(members, shooter, &LandMovingMember::object);
        testing::require(member != members.end(), "the approaching scout is live");
        const auto step = static_cast<double>(member->position.x.raw() - previous_x.raw()) / Fixed::scale;
        if (step > 0 && steps.empty()) expect(elapsed == 2, "the scout starts two samples after the mark");
        if (step > 0 || !steps.empty()) steps.push_back(step);
        previous_x = member->position.x;
        for (const auto& event : frame.snapshot->combat_events()) {
            if (event.kind != CombatEventKind::weapon_fired || event.shooter != shooter
                || !(event.outcome & fired_barrage_shot)) continue;
            const auto gap = std::hypot(static_cast<double>(mark.x.raw() - member->position.x.raw()),
                static_cast<double>(mark.y.raw() - member->position.y.raw())) / Fixed::scale;
            const auto state = approach.ability_state(shooter);
            expect(state && std::any_of(state->slots.begin(), state->slots.end(),
                [&](const auto& slot) { return slot.active && slot.position == mark; }),
                "the walk preserves all three coordinates of the original barrage point");
            expect(event.aim.z.raw() == mark.z.raw() + whole(6).raw(), "the scout aims six units above the ground it was pointed at");
            std::cout << "AT-ST distant Barrage gap=" << gap << " first=+" << elapsed << " steps";
            for (const auto travel : steps) std::cout << ' ' << travel;
            std::cout << '\n';
            testing::require(steps.size() >= 50, "the scout completes all four approaches");
            std::size_t sample = 0;
            for (const auto& [count, brake] : {std::pair{19, 1.583}, {14, 1.168}, {9, 0.733}, {5, 0.0}}) {
                for (int n = 1; n <= count; ++n)
                    expect(std::abs(steps[sample++] - n * 0.08704) < 0.002, "the start clip builds speed from rest");
                if (brake > 0)
                    expect(std::abs(steps[sample++] - brake) < 0.002, "one stop sample precedes each fresh approach");
            }
            expect(member->speed == Fixed{} && std::abs(gap - 239.62) < 0.01,
                "the scout plants after 34.38 units on the axial mark");
            expect(elapsed == 53, "the scout fires on the recorded sample");
            return;
        }
        if (steps.size() == 20) approach = restore(approach, content, serial);
    }
    expect(false, "the stock scout walks into reach and fires");
}

// WLPA-105 (legacy #11579): the stock M1 company given the same Move again on every tick keeps its contact route round a
// company mate and drives on, as it does when ordered once. Returns the farthest distance its squad got from its start.
double contact_reorder_travel(const skirmish::LandStart& built, const char* company, bool every_tick, int ticks) {
    const auto& roots = built.start.units;
    const auto found = std::find_if(roots.begin(), roots.end(), [&](const auto& unit) {
        return unit.role == battle::UnitRole::free_unit && unit.type == company; });
    testing::require(found != roots.end(), "the stock start has the re-ordered company");
    const auto mover = found->state;
    auto initial = built.start.setup;
    const auto witness = std::find_if(initial.units.begin(), initial.units.end(), [&](const auto& unit) {
        return unit.owner != mover.owner && std::any_of(built.content.land.companies.begin(), built.content.land.companies.end(),
            [&](const auto& row) { return row.type == unit.type_id; }); });
    testing::require(witness != initial.units.end(), "the stock start has a witness company");
    initial.units = {mover, *witness};
    initial.free_garrisons.clear();
    std::sort(initial.units.begin(), initial.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
    auto content = built.content;
    content.land.static_objects.clear(); content.land.occupations.clear(); content.land.initial_pad_children.clear();
    const auto& other = initial.units[initial.units.front().entity_id == mover.entity_id ? 1 : 0];
    const sim::math::Vec3 target{Fixed::from_raw(mover.position.x.raw() / 2 + other.position.x.raw() / 2),
        Fixed::from_raw(mover.position.y.raw() / 2 + other.position.y.raw() / 2), {}};
    auto session = take(TacticalSession::create(initial, content));
    const sim::InlineExecutor serial;
    std::uint32_t sequence = 1;
    const auto squad = [&]() -> const LandMovingSquad& {
        for (const auto& row : session.land_movement()->squads()) if (row.object == mover.entity_id) return row;
        throw std::runtime_error("the re-ordered company has no movement squad");
    };
    const auto start = squad().position;
    double travelled = 0;
    for (int i = 0; i < ticks; ++i) {
        if (i == 0 || every_tick)
            must(session.submit({{session.completed_tick(), mover.owner, sequence++}, {mover.entity_id}, MovePayload{target}}));
        take(session.step(serial));
        const auto at = squad().position;
        const double dx = static_cast<double>(at.x.raw() - start.x.raw()) / static_cast<double>(Fixed::scale);
        const double dy = static_cast<double>(at.y.raw() - start.y.raw()) / static_cast<double>(Fixed::scale);
        travelled = std::max(travelled, std::hypot(dx, dy));
    }
    return travelled;
}

int installed_contact_reorder() {
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) { std::cout << "SKIPPED: no game data\n"; return 77; }
    const auto built = stock_start(*root, StockStart::vehicles);
    const auto once = contact_reorder_travel(built, "Imperial_Armor_Group", false, 300);
    const auto repeated = contact_reorder_travel(built, "Imperial_Armor_Group", true, 300);
    std::cout << "stock contact re-order Imperial_Armor_Group: once=" << static_cast<int>(once)
              << " every_tick=" << static_cast<int>(repeated) << '\n';
    expect(once > 60.0, "WLPA-105: the stock M1 company ordered once drives tens of units");
    expect(repeated > once / 2, "WLPA-105: the stock M1 company re-ordered on every tick keeps its contact route and drives on");
    return checks.finish();
}

int installed_walker() {
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) { std::cout << "SKIPPED: no game data\n"; return 77; }
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));
    scene::VfsAssetCache cache(filesystem);
    skirmish::Fixture fixture;
    fixture.map = "data/art/maps/_mp_land_naboo.ted";
    fixture.slots = {{1, "Rebel", 0, true, {}}, {2, "Empire", 1, true, {}}};
    auto discovered = take(skirmish::read_land_start_inputs(fixture, filesystem, loaded.catalog, {}));
    fixture.map_sha256 = discovered.common.map_sha256;
    const std::string walkers = "Imperial_Heavy_Scout_Squad";
    for (auto& faction : discovered.factions) if (faction.faction == "Empire") faction.forces = {walkers};
    units::LoadInput load;
    load.domain = BattleDomain::land; load.catalog = &loaded.catalog; load.filesystem = &filesystem; load.model = cache.access().model;
    installed_turret_contact(load);
    installed_scatter(load);
    installed_duel(*root);
    installed_drop_stance(filesystem);
    installed_recharge(*root);
    std::set<std::string> requested;
    for (const auto& faction : discovered.factions) requested.insert(faction.forces.begin(), faction.forces.end());
    load.types.assign(requested.begin(), requested.end());
    auto tables = take(units::load_unit_tables(load));
    for (const auto& company : tables.land_companies) for (const auto& member : company.members) requested.insert(member.type);
    load.types.assign(requested.begin(), requested.end()); tables = take(units::load_unit_tables(load));
    auto inputs = take(skirmish::read_land_start_inputs(fixture, filesystem, loaded.catalog, tables));
    for (auto& faction : inputs.factions) if (faction.faction == "Empire") { faction.forces = {walkers}; faction.forces_authored = true; }
    auto gates = take(skirmish::authored_land_content_inputs(tables));
    gates.last_known_capacity = {{1, 50}, {2, 50}};
    const auto built = take(skirmish::build_land_start(fixture, inputs, gates));
    auto initial = built.start.setup;
    // The walker: an Empire unit whose company has a Walk_Transition member whose start clock the adapter filled.
    const auto walker_row = std::find_if(built.content.land.companies.begin(), built.content.land.companies.end(), [&](const auto& row) {
        return !row.members.empty() && std::all_of(row.members.begin(), row.members.end(), [](const auto& member) {
            return member.locomotion.walk_transition && member.locomotion.start_clock; });
    });
    if (walker_row == built.content.land.companies.end()) throw std::runtime_error("the stock walker company has no Walk_Transition start clock");
    const auto* walker_guns = built.content.combat.find(walker_row->members.front().type);
    if (!walker_guns) throw std::runtime_error("stock AT-ST has no combat profile");
    const auto gun = std::find_if(walker_guns->weapons.begin(), walker_guns->weapons.end(),
        [](const auto& entry) { return entry.hardpoint == object_weapon; });
    expect(gun != walker_guns->weapons.end() && gun->muzzles.size() == 2 && gun->muzzles[0] != gun->muzzles[1]
        && gun->muzzles[0].z > Fixed{} && gun->muzzles[1].z > Fixed{},
        "the stock AT-ST combat profile resolves its two elevated model muzzles");
    const auto walker_at = std::find_if(initial.units.begin(), initial.units.end(), [&](const auto& unit) {
        return unit.owner == 2 && unit.type_id == walker_row->type; });
    // The witness must be a company too (the static roots were cleared above, so a unit without a company binding would be refused).
    const auto witness = std::find_if(initial.units.begin(), initial.units.end(), [&](const auto& unit) {
        return unit.owner == 1 && std::any_of(built.content.land.companies.begin(), built.content.land.companies.end(),
            [&](const auto& row) { return row.type == unit.type_id; }); });
    if (walker_at == initial.units.end() || witness == initial.units.end()) throw std::runtime_error("the start has no walker or no witness");
    const auto walker_unit = *walker_at, witness_unit = *witness;
    auto content = built.content;
    content.land.static_objects.clear(); content.land.occupations.clear(); content.land.initial_pad_children.clear();
    initial.units = {walker_unit, witness_unit};
    initial.free_garrisons.clear(); // two companies only: the start's free garrison names companies that are gone
    // The session wants the units in ascending entity ID order.
    std::sort(initial.units.begin(), initial.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
    installed_walking_barrage(initial, content, walker_unit);
    const sim::math::Vec3 target{Fixed::from_raw(walker_unit.position.x.raw() / 2 + witness_unit.position.x.raw() / 2),
        Fixed::from_raw(walker_unit.position.y.raw() / 2 + witness_unit.position.y.raw() / 2), {}};
    auto session = take(TacticalSession::create(initial, content));
    must(session.submit({{0, walker_unit.owner, 1}, {walker_unit.entity_id}, MovePayload{target}}));
    platform::ThreadWorkerAdapter executor(4);
    const auto squad_index = [&]() -> std::size_t {
        const auto& squads = session.land_movement()->squads();
        for (std::size_t i = 0; i < squads.size(); ++i) if (squads[i].object == walker_unit.entity_id) return i;
        throw std::runtime_error("the walker has no movement squad");
    }();
    const auto lead_index = [&]() -> std::size_t {
        const auto& members = session.land_movement()->members();
        for (std::size_t i = 0; i < members.size(); ++i) if (members[i].squad == squad_index) return i;
        throw std::runtime_error("the walker squad has no member");
    }();
    const auto start = session.land_movement()->squads()[squad_index].position;
    int first_unit = 0, first_speed = 0, first_starting = 0, first_moving = 0;
    double travelled = 0;
    std::uint32_t wait_ticks = 0;
    bool restored_stride = false;
    for (const auto& member : session.land_movement()->members())
        if (member.profile.walk_transition) wait_ticks = std::max(wait_ticks, member.profile.start_clip_ticks);
    for (int i = 1; i <= 900; ++i) {
        static_cast<void>(take(session.step(executor)));
        const auto& squad = session.land_movement()->squads()[squad_index];
        const auto& lead = session.land_movement()->members()[lead_index];
        const double dx = static_cast<double>(squad.position.x.raw() - start.x.raw()) / static_cast<double>(Fixed::scale);
        const double dy = static_cast<double>(squad.position.y.raw() - start.y.raw()) / static_cast<double>(Fixed::scale);
        travelled = std::max(travelled, std::hypot(dx, dy));
        if (first_unit == 0 && travelled >= 1.0) first_unit = i;
        if (first_speed == 0 && squad.speed > Fixed{}) first_speed = i;
        if (first_starting == 0 && lead.state == sim::tactical::LandWalkState::starting) first_starting = i;
        if (first_moving == 0 && lead.state == sim::tactical::LandWalkState::moving) first_moving = i;
        if (!restored_stride && lead.walker.cursor > Fixed{}) {
            const auto saved = lead.walker;
            auto peer = restore(session, content, executor);
            expect(peer.land_movement()->members()[lead_index].walker == saved,
                "the stock walker retains its active stride through a section 29 save");
            restored_stride = true;
        }
    }
    expect(restored_stride, "the stock walker exercised a nonzero stride checkpoint");
    // One short line: the owner's test output keeps only 1 KB per test.
    std::cout << "stock walker ticks: wait=" << wait_ticks << " starting=" << first_starting << " moving=" << first_moving
              << " speed=" << first_speed << " one_unit=" << first_unit << " travelled=" << static_cast<int>(travelled) << '\n';
    for (const auto& company : tables.land_companies) {
        if (company.id != walker_row->company.id || company.locomotion.empty() || company.members.empty()) continue;
        const auto& loco = company.locomotion.front();
        std::cout << "stock walker clip read=" << loco.start_clip_read << " frames=" << loco.start_clip_frames
                  << " fps=" << static_cast<double>(loco.start_clip_fps.raw()) / static_cast<double>(Fixed::scale)
                  << " max_speed=" << (company.members.front().max_speed ? static_cast<double>(company.members.front().max_speed->raw()) / static_cast<double>(Fixed::scale) : -1.0)
                  << " movement_animation_speed=" << (loco.movement_animation_speed ? static_cast<double>(loco.movement_animation_speed->raw()) / static_cast<double>(Fixed::scale) : -1.0) << '\n';
    }
    expect(first_unit > 0 && first_unit < first_moving && first_speed >= first_starting,
        "the stock walker translates during its start clip");
    expect(wait_ticks > 0 && first_starting > 0 && first_moving - first_starting >= static_cast<int>(wait_ticks),
        "the stock AT-ST remains in starting until its MOVESTART clip is almost finished");
    expect(travelled > 60.0, "a stock walker ordered across the stock map walks tens of units, it does not stand for ever");
    return checks.finish();
}

// WLPA-103 (legacy #11579): a stock walker company given the same Move again on every tick keeps walking, as one given it
// once does.
// Returns the farthest distance the company's squad got from its start in `ticks` ticks.
double reorder_travel(const skirmish::LandStart& built, const char* company, bool every_tick, int ticks) {
    const auto& roots = built.start.units;
    const auto found = std::find_if(roots.begin(), roots.end(), [&](const auto& unit) {
        return unit.role == battle::UnitRole::free_unit && unit.type == company; });
    testing::require(found != roots.end(), "the stock start has the re-ordered company");
    const auto mover = found->state;
    auto initial = built.start.setup;
    const auto witness = std::find_if(initial.units.begin(), initial.units.end(), [&](const auto& unit) {
        return unit.owner != mover.owner && std::any_of(built.content.land.companies.begin(), built.content.land.companies.end(),
            [&](const auto& row) { return row.type == unit.type_id; }); });
    testing::require(witness != initial.units.end(), "the stock start has a witness company");
    initial.units = {mover, *witness};
    initial.free_garrisons.clear();
    std::sort(initial.units.begin(), initial.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
    auto content = built.content;
    content.land.static_objects.clear(); content.land.occupations.clear(); content.land.initial_pad_children.clear();
    const auto& other = initial.units[initial.units.front().entity_id == mover.entity_id ? 1 : 0];
    const sim::math::Vec3 target{Fixed::from_raw(mover.position.x.raw() / 2 + other.position.x.raw() / 2),
        Fixed::from_raw(mover.position.y.raw() / 2 + other.position.y.raw() / 2), {}};
    auto session = take(TacticalSession::create(initial, content));
    const sim::InlineExecutor serial;
    std::uint32_t sequence = 1;
    const auto squad = [&]() -> const LandMovingSquad& {
        for (const auto& row : session.land_movement()->squads()) if (row.object == mover.entity_id) return row;
        throw std::runtime_error("the re-ordered company has no movement squad");
    };
    const auto start = squad().position;
    double travelled = 0;
    for (int i = 0; i < ticks; ++i) {
        if (i == 0 || every_tick)
            must(session.submit({{session.completed_tick(), mover.owner, sequence++}, {mover.entity_id}, MovePayload{target}}));
        take(session.step(serial));
        const auto at = squad().position;
        const double dx = static_cast<double>(at.x.raw() - start.x.raw()) / static_cast<double>(Fixed::scale);
        const double dy = static_cast<double>(at.y.raw() - start.y.raw()) / static_cast<double>(Fixed::scale);
        travelled = std::max(travelled, std::hypot(dx, dy));
    }
    return travelled;
}

int installed_reorder() {
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) { std::cout << "SKIPPED: no game data\n"; return 77; }
    // The M1 company is measured only: re-ordered on every tick it loses the contact route round its own company mates,
    // because a replacement order resets the mover's contacts (WLPA-45). That is a contact follow-up, not this row.
    struct Case { StockStart start; const char* company; bool checked; };
    for (const auto& [start, company, checked] : {Case{StockStart::contact, "Imperial_Heavy_Scout_Squad", true},
             Case{StockStart::vehicles, "Imperial_Armor_Group", false}}) {
        const auto built = stock_start(*root, start);
        const auto once = reorder_travel(built, company, false, 300);
        const auto repeated = reorder_travel(built, company, true, 300);
        std::cout << "stock re-order " << company << ": once=" << static_cast<int>(once)
                  << " every_tick=" << static_cast<int>(repeated) << (checked ? "" : " (measured only)") << '\n';
        if (!checked) continue;
        expect(once > 60.0, "WLPA-103: a stock walker company ordered once walks tens of units");
        expect(repeated > once / 2, "WLPA-103: a stock walker company re-ordered on every tick keeps walking");
    }
    return checks.finish();
}

// LC-29, WPJ-43: a grenade squad ordered onto a target 300 away. Its authored range is 240, but its arc reaches only 145 to a
// target aimed at 30 above the ground: sqrt(1 - 2 * 30 / 178.6) of the 178.6 that 10 squared over 0.56 gives.
void grenade_squad_walks_into_its_arc() {
    auto input = scenario(false, 4);
    for (auto& health : input.content.durability.profiles) health.max_hull = whole(100000);
    for (auto& profile : input.content.combat.profiles) {
        profile.max_attack_distance = whole(240);
        profile.ranged_target_z_adjust = whole(30);
        auto& weapon = profile.weapons.front();
        weapon.range = whole(240);
        weapon.fire_a = weapon.fire_b = {{}, {}, whole(14)}; // a hand above the ground, or the throw ends where it starts
        weapon.shot->speed = whole(10);
        FlightProfile grenade;
        grenade.kind = FlightKind::grenade;
        grenade.curve_distance = take(Fixed::from_ratio(56, 100));
        weapon.shot->flight = grenade;
    }
    input.setup.units[1].position.x = whole(400);
    auto session = take(TacticalSession::create(input.setup, input.content));
    must(session.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    const sim::InlineExecutor serial;
    std::optional<double> thrown;
    for (int tick = 0; tick < 900 && !thrown; ++tick) {
        const auto output = take(session.step(serial));
        const auto squads = session.land_movement()->squads();
        const auto own = std::find_if(squads.begin(), squads.end(), [](const auto& row) { return row.object == 1; });
        const auto other = std::find_if(squads.begin(), squads.end(), [](const auto& row) { return row.object == 2; });
        testing::require(own != squads.end() && other != squads.end(), "both squads stand");
        for (const auto& event : output.snapshot->combat_events())
            if (event.kind == CombatEventKind::weapon_fired && session.unit_state(event.shooter)->owner == 1)
                thrown = static_cast<double>(other->position.x.raw() - own->position.x.raw()) / static_cast<double>(Fixed::scale);
    }
    expect(thrown.has_value(), "LC-29: a grenade squad ordered onto a far target walks on until an arc reaches it, then throws");
    if (thrown) std::cout << "grenade squad throws from " << *thrown << '\n';
    expect(!thrown || (*thrown > 100 && *thrown < 146), "LC-29: it throws from where the arc reaches, inside its authored range");
}

// RFL-17, WDP-07: a stock MPTL fires at a Juggernaut on the ground of stock Naboo, placed and faced as in a recording of the
// original (rig, 2026-12-23). The recording gives the torpedoes' muzzle points, their launch angle and how high they climb.
// One stock launcher firing at one target on the Naboo map's ground, or on `ridge`'s own.
struct TorpedoScene {
    std::string_view name;
    std::int64_t distance{330};
    const char* shooter{"MPTL"};
    std::size_t shots{9};
    const char* target{"HAV_Juggernaut"};
    bool deploy_first{true}, ridge{};
    bool deploys{true}; // a stock launcher; infantry and turrets fire as they stand
    bool holds_fire{};  // out of reach
    // The recorded MPTL stood with its body turned away; only its turret faced the target.
    std::int64_t hull_tenths{-1394}, stands_at{3400};
    bool immobile{};       // a turret
    double target_z{};     // where the original's target stood, when recorded
    double speed{}, deceleration{}; // per second; else the scenario's
    bool squad{};                   // the shooter walks as a squad
    std::array<double, 2> from{}, to{}; // instead of stands_at and distance
};
struct Torpedo {
    std::array<double, 3> origin{};
    double pitch{}, top{};
    std::array<double, 3> last{};
    double stands_from_target{}; // at the end
};

int installed_artillery(const bool grenades) {
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) { std::cout << "SKIPPED: no game data\n"; return 77; }
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));
    scene::VfsAssetCache cache(filesystem);
    units::LoadInput load;
    load.domain = BattleDomain::land; load.catalog = &loaded.catalog; load.filesystem = &filesystem; load.model = cache.access().model;
    load.types = {"MPTL", "SPMAT_Walker", "Underworld_Merc", "Empire_Grenade_Mortar", "Hutt_Grenade_Mortar", "HAV_Juggernaut",
        "E_Ground_Barracks"};
    const auto tables = take(units::load_unit_tables(load));
    const auto bindings = take(skirmish::build_land_bindings(tables, {}, take(skirmish::authored_land_content_inputs(tables))));

    skirmish::Fixture fixture;
    fixture.map = "data/art/maps/_mp_land_naboo.ted";
    fixture.slots = {{1, "Rebel", 0, true, {}}, {2, "Empire", 1, true, {}}};
    const auto start = take(skirmish::read_land_start_inputs(fixture, filesystem, loaded.catalog, {}));
    // Only the ground matters here, so every movement class may stand anywhere.
    constexpr auto anywhere = std::numeric_limits<std::uint32_t>::max();
    const auto naboo = std::make_shared<const LandTerrain>(take(skirmish::load_land_terrain(start.map,
        {{"walker", anywhere}, {"hover", anywhere}, {"infantry", anywhere}})));
    // Flat ground with a bank 70 high from 90 to 150 in front of the launcher.
    const auto bank = [&] {
        LandTerrainInput input;
        input.width = naboo->width(); input.height = naboo->height(); input.spacing = naboo->spacing();
        input.movement_masks = {{"walker", anywhere}, {"hover", anywhere}, {"infantry", anywhere}};
        for (std::uint32_t row = 0; row < input.height; ++row)
            for (std::uint32_t column = 0; column < input.width; ++column) {
                const auto x = input.spacing.raw() * column / Fixed::scale;
                input.heights.push_back(whole(x >= 3490 && x <= 3550 ? 70 : 0));
                input.surfaces.push_back(0);
                input.passability.push_back(0);
            }
        return std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(input))));
    }();

    const auto fire = [&](const TorpedoScene& staged) {
        const auto launcher = skirmish::type_id(staged.shooter);
        const auto deployment = units::load_land_fire_deployment(load, *tables.find(staged.shooter));
        testing::require(!staged.deploys || (deployment && deployment->clocks), "the stock launcher deploys");
        auto input = scenario(true, 1);
        auto& content = input.content;
        const auto target = skirmish::type_id(staged.target);
        content.land_terrain = staged.ridge ? bank : naboo;
        content.combat = bindings.combat;
        content.durability = bindings.durability;
        for (auto& profile : content.combat.profiles) if (profile.type_id == target) profile.weapons.clear();
        for (auto& profile : content.durability.profiles) if (profile.type_id == target) profile.max_hull = whole(100000);
        content.land.companies.front().members.front().type = target;
        content.land.companies.back().members.front().type = launcher;
        // A stock launcher stands alone. Only an independent body deploys (WLAB-17).
        content.land.companies.back().company.members.front().create_team = staged.squad;
        const auto real = [](const double value) { return take(Fixed::from_ratio(std::llround(value * 100), 100)); };
        if (staged.speed > 0) {
            auto& walker = content.land.companies.back();
            auto& steps = walker.members.front().locomotion;
            steps.maximum_speed = real(staged.speed);
            steps.acceleration = steps.deceleration = real(staged.deceleration);
            walker.company.team_max_speed = walker.effective_team_max_speed = steps.maximum_speed;
            walker.company.members.front().max_speed = steps.maximum_speed;
        }
        if (grenades && std::string_view(staged.target) == "HAV_Juggernaut") {
            // LR13-13: its authored length and width lift it on a slope, so it stands where the original's did.
            auto& body = content.land.companies.front().company;
            body.members.front().locomotor = "WALK_LOCOMOTOR";
            body.locomotion.resize(body.members.size());
            body.locomotion.front().overall_length = whole(166);
            body.locomotion.front().overall_width = whole(56);
        }
        if (staged.immobile) {
            auto& gun = content.land.companies.back();
            gun.company.team_max_speed = gun.effective_team_max_speed = Fixed{};
            gun.company.members.front().max_speed = Fixed{};
            gun.members.front().locomotion.maximum_speed = Fixed{};
        }
        if (staged.deploys) content.land.fire_deployments.insert_or_assign(launcher, *deployment);
        content.land.ability_effects = make_land_ability_effects();
        auto& actor = content.abilities.profiles.emplace_back();
        actor.type_id = launcher;
        auto& slot = actor.abilities.emplace_back();
        slot.kind = AbilityKind::deploy;
        slot.team = ability_kind_flags(slot.kind).team;
        const auto place = [&](UnitState& unit, const std::int64_t x, const std::int64_t y) {
            unit.position = {whole(x), whole(y), content.land_terrain->height_at(whole(x), whole(y)).value()};
        };
        place(input.setup.units[0], staged.stands_at, 2900);
        place(input.setup.units[1], 3400 + staged.distance, 2900);
        if (staged.from[0] > 0) for (const auto& [unit, at] : {std::pair{0U, staged.from}, std::pair{1U, staged.to}}) {
            const auto x = real(at[0]), y = real(at[1]);
            input.setup.units[unit].position = {x, y, content.land_terrain->height_at(x, y).value()};
        }
        input.setup.units[0].rotation = take(yaw_rotation(take(Fixed::from_ratio(staged.hull_tenths, 10))));

        auto session = take(TacticalSession::create(input.setup, content));
        const auto shooter = session.land_movement()->members().front().object;
        if (staged.deploy_first) must(session.submit({{0, 1, 1}, {1}, AbilityPayload{AbilityKind::deploy, AbilityAction::activate}}));
        must(session.submit({{1, 1, 2}, {1}, AttackPayload{2}}));
        const auto number = [](const Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); };
        std::map<std::uint64_t, Torpedo> torpedoes;
        const sim::InlineExecutor serial;
        const int limit = staged.holds_fire ? 300 : 1200;
        if (staged.target_z > 0) {
            take(session.step(serial));
            const auto members = session.land_movement()->members();
            const auto body = std::find_if(members.begin(), members.end(), [&](const auto& row) { return row.object != shooter; });
            testing::require(body != members.end(), "the target stands on the field");
            const auto z = number(session.unit_state(body->object)->position.z);
            std::cout << staged.name << ' ' << staged.distance << ": target at height " << z << '\n';
            expect(std::abs(z - staged.target_z) < 1.5, "LR13-13: the target stands as high as the original's");
        }
        for (int tick = 0; tick < limit && (staged.holds_fire || torpedoes.size() < staged.shots || !session.projectiles().empty()); ++tick) {
            take(session.step(serial));
            for (const auto& shot : session.projectiles()) {
                if (shot.shooter != shooter || (torpedoes.size() == staged.shots && !torpedoes.contains(shot.id))) continue;
                const std::array<double, 3> at{number(shot.position.x), number(shot.position.y), number(shot.position.z)};
                auto [entry, fresh] = torpedoes.try_emplace(shot.id);
                auto& row = entry->second;
                if (fresh) {
                    row.origin = at;
                    row.pitch = std::atan2(number(shot.step.z), std::hypot(number(shot.step.x), number(shot.step.y))) * 57.29577951308232;
                }
                row.top = std::max(row.top, at[2]);
                row.last = at;
            }
        }
        if (staged.holds_fire) return torpedoes;
        testing::require(torpedoes.size() == staged.shots, std::string(staged.name) + ": the stock launcher fires its volley, not "
            + std::to_string(torpedoes.size()));
        std::cout << staged.name << '\n';
        {
            const auto squad = [&](const std::uint64_t object) {
                const auto squads = session.land_movement()->squads();
                return *std::find_if(squads.begin(), squads.end(), [&](const auto& row) { return row.object == object; });
            };
            // A squad throws while it still brakes, and a near grenade lands before it stands.
            for (int tick = 0; tick < 60 && squad(1).speed > Fixed{}; ++tick) take(session.step(serial));
            expect(squad(1).speed == Fixed{}, "the shooter stands before its place is measured");
            const auto own = squad(1).position, other = squad(2).position;
            for (auto& [id, row] : torpedoes)
                row.stands_from_target = std::hypot(number(own.x) - number(other.x), number(own.y) - number(other.y));
        }
        for (const auto& [id, row] : torpedoes)
            std::cout << id << ": (" << row.origin[0] << ' ' << row.origin[1] << ' ' << row.origin[2] << ") pitch " << row.pitch
                      << " top " << row.top << " end (" << row.last[0] << ' ' << row.last[1] << ' ' << row.last[2] << ")\n";
        return torpedoes;
    };

    if (grenades) {
        // A recording of the original (test laptop, 2026-12-23) traced a mercenary squad 130 before a Juggernaut on this ground. Its
        // grenades fall 0.56 per frame squared, leave 13.7 above the ground at 62 to 69 degrees and peak 83 to 91 above it.
        for (const auto& [id, row] : fire({.name = "mercenary", .distance = 130, .shooter = "Underworld_Merc", .shots = 1,
                 .deploy_first = false, .deploys = false, .hull_tenths = 0})) {
            const auto height = naboo->height_at(whole(3400), whole(2900)).value();
            const auto ground = static_cast<double>(height.raw()) / static_cast<double>(Fixed::scale);
            expect(std::abs(row.origin[2] - ground - 13.7) < 2, "WPJ-43: a mercenary's grenade leaves the original's height");
            expect(row.pitch > 60 && row.pitch < 71, "WPJ-43: a mercenary's grenade leaves on the original's steep arc");
            expect(row.top - ground > 80 && row.top - ground < 94, "WPJ-43: a mercenary's grenade climbs to the original's height");
        }
        // Recorded the same way (GTX rig and test laptop, 2026-12-23): at 170 the Empire's mortar fires from 52.1 at 63.5 degrees, which
        // half a frame of gravity makes 62.8, and peaks at 146.6. At 200 the target stands 10 higher and the mortar stays silent.
        for (const auto& [id, row] : fire({.name = "mortar", .distance = 170, .shooter = "Empire_Grenade_Mortar", .shots = 4,
                 .deploy_first = false, .deploys = false, .hull_tenths = 0, .immobile = true})) {
            expect(std::abs(row.origin[0] - 3401.2) < 2 && std::abs(row.origin[2] - 52.1) < 2,
                "LC-32: the mortar's raised barrel puts its grenade at the original's muzzle point");
            expect(std::abs(row.pitch - 62.8) < 1.5, "WPJ-43: the mortar's grenade leaves at the original's angle");
            expect(std::abs(row.top - 146.6) < 4, "WPJ-43: the mortar's grenade climbs to the original's height");
        }
        // LC-29: every placement of the two mortars recorded in the original (GTX rig and test laptop, 2026-12-23), east up the slope and
        // west on level ground. The reach is the arc's from where the mortar stands, not from its raised muzzle.
        struct Placement { const char* shooter; std::int64_t distance; double target_z; bool fires; };
        for (const auto& [mortar, distance, target_z, fires] : {
                 Placement{"Hutt_Grenade_Mortar", 120, 40.0, true}, Placement{"Hutt_Grenade_Mortar", 130, 43.8, true},
                 Placement{"Hutt_Grenade_Mortar", 140, 47.5, false}, Placement{"Hutt_Grenade_Mortar", 150, 51.1, false},
                 Placement{"Empire_Grenade_Mortar", 170, 58.0, true}, Placement{"Empire_Grenade_Mortar", 180, 61.1, false},
                 Placement{"Empire_Grenade_Mortar", 185, 62.9, false}, Placement{"Empire_Grenade_Mortar", 190, 64.6, false},
                 Placement{"Empire_Grenade_Mortar", 200, 67.9, false}, Placement{"Empire_Grenade_Mortar", -200, 35.0, true},
                 Placement{"Empire_Grenade_Mortar", -215, 35.0, false}, Placement{"Empire_Grenade_Mortar", -230, 35.0, false}}) {
            const bool fired = !fire({.name = mortar, .distance = distance, .shooter = mortar, .shots = 1, .deploy_first = false,
                .deploys = false, .holds_fire = true, .hull_tenths = distance < 0 ? 1800 : 0, .immobile = true, .target_z = target_z}).empty();
            expect(fired == fires, (std::string("LC-29: ") + mortar + " at " + std::to_string(distance)
                + (fires ? " fires" : " stays silent") + ", as in the original").c_str());
        }
        // WPJ-43, LC-32: a recording of the original (test laptop, 2026-12-23) traced six shells of a stock SPMA-T. Each lies on one
        // parabola per placement: thrown at 60.7 degrees, at 24 or 19.2 per frame, which half a frame of gravity makes 59.7
        // and 59.4 over the first step. The near walker had turned round and stepped back 14 units before it fired.
        struct Recorded { TorpedoScene staged; std::array<double, 3> muzzle{}; double pitch{}, top{}; };
        for (const auto& [staged, muzzle, pitch, top] : {
                 Recorded{{.name = "SPMA-T recorded", .shooter = "SPMAT_Walker", .shots = 2, .hull_tenths = 0}, {3417, 2901, 128}, 59.7, 262},
                 Recorded{{.name = "SPMA-T recorded near", .distance = 240, .shooter = "SPMAT_Walker", .shots = 2, .hull_tenths = 1800,
                     .stands_at = 3386}, {3435, 2900, 128}, 59.4, 213}}) {
            for (const auto& [id, row] : fire(staged)) {
                expect(std::hypot(row.origin[0] - muzzle[0], row.origin[1] - muzzle[1], row.origin[2] - muzzle[2]) < 2.5,
                    "LC-32: the SPMA-T's raised barrel puts its shell at the original's muzzle point");
                expect(std::abs(row.pitch - pitch) < 1, "WPJ-43: the shell leaves at the original's angle");
                expect(std::abs(row.top - top) < 3, "WPJ-43: the shell climbs to the original's height");
            }
        }
        // A capture of the original (GTX rig, 2026-12-24): ordered to attack at this distance and nothing else, the walker deploys
        // at once and fires about three seconds later, small guns or not.
        for (const auto& [id, row] : fire({.name = "SPMA-T with an attack order alone", .shooter = "SPMAT_Walker", .shots = 2,
                 .deploy_first = false, .hull_tenths = 0}))
            expect(std::abs(row.pitch - 59.7) < 1, "WLAB-17: an attack order in range deploys the SPMA-T, and it fires its shells");
        // Its two shells rise steeply and fall on the target, at every distance it may fire from.
        for (const TorpedoScene& staged : {
                 TorpedoScene{.name = "SPMA-T far", .distance = 450, .shooter = "SPMAT_Walker", .shots = 2, .hull_tenths = 0},
                 TorpedoScene{.name = "SPMA-T facing away", .shooter = "SPMAT_Walker", .shots = 2},
                 TorpedoScene{.name = "SPMA-T at a building", .shooter = "SPMAT_Walker", .shots = 2, .target = "E_Ground_Barracks",
                     .hull_tenths = 0},
                 TorpedoScene{.name = "SPMA-T behind a bank", .shooter = "SPMAT_Walker", .shots = 2, .ridge = true, .hull_tenths = 0}}) {
            const auto check = [&](const bool ok, const std::string_view rule) {
                expect(ok, (std::string(staged.name) + ": " + std::string(rule)).c_str());
            };
            for (const auto& [id, row] : fire(staged)) {
                const auto distance = static_cast<double>(staged.distance);
                check(row.pitch > 40, "the shell leaves on the steep arc");
                check(row.top - row.origin[2] > 0.25 * distance, "the shell climbs an arc that fits the distance");
                check(row.last[2] < row.top - 0.15 * distance, "the shell comes down again");
                check(std::abs(row.last[0] - 3400 - distance) < 110 && row.last[0] > 3400 + 0.5 * distance,
                    "the shell ends at its target, not beside the walker");
            }
        }
        // LC-29: two captures of the original (test laptop, 2026-12-24) ordered units onto a Juggernaut out of their arc's reach. Each
        // walked until the first frame in which its arc reached. An SPMA-T stood at once: it walked from 505.9 to 478.5, its
        // reach there is 479.5, and its authored one is 500.
        for (const auto& [id, row] : fire({.name = "SPMA-T beyond its arc", .distance = 480, .shooter = "SPMAT_Walker", .shots = 2,
                 .deploy_first = false, .hull_tenths = 0, .stands_at = 3374, .target_z = 70.9, .speed = 27.9, .deceleration = 837})) {
            std::cout << "walked to " << row.stands_from_target << '\n';
            expect(std::abs(row.stands_from_target - 478.5) < 1.5, "LC-29: a walker stops where its arc first reaches, as in the original");
        }
        // A mercenary squad brakes from there, over 11 at its 1.55 per frame. Its authored 240 plays no part. Recorded on level
        // ground (ten walks, 133.8 to 135.9) and at four places on the slope. A sixth walk, from 600 along y 2900, ended at 81
        // because an enemy base shield stood between. Land battles here have none yet; that case belongs to #11892.
        struct Walk { std::array<double, 2> from, to; double target_z, stands; };
        for (const auto& [from, to, target_z, stands] : {Walk{{3400, 2900}, {3100, 2900}, 35.0, 135.0},
                 Walk{{3400, 2900}, {3700, 2900}, 75.95, 104.9}, Walk{{3437.52, 2760}, {3700, 2760}, 77.13, 86.3},
                 Walk{{3400, 3040}, {3700, 3040}, 75.38, 115.9}, Walk{{3475.04, 2760}, {3818.16, 2793.35}, 75.15, 127.8}})
            for (const auto& [id, row] : fire({.name = "mercenary ordered from afar", .shooter = "Underworld_Merc", .shots = 1,
                     .deploy_first = false, .deploys = false, .hull_tenths = to[0] < from[0] ? 1800 : 0, .target_z = target_z,
                     .speed = 46.5, .deceleration = 97.65, .squad = true, .from = from, .to = to})) {
                std::cout << "walked to " << row.stands_from_target << ", recorded " << stands << '\n';
                expect(std::abs(row.stands_from_target - stands) < 2,
                    ("LC-29: a mercenary squad brakes once its arc reaches and stands at the recorded " + std::to_string(stands)).c_str());
            }
        return checks.finish();
    }
    const auto recorded_shots = fire({.name = "recorded"});
    // Muzzle points the recording caught on the frame of the shot, to a tenth of a unit.
    constexpr std::array<std::array<double, 3>, 7> recorded{{{3428.6, 2918.2, 69.6}, {3428.8, 2912.7, 69.9}, {3428.8, 2907.4, 69.9},
        {3428.0, 2896.4, 69.6}, {3427.8, 2910.6, 71.5}, {3427.6, 2904.0, 71.4}, {3427.2, 2899.0, 71.3}}};
    for (const auto& point : recorded)
        expect(std::any_of(recorded_shots.begin(), recorded_shots.end(), [&](const auto& entry) {
            const auto& at = entry.second.origin;
            return std::hypot(at[0] - point[0], at[1] - point[1], at[2] - point[2]) < 1.0;
        }), "WDP-07: a deployed launcher's torpedoes leave the original's muzzle points");
    for (const auto& [id, row] : recorded_shots) {
        // Recorded: 27.9 to 30.2 degrees over a tenth of a second, tops 134 to 155.
        expect(row.pitch > 27.5 && row.pitch < 30.5, "RFL-15: the torpedo leaves along its deployed tube");
        expect(row.top > 130 && row.top < 162, "RFL-17: the torpedo climbs to the original's height before it falls");
        expect(row.last[0] > 3640 && row.last[2] < row.top - 10, "RFL-17: the torpedo falls onto its target");
    }
    // The arc holds for every placement a player meets: it climbs first, passes what stands before the launcher and comes
    // down at the target, never beside the launcher.
    for (const TorpedoScene& staged : {TorpedoScene{.name = "near", .distance = 215}, TorpedoScene{.name = "far", .distance = 480},
             TorpedoScene{.name = "attack order without a deploy order", .deploy_first = false},
             TorpedoScene{.name = "building", .target = "E_Ground_Barracks"}, TorpedoScene{.name = "bank before the launcher", .ridge = true}}) {
        const auto check = [&](const bool ok, const std::string_view rule) {
            expect(ok, (std::string(staged.name) + ": " + std::string(rule)).c_str());
        };
        for (const auto& [id, row] : fire(staged)) {
            const auto distance = static_cast<double>(staged.distance);
            check(row.pitch > 15, "the torpedo leaves steeply along its deployed tube");
            check(row.top - row.origin[2] > 0.15 * distance, "the torpedo climbs an arc that fits the distance");
            // Its last frame before the hit. A near torpedo meets the tall Juggernaut early in its fall.
            check(row.last[2] < row.top - 0.03 * distance, "the torpedo comes down again");
            check(std::abs(row.last[0] - 3400 - distance) < 110 && row.last[0] > 3400 + 0.5 * distance,
                "the torpedo ends at its target, not beside the launcher");
        }
    }
    return checks.finish();
}

// WLAB-39 to WLAB-41, WPJ-44: stock sticky and remote bombs are thrown, stick where they land and go off on time.
int installed_thrown_bombs() {
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) { std::cout << "SKIPPED: no game data\n"; return 77; }
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));
    scene::VfsAssetCache cache(filesystem);
    units::LoadInput load;
    load.domain = BattleDomain::land; load.catalog = &loaded.catalog; load.filesystem = &filesystem; load.model = cache.access().model;
    load.types = {"Rebel_Infiltrator", "Underworld_Saboteur", "HAV_Juggernaut", "Scout_Trooper", "Scout_Trooper_No_Bike"};
    const auto tables = take(units::load_unit_tables(load));
    const auto bindings = take(skirmish::build_land_bindings(tables, {}, take(skirmish::authored_land_content_inputs(tables))));
    const auto abilities = take(units::land_ability_table(tables));
    const auto number = [](const Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); };

    // WLAB-25/26: the speeder bike drops its bomb. The trooper on foot has none.
    const auto* bike = abilities.find(skirmish::type_id("Scout_Trooper"));
    const auto drop = bike ? ability_slot(*bike, AbilityKind::untargeted_sticky_bomb) : std::nullopt;
    const auto* dropped = drop && bike->abilities[*drop].spawned ? &*bike->abilities[*drop].spawned : nullptr;
    expect(dropped && dropped->type == skirmish::type_id("Proj_Speeder_Bomb") && dropped->countdown_frames == 4 * 30
        && dropped->blast.damage == whole(75) && dropped->blast.radius == whole(80) && dropped->blast.max_delay == Fixed{}
        && bike->abilities[*drop].recharge_frames == 64 * 30, "the stock bike binds its bomb");
    const auto* walker = abilities.find(skirmish::type_id("Scout_Trooper_No_Bike"));
    expect(walker && !ability_slot(*walker, AbilityKind::untargeted_sticky_bomb), "the stock trooper on foot has no bomb");

    struct Scene {
        std::string_view name, thrower;
        AbilityKind kind;
        std::int64_t distance;
        bool host_moves;
    };
    // The original threw at a Juggernaut 80 away, 5 past the Infiltrator's maximum range: the range reaches to the target's edge.
    for (const Scene& staged : {Scene{"sticky", "Rebel_Infiltrator", AbilityKind::sticky_bomb, 80, false},
             Scene{"sticky on a moving host", "Rebel_Infiltrator", AbilityKind::sticky_bomb, 80, true},
             Scene{"remote", "Underworld_Saboteur", AbilityKind::place_remote_bomb, 110, false}}) {
        const auto check = [&](const bool ok, const std::string_view rule) {
            expect(ok, (std::string(staged.name) + ": " + std::string(rule)).c_str());
        };
        const bool remote = staged.kind == AbilityKind::place_remote_bomb;
        const auto thrower = skirmish::type_id(staged.thrower);
        const auto host = skirmish::type_id("HAV_Juggernaut");
        auto input = scenario(true, 1);
        auto& content = input.content;
        content.combat = bindings.combat;
        content.durability = bindings.durability;
        for (auto& profile : content.combat.profiles) profile.weapons.clear(); // only the bombs fly
        for (auto& profile : content.durability.profiles) if (profile.type_id == host) profile.max_hull = whole(100000);
        content.land.companies.front().members.front().type = host;
        content.land.companies.back().members.front().type = thrower;
        content.land.companies.back().company.members.front().create_team = false;
        content.land.ability_effects = make_land_ability_effects();
        const auto* row = abilities.find(thrower);
        const auto slot = row ? ability_slot(*row, staged.kind) : std::nullopt;
        testing::require(slot && row->abilities[*slot].land_payload, "the stock thrower holds its bomb");
        content.abilities.profiles = {*row};
        const auto& payload = *row->abilities[*slot].land_payload;
        input.setup.units[0].position = {whole(100), whole(150), {}};
        input.setup.units[1].position = {whole(100 + staged.distance), whole(150), {}};

        auto session = take(TacticalSession::create(input.setup, content));
        EntityId target{};
        for (const auto& unit : session.snapshot()->instances()) if (unit.type_id == host) target = unit.entity_id;
        testing::require(target != invalid_entity_id, "the stock host stands");
        const sim::InlineExecutor serial;
        AbilityPayload order{staged.kind, AbilityAction::activate};
        order.target = target;
        must(session.submit({{0, 1, 1}, {1}, order}));
        std::optional<std::uint64_t> thrown, still, gone, detonated;
        sim::math::Vec3 hand{}, last{}, held{}, carried{};
        double top{};
        bool stays = true, untouched = true;
        const auto hull = session.durability_state(target)->hull;
        for (int step = 0; step < 700 && !gone; ++step) {
            take(session.step(serial));
            const auto tick = session.completed_tick();
            const auto shots = session.projectiles();
            const auto at = session.unit_state(target)->position;
            if (shots.empty()) {
                if (thrown) gone = tick;
                continue;
            }
            const auto& bomb = shots.front();
            if (!thrown) { thrown = tick; hand = bomb.position; }
            else if (!still && bomb.step == sim::math::Vec3{}) {
                still = tick; held = bomb.position; carried = at;
                if (staged.host_moves) must(session.submit({{tick, 2, 1}, {2}, MovePayload{{whole(400), whole(300), {}}}}));
            } else if (still && !staged.host_moves) stays = stays && bomb.position == held;
            top = std::max(top, number(bomb.position.z));
            last = bomb.position;
            untouched = untouched && session.durability_state(target)->hull == hull;
            if (remote && still && !detonated && tick >= *still + 300) {
                must(session.submit({{tick, 1, 2}, {1}, AbilityPayload{AbilityKind::detonate_remote_bomb, AbilityAction::activate}}));
                detonated = tick;
            }
        }
        check(thrown.has_value(), "the bomb is thrown");
        if (!thrown) continue;
        std::cout << staged.name << ": thrown at " << *thrown << " from (" << number(hand.x) << ' ' << number(hand.y) << ' '
                  << number(hand.z) << ") top " << top << " still at " << still.value_or(0) << " (" << number(held.x) << ' '
                  << number(held.y) << ' ' << number(held.z) << ") gone at " << gone.value_or(0) << '\n';
        check(*thrown >= payload.delay && *thrown <= payload.delay + 3U, "the bomb leaves the hand at the toss clip's spawn frame");
        check(std::hypot(number(hand.x) - 100, number(hand.y) - 150) < 15 && number(hand.z) > 2, "the bomb leaves the thrower's hand");
        check(top > number(hand.z) + 5, "the bomb climbs an arc");
        if (remote) {
            // Recorded in the original (GTX rig, 2026-12-23), placed the same way: two bombs leave a point 8 to 10 ahead, 2 to the
            // side and 10 to 12 up, and climb to 81 and 83 above the thrower's ground.
            check(std::abs(number(hand.x) - 109) < 2 && std::abs(number(hand.y) - 148) < 2 && std::abs(number(hand.z) - 11) < 2,
                "the bomb leaves the original's point");
            check(top > 77 && top < 87, "the bomb climbs to the original's height");
        }
        check(still.has_value() && gone.has_value(), "the bomb sticks where it lands and then goes off");
        if (!still || !gone) continue;
        check(stays && untouched, "a stuck bomb stays put and harmless until it goes off");
        if (staged.host_moves) {
            const auto end = session.unit_state(target)->position;
            check(std::hypot(number(end.x) - number(carried.x), number(end.y) - number(carried.y)) > 20, "the host drives off");
            check(std::hypot(number(last.x) - number(end.x), number(last.y) - number(end.y))
                < std::hypot(number(held.x) - number(carried.x), number(held.y) - number(carried.y)) + 5, "the bomb rides on its host");
        }
        if (remote) check(detonated && *gone <= *detonated + 2, "a remote bomb waits for its order");
        else check(payload.fuse > 0 && *gone >= *thrown + payload.fuse && *gone <= *thrown + payload.fuse + 2,
            "the fuse runs from the throw");
        take(session.step(serial));
        check(session.durability_state(target)->hull < hull, "the bomb harms its host");
    }
    return checks.finish();
}

// WLAB-70, WHZ-61: the stock mercenaries' mines, laid by the squad's container beside a stock tank.
int installed_mines() {
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) { std::cout << "SKIPPED: no game data\n"; return 77; }
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));
    scene::VfsAssetCache cache(filesystem);
    units::LoadInput load;
    load.domain = BattleDomain::land; load.catalog = &loaded.catalog; load.filesystem = &filesystem; load.model = cache.access().model;
    load.types = {"Underworld_Merc_Squad", "Underworld_Merc_Skiff_Pilot", "HAV_Juggernaut"};
    const auto tables = take(units::load_unit_tables(load));
    const auto bindings = take(skirmish::build_land_bindings(tables, {}, take(skirmish::authored_land_content_inputs(tables))));
    const auto abilities = take(units::land_ability_table(tables));
    const auto mine = skirmish::type_id("Proximity_Mine");
    const auto mines_of = [&](const std::string_view type) -> const LandPayloadProfile* {
        const auto* row = abilities.find(skirmish::type_id(type));
        const auto slot = row ? ability_slot(*row, AbilityKind::proximity_mines) : std::nullopt;
        return slot && row->abilities[*slot].land_payload ? &*row->abilities[*slot].land_payload : nullptr;
    };
    const auto* team = mines_of("Underworld_Merc_Squad");
    const auto* pilot = mines_of("Underworld_Merc_Skiff_Pilot");
    expect(team && team->object == mine && team->count == 6 && team->scatter == whole(60) && team->trigger_radius == whole(30)
        && team->max_range == whole(70) && team->delay == 90, "a stock mercenary squad lays six mines within 60, armed after 3 seconds");
    expect(team && team->mark_front == whole(100) && team->mark_side == whole(100),
        "WLAB-70: the stock marker of a mine order adds 100 to the range of 70");
    expect(pilot && pilot->object == mine && pilot->count == 3 && pilot->scatter == whole(50), "a stock skiff pilot lays three mines within 50");
    const auto* health = bindings.durability.find(mine);
    const auto* body = bindings.combat.find(mine);
    expect(health && health->max_hull == whole(1), "a stock mine has 1 health");
    expect(body && body->living_projectile_collision && body->valid_target && body->collision && body->category_bits,
        "a stock mine can be aimed at and hit");
    expect(body && body->death_projectiles.size() == 1 && body->death_projectiles.front().blast.damage == whole(20)
        && body->death_projectiles.front().blast.radius == whole(30), "a stock mine deals 20 within 30 when it dies");
    if (!team || !health || !body || body->death_projectiles.empty()) return checks.finish();

    auto input = scenario(true, 1);
    auto& content = input.content;
    content.combat = bindings.combat;
    content.durability = bindings.durability;
    for (auto& profile : content.combat.profiles) profile.weapons.clear(); // only the mines do harm
    const auto host = skirmish::type_id("HAV_Juggernaut");
    const auto merc = skirmish::type_id("Underworld_Merc");
    content.land.companies.front().members.front().type = host;
    content.land.companies.back().members.front().type = merc;
    content.land.companies.back().company.members.front().create_team = false;
    content.land.ability_effects = make_land_ability_effects();
    content.abilities.profiles = {*abilities.find(merc)};
    input.setup.units[0].position = {whole(100), whole(150), {}};
    input.setup.units[1].position = {whole(150), whole(150), {}};
    auto session = take(TacticalSession::create(input.setup, content));
    EntityId tank{};
    for (const auto& unit : session.snapshot()->instances()) if (unit.type_id == host) tank = unit.entity_id;
    testing::require(tank != invalid_entity_id, "the stock tank stands");
    const auto standing = [&] {
        const auto rows = session.snapshot()->instances();
        return std::count_if(rows.begin(), rows.end(), [&](const auto& unit) { return unit.type_id == mine; });
    };
    AbilityPayload order{AbilityKind::proximity_mines, AbilityAction::activate};
    order.position = session.unit_state(tank)->position;
    must(session.submit({{0, 1, 1}, {1}, order}));
    const sim::InlineExecutor serial;
    take(session.step(serial));
    expect(standing() == 6, "one stock mercenary lays six mines");
    const auto hull = session.durability_state(tank)->hull;
    while (session.completed_tick() < 91) take(session.step(serial));
    expect(standing() == 6 && session.durability_state(tank)->hull == hull, "the stock mines wait until they are armed");
    while (session.completed_tick() < 105) take(session.step(serial));
    expect(standing() < 6 && session.durability_state(tank)->hull < hull, "the armed mines go off under the tank and harm it");
    return checks.finish();
}

// WLAB-23, WSD-11: a stock vehicle that blows itself up names its blast object's detonation sound in that one tick, also when
// a shot takes it there; one that is shot down before, or that switched the countdown off, names none.
void installed_self_destruct() {
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) return; // installed_thrown_bombs reports the skip
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));
    scene::VfsAssetCache cache(filesystem);
    units::LoadInput load;
    load.domain = BattleDomain::land; load.catalog = &loaded.catalog; load.filesystem = &filesystem; load.model = cache.access().model;
    load.types = {"TIE_Crawler", "MZ8_Pulse_Cannon_Tank"};
    const auto tables = take(units::load_unit_tables(load));
    const auto bindings = take(skirmish::build_land_bindings(tables, {}, take(skirmish::authored_land_content_inputs(tables))));
    const auto abilities = take(units::land_ability_table(tables));

    enum class Ending { blast, shot_early, shot_in_the_last_tick, cancelled };
    struct Sounds { const presentation::audio::SfxEvent* self_destruct_blast{}; };
    for (const std::string name : {"TIE_Crawler", "MZ8_Pulse_Cannon_Tank"}) {
        const auto type = std::ranges::find(tables.units, name, &units::UnitType::id);
        testing::require(type != tables.units.end(), "the stock vehicle loads");
        const std::string blast{presentation::audio::land_self_destruct_object(*type)};
        const auto object = loaded.catalog.resolve(blast, data::Category::game_object);
        expect(static_cast<bool>(object), (name + ": the self-destruct names a blast object").c_str());
        if (!object) continue;
        const auto authored = object.value().single("Projectile_SFXEvent_Detonate");
        presentation::audio::SfxEvent event;
        if (authored) event.name = core::trim(authored->value.raw_text);
        std::cout << name << ": " << blast << " sounds as " << event.name << '\n';
        expect(event.name == "SFX_Plex_Missile_Detonation", (name + ": the blast has its own detonation sound").c_str());
        expect(loaded.catalog.find(event.name, data::Category::sfx) != nullptr, (name + ": the detonation sound is a stock event").c_str());
        const Sounds sounds{&event};

        const auto id = skirmish::type_id(name);
        const auto* row = abilities.find(id);
        const auto slot = row ? ability_slot(*row, AbilityKind::self_destruct) : std::nullopt;
        testing::require(slot.has_value(), "the stock vehicle holds SELF_DESTRUCT");
        const auto countdown = row->abilities[*slot].expiration_frames;
        for (const auto ending : {Ending::blast, Ending::shot_early, Ending::shot_in_the_last_tick, Ending::cancelled}) {
            auto input = scenario(true, 1);
            auto& content = input.content;
            content.combat = bindings.combat;
            content.durability = bindings.durability;
            for (auto& profile : content.combat.profiles) profile.weapons.clear();
            for (auto& company : content.land.companies) {
                company.members.front().type = id;
                company.company.members.front().create_team = false;
            }
            content.land.ability_effects = make_land_ability_effects();
            content.abilities.profiles = {*row};
            auto session = take(TacticalSession::create(input.setup, content));
            const sim::InlineExecutor serial;
            must(session.submit({{0, 1, 1}, {1}, AbilityPayload{AbilityKind::self_destruct, AbilityAction::activate}}));
            std::vector<std::string> heard;
            std::optional<std::uint64_t> died;
            for (std::uint32_t step = 0; step < countdown + 60 && !died; ++step) {
                const auto before = session.snapshot();
                const auto tick = session.completed_tick();
                const auto body = std::ranges::find_if(before->instances(), [&](const auto& unit) {
                    return unit.owner == 1 && unit.type_id == id;
                });
                testing::require(body != before->instances().end(), "the vehicle stands until it dies");
                if ((ending == Ending::shot_early && tick == countdown / 2)
                    || (ending == Ending::shot_in_the_last_tick && std::ranges::any_of(body->abilities, [](const auto& status) {
                           return status.active && status.total_frames && !status.remaining_frames; }))
                    || (ending == Ending::cancelled && tick == countdown + 30))
                    must(session.submit({{tick, 1, 2}, {body->entity_id}, DamagePayload{whole(100000)}}));
                if (ending == Ending::cancelled && tick == countdown / 2)
                    must(session.submit({{tick, 1, 3}, {1}, AbilityPayload{AbilityKind::self_destruct, AbilityAction::deactivate}}));
                const auto stepped = take(session.step(serial));
                for (const auto& death : stepped.snapshot->events()) {
                    if (death.kind != EventKind::unit_destroyed || death.unit != body->entity_id) continue;
                    died = tick;
                    if (const auto* cue = presentation::audio::land_self_destruct_sound(sounds, *body)) heard.push_back(cue->name);
                }
            }
            const bool sounded = ending == Ending::blast || ending == Ending::shot_in_the_last_tick;
            const auto label = name + ", ending " + std::to_string(static_cast<int>(ending));
            expect(died.has_value(), (label + ": the vehicle dies").c_str());
            expect(heard == std::vector<std::string>(sounded ? 1U : 0U, event.name),
                (label + ": the blast sounds once, and only a blast does").c_str());
        }
    }
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--installed-mines") return installed_mines();
        if (argc == 2 && std::string_view(argv[1]) == "--installed-bombs") {
            installed_self_destruct();
            return installed_thrown_bombs();
        }
        if (argc == 2 && std::string_view(argv[1]) == "--installed-contact-reorder") return installed_contact_reorder();
        if (argc == 2 && std::string_view(argv[1]) == "--installed-torpedo") return installed_artillery(false);
        if (argc == 2 && std::string_view(argv[1]) == "--installed-grenade") return installed_artillery(true);
        if (argc == 2 && std::string_view(argv[1]) == "--installed") return installed();
        if (argc == 2 && std::string_view(argv[1]) == "--installed-walker") return installed_walker();
        if (argc == 2 && std::string_view(argv[1]) == "--installed-reorder") return installed_reorder();
        if (argc == 2 && std::string_view(argv[1]) == "--stress") return stress();
        captured_duel();
        melee_clash();
        material_cover();
        research_impacts();
        weather_effects();
        surface_turns();
        battle_switches();
        land_reflect_impacts();
        reflect_building();
        land_projectile_defences();
        land_permanent_swap_fire();
        swapped_squad_muzzles();
        swapped_squad_lobs();
        land_targeted_fire(false);
        land_targeted_fire(false, true);
        land_targeted_fire(true);
        maximum_firepower_follows_squad();
        land_barrage_turret_crossing();
        land_barrage_redirect(BarrageStart::first_step);
        land_barrage_redirect(BarrageStart::full_speed);
        land_barrage_redirect(BarrageStart::engaged);
        land_barrage_redirect(BarrageStart::out_of_range);
        land_scatter_uses_authored_inaccuracy();
        land_barrage_pivot();
        land_barrage_pivot(true);
        land_barrage_pivot(true, true);
        land_barrage_pulses(BarrageSpread::ability, false);
        land_barrage_pulses(BarrageSpread::unit, false);
        land_barrage_pulses(BarrageSpread::projectile, false);
        land_barrage_pulses(BarrageSpread::absent, true);
        land_flare_discharge();
        land_flare_depletion();
        land_flare_empty_shield();
        grenade_squad_walks_into_its_arc();
        posed_land_admission();
        negative_weapon_blends();
        standing_weapon_stance();
        land_attached_turret_frame();
        terrain_contacts(); range_policy(); ground_blast_once(); default_shots_pass_ground(); retained_contact_death(); direct_body_wrapper(); land_muzzle_origins(); land_marker_frames(); animated_land_muzzles(); commands_and_armor(); heal_restores_hardpoints(); target_priorities_and_replacement(); replacement_deterministic(); fog_targeting(); fog_two_enemies(); deterministic(); return checks.finish();
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
