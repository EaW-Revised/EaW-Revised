#include "../support/check.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "../../src/sim/tactical/session_types.hpp"

#include <algorithm>
#include <cmath>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <limits>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace { std::atomic<std::size_t> allocations{}; }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
void* operator new(const std::size_t size) {
    allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* const memory = std::malloc(size == 0 ? 1 : size)) return memory;
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace {
namespace t = eawr::sim::tactical;
namespace m = eawr::sim::math;
using m::Fixed;
constexpr auto one = Fixed::scale;
eawr::testing::Checker local_checker;
int& failures = local_checker.failures;
Fixed q(const std::int64_t n) { return Fixed::from_raw(n * one); }
m::Vec3 at(const std::int64_t x, const std::int64_t y = 0, const std::int64_t z = 0) { return {q(x), q(y), q(z)}; }
void expect(const bool value, const std::string_view message) {
    if (!value) local_checker.check_before_print(value, message, std::cerr, "FAIL ");
}
t::TacticalSetup setup() {
    t::TacticalSetup value;
    value.seed = 995;
    value.players = {{1, 0, 100, 1}, {2, 1, 200, 1}, {3, 0, 300, 1}, {4, 2, 400, 0}};
    value.units = {{1, 10, 1, at(0), m::identity_quat(), {}},
        {2, 10, 2, at(500), m::identity_quat(), {}}, {3, 20, 4, at(10), m::identity_quat(), {}}};
    return value;
}
t::EconomyRules rules() {
    t::EconomyRules value;
    value.players = {{1, q(1000), 0}, {2, q(1000), 0}, {3, q(1000), 0}};
    for (const auto faction : {100ULL, 300ULL}) {
        t::StationMenu menu;
        menu.station = 20;
        menu.faction = faction;
        menu.options = {{30, t::BuildKind::structure, t::BuildQueue::units, q(100), 30, 30, 0, true}};
        menu.station_producer = false;
        value.menus.push_back(std::move(menu));
    }
    value.pads.neutral = 4;
    value.pads.capture = {{20, q(100), q(1), {100, 200, 300, 400}, false, true, true}};
    value.pads.construction = {{30, 40, q(100), 1, 1}};
    value.pads.influence = {{20, false}, {30, false}, {40, false}};
    return value;
}
t::DurabilityTable durability() {
    t::DurabilityTable value;
    for (const t::TypeId type : {10U, 20U, 30U, 40U}) {
        t::DurabilityProfile profile;
        profile.type_id = type;
        profile.max_hull = q(type == 40 ? 600 : 300);
        value.profiles.push_back(profile);
    }
    return value;
}
t::TacticalSession session(t::TacticalSetup start = setup(), t::EconomyRules economy = rules(),
    const t::VictoryRules& victory = {}) {
    auto made = t::TacticalSession::create(start, {}, durability(), {}, {}, {}, victory, {}, economy);
    expect(static_cast<bool>(made), "valid synthetic pad content");
    return std::move(made).value();
}
void steps(t::TacticalSession& value, const std::uint64_t until, const eawr::sim::PartitionExecutor& executor) {
    while (value.completed_tick() < until) {
        const auto result = value.step(executor);
        expect(static_cast<bool>(result), "partitioned step succeeds");
        if (!result) { std::cerr << result.error().message << '\n'; break; }
    }
}
class AllocationExecutor final : public eawr::sim::PartitionExecutor {
public:
    std::size_t worker_count() const noexcept override { return 1; }
    eawr::core::Result<void> execute(const std::size_t count,
        const std::function<void(std::size_t)>& run) const override {
        for (std::size_t slot = 0; slot < count; ++slot) run(slot);
        return eawr::core::Result<void>::success();
    }
    eawr::core::Result<void> execute_phase(const std::string_view name, const std::size_t count,
        const std::function<void(std::size_t)>& run) const override {
        const auto before = allocations.load();
        auto result = execute(count, run);
        if (name == "capture-prepare" || name == "capture-service" || name == "unit-systems" || name == "income-sources" || name == "income-modifiers") {
            expect(allocations.load() == before, "warmed capture preparation, queries and systems allocate nothing");
        }
        return result;
    }
};
class FailingSystemsExecutor final : public eawr::sim::PartitionExecutor {
public:
    std::size_t worker_count() const noexcept override { return 1; }
    eawr::core::Result<void> execute(const std::size_t count,
        const std::function<void(std::size_t)>& run) const override {
        for (std::size_t slot = 0; slot < count; ++slot) run(slot);
        return eawr::core::Result<void>::success();
    }
    eawr::core::Result<void> execute_phase(const std::string_view name, const std::size_t count,
        const std::function<void(std::size_t)>& run) const override {
        if (name == "unit-systems" || name == "income-sources") return eawr::core::Result<void>::failure(eawr::core::Diagnostic{});
        return execute(count, run);
    }
};
void test_transfer_boundary() {
    // WNO-23/42: exercise upgrade notifications and capture completion in a live session.
    for (const bool claim : {false, true}) {
        std::vector<std::vector<std::uint8_t>> states;
        std::vector<std::vector<std::uint8_t>> snapshots;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            auto start = setup();
            start.units.back().owner = claim ? 4 : 1;
            if (!claim) start.units.front().position = at(2000);
            start.units.push_back({4, 40, 3, at(5000), m::identity_quat(), {}});
            auto content = rules();
            content.pads.capture.front().build_pad = false;
            for (auto& menu : content.menus) {
                menu.station_producer = true;
                menu.options.front().kind = t::BuildKind::unit;
            }
            // The upgrade is held by an allied owner, not the capturing player.
            content.players.back().population_cap = 10;
            t::StationMenu station;
            station.station = 40; station.faction = 300;
            t::BuildOption upgrade;
            upgrade.type = 90; upgrade.kind = t::BuildKind::upgrade;
            upgrade.queue = t::BuildQueue::upgrades; upgrade.price = q(10);
            upgrade.build_frames = 1; upgrade.ai_build_frames = 1; upgrade.available = true;
            station.options.push_back(upgrade);
            content.menus.push_back(station);
            const auto half = Fixed::from_raw(one / 2);
            content.upgrades = {{90, false, false, 0, {{1, {20}, {half, {}, {}, half, {}, {}}}}}};
            auto health = durability();
            health.profiles[1].max_hull = q(100);
            health.profiles[1].hardpoints = {{t::HardpointRole::weapon, true, q(100)}};
            const std::vector<t::SensorProfile> sensors{{20, q(1000)}};
            auto made = t::TacticalSession::create(start, sensors, health, {}, {}, {}, {}, {}, content);
            expect(static_cast<bool>(made), "WNO-42 transfer fixture creates");
            if (!made) continue;
            auto value = std::move(made).value();
            expect(value.submit({{0, 3, 0}, {4}, t::BuyPayload{90}}).has_value(), "allied upgrade submits");
            eawr::platform::ThreadWorkerAdapter executor(workers);
            steps(value, 8, executor);
            expect(value.durability_state(3)->hull == q(claim ? 100 : 150),
                "ordinary bonus gain adds maximum delta before transfer");
            expect(value.submit({{8, 1, 1}, {3}, t::DamagePayload{q(claim ? 50 : 75)}}).has_value(),
                "wound transferred point to half health");
            expect(value.submit({{8, 1, 2}, {3}, t::DamagePayload{q(claim ? 50 : 75), 0}}).has_value(),
                "wound transferred hardpoint to half health");
            while (value.completed_tick() < 40) {
                const auto result = value.step(executor);
                expect(static_cast<bool>(result), "WNO-42 capture boundary step");
                if (!result) break;
                const auto tick = value.completed_tick();
                const auto frame_events = result.value().snapshot->events();
                if (workers == 1) {
                    states.push_back(value.canonical_state_bytes());
                    snapshots.push_back(result.value().snapshot->canonical_bytes());
                } else {
                    expect(value.canonical_state_bytes() == states[tick - 9], "WNO-42 1/2/4/8 state bytes");
                    expect(result.value().snapshot->canonical_bytes() == snapshots[tick - 9],
                        "WNO-42 1/2/4/8 snapshot and event bytes");
                }
                if (tick == 31) {
                    expect(value.units()[2].owner == (claim ? 4U : 1U)
                        && value.durability_state(3)->hull == q(claim ? 50 : 75),
                        "WNO-23 transfer waits for the eighth four-frame service");
                    expect(value.durability_state(3)->hardpoints[0] == q(claim ? 50 : 75),
                        "WNO-42 hardpoint retains its wound before transfer");
                    expect(value.build_allowed(1, 3, 30) == !claim && value.build_allowed(3, 3, 30) == !claim,
                        "WNO-23 producer permissions use pre-transfer owner before completion");
                }
                if (tick == 32) {
                    expect(value.units()[2].owner == (claim ? 1U : 4U)
                        && value.durability_state(3)->hull == q(claim ? 75 : 50),
                        "WNO-42 50/100 to 75/150 and reverse at capture completion");
                    // WHE-19 clamps immediately; WFO-23's next pre-fire service
                    // then applies HS-04 using the restored hull fraction.
                    expect(value.durability_state(3)->hardpoints[0] == q(75),
                        "WNO-42 transfer notifications precede the next pre-fire hull constraint");
                    expect(std::count_if(frame_events.begin(), frame_events.end(), [](const auto& event) {
                        return event.kind == t::EventKind::pad_captured;
                    }) == 1, "WNO-23 one transfer event on completion");
                    expect(value.production_counts(claim ? 1U : 4U, 20).owned_player == 1,
                        "WNO-23 current-owner ownership index follows transfer");
                    expect(value.build_allowed(1, 3, 30) == claim && value.build_allowed(3, 3, 30) == claim,
                        "WNO-23 owner and allied producer permissions change at completion");
                    const auto seen = std::find_if(result.value().snapshot->instances().begin(),
                        result.value().snapshot->instances().end(), [](const auto& instance) { return instance.entity_id == 2; });
                    expect(seen != result.value().snapshot->instances().end()
                        && ((seen->visible_to & 1U) != 0) == claim, "WNO-23 reveal uses the new owner on completion");
                }
                if (tick == 33) {
                    const auto hardpoint = claim ? q(75) : Fixed::from_raw(225 * one / 4);
                    expect(value.durability_state(3)->hardpoints[0] == hardpoint,
                        "WFO-23/WNO-42 next pre-fire hull service applies the restored-owner constraint");
                }
                if (tick >= 32) expect(value.durability_state(3)->hull == q(claim ? 75 : 50),
                    "WNO-42 later services do not restore or apply owner bonuses twice");
            }
        }
    }
}

void test_transfer_state() {
    t::session_detail::LiveUnit converted;
    converted.garrison_unit = true;
    converted.state = {3, 20, 1, at(0), m::identity_quat(), {t::OrderKind::attack, 0, {}, 2}};
    converted.combat.emplace();
    converted.combat->attack_target = 2; converted.combat->attack_hardpoint = 0; converted.combat->direct = true;
    t::WeaponState weapon;
    weapon.opportunity = {2, 17}; weapon.countdown = 19;
    weapon.manual.emplace(); weapon.manual->target = 2;
    weapon.manual->requesting_player = 1; weapon.manual->assigned_frame = 11;
    weapon.manual->yaw = q(30);
    converted.combat->weapons.push_back(weapon);
    unsigned notifications{};
    const auto notify = [&](const auto& unit) {
        ++notifications;
        expect(unit.state.owner == 3 && unit.state.order.kind == t::OrderKind::none
            && unit.combat->attack_target == 2, "WNO-23 new owner notifies before target cleanup");
        return eawr::core::Result<void>::success();
    };
    expect(t::session_detail::transfer_owner(converted, 1, notify).has_value() && notifications == 0
        && converted.combat->attack_target == 2 && converted.combat->weapons[0].manual->requesting_player == 1
        && converted.combat->weapons[0].manual->assigned_frame == 11, "WNO-23 same owner does not notify or clear");
    const std::vector<t::SnapshotPlayer> relationships{{1, 0, false}, {2, 1, false}, {3, 0, false}};
    expect(t::players_hostile(relationships, 3, 2), "WNO-42 old target stays hostile to converted owner");
    expect(t::session_detail::transfer_owner(converted, 3, notify).has_value() && notifications == 1
        && converted.combat->attack_target == 0 && !converted.combat->direct
        && converted.combat->attack_hardpoint == t::no_hardpoint
        && converted.combat->weapons[0].opportunity.target == 0 && converted.combat->weapons[0].manual->target == 0
        && converted.combat->weapons[0].manual->requesting_player == 0
        && converted.combat->weapons[0].manual->assigned_frame == 0,
        "WNO-42 transfer clears all targets even when still hostile");
    expect(converted.combat->weapons[0].countdown == 19
        && converted.combat->weapons[0].opportunity.last_scan_frame == 17
        && converted.combat->weapons[0].manual->yaw == q(30),
        "WNO-42 transfer retains weapon service clocks");
    expect(converted.garrison_unit,
        "WU-37: conversion retains a craft's birth mark independently of owner and target cleanup");
    auto start = setup();
    start.units.front().position = at(2000);
    start.units[1].type_id = 50; start.units[1].position = at(200);
    start.units[1].rotation = {Fixed{}, Fixed{}, q(1), Fixed{}};
    start.units.back().owner = 1;
    start.units.push_back({4, 40, 3, at(5000), m::identity_quat(), {}});
    auto content = rules();
    content.pads.influence.push_back({50, false});
    t::StationMenu station;
    station.station = 40; station.faction = 300;
    t::BuildOption upgrade;
    upgrade.type = 90; upgrade.kind = t::BuildKind::upgrade; upgrade.queue = t::BuildQueue::upgrades;
    upgrade.price = q(10); upgrade.build_frames = upgrade.ai_build_frames = 1; upgrade.available = true;
    station.options.push_back(upgrade); content.menus.push_back(station);
    const auto half = Fixed::from_raw(one / 2);
    content.upgrades = {{90, false, false, 0, {{1, {20}, {half, {}, {}, half, {}, {}}}}}};
    auto health = durability();
    health.profiles[1].max_hull = health.profiles[1].max_shields = q(100);
    t::DurabilityProfile shooter_health; shooter_health.type_id = 50; shooter_health.max_hull = q(100);
    health.profiles.push_back(shooter_health);
    t::DamageRules damage;
    damage.shield_recharge_frames = 10000;
    damage.diminishing = {{q(0), q(1)}, {q(1), q(1)}};
    health.damage = damage;
    t::WeaponProfile gun;
    gun.range = q(1000); gun.pulse_count = 1; gun.cone_width = gun.cone_height = q(180);
    t::CombatTable combat;
    t::CombatProfile point; point.type_id = 20; point.category_bits = 1;
    point.max_attack_distance = q(1000); point.weapons.push_back(gun);
    point.collision = t::CollisionBox{at(-5, -5, -5), at(5, 5, 5)};
    t::CombatProfile shooter = point; shooter.type_id = 50;
    shooter.priority_set = 0;
    shooter.weapons[0].shot = t::ShotProfile{q(75), t::no_type_index, q(100), q(1000), false, true, {}};
    combat.profiles = {point, shooter};
    // Manual attacks remain admitted while automatic scans exclude the wounded point.
    combat.priority_sets = {{{{20, std::nullopt}}, q(1)}};
    const std::vector<t::SensorProfile> sensors{{20, q(2000)}, {50, q(2000)}};
    auto made = t::TacticalSession::create(start, sensors, health, {}, {}, combat, {}, {}, content);
    expect(static_cast<bool>(made), "WNO-42 armed/shielded point fixture creates");
    if (!made) { std::cerr << made.error().message << '\n'; return; }
    auto value = std::move(made).value();
    eawr::sim::InlineExecutor executor;
    expect(value.submit({{0, 3, 0}, {4}, t::BuyPayload{90}}).has_value(), "shield owner bonus submits");
    expect(value.submit({{8, 1, 1}, {3}, t::DamagePayload{q(75)}}).has_value(), "half shield wound submits");
    expect(value.submit({{8, 1, 2}, {3}, t::AttackPayload{2}}).has_value(), "old point attack submits");
    expect(value.submit({{8, 2, 0}, {2}, t::AttackPayload{3}}).has_value(), "one shield-bypassing hull hit submits");
    expect(value.submit({{9, 2, 1}, {2}, t::StopPayload{}}).has_value(), "hull shooter stops after one shot");
    steps(value, 31, executor);
    expect(value.durability_state(3)->hull == q(75) && value.durability_state(3)->shields == q(75),
        "WNO-42 point has half hull and shields before neutralization");
    expect(value.combat_state(3)->attack_target == 2, "WNO-42 armed point retains old target before transfer");
    steps(value, 32, executor);
    expect(value.durability_state(3)->hull == q(50) && value.durability_state(3)->shields == q(50),
        "WNO-42 neutralization preserves both half fractions");
    expect(value.combat_state(3)->attack_target == 0 && !value.combat_state(3)->direct
        && value.units()[2].order.kind == t::OrderKind::none
        && value.combat_state(3)->weapons[0].opportunity.target == 0,
        "WNO-42 object order and weapon targets leave on transfer");
    expect(value.stage_spawn({0, 10, 1, at(0), m::identity_quat(), {}}).has_value(), "claim influence arrives");
    steps(value, 64, executor);
    expect(value.durability_state(3)->hull == q(75) && value.durability_state(3)->shields == q(75),
        "WNO-42 wounded armed point claim restores both half fractions");
    expect(value.submit({{64, 1, 3}, {3}, t::AttackPayload{2}}).has_value(), "new owner attack submits");
    steps(value, 72, executor);
    expect(value.combat_state(3)->attack_target == 2 && value.durability_state(3)->hull == q(75),
        "WNO-23 same-owner capture services retain target and fractions");
}

