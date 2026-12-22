#include "land_test_support.hpp"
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
#include "eawr/skirmish/land_surface_binding.hpp"
#include "eawr/sim/tactical/damage.hpp"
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
    return std::move(loaded.session);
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
        if (resumes && tick == 120) session = restore(session, input.content, executor);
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
        const auto input = scenario(tank);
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

void land_targeted_fire(bool area) {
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
    else must(duel.submit({{0, 2, 1}, {2}, AbilityPayload{row.kind, AbilityAction::activate, victim}}));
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
            expect(held.active && (area ? held.position == point : held.target == victim), "active aim survives a checkpoint");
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
                expect((event.target == close && event.weapon == 1) || (event.target == distant && event.weapon == object_weapon),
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
    input.setup.units[1].position.x = whole(600);
    auto distant = take(TacticalSession::create(input.setup, input.content));
    const auto position = distant.land_movement()->squads()[0].position;
    must(distant.submit({{0, 1, 1}, {1}, AttackPayload{2}}));
    const auto output = take(distant.step(executor));
    expect(output.diagnostics.size() == 1 && distant.unit_state(1)->order.kind == OrderKind::attack
        && distant.land_movement()->squads()[0].position == position,
        "out-of-range attack retains its target and visibly diagnoses the unqualified no-chase fallback");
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

// LC-28/LC-29 (#5895): which squad member an idle attacker holds, for priority sets and each Is_Better_Target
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
            const bool clear = fog_point_revealed(fog->rules, fog->values, at);
            const bool seen = std::binary_search(observer.visible().begin(), observer.visible().end(), member);
            if (unit->owner == player && clear && seen) own = true;
            if (unit->owner == other && !clear && !seen && !observer.point_visible(other, at, fog.get())) hidden = true;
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

enum class StockStart { ordinary, contact, vehicles };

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
        expect(menu && menu->station_producer && menu->options.size() == 1 && offer && offer->available == seated
            && offer->disabled_reason.empty() == seated && offer->kind == BuildKind::upgrade && offer->queue == BuildQueue::upgrades
            && offer->price == whole(1000) && offer->build_frames == 25U * logical_frames_per_second
            && offer->requirements.current_allies == 1U && effect && effect->all_allies && effect->bonus.stacking_category == 3
            && effect->capture_delta == Fixed::from_decimal("-0.15").value(),
            "only the faction's Secure Area card binds and only seated factions have a matching target");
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
    const auto unsupported = skirmish::type_id("R_Magnetically_Sealed_Structure_Upgrade");
    const auto* offer = owned.build_option(rebel, id, secure);
    expect(offer && offer->price == whole(1000) && owned.build_allowed(rebel, id, secure)
        && !owned.build_option(rebel, id, unsupported) && !owned.build_allowed(rebel, id, unsupported)
        && !owned.build_allowed(rebel, id, skirmish::type_id("E_Secure_Area_Upgrade")),
        "the owned Outfitter sells only the supported Rebel upgrade");
    must(owned.submit({{0, rebel, 1}, {id}, BuyPayload{unsupported}}));
    must(owned.submit({{0, rebel, 2}, {id}, BuyPayload{secure}}));
    const auto purchase = take(owned.step(sim::InlineExecutor{}));
    const auto events = purchase.snapshot->events();
    expect(std::any_of(events.begin(), events.end(), [](const Event& event) {
        return event.kind == EventKind::order_rejected && event.sequence == 1 && event.reason == RejectReason::cannot_produce;
    }) && !owned.build_allowed(rebel, id, secure), "the unsupported order rejects and the paid card cannot be bought twice");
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
    else fixture.slots = {{1, "Rebel", 0, true, {}}, {2, "Empire", 1, true, {}}};
    // Same stock deployment as installed_walker, including the member model/clip reads.
    const auto select_forces = [mode](skirmish::LandStartInputs& inputs) {
        if (mode == StockStart::vehicles) skirmish::set_land_vehicles_only(inputs, true);
        if (mode != StockStart::contact) return;
        for (auto& faction : inputs.factions) if (faction.faction == "Empire") {
            faction.forces = {"Imperial_Heavy_Scout_Squad"};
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
        if (mode == StockStart::vehicles && faction.faction != "Empire" && faction.faction != "Rebel") continue;
        requested.insert(faction.forces.begin(), faction.forces.end());
        if (mode == StockStart::vehicles)
            requested.insert(faction.vehicle_forces.begin(), faction.vehicle_forces.end());
    }
    load.types.assign(requested.begin(), requested.end());
    auto tables = take(units::load_unit_tables(load));
    for (const auto& company : tables.land_companies) for (const auto& member : company.members) requested.insert(member.type);
    load.types.assign(requested.begin(), requested.end()); tables = take(units::load_unit_tables(load));
    auto inputs = take(skirmish::read_land_start_inputs(fixture, filesystem, catalog, tables));
    select_forces(inputs);
    auto built = take(skirmish::build_land_start(fixture, inputs, take(skirmish::authored_land_content_inputs(tables))));
    if (check_outfitter) stock_outfitter(inputs, built);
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

void installed_combat(const std::filesystem::path& root) {
    const auto built = stock_start(root, StockStart::ordinary, true);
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

void installed_turret_contact(units::LoadInput load) {
    load.types = {"T2B_Tank", "T4B_Tank", "AT_ST_Walker", "Empire_Anti_Vehicle_Turret", "M1_Repulsor_Tank",
        "AT_AA_Walker", "Empire_Grenade_Mortar"};
    const auto tables = take(units::load_unit_tables(load));
    const auto bindings = take(skirmish::build_land_bindings(tables, {}, take(skirmish::authored_land_content_inputs(tables))));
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
    check("T2B_Tank", 4, true, false);
    check("T4B_Tank", 2, true, false);
    check("AT_ST_Walker", 2, false, false);
    check("Empire_Anti_Vehicle_Turret", 1, false, true);
}

// #6145 (LR13-17): a stock walker (AT-ST, Walk_Transition) ordered from a standstill must leave its place. Nothing published
// the start-clip gate in a live session, so such a unit stood for ever after its first order. The Empire side is given the
// stock "Imperial_Heavy_Scout_Squad" (four AT-ST walkers, one object per squad); the Rebel side only supplies the witness
// the walker is sent towards.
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
                "the stock walker retains its active stride through a section 28 save");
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

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--installed") return installed();
        if (argc == 2 && std::string_view(argv[1]) == "--installed-walker") return installed_walker();
        if (argc == 2 && std::string_view(argv[1]) == "--stress") return stress();
        material_cover();
        research_impacts();
        surface_turns();
        battle_switches();
        land_reflect_impacts();
        land_projectile_defences();
        land_permanent_swap_fire();
        land_targeted_fire(false);
        land_targeted_fire(true);
        land_flare_discharge();
        terrain_contacts(); range_policy(); ground_blast_once(); retained_contact_death(); direct_body_wrapper(); land_muzzle_origins(); commands_and_armor(); target_priorities_and_replacement(); replacement_deterministic(); fog_targeting(); fog_two_enemies(); deterministic(); return checks.finish();
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