void test_capture() {
    auto content = rules();
    const auto& profile = content.pads.capture.front();
    auto start = setup();
    t::PadState state{4};
    std::vector<t::CaptureCandidate> candidates{{{1, 1, at(100)}, 10}, {{2, 2, at(101)}, 10}};
    auto owner = t::service_capture(profile, state, 4, 4, start.players, candidates, content.pads, 3, at(0));
    expect(owner == 4 && state.target == 1 && state.progress.raw() > 0, "WBP-04 inclusive raw radius, no scale");
    expect(t::pad_construction_allowed(profile, {}, 4, start.players, candidates, content.pads, 3, at(0)),
        "WBP-07 exact boundary does not block construction");
    candidates[0].body.position = at(99);
    expect(!t::pad_construction_allowed(profile, {}, 4, start.players, candidates, content.pads, 3, at(0)),
        "WBP-07 hostile strictly inside blocks");
    const auto progress = state.progress;
    candidates[0].body.owner = 2;
    owner = t::service_capture(profile, state, 4, 4, start.players, candidates, content.pads, 3, at(0));
    expect(owner == 4 && state.target == 2 && state.progress > progress, "WHZ-44 target change retains progress");
    candidates.push_back({{5, 1, at(0)}, 10});
    const auto contested = state.progress;
    owner = t::service_capture(profile, state, 4, 4, start.players, candidates, content.pads, 3, at(0));
    expect(owner == 4 && state.progress < contested, "WHZ-42 contested neutral point rolls progress back");
    auto domain = content.pads;
    domain.influence.push_back({50, true, true, false});
    candidates = {{{1, 1, at(50)}, 10}, {{5, 4, at(0)}, 50}};
    state = {4};
    owner = t::service_capture(profile, state, 4, 4, start.players, candidates, domain, 3, at(0));
    expect(owner == 4 && state.target == 1 && state.progress.raw() > 0,
        "WBP-50: a noncollidable neutral field does not contest capture despite default influence");
    expect(t::pad_construction_allowed(profile, {}, 1, start.players, candidates, domain, 3, at(0)),
        "WBP-50: a noncollidable neutral field does not block the build palette");
    domain.influence.back().collidable = true;
    state = {4};
    owner = t::service_capture(profile, state, 4, 4, start.players, candidates, domain, 3, at(0));
    expect(owner == 4 && state.progress.raw() == 0,
        "WBP-50: an admitted neutral contender still contests capture");
    expect(!t::pad_construction_allowed(profile, {}, 1, start.players, candidates, domain, 3, at(0)),
        "WBP-50: an admitted nonallied contender still blocks construction");
    candidates = {{{1, 1, at(100)}, 10}, {{2, 2, at(101)}, 10}, {{5, 1, at(0)}, 10}};
    state = {1, q(1)};
    owner = t::service_capture(profile, state, 1, 4, start.players, {}, content.pads, 3, at(0));
    expect(owner == 4 && state.progress.raw() == 0, "WHZ-43 empty nonsticky point neutralizes");
    auto sticky = profile;
    sticky.ownership_sticks = true;
    state = {1};
    expect(t::service_capture(sticky, state, 1, 4, start.players, {}, content.pads, 3, at(0)) == 1,
        "WHZ-43 sticky owner survives absence");
    state.under_construction = 9;
    expect(t::service_capture(profile, state, 1, 4, start.players, candidates, content.pads, 3, at(0)) == 1,
        "WBP-05 child locks pad ownership");
    auto value = session();
    eawr::sim::InlineExecutor executor;
    steps(value, 3, executor);
    expect(value.pads().at(3).progress.raw() == 0, "WHZ-40 no service before four logical frames");
    steps(value, 4, executor);
    expect(value.pads().at(3).progress.raw() > 0, "WHZ-40 first four-frame service");
    steps(value, 32, executor);
    expect(value.units().back().owner == 1, "WHZ-46 frame service captures a neutral pad");
    auto sparse = setup();
    for (eawr::sim::EntityId id = 4; id < 204; ++id) sparse.units.push_back({id, 10, 2,
        at(static_cast<std::int64_t>(id) * 1000), m::identity_quat(), {}});
    auto budget = session(sparse);
    steps(budget, 3, executor);
    const auto due = budget.step(executor);
    expect(due && due.value().capture_candidates <= 3 && due.value().capture_index_bodies == sparse.units.size()
        && due.value().capture_prepare_bodies == sparse.units.size() && due.value().capture_serial_bodies == 0,
        "WBP-04 count inspected broadphase bodies and partitioned fallback index preparation");
    t::CombatTable combat;
    t::CombatProfile passive;
    passive.type_id = 10;
    combat.profiles.push_back(passive);
    auto shared = t::TacticalSession::create(sparse, {}, durability(), {}, {}, combat, {}, {}, rules()).value();
    steps(shared, 3, executor);
    const auto reused = shared.step(executor);
    expect(reused && reused.value().capture_candidates <= 3 && reused.value().capture_index_bodies == 0
        && reused.value().capture_prepare_bodies == sparse.units.size() && reused.value().capture_serial_bodies == 0,
        "WBP-04 reuse the existing moved-world index without rebuilding any body");
    auto instant_rules = rules();
    instant_rules.pads.capture.front().transition_seconds = {};
    auto dying_pad = session(setup(), instant_rules);
    expect(dying_pad.submit({{3, 1, 0}, {3}, t::DamagePayload{q(300), t::attack_hull}}).has_value(),
        "dead-pad capture boundary damage delivers");
    steps(dying_pad, 3, executor);
    const auto killed = dying_pad.step(executor);
    expect(killed && !dying_pad.pads().contains(3)
        && std::none_of(killed.value().snapshot->events().begin(), killed.value().snapshot->events().end(),
            [](const auto& event) { return event.kind == t::EventKind::pad_captured; }),
        "U-BP-1 live-pad policy: lethal damage prevents same-frame capture");
}
// WHZ-40: a countdown holds back an owned point, not a neutral one, and does not stop the service afterwards.
void test_capture_countdown() {
    auto owned = setup();
    owned.units[2].owner = 2;
    auto neutral_rules = rules();
    neutral_rules.pads.capture_countdown_frames = 60;
    std::vector<std::string> reference;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto value = session(owned, neutral_rules);
        std::vector<std::string> hashes;
        while (value.completed_tick() < 72) {
            const auto result = value.step(executor);
            expect(static_cast<bool>(result), "WHZ-40 countdown step succeeds");
            if (!result) return;
            hashes.push_back(result.value().state_hash.get());
            if (value.completed_tick() == 60)
                expect(value.pads().at(3) == t::PadState{2}, "WHZ-40 an owned point runs no service before the countdown");
        }
        expect(value.pads().at(3).progress.raw() > 0 && value.pads().at(3).target == 4,
            "WHZ-40 the owned point is serviced once the countdown has passed");
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "WHZ-40 the countdown is the same for 1/2/4/8 workers");
    }
    eawr::sim::InlineExecutor executor;
    auto free = session(setup(), neutral_rules);
    steps(free, 4, executor);
    expect(free.pads().at(3).progress.raw() > 0, "WHZ-40 a neutral point bypasses the countdown");
    auto none = session(owned, rules());
    steps(none, 4, executor);
    expect(none.pads().at(3).progress.raw() > 0, "WHZ-40 without a countdown an owned point is serviced from the first frames");
}
// WBR-02: the capture-time player ledger scales the transition of the player the point moves toward.
// A bonus row on type 11 binds to a standing player-1 body far from the point (unit 5); `remove_at` retires it
// when that many frames have completed (0 keeps it), so the ledger loses its contribution mid-capture.
std::uint64_t capture_tick(const std::vector<t::CommandBonusProfile>& bonuses, const unsigned workers,
    const bool remote_source = false, const std::uint64_t remove_at = 0) {
    auto content = rules();
    content.command_bonuses = bonuses;
    auto start = setup();
    if (remote_source) start.units.push_back({5, 11, 1, at(5000), m::identity_quat(), {}});
    auto value = session(start, content);
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    while (value.completed_tick() < 400) {
        if (remote_source && remove_at != 0 && value.completed_tick() == remove_at)
            expect(static_cast<bool>(value.stage_remove(5)), "WBR-02 the capture-time source stages for removal");
        const auto result = value.step(executor);
        expect(static_cast<bool>(result), "WBR-02 capture-time step succeeds");
        if (!result) return 0;
        for (const auto& event : result.value().snapshot->events())
            if (event.kind == t::EventKind::pad_captured) return value.completed_tick();
    }
    return 0;
}
void test_capture_time_ledger() {
    auto content = rules();
    const auto& profile = content.pads.capture.front();
    const auto start = setup();
    const std::vector<t::CaptureCandidate> candidates{{{1, 1, at(100)}, 10}};
    const auto progress_after = [&](const std::vector<std::pair<t::PlayerId, Fixed>>& adjustments) {
        t::PadState state{4};
        const auto owner = t::service_capture(profile, state, 4, 4, start.players, candidates, content.pads, 3, at(0), adjustments);
        expect(owner == 4 && state.target == 1, "WBR-02 the point moves toward the claimant");
        return state.progress.raw();
    };
    const auto plain = progress_after({});
    const auto near = [](const std::int64_t a, const std::int64_t b) { return a - b <= 2 && b - a <= 2; }; // fixed-point step rounding
    expect(near(progress_after({{1, Fixed::from_raw(one)}}), plain / 2), "WBR-02 +1.0 doubles the duration of the claimant's capture");
    expect(near(progress_after({{1, Fixed::from_raw(-one / 2)}}), plain * 2), "WBR-02 a negative total shortens it");
    expect(progress_after({{2, Fixed::from_raw(one)}, {3, Fixed::from_raw(one)}}) == plain,
        "WBR-02 another player's ledger does not affect the claimant");
    expect(progress_after({{1, Fixed::from_raw(-one)}}) == plain, "WBR-02 a modifier that is not positive falls back to one");
    // A live source: type 10 doubles its owner's capture times; the same row locked to the enemy changes nothing here.
    const auto source = [&](const std::vector<t::PlayerId>& owners, const Fixed delta) {
        t::CommandBonusProfile row;
        row.type = 10; row.bonus.applicable = {10}; row.battlefield = true; row.apply_to_self = true;
        row.capture_delta = delta; row.enabled_players = owners;
        return row;
    };
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        expect(capture_tick({}, workers) == 32, "WBR-02 baseline capture completes at the eighth service");
        expect(capture_tick({source({1, 2}, Fixed::from_raw(one))}, workers) == 60,
            "WBR-02 an owner source doubles the transition: fifteen services");
        expect(capture_tick({source({2}, Fixed::from_raw(one))}, workers) == 32,
            "WBR-02 a source of the other player leaves the claimant's capture unchanged");
        expect(capture_tick({source({1}, Fixed::from_raw(-3 * one / 2))}, workers) <= 8,
            "WBR-02 the ledger floors a very negative total at -0.99");
        // Removal: the doubled duration holds while the source stands and ends with it.
        auto remote = source({1}, Fixed::from_raw(one));
        remote.type = 11; remote.bonus.applicable = {11};
        const auto standing = capture_tick({remote}, workers, true, 0);
        const auto removed_early = capture_tick({remote}, workers, true, 1);
        const auto removed_midway = capture_tick({remote}, workers, true, 12);
        expect(standing == 60, "WBR-02 a remote owner source doubles the transition while it stands");
        expect(removed_early == 32, "WBR-02 removing the source before the capture starts restores the plain duration");
        expect(removed_midway > 32 && removed_midway < 60,
            "WBR-02 removing the source mid-capture ends its effect from that frame on");
    }
}

void test_captured_pad_reveals_for_build() {
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto start = setup();
        start.units[0].position = at(310);
        start.units[1].position = at(1500);
        auto content = rules();
        content.pads.capture.front().radius = q(550);
        const std::vector<t::SensorProfile> sensors{{10, q(1000), Fixed::from_raw(one / 5)}, {20, q(275)}};
        t::FogRules fog{q(-2000), q(2000), q(100), 40, 40};
        fog.dense_circles = {{at(0), q(1000)}};
        auto value = t::TacticalSession::create(start, sensors, durability(), {}, fog, {}, {}, {}, content).value();
        expect(!value.fog_cells()->revealed(0, at(10)), "V-22: scout cannot reveal the dense pad cell before capture");
        steps(value, 32, executor);
        expect(value.units().back().owner == 1, "WNO-35: stationary pad captures beyond scout dense sight");
        expect(value.fog_cells()->revealed(0, at(10)) && value.fog_cells()->revealed(2, at(10)),
            "V-23: captured pad reveals its own cell to owner and ally");
        expect(value.submit({{610, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "WBP-09: captured-pad build submits");
        steps(value, 611, executor);
        expect(value.pads().at(3).under_construction != 0 && value.ledgers()[0].credits == q(900),
            "WBP-09/V-23: captured pad builds and debits once without scout proximity changes");
    }
}

void test_ship_class_capture() {
    // WBP-04/50/51: capture eligibility does not depend on the ship layer.
    for (const auto layer : {t::SpaceLayer::corvette, t::SpaceLayer::frigate, t::SpaceLayer::capital}) {
        auto start = setup();
        start.units.front().position = at(70, 0, 80); // Exactly 100 units from the pad in 3D.
        auto economy = rules();
        economy.pads.influence.insert(economy.pads.influence.begin(), {10, true, true, true});
        t::MotionTable motion;
        motion.footprints = {{10, layer, q(20), q(20), q(20), false}};
        std::vector<std::string> reference;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            auto made = t::TacticalSession::create(start, {}, durability(), motion, {}, {}, {}, {}, economy);
            expect(static_cast<bool>(made), "WBP-04: capture session admits every ship layer");
            if (!made) continue;
            auto value = std::move(made).value();
            eawr::platform::ThreadWorkerAdapter executor(workers);
            for (unsigned tick = 0; tick < 32; ++tick) {
                const auto result = value.step(executor);
                expect(static_cast<bool>(result), "WBP-04: class capture frame succeeds");
                if (!result) break;
                if (workers == 1) reference.push_back(result.value().state_sha256);
                else expect(tick < reference.size() && result.value().state_sha256 == reference[tick],
                    "WBP-04: corvette/frigate/capital capture hashes agree on 1/2/4/8 workers");
            }
            const auto units = value.units();
            const auto pad = std::find_if(units.begin(), units.end(), [](const auto& unit) { return unit.entity_id == 3; });
            expect(pad != units.end() && pad->owner == 1,
                "WBP-04/50: an admitted corvette, frigate or capital captures at the inclusive 3D boundary");
        }
    }
}

void test_capture_allocations() {
    auto content = rules();
    content.pads.capture.front().transition_seconds = q(10000);
    auto enabled = session(setup(), content);
    content.pads = {};
    auto disabled = session(setup(), content);
    eawr::sim::InlineExecutor warm;
    steps(enabled, 16, warm);
    steps(disabled, 16, warm);
    const auto measure = [](t::TacticalSession& value) {
        const auto before = allocations.load();
        AllocationExecutor executor;
        for (int frame = 0; frame < 8; ++frame) expect(value.step(executor).has_value(), "warmed allocation step");
        return allocations.load() - before;
    };
    const auto without = measure(disabled);
    const auto with = measure(enabled);
    std::cout << "warmed eight-tick allocations: disabled=" << without << " enabled=" << with << '\n';
    expect(with <= without + 8, "capture adds only one published pad-view allocation per tick");

    auto start = setup();
    start.units.back().owner = 1;
    auto locked = session(start);
    expect(locked.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "locked-pad allocation fixture");
    steps(locked, 16, warm);
    for (int frame = 0; frame < 8; ++frame) {
        const auto tick = locked.step(AllocationExecutor{});
        expect(tick && tick.value().capture_candidates == 0 && tick.value().capture_index_bodies == 0
            && tick.value().capture_prepare_bodies == 0 && tick.value().capture_serial_bodies == 0,
            "WBP-05 locked pads perform no capture preparation, indexing or queries");
    }
}
void test_legacy_queue() {
    eawr::sim::InlineExecutor executor;
    for (const auto occupied : {0U, 1U, 2U}) {
        auto start = setup();
        start.units.back().owner = 1;
        auto value = session(start);
        if (occupied != 0) {
            expect(value.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "legal occupancy fixture");
            steps(value, occupied == 1 ? 1 : 32, executor);
        }
        const auto credits = value.ledgers().front().credits;
        const auto tick = value.completed_tick();
        expect(value.submit({{tick, 1, 1}, {3}, t::BuyPayload{30}}).has_value(), "legacy opcode 9 delivers to pad");
        expect(value.submit({{tick, 1, 2}, {}, t::CancelPayload{0, 0}}).has_value(), "cancel illegal pad buy delivers");
        const auto result = value.step(executor);
        expect(result && std::any_of(result.value().snapshot->events().begin(), result.value().snapshot->events().end(),
            [](const auto& event) { return event.sequence == 1 && event.reason == t::RejectReason::cannot_produce; }),
            "legacy station queue rejects empty, under-construction and occupied pads");
        steps(value, tick + 35, executor);
        const auto& ledger = value.ledgers().front();
        expect(ledger.credits == credits && ledger.queues[0].empty() && ledger.completed.empty() && ledger.pool.empty(),
            "illegal legacy pad buys never debit, refund or leave phantom ledger builds");
        const auto bytes = t::write_replay(value.record());
        expect(bytes.has_value(), "legacy pad buy replay writes");
        if (!bytes) continue;
        const auto replay = t::parse_replay(bytes.value());
        expect(replay.has_value(), "legacy pad buy replay round trip");
        if (replay) {
            auto rerun = t::TacticalSession::from_replay(replay.value(), {}, durability(), {}, {}, {}, {}, {}, rules()).value();
            steps(rerun, value.completed_tick(), executor);
            expect(rerun.state_sha256() == value.state_sha256(), "crafted opcode 9 replay uses the same rejection route");
        }
    }
    for (const bool producer : {false, true}) {
        auto content = rules();
        const t::TypeId type = producer ? 30 : 40;
        t::StationMenu menu;
        menu.station = 10;
        menu.faction = 100;
        menu.options = {{type, t::BuildKind::unit, t::BuildQueue::units, q(100), 30, 30, 0, true}};
        menu.station_producer = producer;
        content.menus = {std::move(menu)};
        auto value = session(setup(), content);
        expect(value.submit({{0, 1, 0}, {1}, t::BuyPayload{type}}).has_value(), "legacy non-pad producer fixture");
        steps(value, 35, executor);
        expect(value.ledgers().front().credits == q(1000) && value.ledgers().front().pool.empty(),
            "station queues reject UC types even on station menus, and reject non-station producers");
    }
}
void test_captured_producer() {
    // WBP-33/34: capture points can be ordinary producers; construction pads cannot.
    auto content = rules();
    content.pads.capture.front().build_pad = false;
    content.pads.capture.front().ownership_sticks = true;
    for (auto& player : content.players) player.population_cap = 2;
    for (auto& menu : content.menus) {
        menu.station_producer = true;
        menu.options = {{10, t::BuildKind::unit, t::BuildQueue::units, q(100), 30, 30, 2, true}};
    }
    t::TacticalReplay replay{setup(), 260, {
        {{0, 1, 0}, {3}, t::BuyPayload{10}}, // neutral ownership
        {{40, 1, 1}, {3}, t::PadBuildPayload{30}}, // ordinary producer is not a UC pad
        {{40, 1, 2}, {3}, t::BuyPayload{10}},
        {{40, 2, 0}, {3}, t::BuyPayload{10}}, // hostile ownership
        {{40, 3, 0}, {3}, t::BuyPayload{10}}, // ally uses the dock owner's faction menu
        {{75, 1, 3}, {}, t::ReinforcePayload{10, at(200, 200)}},
        {{75, 3, 1}, {}, t::ReinforcePayload{10, at(300, 200)}}}};
    const auto encoded = t::write_replay(replay);
    const auto parsed = encoded ? t::parse_replay(encoded.value())
        : eawr::core::Result<t::TacticalReplay>::failure(encoded.error());
    expect(parsed && parsed.value() == replay, "captured-producer commands round trip");
    if (!parsed) return;
    std::vector<std::string> hashes;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto made = t::TacticalSession::from_replay(parsed.value(), {}, durability(), {}, {}, {}, {}, {}, content);
        expect(made.has_value(), "captured-producer content binds");
        if (!made) return;
        auto value = std::move(made).value();
        value.scramble_storage_for_testing();
        while (value.completed_tick() < replay.final_tick_count) {
            const auto stepped = value.step(executor);
            expect(stepped.has_value(), "captured-producer frame succeeds");
            if (!stepped) return;
            const auto tick = value.completed_tick();
            if (workers == 1) hashes.push_back(value.state_sha256());
            else expect(value.state_sha256() == hashes[tick - 1], "merchant per-frame 1/2/4/8 equality");
            if (tick == 1 || tick == 41) {
                const auto events = stepped.value().snapshot->events();
                const auto refused = std::count_if(events.begin(), events.end(), [](const auto& event) {
                    return event.kind == t::EventKind::order_rejected && event.reason == t::RejectReason::cannot_produce;
                });
                expect(refused == (tick == 1 ? 1 : 2), "neutral, enemy and UC-route purchases refuse without payment");
            }
            if (tick == 41) {
                expect(value.units().back().owner == 1, "dock captures before the purchase");
                expect(value.ledgers()[0].credits == q(900) && value.ledgers()[2].credits == q(900),
                    "owner and allied buyer each pay once");
                expect(value.ledgers()[0].queues[0].size() == 1 && value.ledgers()[2].queues[0].size() == 1,
                    "merchant buys enter ordinary units queues");
                expect(value.pads().at(3).under_construction == 0 && value.pads().at(3).constructed == 0,
                    "merchant buy leaves capture point free of pad children");
            }
            if (tick == 75) {
                expect(value.ledgers()[0].pool == std::vector<t::TypeId>{10}
                    && value.ledgers()[2].pool == std::vector<t::TypeId>{10}, "merchant completes into each buyer's pool");
            }
        }
        const auto snapshot = value.snapshot();
        expect(snapshot->economy()[0].population == 2 && snapshot->economy()[2].population == 2,
            "merchant reinforcements count normal population");
        expect(value.ledgers()[0].pool.empty() && value.ledgers()[2].pool.empty(), "delivery consumes bought pool entries");
        const auto units = value.units();
        expect(std::count_if(units.begin(), units.end(), [](const auto& unit) {
            return unit.type_id == 10 && ((unit.owner == 1 && unit.position == at(200, 200))
                || (unit.owner == 3 && unit.position == at(300, 200)));
        }) == 2, "merchant units land at the buyer's chosen points");
    }
}
// #12263 (LC-92, WBP-01): a build pad that is no capture point is a pad however it enters the battle: launched by a hangar, or
// bought and brought in. A script's start then builds on it, free of charge, and its owner keeps it.
void test_created_pads() {
    for (const bool launched : {true, false}) {
        std::vector<std::string> hashes;
        for (const unsigned workers : {1U, 2U, 4U, 8U}) {
            auto start = setup();
            auto content = rules();
            t::MotionTable motion;
            const t::TypeId pad_type = launched ? 20 : 10;
            if (launched) {
                start.units.pop_back(); // no placed pad: ship 1 launches one
                content.pads.capture.front().captures = false;
                content.pads.capture.front().affiliation.clear();
                t::SpawnEntryProfile entry;
                entry.squadron = pad_type; entry.starting = 1; entry.ship = true;
                t::SpawnerProfile hangar;
                hangar.type_id = 10; hangar.delay_frames = 1; hangar.entries = {entry};
                hangar.bays = {{t::no_hardpoint, at(0), at(200)}};
                motion.squadrons.spawners = {hangar};
            } else {
                // A captured dock sells a ship that is itself a build pad.
                content.pads.capture.front().build_pad = false;
                content.pads.capture.front().ownership_sticks = true;
                t::CaptureProfile ship;
                ship.type = pad_type; ship.radius = q(200); ship.transition_seconds = q(2); ship.build_pad = true; ship.captures = false;
                content.pads.capture.insert(content.pads.capture.begin(), ship);
                for (auto& player : content.players) player.population_cap = 4;
                t::StationMenu offers = content.menus.front();
                offers.station = pad_type;
                for (auto& menu : content.menus) {
                    menu.station_producer = true;
                    menu.options = {{pad_type, t::BuildKind::unit, t::BuildQueue::units, q(100), 30, 30, 2, true}};
                }
                content.menus.insert(content.menus.begin(), offers);
            }
            auto made = t::TacticalSession::create(start, {}, durability(), motion, {}, {}, {}, {}, content);
            expect(made.has_value(), "created-pad content binds");
            if (!made) { std::cerr << made.error().message << '\n'; return; }
            auto value = std::move(made).value();
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            if (!launched) {
                expect(value.submit({{40, 1, 0}, {3}, t::BuyPayload{pad_type}}).has_value()
                    && value.submit({{75, 1, 1}, {}, t::ReinforcePayload{pad_type, at(200, 200)}}).has_value(), "the pad ship's purchase submits");
            }
            steps(value, 80, executor);
            eawr::sim::EntityId pad{};
            for (const auto& unit : value.units())
                if (unit.type_id == pad_type && unit.owner == 1 && unit.entity_id > 3) pad = unit.entity_id;
            if (launched) for (const auto& unit : value.units()) if (unit.type_id == pad_type && unit.owner == 1) pad = unit.entity_id;
            expect(pad != 0, launched ? "WSL-16 the hangar launches the pad" : "LC-92 a station may sell a ship that is a build pad");
            expect(value.pads().contains(pad), "WBP-01 a pad created during the battle has pad state");
            if (!value.pads().contains(pad)) return;
            const auto credits = value.ledgers().front().credits;
            expect(value.submit({{value.completed_tick(), 1, 2}, {pad}, t::PadBuildPayload{30, true}}).has_value(), "the script's start submits");
            steps(value, 125, executor);
            expect(value.pads().at(pad).constructed != 0 && value.ledgers().front().credits == credits,
                "EX-60 the created pad's structure completes, free of charge");
            for (const auto& unit : value.units())
                if (unit.entity_id == pad) expect(unit.owner == 1, "LC-92 the created pad keeps its owner");
            hashes.push_back(value.state_sha256());
            expect(hashes.back() == hashes.front(), "created pads agree on 1/2/4/8 workers");
        }
    }
}
// #9996: the console's `complete` makes a structure its target player is building on a pad due now; the same tick's pad service
// finishes it whole. The command names a player: another player's construction is left alone. Every worker count agrees.
void test_complete_structure() {
    std::vector<std::vector<std::string>> hashes;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        for (const std::uint32_t target : {3U, 1U}) {
            auto start = setup();
            start.units.back().owner = 1;
            start.debug_permitted = true;
            auto value = session(start);
            expect(value.submit({{0, 3, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "complete fixture: the build submits");
            t::PlayerCommand cheat{{5, 3, 1}, {}, t::BattleCheatPayload{t::BattleCheatKind::complete, target, 0}};
            cheat.debug = true;
            expect(value.submit(cheat).has_value(), "complete fixture: the cheat submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> row;
            while (value.completed_tick() < 8) {
                const auto stepped = value.step(executor);
                expect(static_cast<bool>(stepped), "complete fixture: steps");
                if (!stepped) return;
                row.push_back(stepped.value().state_sha256);
            }
            if (target == 3) {
                expect(value.construction().empty() && value.pads().at(3).under_construction == 0 && value.pads().at(3).constructed == 5,
                    "complete: the builder's structure is finished at once, long before its 30 frames");
                expect(value.durability_state(5) && value.durability_state(5)->hull == q(600), "complete: the finished structure comes out whole");
                expect(!value.durability_state(4), "complete: the unfinished object is replaced");
            } else {
                expect(value.construction().size() == 1 && value.construction().at(4).finish_frame == 30 && value.pads().at(3).under_construction == 4,
                    "complete for another player leaves this construction alone");
                expect(value.durability_state(4) && value.durability_state(4)->hull < q(300), "and it is still being built");
            }
            hashes.push_back(std::move(row));
        }
    }
    for (std::size_t index = 2; index < hashes.size(); ++index)
        expect(hashes[index] == hashes[index % 2], "complete: the same hashes at 1/2/4/8 workers");
}
// #13444: with the standing switch on, a structure is finished by the pad service on the tick after its site appears.
void test_instant_build_structure() {
    std::vector<std::vector<std::string>> hashes;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        auto start = setup();
        start.units.back().owner = 1;
        start.debug_permitted = true;
        auto value = session(start);
        t::PlayerCommand cheat{{0, 3, 0}, {}, t::BattleCheatPayload{t::BattleCheatKind::instant_build, 1, 0}};
        cheat.debug = true;
        expect(value.submit(cheat).has_value() && value.submit({{2, 3, 1}, {3}, t::PadBuildPayload{30}}).has_value(),
            "instant build fixture: the switch and the build submit");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> row;
        while (value.completed_tick() < 6) {
            const auto stepped = value.step(executor);
            expect(static_cast<bool>(stepped), "instant build fixture: steps");
            if (!stepped) return;
            row.push_back(stepped.value().state_sha256);
        }
        expect(value.construction().empty() && value.pads().at(3).under_construction == 0 && value.pads().at(3).constructed == 5,
            "instant build: the structure stands long before its 30 frames");
        expect(value.durability_state(5) && value.durability_state(5)->hull == q(600), "instant build: it comes out whole");
        hashes.push_back(std::move(row));
    }
    for (std::size_t index = 1; index < hashes.size(); ++index)
        expect(hashes[index] == hashes[0], "instant build: the same hashes at 1/2/4/8 workers");
}
void test_construction() {
    eawr::sim::InlineExecutor executor;
    auto start = setup();
    start.units.back().owner = 1;
    start.units.back().rotation = {Fixed{}, Fixed{}, q(1), Fixed{}};
    auto attachment_rules = rules();
    attachment_rules.pads.capture.front().attachment = at(2, 3, 4);
    auto value = session(start, attachment_rules);
    expect(value.submit({{0, 3, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "WBP-09 ally may build");
    steps(value, 1, executor);
    expect(value.pads().at(3).under_construction == 4 && value.units().back().owner == 3,
        "WBP-05/13 immediate occupancy, builder differs from pad owner");
    expect(value.durability_state(4)->hull == t::initial_construction_hull, "WBP-14 0.01 absolute hull on creation");
    expect(value.units().back().position == at(8, -3, 4)
        && value.units().back().rotation == start.units.back().rotation,
        "WBP-13 UC uses the transformed attachment and pad facing");
    expect(value.ledgers()[2].credits == q(900) && value.ledgers()[0].credits == q(1000), "WBP-10 debit builder once");
    expect(value.ledgers()[2].queues[0].empty() && value.ledgers()[2].pool.empty(), "WBP-12 no queue or population");
    steps(value, 11, executor);
    expect(value.durability_state(4)->hull.raw() == t::initial_construction_hull.raw() + q(100).raw(),
        "WBP-15/16 fixed healing per frame");
    const auto deadline = value.construction().at(4).finish_frame;
    expect(value.submit({{11, 3, 1}, {4}, t::DamagePayload{q(50), t::attack_hull}}).has_value(), "scripted construction damage");
    steps(value, 12, executor);
    expect(value.construction().at(4).finish_frame == deadline, "WBP-16 damage does not move deadline");
    steps(value, 31, executor);
    const auto completion_events = value.snapshot()->events();
    expect(std::count_if(completion_events.begin(), completion_events.end(), [](const auto& event) {
        return event.kind == t::EventKind::pad_construction_completed
            && event.player == 3 && event.unit == 5 && event.sequence == 4;
    }) == 1, "WBP-18 completion preserves the replaced UC id for its authored audio cue");
    expect(!value.durability_state(4) && value.pads().at(3).constructed == 5 && value.construction().empty(),
        "WBP-18/19 replace UC and clear link");
    expect(value.durability_state(5)->hull < q(600) && value.durability_state(5)->hull > q(499),
        "WBP-19 replacement preserves damaged health fraction across maxima");
    auto completed_at = at(8, -3, 4);
    completed_at.z = Fixed::from_raw(completed_at.z.raw() + one / 10);
    expect(value.units().back().position == completed_at
        && value.units().back().rotation == start.units.back().rotation,
        "WBP-18 completion retains the attachment, raises Z and uses pad facing");
    auto dying = session(start);
    expect(dying.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "death case build");
    expect(dying.submit({{1, 1, 1}, {4}, t::DamagePayload{q(1), t::attack_hull}}).has_value(), "death case damage");
    steps(dying, 32, executor);
    expect(dying.construction().empty() && dying.pads().at(3).constructed == 0
        && dying.pads().at(3).under_construction == 0 && dying.ledgers()[0].credits == q(900),
        "WBP-16 killed UC detaches, never completes or refunds");

    auto racing = session(start);
    expect(racing.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value()
        && racing.submit({{0, 3, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "two allied requests in one frame");
    steps(racing, 1, executor);
    expect(racing.construction().size() == 1 && racing.ledgers()[0].credits == q(900)
        && racing.ledgers()[2].credits == q(1000), "WBP-09/13 execution rechecks links before second debit");
    auto killed_before_execution = session(start);
    expect(killed_before_execution.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value()
        && killed_before_execution.submit({{0, 1, 1}, {3}, t::DamagePayload{q(300), t::attack_hull}}).has_value(),
        "pad death between human request and execution delivers");
    steps(killed_before_execution, 1, executor);
    expect(killed_before_execution.construction().empty() && killed_before_execution.ledgers().front().credits == q(1000),
        "WBP-09/10 live-pad execution check rejects a dead parent before debit");

    for (const bool ai_builder : {false, true}) {
        auto gated_rules = rules();
        gated_rules.disabled_types = {30};
        gated_rules.players.front().ai = ai_builder;
        auto gated = session(start, gated_rules);
        expect(!gated.build_allowed(1, 3, 30), "RG-04: AI pad discovery rejects a gated type in an available menu");
        expect(gated.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(),
            "gated pad request with stale available menu delivers");
        const auto rejected = gated.step(executor);
        expect(rejected && std::any_of(rejected.value().snapshot->events().begin(),
            rejected.value().snapshot->events().end(), [](const auto& event) {
                return event.reason == t::RejectReason::cannot_produce;
            }) && gated.construction().empty() && gated.pads().at(3).under_construction == 0
            && gated.ledgers().front().credits == q(1000),
            "indexed roster gate rejects human and AI pad construction before debit or creation");
    }

    auto poor_rules = rules();
    poor_rules.players.front().credits = q(99);
    auto poor = session(start, poor_rules);
    expect(poor.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "unaffordable request delivers");
    steps(poor, 1, executor);
    expect(poor.construction().empty() && poor.ledgers().front().credits == q(99), "WBP-09 rejects unaffordable request");

    auto occupied_start = start;
    occupied_start.units[1].position = occupied_start.units.back().position;
    auto entered = session(occupied_start);
    expect(!entered.pad_build_allowed(1, 3).value(), "WBP-07 hostile presence prevents opening a new menu");
    expect(entered.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "already-open menu request delivers");
    steps(entered, 1, executor);
    expect(entered.pads().at(3).under_construction != 0,
        "WBP-08/10 request and execution do not repeat menu proximity");

    auto missing_child_health = durability();
    std::erase_if(missing_child_health.profiles, [](const auto& profile) { return profile.type_id == 30; });
    auto failed = t::TacticalSession::create(start, {}, missing_child_health, {}, {}, {}, {}, {}, rules());
    expect(failed && failed.value().submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(),
        "post-debit creation failure delivers");
    if (failed) {
        steps(failed.value(), 1, executor);
        expect(failed.value().construction().empty() && failed.value().ledgers().front().credits == q(900),
            "WBP-10 failure after debit has no refund");
    }

    auto missing_final_health = durability();
    std::erase_if(missing_final_health.profiles, [](const auto& profile) { return profile.type_id == 40; });
    auto incomplete = t::TacticalSession::create(start, {}, missing_final_health, {}, {}, {}, {}, {}, rules());
    expect(incomplete && incomplete.value().submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(),
        "completion creation failure delivers");
    if (incomplete) {
        steps(incomplete.value(), 31, executor);
        expect(incomplete.value().construction().empty() && !incomplete.value().durability_state(4)
            && incomplete.value().pads().at(3).under_construction == 0
            && incomplete.value().pads().at(3).constructed == 0 && incomplete.value().ledgers().front().credits == q(900),
            "WBP-18 completion failure clears occupancy and UC without a refund");
    }

    auto ai_rules = rules();
    ai_rules.players.front().ai = true;
    ai_rules.players.front().ai_build_time_multiplier = q(2);
    auto ai = session(start, ai_rules);
    expect(ai.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "AI direct construction delivers");
    steps(ai, 1, executor);
    expect(ai.construction().at(4).finish_frame == 60 && ai.ledgers().front().credits == q(1000),
        "WBP-13/15 AI duration is distinct and this path does not debit plan budget");
    steps(ai, 60, executor);
    expect(ai.pads().at(3).constructed == 0, "AI does not complete before its deadline");
    steps(ai, 61, executor);
    expect(ai.pads().at(3).constructed != 0, "AI completes on its fixed deadline");

    {
        // WTA-45 (#735): an AI player's Space_Build_Time_Multiplier scales its pad construction time (whole seconds,
        // truncated) and its queue ticks (rounded); Normal's 1 leaves both as authored.
        auto slow_rules = rules();
        slow_rules.players.front().ai = true;
        slow_rules.pads.construction.front().seconds = 2;
        slow_rules.players.front().ai_build_time_multiplier = Fixed::from_raw(one * 3 / 2);
        auto slow = session(start, slow_rules);
        expect(slow.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "scaled AI construction delivers");
        steps(slow, 1, executor);
        expect(slow.construction().at(4).finish_frame == 90,
            "WTA-45: 2 authored seconds at a 1.5 multiplier finish after 3 whole seconds");
        expect(t::scaled_ai_frames(3, Fixed::from_raw(one / 2)) == 2,
            "WTA-45: an exact half tick rounds up");
        expect(t::scaled_ai_seconds(0, Fixed::from_raw(one / 2)) == 0
                && t::scaled_ai_seconds(1, Fixed::from_raw(one / 2)) == 0,
            "WBP-15: zero and subsecond durations remain zero");
        expect(t::scaled_ai_frames(30, Fixed::from_raw(one)) == 30 && t::scaled_ai_frames(30, Fixed::from_raw(one * 3 / 2)) == 45
                && t::scaled_ai_frames(1, Fixed::from_raw(one * 2 / 5)) == 1 && t::scaled_ai_seconds(7, Fixed::from_raw(one)) == 7
                && t::scaled_ai_seconds(7, Fixed::from_raw(one * 9 / 10)) == 6,
            "WTA-45: ticks round to nearest and stay at least 1; seconds truncate; 1 is the identity");
        // The largest multiplier the rules admit on a long build time: the product does not fit the number format (#4134).
        const auto largest = Fixed::from_raw((std::int64_t{1} << 32) * one);
        expect(t::scaled_ai_frames(50000 * 30, largest) == 86400 * 30 && t::scaled_ai_seconds(50000, largest) == 86400
                && t::scaled_ai_frames(30, largest) == 86400 * 30 && t::scaled_ai_seconds(2, largest) == 86400,
            "WTA-45: an overflowing multiplier gives the longest build time, not the unscaled one");
        expect(t::scaled_ai_frames(128, Fixed::from_raw(largest.raw() - 1)) == 86400 * 30,
            "WTA-45: a product just below the number format's limit does not overflow on rounding");

        auto normal_rules = rules();
        normal_rules.players.front().ai = true;
        normal_rules.pads.construction.front().ai_seconds = 9; // metadata only: nothing may time the pad by it
        auto normal = session(start, normal_rules);
        expect(normal.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "Normal AI construction delivers");
        steps(normal, 1, executor);
        expect(normal.construction().at(4).finish_frame == 30,
            "WTA-45: Normal AI ignores the selected difficulty's nonidentity pad duration");

        auto human_rules = slow_rules;
        human_rules.players.front().ai = false;
        auto human = session(start, human_rules);
        expect(human.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "human construction delivers");
        steps(human, 1, executor);
        expect(human.construction().at(4).finish_frame == 60,
            "WTA-45: human pad duration ignores an AI multiplier");

        auto zero_rules = normal_rules;
        zero_rules.players.front().ai_build_time_multiplier = Fixed::from_raw(one / 2);
        auto zero = session(start, zero_rules);
        expect(zero.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "subsecond construction request delivers");
        steps(zero, 1, executor);
        expect(zero.construction().empty() && zero.pads().at(3).under_construction == 0,
            "WBP-15: a duration truncated to zero cannot produce a pad child");

        auto option = normal_rules.menus.front().options.front();
        option.build_frames = 7;
        option.ai_build_frames = 3;
        auto queue_player = normal_rules.players.front();
        queue_player.ai_build_time_multiplier = Fixed::from_raw(one / 2);
        t::PlayerEconomy queue_state;
        queue_state.credits = q(1000);
        expect(t::queue_build(queue_state, queue_player, normal_rules, option, 3, 10) == t::RejectReason::none
                && queue_state.queues[0].front().frames == 2 && queue_state.queues[0].front().complete_frame == 12,
            "WTA-45: queue_build applies the AI multiplier and rounds a half tick up");
        queue_player.ai = false;
        t::PlayerEconomy human_queue;
        human_queue.credits = q(1000);
        expect(t::queue_build(human_queue, queue_player, normal_rules, option, 3, 10) == t::RejectReason::none
                && human_queue.queues[0].front().frames == 7 && human_queue.queues[0].front().complete_frame == 17,
            "WTA-45: human queue_build uses authored human ticks despite an AI multiplier");
        // WST-146: the galaxy's tutorial player, human or AI, queues every item for 5 s.
        for (const bool ai : {false, true}) {
            queue_player.ai = ai; queue_player.tutorial = true;
            t::PlayerEconomy tutorial_queue;
            tutorial_queue.credits = q(1000);
            expect(t::queue_build(tutorial_queue, queue_player, normal_rules, option, 3, 10) == t::RejectReason::none
                    && tutorial_queue.queues[0].front().frames == 150 && tutorial_queue.queues[0].front().complete_frame == 160,
                "WST-146: a tutorial player's queued item takes 5 s whatever its authored frames");
        }
    }

    auto lethal_finish = session(start);
    expect(lethal_finish.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value()
        && lethal_finish.submit({{30, 1, 1}, {4}, t::DamagePayload{q(1000), t::attack_hull}}).has_value(),
        "deadline lethal damage delivers");
    steps(lethal_finish, 31, executor);
    expect(lethal_finish.pads().at(3).constructed == 0 && lethal_finish.construction().empty(),
        "U-BP-1 explicit policy: lethal damage wins on the deadline");

    auto retry = session(start);
    auto successful = session(start);
    const t::PlayerCommand request{{0, 1, 0}, {3}, t::PadBuildPayload{30}};
    expect(retry.submit(request).has_value() && successful.submit(request).has_value(), "transaction retry fixture");
    const auto before = retry.state_sha256();
    expect(!retry.step(FailingSystemsExecutor{}) && retry.state_sha256() == before
        && retry.pads().at(3).under_construction == 0 && retry.construction().empty(),
        "failed systems phase leaves committed pad links and construction unchanged");
    steps(retry, 32, executor);
    steps(successful, 32, executor);
    expect(retry.state_sha256() == successful.state_sha256(), "retained staging restores failed command writes before retry");
}
void test_sale() {
    auto content = rules();
    content.pad_sales = {{40, Fixed::from_raw(one / 2)}};
    content.pads.capture.front().destroy_when_child_dies = true;
    content.pads.respawn = {{20, 45 * 30}};
    content.menus.front().options.front().price = q(875);
    content.pads.construction.front().price = q(875);
    auto start = setup(); start.units.back().owner = 1;
    std::vector<std::string> hashes;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto value = session(start, content);
        expect(value.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "sale fixture build");
        steps(value, 31, pool);
        expect(value.pad_sale_allowed(1, 5) && !value.pad_sale_allowed(3, 5)
            && !value.pad_sale_allowed(1, 5, true), "WBP-30 exact owner, allied refusal and single-step guard");
        expect(!value.pad_sale_allowed(1, 3), "WBP-30 empty pad has no sale behavior");
        expect(value.submit({{31, 3, 0}, {5}, t::PadSellPayload{}}).has_value(), "allied sale command records");
        steps(value, 32, pool);
        expect(value.pads().at(3).constructed == 5 && value.ledgers()[0].credits == q(125),
            "WBP-30 allied sale execution cannot remove or refund child");
        expect(value.submit({{32, 1, 1}, {5}, t::DamagePayload{q(200), t::attack_hull}}).has_value()
            && value.submit({{32, 1, 2}, {5}, t::PadSellPayload{}}).has_value(), "damaged sale records");
        steps(value, 33, pool);
        expect(!value.durability_state(5) && value.durability_state(3)
            && value.pads().at(3).constructed == 0 && value.pads().at(3).cooldown_until == 0
            && value.units().back().owner == 1 && value.ledgers()[0].credits == q(563),
            "WBP-31/32 damaged 875-cost satellite refunds 438 and preserves live owned pad without cooldown");
        const auto hash = value.state_sha256();
        if (workers == 1) hashes.push_back(hash); else expect(hash == hashes.front(), "sale hash equals 1/2/4/8 workers");
        const auto record = value.record();
        const auto bytes = t::write_replay(record);
        const auto decoded = bytes ? t::parse_replay(bytes.value()) : eawr::core::Result<t::TacticalReplay>::failure(bytes.error());
        expect(decoded && decoded.value() == record, "WBP-30 opcode 15 sale replay round trip");
        if (decoded) {
            auto replayed = t::TacticalSession::from_replay(decoded.value(), {}, durability(), {}, {}, {}, {}, {}, content).value();
            replayed.scramble_storage_for_testing();
            steps(replayed, value.completed_tick(), pool);
            expect(replayed.canonical_state_bytes() == value.canonical_state_bytes(),
                "WBP-30 sale replay executes identically with scrambled storage");
        }
        expect(value.submit({{33, 1, 3}, {5}, t::PadSellPayload{}}).has_value(), "repeat sale records");
        steps(value, 34, pool);
        expect(value.ledgers()[0].credits == q(563) && value.pads().contains(3),
            "WBP-31 repeat sale cannot refund twice");
        auto neutralize = start;
        neutralize.units.front().position = at(1000);
        auto vacant = session(neutralize, content);
        expect(vacant.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "vacant build records");
        steps(vacant, 31, pool);
        expect(vacant.submit({{32, 1, 1}, {5}, t::PadSellPayload{}}).has_value(), "vacant sale records");
        steps(vacant, 64, pool);
        expect(vacant.pads().contains(3) && vacant.units().back().owner == 4,
            "WBP-32 empty sold pad uses later ordinary neutralization");
    }
    t::PadState locked; locked.contents_locked = true;
    expect(!t::pad_sale_permission(1, 1, true, &locked), "WBP-30 parent contents lock denies sale");
    {
        auto value = session(start, content);
        eawr::sim::InlineExecutor executor;
        expect(value.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "rollback sale builds");
        steps(value, 1, executor);
        expect(!value.pad_sale_allowed(1, 4), "WBP-30 UC has no sale action");
        steps(value, 31, executor);
        expect(value.submit({{32, 1, 1}, {5}, t::PadSellPayload{}}).has_value(), "rollback sale queues");
        steps(value, 32, executor);
        const auto before = value.state_sha256();
        expect(!value.step(FailingSystemsExecutor{}) && value.state_sha256() == before,
            "WBP-32 failed tick rolls back sale refund and parent detach");
        steps(value, 33, executor);
        expect(value.ledgers()[0].credits == q(563) && value.pads().at(3).constructed == 0,
            "WBP-32 sale retry commits once");
    }
    {
        auto value = session(start, content);
        eawr::sim::InlineExecutor executor;
        expect(value.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "lethal sale builds");
        steps(value, 31, executor);
        expect(value.submit({{32, 1, 1}, {5}, t::DamagePayload{q(1000), t::attack_hull}}).has_value()
            && value.submit({{32, 1, 2}, {5}, t::PadSellPayload{}}).has_value(), "death before sale records");
        steps(value, 33, executor);
        expect(value.pads().empty() && value.ledgers()[0].credits == q(125),
            "WBP-30/31 lethal removal before sale refuses refund and retains the death route");
    }
    for (const auto price : {700, 750, 1000, 1200, 875}) {
        auto alternate = content;
        alternate.menus.front().options.front().price = q(price);
        alternate.pads.construction.front().price = q(price);
        alternate.players.front().credits = q(2000);
        auto value = session(start, alternate);
        eawr::sim::InlineExecutor executor;
        expect(value.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "alternative sale builds");
        steps(value, 31, executor);
        expect(value.submit({{32, 1, 1}, {5}, t::PadSellPayload{}}).has_value(), "full-health sale records");
        steps(value, 33, executor);
        expect(value.ledgers().front().credits == q(2000 - price + (price + 1) / 2),
            "WBP-31 full-health faction alternatives use round-half generic cost");
    }
    {
        auto value = session(start, content);
        eawr::sim::InlineExecutor executor;
        expect(value.submit({{0, 3, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "allied builder sale fixture");
        steps(value, 31, executor);
        expect(!value.pad_sale_allowed(1, 5) && value.pad_sale_allowed(3, 5),
            "WBP-30 child builder owns the sale permission independently of parent owner");
        expect(value.submit({{31, 3, 1}, {5}, t::PadSellPayload{}}).has_value()
            && value.submit({{31, 3, 2}, {5}, t::PadSellPayload{}}).has_value(), "same-frame duplicate sales record");
        steps(value, 32, executor);
        expect(value.ledgers()[0].credits == q(1000) && value.ledgers()[2].credits == q(175)
            && value.pads().at(3).constructed == 0 && value.units().back().owner == 1,
            "WBP-31 owning faction's 100-cost menu refunds 50 once, independent of the 875 pad debit");
    }
    for (const bool missing_menu : {false, true}) {
        auto alternate = content;
        alternate.pad_sales.front().percentage = Fixed::from_raw(-one / 2);
        auto value = session(start, alternate);
        eawr::sim::InlineExecutor executor;
        if (missing_menu) {
            auto detached = start;
            detached.units.back().type_id = 40;
            auto no_menu = session(detached, content);
            expect(no_menu.submit({{0, 1, 0}, {3}, t::PadSellPayload{}}).has_value(), "detached sale records");
            steps(no_menu, 1, executor);
            expect(!no_menu.durability_state(3) && no_menu.ledgers()[0].credits == q(1000),
                "WBP-31 missing parent menu still removes the child with zero refund");
        } else {
            expect(value.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "negative percentage builds");
            steps(value, 31, executor);
            expect(value.submit({{31, 1, 1}, {5}, t::PadSellPayload{}}).has_value(), "negative percentage sale records");
            steps(value, 32, executor);
            expect(!value.durability_state(5) && value.ledgers()[0].credits == q(125),
                "WBP-31 nonpositive refund removes child without debiting its owner");
        }
    }
}

void test_ai_sale_credits() {
    for (const auto multiplier : {"0.5", "1.2"}) {
        auto content = rules();
        content.players.front().ai = true;
        content.players.front().credit_multiplier = Fixed::from_decimal(multiplier).value();
        content.pad_sales = {{40, Fixed::from_raw(one / 2)}};
        content.menus.front().options.front().price = q(875);
        content.pads.construction.front().price = q(875);
        auto start = setup(); start.units.back().owner = 1;
        auto value = session(start, content);
        eawr::sim::InlineExecutor executor;
        expect(value.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "WPR-12 AI sale fixture builds");
        steps(value, 31, executor);
        expect(value.submit({{31, 1, 1}, {5}, t::PadSellPayload{}}).has_value(), "WPR-12 AI sale records");
        steps(value, 32, executor);
        expect(value.ledgers().front().credits == m::add(q(1000),
            m::multiply(q(438), content.players.front().credit_multiplier).value()).value(),
            "WPR-12/WBP-31: sale rounds its proceeds first, then applies the positive AI multiplier");
    }
}
void test_sale_victory() {
    auto content = rules();
    content.pad_sales = {{40, Fixed::from_raw(one / 2)}};
    auto start = setup();
    start.units.erase(start.units.begin()); // Seller has only the pad and its future child.
    start.units.back().owner = 1;
    t::VictoryRules victory;
    victory.condition = t::VictoryCondition::all_enemy_units_destroyed;
    victory.contenders = {1, 2, 3}; victory.humans = {1, 2, 3};
    victory.controlled_players = {1, 2, 3}; victory.installed_players = {1, 2, 3};
    victory.relevant_types = {10, 40};
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto value = session(start, content, victory);
        expect(value.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "last-unit sale fixture builds");
        steps(value, 31, pool);
        expect(!value.outcome() && value.pads().at(3).constructed == 5, "admitting the relevant child decides nothing");
        expect(value.submit({{31, 3, 0}, {5}, t::PadSellPayload{}}).has_value(), "allied last-unit sale records");
        steps(value, 32, pool);
        expect(!value.outcome() && value.pads().at(3).constructed == 5, "rejected sale preserves victory count");
        expect(value.submit({{32, 1, 1}, {5}, t::PadSellPayload{}}).has_value(), "last relevant structure sale records");
        steps(value, 33, pool);
        expect(value.outcome() && value.outcome()->winner == 2U && value.outcome()->deciding_unit == 5
            && value.outcome()->decided_tick == 32 && value.pads().contains(3),
            "WBP-32/WBF-31/35 selling the last relevant structure evaluates elimination in its frame");
        if (workers == 1) reference = value.state_sha256();
        else expect(value.state_sha256() == reference, "last-structure sale victory hashes agree on 1/2/4/8 workers");
    }
    victory.condition = t::VictoryCondition::enemy_starbase_destroyed;
    victory.starbase_types = {10};
    auto value = session(start, content, victory);
    eawr::sim::InlineExecutor executor;
    expect(value.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "starbase-only sale fixture builds");
    steps(value, 31, executor);
    expect(value.submit({{32, 1, 1}, {5}, t::PadSellPayload{}}).has_value(), "starbase-only sale records");
    steps(value, 33, executor);
    expect(!value.outcome(), "WBF-35 selling a non-starbase cannot decide the starbase-only condition");
}

// WIS-01..03 (legacy #6266): an event-styled income stream pays nothing until its trigger, then the whole
// frame-accurate stream of an ordinary one; an ordinary stream (no event style) is unchanged.
void test_event_income_streams() {
    eawr::sim::InlineExecutor executor;
    const auto rate = m::divide(q(200), q(300)).value();
    t::IncomeProfile profile{10, rate, {}};
    profile.base_value = q(200); profile.interval_seconds = q(10);
    // The gates every style shares, and Special_Attack's null-target rule (the stream's handler refuses a target).
    for (const auto style : {t::IncomeEventStyle::special_attack, t::IncomeEventStyle::take_damage,
                             t::IncomeEventStyle::user_input}) {
        auto event = profile; event.event_style = style;
        for (const auto trigger : {t::IncomeEventStyle::special_attack, t::IncomeEventStyle::take_damage,
                                   t::IncomeEventStyle::user_input}) {
            expect(t::income_event_admits(event, trigger, false) == (trigger == style),
                "WIS-01 only the stream's own trigger starts it");
            expect(!t::income_event_admits(event, trigger, true),
                "WIS-02/03 the income handler refuses a request that carries a target object, whatever the style");
        }
        expect(!t::income_event_admits(event, t::IncomeEventStyle::none, false)
            && !t::income_event_admits(profile, style, false), "WIS-01 none and plain streams never start");
    }
    auto content = rules();
    auto stream = profile; stream.event_style = t::IncomeEventStyle::take_damage;
    content.income = {stream};
    auto start = setup();
    auto value = session(start, content);
    steps(value, 40, executor);
    expect(value.ledgers()[0].credits == q(1000) && value.ledgers()[1].credits == q(1000)
        && value.ledgers()[2].credits == q(1000), "WIS-01 an untriggered Take_Damage stream pays nothing");
    // WIS-02: a hit that leaves the unit alive starts its stream, once; the enemy's twin stays inert.
    expect(value.submit({{value.completed_tick(), 1, 0}, {1}, t::DamagePayload{q(10), t::attack_hull}}).has_value(),
        "non-lethal damage delivers");
    steps(value, value.completed_tick() + 2, executor);
    const auto first = value.ledgers()[0].credits;
    expect(first.raw() >= q(1000).raw() + rate.raw() && value.ledgers()[1].credits == q(1000),
        "WIS-02 damage starts the stream of the unit that took it, not its enemy's");
    expect(value.submit({{value.completed_tick(), 1, 1}, {1}, t::DamagePayload{q(10), t::attack_hull}}).has_value(),
        "a second hit delivers");
    const auto before = value.ledgers()[0].credits;
    steps(value, value.completed_tick() + 10, executor);
    expect(value.ledgers()[0].credits.raw() - before.raw() <= 11 * rate.raw()
        && value.ledgers()[0].credits.raw() - before.raw() >= 9 * rate.raw(),
        "WIS-02 a second hit starts no second stream");
    // The earner list carries the state: a checkpoint taken after the trigger resumes identically.
    auto saved = value.save_checkpoint_state();
    expect(static_cast<bool>(saved), "WIS-04 the triggered stream saves");
    if (saved) {
        auto fresh = session(start, content);
        expect(static_cast<bool>(fresh.load_checkpoint_state(saved.value())), "WIS-04 the triggered stream loads");
        steps(value, value.completed_tick() + 20, executor);
        steps(fresh, value.completed_tick(), executor);
        expect(fresh.state_sha256() == value.state_sha256() && fresh.ledgers()[0].credits == value.ledgers()[0].credits,
            "WIS-04 a restored session keeps paying the triggered stream");
    }
    // A lethal hit never starts a stream (the retail damage routine's live branch only).
    auto lethal = session(start, content);
    expect(lethal.submit({{0, 1, 0}, {1}, t::DamagePayload{q(1000), t::attack_hull}}).has_value(), "lethal hit delivers");
    steps(lethal, 20, executor);
    expect(lethal.ledgers()[0].credits == q(1000), "WIS-02 a destroyed unit starts no stream");
    // The worker count does not matter.
    std::string reference_hash;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto run = session(start, content);
        expect(run.submit({{5, 1, 0}, {1}, t::DamagePayload{q(10), t::attack_hull}}).has_value(), "hash-run damage delivers");
        steps(run, 60, pool);
        const auto hash = run.state_sha256();
        if (workers == 1) reference_hash = hash;
        else expect(hash == reference_hash, "WIS-01 event stream hashes agree on 1/2/4/8 workers");
    }
}
// WIS-02: the income handler admits only a request with no target object, and a projectile hit passes the projectile
// as the damage source. A shot that wounds the unit (alive, hull down) starts no Take_Damage stream; in the same
// fixture a scripted hit (no source) does, which proves the stream is wired and the unit keeps its owner.
std::optional<t::TacticalSession> take_damage_fixture(const bool shooter_attacks) {
    auto start = setup();
    start.units[0].position = at(10);
    start.units[1].type_id = 50; start.units[1].position = at(200);
    start.units[1].rotation = {Fixed{}, Fixed{}, q(1), Fixed{}};
    start.units[2].position = at(5000);
    auto content = rules();
    t::IncomeProfile stream{10, m::divide(q(200), q(300)).value(), {}};
    stream.base_value = q(200); stream.interval_seconds = q(10);
    stream.event_style = t::IncomeEventStyle::take_damage;
    content.income = {stream};
    auto health = durability();
    health.profiles[0].max_hull = q(100);
    t::DurabilityProfile shooter_health; shooter_health.type_id = 50; shooter_health.max_hull = q(100);
    health.profiles.push_back(shooter_health);
    t::DamageRules damage;
    damage.shield_recharge_frames = 10000;
    damage.diminishing = {{q(0), q(1)}, {q(1), q(1)}};
    health.damage = damage;
    t::WeaponProfile gun;
    gun.range = q(1000); gun.pulse_count = 1; gun.cone_width = gun.cone_height = q(180);
    t::CombatTable combat;
    t::CombatProfile target; target.type_id = 10; target.category_bits = 1;
    target.max_attack_distance = q(1000); target.weapons.push_back(gun);
    target.collision = t::CollisionBox{at(-5, -5, -5), at(5, 5, 5)};
    t::CombatProfile shooter = target; shooter.type_id = 50;
    shooter.priority_set = 0;
    shooter.weapons[0].shot = t::ShotProfile{q(75), t::no_type_index, q(100), q(1000), false, true, {}};
    combat.profiles = {target, shooter};
    combat.priority_sets = {{{{10, std::nullopt}}, q(1)}};
    const std::vector<t::SensorProfile> sensors{{10, q(2000)}, {50, q(2000)}};
    auto made = t::TacticalSession::create(start, sensors, health, {}, {}, combat, {}, {}, content);
    expect(static_cast<bool>(made), "WIS-02 projectile fixture creates");
    if (!made) { std::cerr << made.error().message << '\n'; return std::nullopt; }
    auto value = std::move(made).value();
    if (shooter_attacks) {
        expect(value.submit({{8, 2, 0}, {2}, t::AttackPayload{1}}).has_value(), "WIS-02 the shooter attack submits");
        expect(value.submit({{9, 2, 1}, {2}, t::StopPayload{}}).has_value(), "WIS-02 the shooter stops after one shot");
    }
    return value;
}
void test_sourced_hit_starts_no_stream() {
    eawr::sim::InlineExecutor executor;
    auto shot = take_damage_fixture(true);
    if (!shot) return;
    steps(*shot, 80, executor);
    const auto wounded = shot->durability_state(1);
    expect(wounded && wounded->hull.raw() > 0 && wounded->hull < q(100),
        "WIS-02 the shot wounded the unit and left it alive");
    expect(shot->ledgers()[0].credits == q(1000), "WIS-02 a projectile hit starts no Take_Damage stream");
    auto scripted = take_damage_fixture(false);
    if (!scripted) return;
    expect(scripted->submit({{8, 1, 0}, {1}, t::DamagePayload{q(1), t::attack_hull}}).has_value(),
        "WIS-02 a scripted hit submits");
    steps(*scripted, 30, executor);
    expect(scripted->ledgers()[0].credits > q(1000), "WIS-02 a hit with no source starts the stream (control)");
}
void test_mine_income() {
    eawr::sim::InlineExecutor executor;
    for (const auto amount : {200, 205}) {
        auto content = rules();
        const auto rate = m::divide(q(amount), q(300)).value();
        content.income = {{40, rate, {}}};
        auto start = setup(); start.units.back().owner = 1;
        auto value = session(start, content);
        expect(value.submit({{0, 3, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "mine builds for allied builder");
        steps(value, 30, executor);
        expect(value.ledgers()[0].credits == q(1000) && value.ledgers()[2].credits == q(900),
            "WBP-22 empty pad and UC earn nothing");
        steps(value, 31, executor);
        expect(value.ledgers()[0].credits.raw() == q(1000).raw() + rate.raw()
            && value.ledgers()[2].credits.raw() == q(900).raw() + rate.raw()
            && value.ledgers()[1].credits == q(1000),
            "WBP-22/23 completion-frame payment gives each ally the full rate, no enemy income");
        steps(value, 330, executor);
        expect(value.ledgers()[0].credits.raw() == q(1000).raw() + 300 * rate.raw()
            && std::abs(300 * rate.raw() - q(amount).raw()) <= 150,
            "WBP-22 E/R 200 and U 205 per ten seconds, bounded fixed-point rounding");
        for (int frame = 0; frame < 8; ++frame) expect(value.step(AllocationExecutor{}).has_value(), "warmed income step");
        const auto before = value.ledgers()[0].credits;
        const auto mine = value.pads().at(3).constructed;
        expect(value.submit({{value.completed_tick(), 3, 1}, {mine}, t::DamagePayload{q(1000), t::attack_hull}}).has_value(),
            "mine lethal damage delivers");
        steps(value, value.completed_tick() + 10, executor);
        expect(value.ledgers()[0].credits == before && !value.durability_state(mine),
            "WBP-26 lethal damage removes the stream before that frame's income");
    }
    // A synthetic capture source exercises live ownership through the existing owner-change path;
    // stock completed mines themselves have no occupied-pad recapture route (WBP-26).
    auto content = rules();
    content.income = {{40, q(1), {}}};
    auto source_profile = content.pads.capture.front(); source_profile.type = 40; source_profile.build_pad = false;
    content.pads.capture.push_back(source_profile);
    auto start = setup(); start.units.back().type_id = 40; start.units.back().owner = 1; start.units.back().position = at(500);
    auto value = session(start, content);
    steps(value, 64, executor);
    expect(value.units().back().owner == 2, "synthetic source ownership changes through partitioned capture");
    const auto old = value.ledgers()[0].credits; const auto live = value.ledgers()[1].credits;
    steps(value, 65, executor);
    expect(value.ledgers()[0].credits == old && value.ledgers()[1].credits == m::add(live, q(1)).value(),
        "WBP-26 live ownership moves the stream away from cached placement ownership");
}
Fixed fraction(const char* value) { return Fixed::from_decimal(value).value(); }
t::EconomyRules modifier_rules() {
    auto content = rules();
    content.pads = {};
    content.menus.clear();
    t::IncomeProfile stream{40, m::divide(q(200), q(300)).value(), {}};
    stream.base_value = q(200); stream.interval_seconds = q(10);
    content.income = {stream};
    stream.source = 50; content.income.push_back(stream);
    t::IncomeModifier low{40, 1, fraction("0.2"), {}, {}, true, false};
    auto high = low; high.percentage = fraction("0.4");
    content.upgrades = {{90, false, false, 0, {}, {low}}, {91, false, false, 90, {}, {high}},
        {92, false, false, 91, {}, {}}};
    for (const auto faction : {100ULL, 300ULL}) {
        t::StationMenu menu;
        menu.station = 40; menu.faction = faction;
        for (const auto type : {90ULL, 91ULL, 92ULL}) {
            t::BuildOption option;
            option.type = type; option.kind = t::BuildKind::upgrade; option.queue = t::BuildQueue::upgrades;
            option.price = q(type == 91 ? 500 : 250);
            option.build_frames = 2; option.ai_build_frames = 2; option.available = true;
            option.requirements.current_allies = 1;
            if (type == 91) option.requirements.prerequisites = {90};
            menu.options.push_back(std::move(option));
        }
        content.menus.push_back(std::move(menu));
    }
    return content;
}
t::TacticalSetup modifier_setup() {
    auto start = setup();
    start.units = {{10, 40, 1, at(0), m::identity_quat(), {}},
        {11, 40, 3, at(300), m::identity_quat(), {}},
        {12, 40, 2, at(700), m::identity_quat(), {}},
        {13, 50, 3, at(1000), m::identity_quat(), {}}};
    return start;
}
void test_modifier_reduction() {
    auto content = modifier_rules();
    auto other = content.upgrades.front().income_modifiers.front();
    other.stacking_category = 2;
    content.upgrades.back().income_modifiers = {other};
    auto categories = t::initial_income_categories(content, 1);
    t::reduce_income_modifier(content.upgrades.front().income_modifiers.front(), categories);
    t::reduce_income_modifier(content.upgrades[1].income_modifiers.front(), categories);
    expect(t::modified_income_per_frame(q(200), q(10), categories).value()
        == m::divide(q(280), q(300)).value(), "WBP-44 same-category maximum is 40 percent, not 60");
    t::reduce_income_modifier(other, categories);
    expect(std::abs(t::modified_income_per_frame(q(200), q(10), categories).value().raw()
        - m::divide(q(320), q(300)).value().raw()) <= 1, "WBP-44 different category winners add");
    for (auto& category : categories) category.winners = {};
    other.stacking_category = 1; other.percentage = fraction("-0.4");
    t::reduce_income_modifier(other, categories);
    other.percentage = fraction("-0.2"); t::reduce_income_modifier(other, categories);
    other.percentage = {}; t::reduce_income_modifier(other, categories);
    expect(std::abs(t::modified_income_per_frame(q(200), q(10), categories).value().raw()
        - m::divide(q(160), q(300)).value().raw()) <= 1, "WBP-44 signed negative maximum survives neutral input");
    for (auto& category : categories) category.winners = {};
    other.percentage = {}; other.additive = q(10); other.interval_percentage = fraction("-0.99");
    t::reduce_income_modifier(other, categories);
    expect(t::modified_income_per_frame(q(200), q(10), categories).value() == q(7),
        "WBP-44 additive value and one-second interval floor are independent lists");
    for (const auto& [base, percent, rate] : {std::tuple{205, "0.15", "0.785833333"},
                                           std::tuple{205, "0.45", "0.990833333"}}) {
        for (auto& category : categories) category.winners = {};
        other.percentage = fraction(percent); other.additive = {}; other.interval_percentage = {};
        t::reduce_income_modifier(other, categories);
        expect(std::abs(t::modified_income_per_frame(q(base), q(10), categories).value().raw()
            - fraction(rate).raw()) <= 2, "WBP-44 Underworld rates are 23.575 and 29.725 credits per second");
    }
    for (auto& category : categories) category.winners = {};
    other.percentage = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
    t::reduce_income_modifier(other, categories);
    expect(!t::modified_income_per_frame(q(200), q(10), categories), "modifier overflow is a checked failure");
}
void test_modifier_service() {
    eawr::sim::InlineExecutor executor;
    auto value = session(modifier_setup(), modifier_rules());
    expect(value.submit({{0, 1, 0}, {10}, t::BuyPayload{91}}).has_value(), "L2 request without prerequisite delivers");
    steps(value, 1, executor);
    expect(value.ledgers()[0].completed.empty() && value.ledgers()[0].queues[1].empty(), "WBP-24 L2 prerequisite refuses before debit");
    expect(value.submit({{1, 1, 1}, {10}, t::BuyPayload{90}}).has_value(), "mine queues L1 through ordinary upgrade route");
    steps(value, 4, executor);
    expect(value.ledgers()[0].completed.size() == 1, "WBP-24 queue completion creates a modifier object");
    if (value.ledgers()[0].completed.empty()) return;
    auto state = value.ledgers()[0].completed.front().income_modifiers.front();
    expect(state.initialized && state.attached == std::vector<eawr::sim::EntityId>{10, 11},
        "WBP-25 activation immediately discovers allied matching source types, excluding enemy and other stream");
    expect(state.next_scan_frame >= 3 && state.next_scan_frame <= 153, "WBP-45 bounded randomized first deadline");
    const auto before = value.ledgers()[0].credits;
    const auto ally_before = value.ledgers()[2].credits;
    const auto enemy_before = value.ledgers()[1].credits;
    steps(value, 5, executor);
    const auto base = m::divide(q(200), q(300)).value();
    const auto boosted = m::divide(q(240), q(300)).value();
    expect(value.ledgers()[0].credits.raw() - before.raw() == 2 * boosted.raw() + base.raw()
        && value.ledgers()[2].credits.raw() - ally_before.raw() == 2 * boosted.raw() + base.raw()
        && value.ledgers()[1].credits.raw() - enemy_before.raw() == base.raw(),
        "WBP-23/44 full upgraded amount reaches each ally; enemy only receives its base stream");
    const auto first_due = std::max(value.completed_tick(), state.next_scan_frame);
    steps(value, first_due + 1, executor);
    const auto next = value.ledgers()[0].completed.front().income_modifiers.front().next_scan_frame;
    expect(next == first_due + 150, "WBP-45 subsequent service is actual scan frame plus 150");
    const auto new_mine = value.stage_spawn({0, 40, 3, at(1500), m::identity_quat(), {}});
    expect(new_mine.has_value(), "new allied mine appears after the scan");
    if (!new_mine) return;
    const auto waiting_before = value.ledgers()[2].credits;
    steps(value, next, executor);
    expect(value.ledgers()[2].credits.raw() - waiting_before.raw()
        == static_cast<std::int64_t>(next - first_due - 1) * (2 * boosted.raw() + 2 * base.raw()),
        "WBP-45 newly created source receives base income until discovery, without repayment");
    state = value.ledgers()[0].completed.front().income_modifiers.front();
    expect(!std::binary_search(state.attached.begin(), state.attached.end(), new_mine.value()), "new mine absent before due scan");
    const auto scan_before = value.ledgers()[2].credits;
    steps(value, next + 1, executor);
    state = value.ledgers()[0].completed.front().income_modifiers.front();
    expect(state.attached.size() == 3 && state.next_scan_frame == next + 150
        && value.ledgers()[2].credits.raw() - scan_before.raw() == 3 * boosted.raw() + base.raw(),
        "WBP-45 due scan discovers once and boosts only the current and later frames");
    for (int frame = 0; frame < 6; ++frame) expect(value.step(AllocationExecutor{}).has_value(), "warmed modifier reduction allocation contract");
    expect(value.submit({{value.completed_tick(), 3, 0}, {11}, t::BuyPayload{90}}).has_value(), "allied duplicate L1 request delivers");
    steps(value, value.completed_tick() + 1, executor);
    expect(value.ledgers()[2].queues[1].empty(), "WBP-24 current allied build limit prevents duplicate L1");
    expect(value.submit({{value.completed_tick(), 1, 2}, {10}, t::BuyPayload{91}}).has_value(), "L2 with prerequisite delivers");
    steps(value, value.completed_tick() + 3, executor);
    expect(value.ledgers()[0].completed.size() == 1 && value.ledgers()[0].completed.front().type == 91,
        "WBP-24 previous-level replacement removes only allied L1 object");
    const auto high_before = value.ledgers()[2].credits;
    steps(value, value.completed_tick() + 1, executor);
    const auto high = m::divide(q(280), q(300)).value();
    expect(value.ledgers()[2].credits.raw() - high_before.raw() == 3 * high.raw() + base.raw(), "WBP-44 L2 gives 28/sec per mine");
    expect(value.submit({{value.completed_tick(), 1, 3}, {10}, t::DamagePayload{q(1000), t::attack_hull}}).has_value(), "mine source lethal damage delivers");
    const auto death_before = value.ledgers()[2].credits;
    steps(value, value.completed_tick() + 1, executor);
    expect(value.ledgers()[2].credits.raw() - death_before.raw() == 2 * high.raw() + base.raw(),
        "WBP-26 dead stream disappears before current-frame income; U-BP-6 does not infer host modifier deletion");
    state = value.ledgers()[0].completed.front().income_modifiers.front();
    expect(state.attached.size() == 2 && !std::binary_search(state.attached.begin(), state.attached.end(), 10),
        "WBP-46 dead source attachment is removed without disturbing surviving streams");
}
void test_modifier_determinism() {
    std::vector<std::string> hashes;
    std::optional<t::TacticalReplay> recording;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto value = recording
            ? t::TacticalSession::from_replay(*recording, {}, durability(), {}, {}, {}, {}, {}, modifier_rules()).value()
            : session(modifier_setup(), modifier_rules());
        value.scramble_storage_for_testing();
        if (!recording) expect(value.submit({{0, 1, 0}, {10}, t::BuyPayload{90}}).has_value()
            && value.submit({{10, 1, 1}, {10}, t::BuyPayload{91}}).has_value(), "modifier deterministic commands deliver");
        while (value.completed_tick() < 400) {
            const auto stepped = value.step(executor);
            expect(stepped.has_value(), "partitioned modifier frame succeeds");
            if (!stepped) break;
            const auto slot = static_cast<std::size_t>(value.completed_tick() - 1);
            if (workers == 1) hashes.push_back(value.state_sha256());
            else expect(hashes[slot] == value.state_sha256(), "WBP-45 randomized discovery and IMOD are identical on 1/2/4/8 workers");
        }
        if (workers == 1) {
            const auto encoded = t::write_replay(value.record());
            expect(encoded.has_value(), "mine upgrade queue replay writes");
            if (!encoded) return;
            const auto decoded = t::parse_replay(encoded.value());
            expect(decoded && decoded.value() == value.record(), "mine upgrade ordinary buy commands round trip");
            if (!decoded) return;
            recording = decoded.value();
        }
    }
}
void test_modifier_removal() {
    eawr::sim::InlineExecutor executor;
    auto content = modifier_rules();
    content.upgrades[1].removes_previous = 0; // Coexisting contributors exercise source-specific withdrawal.
    auto value = session(modifier_setup(), content);
    expect(value.submit({{0, 1, 0}, {10}, t::BuyPayload{90}}).has_value()
        && value.submit({{4, 1, 1}, {10}, t::BuyPayload{91}}).has_value(), "coexisting L1/L2 requests deliver");
    steps(value, 8, executor);
    expect(value.ledgers()[0].completed.size() == 2, "WBP-44 explicit previous-level opt-out retains L1");
    const auto high_before = value.ledgers()[2].credits;
    steps(value, 9, executor);
    const auto base = m::divide(q(200), q(300)).value();
    const auto low = m::divide(q(240), q(300)).value();
    const auto high = m::divide(q(280), q(300)).value();
    expect(value.ledgers()[2].credits.raw() - high_before.raw() == 2 * high.raw() + base.raw(),
        "WBP-44 coexisting same-category L1/L2 choose L2");
    expect(value.submit({{9, 1, 2}, {10}, t::BuyPayload{92}}).has_value(), "L2 removal request delivers");
    steps(value, 13, executor);
    const auto fallback_before = value.ledgers()[2].credits;
    steps(value, 14, executor);
    expect(value.ledgers()[2].credits.raw() - fallback_before.raw() == 2 * low.raw() + base.raw(),
        "WBP-46 removing L2 withdraws only its contribution and exposes surviving L1");
    steps(value, 620, executor);
    const auto retained_before = value.ledgers()[2].credits;
    steps(value, 621, executor);
    const auto value_ledgers = value.ledgers();
    const auto& attached = value_ledgers[0].completed.front().income_modifiers.front().attached;
    expect(value.ledgers()[2].credits.raw() - retained_before.raw() == 2 * low.raw() + base.raw()
        && attached == std::vector<eawr::sim::EntityId>{10, 11},
        "WBP-45/46 repeated scans neither duplicate contributions nor expire them at five seconds");

    content = modifier_rules();
    content.upgrades.front().income_modifiers.front().all_allies = false;
    auto exact = session(modifier_setup(), content);
    expect(exact.submit({{0, 1, 0}, {10}, t::BuyPayload{90}}).has_value(), "exact-owner modifier delivers");
    steps(exact, 4, executor);
    expect(exact.ledgers()[0].completed.front().income_modifiers.front().attached
        == std::vector<eawr::sim::EntityId>{10}, "WBP-25 false allied flag discovers only the exact owner's matching source");
    const auto exact_before = exact.ledgers()[2].credits;
    steps(exact, 5, executor);
    expect(exact.ledgers()[2].credits.raw() - exact_before.raw() == low.raw() + 2 * base.raw(),
        "WBP-23 an exact-owner source modifier still pays each allied recipient in full");

    content = modifier_rules();
    content.upgrades.front().income_modifiers.front().reverse = true;
    auto reversed = session(modifier_setup(), content);
    expect(reversed.submit({{0, 1, 0}, {10}, t::BuyPayload{90}}).has_value(), "reverse modifier delivers");
    steps(reversed, 4, executor);
    const auto reversed_ledgers = reversed.ledgers();
    const auto& reverse_state = reversed_ledgers[0].completed.front().income_modifiers.front();
    expect(reverse_state.initialized && reverse_state.attached.empty() && reverse_state.next_scan_frame == 0,
        "WBP-45 reverse activation removes contributions and schedules no periodic service");
    const auto reverse_before = reversed.ledgers()[2].credits;
    steps(reversed, 5, executor);
    expect(reversed.ledgers()[2].credits.raw() - reverse_before.raw() == 3 * base.raw(), "reverse activation leaves base income");
    content = modifier_rules();
    // L2 removal of reverse L1 exchanges termination's remove role for apply.
    // L2's own neutral modifier does not obscure the reverse termination contribution.
    content.upgrades.front().income_modifiers.front().reverse = true;
    content.upgrades[1].income_modifiers.front().percentage = {};
    auto termination = session(modifier_setup(), content);
    expect(termination.submit({{0, 1, 0}, {10}, t::BuyPayload{90}}).has_value()
        && termination.submit({{4, 1, 1}, {10}, t::BuyPayload{91}}).has_value(), "reverse termination commands deliver");
    steps(termination, 8, executor);
    const auto termination_ledgers = termination.ledgers();
    const auto& residuals = termination_ledgers[0].income_residuals;
    expect(residuals.size() == 1 && residuals.front().income_modifiers.front().attached
        == std::vector<eawr::sim::EntityId>{10, 11}
        && residuals.front().income_modifiers.front().next_scan_frame == 0,
        "WBP-45 reverse termination applies existing eligible streams once without a periodic service");
    const auto terminated_before = termination.ledgers()[2].credits;
    steps(termination, 9, executor);
    expect(termination.ledgers()[2].credits.raw() - terminated_before.raw() == 2 * low.raw() + base.raw(),
        "WBP-45 reverse termination exchanges application/removal roles");
}
void test_occupied_respawn() {
    std::string baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto start = setup();
        const auto position = start.units.back().position;
        start.units.back().owner = 1;
        // Three stationary occupants share the authored pad position throughout the deadline.
        start.units.front().position = position;
        start.units[1].position = position;
        start.units.push_back({4, 10, 1, position, m::identity_quat(), {}});
        auto content = rules();
        content.pads.respawn = {{20, 38 * 30}};
        auto value = session(start, content);
        expect(value.submit({{0, 1, 0}, {3}, t::DamagePayload{q(1000), t::attack_hull}}).has_value(),
            "occupied respawn death admitted");
        constexpr std::uint64_t due = 38 * 30;
        for (std::uint64_t frame = 0; frame <= due + 1; ++frame) {
            steps(value, frame + 1, executor);
            const auto units = value.units();
            for (const auto id : {1U, 2U, 4U}) {
                const auto occupant = std::find_if(units.begin(), units.end(), [id](const auto& unit) {
                    return unit.entity_id == id;
                });
                expect(occupant != units.end() && occupant->position == position,
                    "occupants remain on the respawn position without displacement");
            }
            expect(value.pads().size() == (frame < due ? 0U : 1U),
                "WNO-26/27 occupied slot creates exactly at the authored deadline");
            if (frame == 0 || frame + 1 >= due) {
                std::cout << "occupied-respawn workers=" << workers << " frame=" << frame
                    << " deadline=" << due << " pads=" << value.pads().size() << '\n';
            }
        }
        if (baseline.empty()) baseline = value.state_sha256();
        expect(value.state_sha256() == baseline, "occupied respawn state is worker-count independent");
    }
}
void test_script_despawn_pad_child() {
    // #7886: a script despawn of a pad's under-construction or finished child detaches it: the station keeps its owner and
    // hull whatever its destroy-when-child-dies setting says, nothing is destroyed, no replacement is scheduled and no
    // credits are refunded or scored.
    eawr::sim::InlineExecutor executor;
    for (const bool destroys : {true, false}) {
        for (const bool completed : {false, true}) {
            auto content = rules();
            content.pads.capture.front().destroy_when_child_dies = destroys;
            content.pads.respawn = {{20, 38U * 30}};
            auto start = setup(); start.units.back().owner = 1;
            start.units.back().rotation = {Fixed{}, Fixed{}, q(1), Fixed{}};
            auto value = session(start, content);
            expect(value.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "#7886: pad child fixture builds");
            steps(value, completed ? 31 : 1, executor);
            const auto child = completed ? value.pads().at(3).constructed : value.pads().at(3).under_construction;
            expect(child != 0, "#7886: the pad has a child to remove");
            const auto credits = value.ledgers()[0].credits;
            expect(value.submit({{value.completed_tick(), 1, 1}, {child}, t::ScriptDespawnPayload{}}).has_value(),
                "#7886: the child despawn submits");
            bool destroyed = false;
            for (unsigned frame = 0; frame < 3; ++frame) {
                const auto step = value.step(executor);
                expect(step.has_value(), "#7886: the despawn step succeeds");
                if (!step) break;
                for (const auto& event : step.value().snapshot->events())
                    destroyed = destroyed || event.kind == t::EventKind::unit_destroyed || event.kind == t::EventKind::pad_captured;
            }
            expect(!value.durability_state(child), "#7886: the child is gone");
            expect(value.durability_state(3) && value.units().back().owner == 1,
                "#7886: the station survives and keeps its owner after its child is despawned");
            expect(!destroyed, "#7886: removing the child destroys or captures nothing");
            expect(value.pads().count(3) == 1 && value.pads().at(3).constructed == 0 && value.pads().at(3).under_construction == 0,
                "#7886: the pad is detached from the removed child");
            expect(value.ledgers()[0].credits == credits, "#7886: the removal refunds nothing");
        }
    }
}

void test_standing_pad_children() {
    // WGT-84: a campaign setup links a pad and the finished structure that stands exactly at its attachment, whoever owns them.
    auto content = rules();
    content.pads.capture.front().attachment = {{}, {}, q(7)};
    auto start = setup();
    const auto pad = start.units.back();
    auto child = pad; child.entity_id = pad.entity_id + 1; child.type_id = 40; child.owner = 2;
    child.position = t::pad_attachment_position(content.pads.capture.front(), pad.position, pad.rotation).value();
    start.units.push_back(child);
    expect(t::standing_pad_children(content.pads, start.units) == std::vector<t::PadChild>{{pad.entity_id, child.entity_id}},
        "a finished structure at the attachment belongs to its pad");
    auto raised = start; raised.units.back().position.z = Fixed::from_raw(child.position.z.raw() + one / 10);
    auto turned = start; turned.units.back().rotation = {Fixed{}, Fixed{}, q(1), Fixed{}};
    auto unfinished = start; unfinished.units.back().type_id = 30;
    for (const auto& other : {raised, turned, unfinished})
        expect(t::standing_pad_children(content.pads, other.units).empty(), "another height, facing or type is no pad child");
    expect(session(start, content).pads().at(pad.entity_id).constructed == 0, "outside a campaign battle a setup links nothing");
}

// SCP-01: Lua Disable_Capture counts. While a point's counter is above zero it runs no capture service (no progress, no
// transfer); false takes one off and never goes below zero; the counter is checkpointed and hashed.
void test_script_capture_disable() {
    eawr::sim::InlineExecutor executor;
    // Each scenario lists (frame, disable?) commands against pad 3; the result is the pad owner and progress after `until`.
    struct Outcome { std::uint32_t owner; std::int64_t progress; std::vector<std::uint8_t> hash; };
    const auto run = [&](const std::vector<std::pair<std::uint64_t, bool>>& commands, const std::uint64_t until) -> Outcome {
        auto value = session();
        std::uint64_t sequence = 0;
        for (const auto& [frame, disable] : commands)
            expect(value.submit({{frame, 1, sequence++}, {3}, t::ScriptCaptureDisablePayload{disable}}).has_value(),
                "SCP-01: the command submits");
        steps(value, until, executor);
        const auto pad = value.pads().find(3);
        return {value.units().back().owner, pad == value.pads().end() ? -1 : pad->second.progress.raw(),
            value.canonical_state_bytes()};
    };
    const auto free_run = run({}, 90);
    expect(free_run.owner == 1, "SCP-01 fixture: an undisturbed neutral point is captured within 90 frames");
    const auto disabled = run({{0, true}}, 90);
    expect(disabled.owner != 1 && disabled.progress == 0, "SCP-01: a disabled point makes no capture progress");
    const auto restored = run({{0, true}, {20, false}}, 90);
    expect(restored.owner == 1, "SCP-01: false re-enables the point and the capture completes");
    const auto double_off = run({{0, true}, {1, true}, {20, false}}, 90);
    expect(double_off.owner != 1 && double_off.progress == 0, "SCP-01: two disables need two enables");
    const auto double_back = run({{0, true}, {1, true}, {20, false}, {30, false}}, 120);
    expect(double_back.owner == 1, "SCP-01: the second enable restores the service");
    const auto floored = run({{0, false}, {1, false}, {2, true}, {40, false}}, 120);
    expect(floored.owner == 1, "SCP-01: enables on a zero counter do not bank credit against a later disable");
    const auto noop = run({{0, false}}, 90);
    expect(noop.owner == 1 && noop.hash == free_run.hash, "SCP-01: enabling a point that is not disabled changes nothing, hash included");
    expect(disabled.hash != free_run.hash, "SCP-01: the counter is part of the canonical state");
    const auto replay = run({{0, true}}, 90);
    expect(replay.hash == disabled.hash, "SCP-01: the same commands give the same hash");

    // A mid-run checkpoint keeps the counter: the restored session matches byte for byte and stays disabled.
    auto value = session();
    expect(value.submit({{0, 1, 0}, {3}, t::ScriptCaptureDisablePayload{true}}).has_value(), "SCP-01: checkpoint fixture command submits");
    steps(value, 20, executor);
    const auto saved = value.save_checkpoint_state();
    expect(saved.has_value(), "SCP-01: a disabled point checkpoints");
    if (saved) {
        auto fresh = session();
        expect(fresh.load_checkpoint_state(saved.value()).has_value(), "SCP-01: the checkpoint restores");
        expect(fresh.canonical_state_bytes() == value.canonical_state_bytes(), "SCP-01: the checkpoint preserves canonical state");
        steps(fresh, 90, executor);
        expect(fresh.units().back().owner != 1, "SCP-01: a restored disabled point stays disabled");
    }
}

void test_respawn() {
    eawr::sim::InlineExecutor executor;
    for (const auto seconds : {38U, 45U, 80U}) {
        for (const bool completed : {false, true}) {
            auto content = rules();
            content.pads.capture.front().destroy_when_child_dies = true;
            content.pads.respawn = {{20, seconds * 30}};
            auto start = setup(); start.units.back().owner = 1;
            start.units.back().rotation = {Fixed{}, Fixed{}, q(1), Fixed{}};
            auto value = session(start, content);
            expect(value.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "respawn construction fixture");
            steps(value, completed ? 31 : 1, executor);
            const auto dead = completed ? value.pads().at(3).constructed : value.pads().at(3).under_construction;
            const auto death = value.completed_tick(); const auto due = death + seconds * 30;
            expect(value.submit({{death, 1, 1}, {dead}, t::DamagePayload{q(1000), t::attack_hull}}).has_value(),
                "child death delivers");
            steps(value, death + 1, executor);
            expect(value.pads().empty() && !value.durability_state(3) && !value.durability_state(dead)
                && value.ledgers()[0].credits == q(900), "WBP-27 UC/final death destroys stock pad without refund");
            steps(value, due, executor);
            expect(value.pads().empty(), "WBP-29 replacement absent before the due logical frame");
            steps(value, due + 1, executor);
            expect(value.pads().size() == 1, "WBP-29 deferred creation occurs at frame equal to deadline");
            const auto id = value.pads().begin()->first;
            const auto units = value.units();
            const auto pad = std::find_if(units.begin(), units.end(), [id](const auto& unit) { return unit.entity_id == id; });
            expect(pad != units.end() && id != 3 && pad->type_id == 20 && pad->owner == 4
                && pad->position == start.units.back().position && pad->rotation == start.units.back().rotation
                && value.pads().begin()->second.under_construction == 0 && value.pads().begin()->second.constructed == 0
                && value.pads().begin()->second.progress.raw() == 0,
                "WBP-29 neutral typed replacement keeps position/facing and no old child/capture state");
        }
    }
    auto content = rules(); content.pads.capture.front().destroy_when_child_dies = true;
    auto start = setup(); start.units.back().owner = 1;
    auto no_respawn = session(start, content);
    expect(no_respawn.submit({{0, 1, 0}, {3}, t::DamagePayload{q(1000), t::attack_hull}}).has_value(), "no-delay death");
    steps(no_respawn, 2500, executor);
    expect(no_respawn.pads().empty(), "WHZ-52 no authored positive delay schedules no replacement");
    content.pads.respawn = {{10, 2}, {20, 2}};
    const auto neutral = t::respawn_after_death(start.units.back(), content.pads);
    const auto ordinary = t::respawn_after_death(start.units.front(), content.pads);
    expect(neutral && neutral->owner == 4 && ordinary && ordinary->owner == 1,
        "WHZ-52 capture replacements neutralize, ordinary replacements retain the live owner");
    expect(!t::respawn_after_death(start.units.back(), content.pads, true), "WHZ-52 death clones never schedule");
    auto uncaptured = content.pads; uncaptured.capture.front().captures = false;
    const auto kept = t::respawn_after_death(start.units.back(), uncaptured);
    expect(kept && kept->owner == 1, "WHZ-52 a build pad that is no capture point comes back with its owner");
    auto direct = session(start, content);
    expect(direct.submit({{0, 1, 0}, {3}, t::DamagePayload{q(1000), t::attack_hull}}).has_value(), "direct capture-point death");
    steps(direct, 2, executor); expect(direct.pads().empty(), "direct death waits its rounded deadline");
    steps(direct, 3, executor); expect(direct.pads().size() == 1, "direct capture-point death respawns");
    auto cooldown = rules(); cooldown.pads.capture.front().rebuild_frames = 15;
    auto surviving = session(start, cooldown);
    expect(surviving.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value()
        && surviving.submit({{0, 1, 1}, {3}, t::DamagePayload{q(150)}}).has_value()
        && surviving.submit({{1, 1, 2}, {4}, t::DamagePayload{q(1000), t::attack_hull}}).has_value(), "surviving wounded pad cooldown fixture");
    steps(surviving, 1, executor);
    const auto reclaimed = surviving.step(executor);
    expect(reclaimed && std::any_of(reclaimed.value().snapshot->events().begin(), reclaimed.value().snapshot->events().end(),
        [](const auto& event) { return event.kind == t::EventKind::pad_captured && event.unit == 3
            && event.sequence == 1 && event.player == 4; }), "WNO-23 child-death reclamation notifies previous owner");
    expect(surviving.durability_state(3)->hull == q(150) && surviving.durability_state(3)->shields == Fixed{},
        "WNO-42 surviving unshielded pad keeps its wounded fraction");
    expect(surviving.units().back().owner == 4 && surviving.pads().at(3).cooldown_until == 16
        && t::pad_cooldown_progress(surviving.pads().at(3), 1).raw() == 0
        && t::pad_cooldown_progress(surviving.pads().at(3), 16) == q(1)
        && t::pad_cooldown_progress({}, 1) == q(1), "WBP-28 neutral surviving pad, authored cooldown and clamped progress");
}
class FailingIncomeExecutor final : public eawr::sim::PartitionExecutor {
public:
    std::size_t worker_count() const noexcept override { return 1; }
    eawr::core::Result<void> execute(const std::size_t count,
        const std::function<void(std::size_t)>& run) const override {
        for (std::size_t slot = 0; slot < count; ++slot) run(slot);
        return eawr::core::Result<void>::success();
    }
    eawr::core::Result<void> execute_phase(const std::string_view name, const std::size_t count,
        const std::function<void(std::size_t)>& run) const override {
        if (name == "income-sources") return eawr::core::Result<void>::failure(eawr::core::Diagnostic{});
        return execute(count, run);
    }
};
void test_bulk_child_death_work() {
    constexpr std::uint32_t count = 128;
    for (const bool completed : {false, true}) {
        auto start = setup();
        start.units.clear();
        for (std::uint32_t index = 0; index < count; ++index) {
            start.units.push_back({index + 1U, 20, 1, at(static_cast<std::int64_t>(index) * 250),
                m::identity_quat(), {}});
        }
        auto content = rules();
        content.players.front().credits = q(100000);
        content.pads.capture.front().destroy_when_child_dies = true;
        content.pads.respawn = {{20, 5}};
        std::string hash;
        std::uint64_t work = 0;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto value = session(start, content);
            value.scramble_storage_for_testing();
            for (std::uint32_t index = 0; index < count; ++index) {
                expect(value.submit({{0, 1, index}, {index + 1U}, t::PadBuildPayload{30}}).has_value(),
                    "bulk pad construction command accepts");
            }
            steps(value, completed ? 31 : 1, executor);
            std::vector<eawr::sim::EntityId> children;
            for (const auto& [id, pad] : value.pads()) {
                static_cast<void>(id);
                children.push_back(completed ? pad.constructed : pad.under_construction);
            }
            expect(children.size() == count, "bulk fixture holds every requested child");
            expect(value.submit({{value.completed_tick(), 1, count}, children,
                t::DamagePayload{q(1000), t::attack_hull}}).has_value(), "bulk child damage accepts");
            expect(value.step(executor).has_value(), "bulk child death frame succeeds");
            const auto measured = value.tick_work().pad_death_membership_work;
            expect(value.pads().empty() && value.units().empty(), "bulk child death destroys all stock parents");
            // 128 queries with at most log2(128)+2 comparisons each. This deterministic
            // budget excludes sort work and rejects a scan of 128 removals for each pad.
            expect(measured >= count && measured <= count * 10U,
                "WBP-27 bulk parent membership stays within logarithmic work per pad");
            if (workers == 1) { hash = value.state_sha256(); work = measured; }
            else expect(value.state_sha256() == hash && measured == work,
                "bulk deaths and measured commit work match 1/2/4/8 workers");
        }
    }
}
void test_respawn_rollback() {
    auto content = rules(); content.income = {{40, q(1), {}}}; content.pads.respawn = {{20, 2}};
    auto start = setup(); start.units.push_back({4, 40, 2, at(800), m::identity_quat(), {}});
    auto retry = session(start, content); auto baseline = session(start, content);
    const t::PlayerCommand death{{0, 1, 0}, {3}, t::DamagePayload{q(1000), t::attack_hull}};
    expect(retry.submit(death).has_value() && baseline.submit(death).has_value(), "respawn rollback death fixture");
    const auto before = retry.state_sha256();
    expect(!retry.step(FailingIncomeExecutor{}) && retry.state_sha256() == before && retry.pads().contains(3),
        "failed income phase rolls back deferred scheduling and parent death");
    eawr::sim::InlineExecutor executor;
    steps(retry, 5, executor); steps(baseline, 5, executor);
    expect(retry.state_sha256() == baseline.state_sha256() && retry.pads().size() == 1,
        "respawn retry creates exactly one replacement with the baseline stable ID");
}
void test_modifier_rollback() {
    eawr::sim::InlineExecutor executor;
    auto retry = session(modifier_setup(), modifier_rules());
    auto baseline = session(modifier_setup(), modifier_rules());
    const t::PlayerCommand buy{{0, 1, 0}, {10}, t::BuyPayload{90}};
    expect(retry.submit(buy).has_value() && baseline.submit(buy).has_value(), "modifier rollback requests deliver");
    steps(retry, 4, executor); steps(baseline, 4, executor);
    const auto due = std::max(retry.completed_tick(), retry.ledgers()[0].completed.front().income_modifiers.front().next_scan_frame);
    steps(retry, due, executor); steps(baseline, due, executor);
    const auto spawned = retry.stage_spawn({0, 40, 3, at(1500), m::identity_quat(), {}});
    const auto baseline_spawned = baseline.stage_spawn({0, 40, 3, at(1500), m::identity_quat(), {}});
    expect(spawned && baseline_spawned && spawned.value() == baseline_spawned.value(), "rollback discovers the same new source ID");
    const auto before = retry.state_sha256();
    expect(!retry.step(FailingIncomeExecutor{}) && retry.state_sha256() == before,
        "failed income payment rolls back the preceding due scan's attachments and deadline");
    steps(retry, due + 2, executor); steps(baseline, due + 2, executor);
    expect(retry.state_sha256() == baseline.state_sha256(), "modifier retry matches an uninterrupted scan and payment");

    auto overflow = session(modifier_setup(), modifier_rules());
    expect(overflow.submit({{0, 1, 0}, {10}, t::BuyPayload{90}}).has_value(), "overflow fixture activates its modifier");
    steps(overflow, 4, executor);
    const auto grant = Fixed::from_raw(std::numeric_limits<std::int64_t>::max()
        - overflow.ledgers()[0].credits.raw() - q(1).raw());
    expect(overflow.submit({{4, 1, 1}, {}, t::CreditGrantPayload{grant}}).has_value(), "overflow fixture records a checked positive credit grant");
    const auto overflow_before = overflow.state_sha256();
    expect(!overflow.step(executor) && overflow.state_sha256() == overflow_before && overflow.completed_tick() == 4,
        "ledger addition overflow fails atomically instead of wrapping credits");
}
void test_determinism() {
    auto start = setup();
    start.units.back().owner = 1;
    auto content = rules();
    content.income = {{40, q(1), {}}};
    content.pads.capture.front().destroy_when_child_dies = true;
    content.pads.respawn = {{20, 7}};
    auto baseline = session(start, content);
    expect(baseline.submit({{0, 1, 0}, {3}, t::PadBuildPayload{30}}).has_value(), "record build command");
    expect(baseline.submit({{35, 1, 1}, {5}, t::DamagePayload{q(1000), t::attack_hull}}).has_value(), "record mine and pad death");
    eawr::sim::InlineExecutor inline_executor;
    std::vector<std::string> hashes;
    while (baseline.completed_tick() < 55) {
        expect(baseline.step(inline_executor).has_value(), "baseline logical frame succeeds");
        hashes.push_back(baseline.state_sha256());
    }
    const auto bytes = t::write_replay(baseline.record());
    expect(static_cast<bool>(bytes), "pad replay writes");
    const auto replay = t::parse_replay(bytes.value());
    expect(static_cast<bool>(replay) && replay.value() == baseline.record(), "opcode 13 round trip");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto replayed = t::TacticalSession::from_replay(replay.value(), {}, durability(), {}, {}, {}, {}, {}, content).value();
        replayed.scramble_storage_for_testing();
        while (replayed.completed_tick() < 55) {
            expect(replayed.step(executor).has_value(), "worker logical frame succeeds");
            expect(replayed.state_sha256() == hashes[replayed.completed_tick() - 1], "per-frame 1/2/4/8 worker equality");
        }
        expect(replayed.canonical_state_bytes() == baseline.canonical_state_bytes(), "1/2/4/8 worker and storage equality");
    }
    auto no_pads = rules();
    no_pads.pads = {};
    const auto ordinary = session(start, no_pads).canonical_state_bytes();
    const std::array<std::uint8_t, 4> tag{'P', 'A', 'D', 'S'};
    expect(std::search(ordinary.begin(), ordinary.end(), tag.begin(), tag.end()) == ordinary.end(),
        "empty pads omit PADS state extension");
}
}
int main() {
    test_captured_pad_reveals_for_build();
    test_transfer_boundary();
    test_transfer_state();
    test_capture();
    test_capture_countdown();
    test_script_capture_disable();
    test_capture_time_ledger();
    test_ship_class_capture();
    test_capture_allocations();
    test_legacy_queue();
    test_captured_producer();
    test_created_pads();
    test_construction();
    test_complete_structure();
    test_instant_build_structure();
    test_mine_income();
    test_event_income_streams();
    test_sourced_hit_starts_no_stream();
    test_modifier_reduction();
    test_modifier_service();
    test_modifier_determinism();
    test_modifier_removal();
    test_modifier_rollback();
    test_sale();
    test_ai_sale_credits();
    test_sale_victory();
    test_respawn();
    test_script_despawn_pad_child();
    test_standing_pad_children();
    test_occupied_respawn();
    test_bulk_child_death_work();
    test_respawn_rollback();
    test_determinism();
    return failures == 0 ? 0 : 1;
}
