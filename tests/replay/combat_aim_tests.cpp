#include "combat_support.hpp"
#include "../../src/sim/tactical/combat_internal.hpp"
#include "../../src/sim/tactical/combat_algorithms.hpp"
#include "../../src/units/unit_turret_frame.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace combat_test_support {

void test_hardpoint_min_range() {
    namespace detail = tactical::detail;
    detail::CombatWorld world;
    const std::vector<tactical::Player> owners{{1, 1, 1, tactical::player_flag_commandable},
        {2, 2, 2, tactical::player_flag_commandable}};
    const std::vector<tactical::SnapshotPlayer> relationships{{1, 1, false}, {2, 2, false}};
    world.players = owners; world.relationships = relationships; world.seed = 777; world.frame = 11;
    tactical::CombatProfile source, victim;
    victim.hardpoints.push_back({0, at(0, 0), true});
    auto gun = ion();
    gun.min_range = units(100);
    gun.cone_width = gun.cone_height = units(360);
    gun.fire_a = at(20, 0); gun.fire_b = at(40, 0);
    source.weapons = {gun};
    tactical::CombatState state;
    state.attack_target = 2; state.direct = true;
    state.weapons.resize(1); state.weapons.front().pulses_left = 2;
    detail::CombatUnit self, target;
    self.id = 1; self.owner = self.team = 1; self.profile = &source; self.combat = &state;
    self.position = at(10, 0);
    self.transform = math::to_matrix(math::identity_quat(), self.position).value();
    target.id = 2; target.owner = target.team = 2; target.visible_to = 1; target.profile = &victim;
    const auto attempt = [&](const Fixed x, const bool expected) {
        target.position = target.previous_position = {x, {}, units(80)};
        target.transform = math::to_matrix(math::identity_quat(), target.position).value();
        world.units = {self, target};
        tactical::CombatRandom random(world.seed, world.frame, 1, 0);
        detail::combat_detail::UnitCombat service(world, world.units.front());
        expect(service.attempt(0, 2, random) == expected, "WWP-20: inclusive planar minimum gates each attempt");
        expect(random.draws() == (expected ? 1U : 0U), "WWP-20: minimum rejection precedes muzzle draws");
    };
    attempt(Fixed::from_raw(units(140).raw() - 1), false);
    attempt(units(140), true);
    attempt(Fixed::from_raw(units(140).raw() + 1), true);
    // The aim point is the selected hardpoint, rather than the target centre or a muzzle endpoint.
    victim.hardpoints.front().position = at(-20, 0);
    attempt(units(150), false);
    victim.hardpoints.front().position = at(20, 0);
    attempt(units(130), true);
    victim.hardpoints.front().position = {};
    source.weapons.front().min_range = {};
    attempt(units(80), true);
    source.weapons.front().min_range = units(-100);
    attempt(units(80), true);
    tactical::TargetFootprint footprint;
    footprint.radius = units(200);
    target.footprint = &footprint;
    source.weapons.front().min_range = units(100);
    attempt(units(130), false); // Target radius cannot relax the lower bound.
    source.weapons.front().range = units(50);
    attempt(units(140), true); // Radius still extends the upper bound beyond nominal range.

    auto content = table();
    auto& weapon = content.profiles.front().weapons.front();
    weapon.min_range = units(300);
    const auto initial = setup({unit(1, shooter_type, 1, at(0, 0)),
        unit(2, bomber_type, 2, at(200, 0)), unit(3, shooter_type, 1, at(-200, 0))});
    std::vector<std::string> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto value = session(initial, content);
        expect(static_cast<bool>(value.submit({{0, 1, 1}, {1, 3}, tactical::AttackPayload{2}})),
            "WWP-20: minimum-range session accepts direct orders");
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        unsigned near_shots = 0, far_shots = 0;
        for (unsigned tick = 0; tick < 150; ++tick) {
            const auto step = value.step(executor);
            expect(static_cast<bool>(step), "WWP-20: minimum-range partitioned session succeeds");
            if (!step) return;
            hashes.push_back(step.value().state_sha256 + step.value().snapshot->sha256());
            for (const auto& event : step.value().snapshot->combat_events()) {
                if (event.kind != tactical::CombatEventKind::weapon_fired) continue;
                if (event.shooter == 1) ++near_shots;
                if (event.shooter == 3) ++far_shots;
            }
        }
        expect(near_shots == 0 && far_shots > 0, "WWP-20: only the hardpoint outside minimum range fires");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "WWP-20: nonzero minimum is identical on 1/2/4/8 workers");
    }
}

void test_randomized_fire_bones() {
    namespace detail = tactical::detail;
    detail::CombatWorld world;
    const std::vector<tactical::Player> owners{{1, 1, 1, tactical::player_flag_commandable},
        {2, 2, 2, tactical::player_flag_commandable}};
    const std::vector<tactical::SnapshotPlayer> relationships{{1, 1, false}, {2, 2, false}};
    world.players = owners; world.relationships = relationships; world.seed = 777; world.frame = 11;
    tactical::CombatProfile source, victim;
    // An aimed hardpoint bypasses the earlier R-10 aim search, reaching the late cone gate.
    victim.hardpoints.push_back({0, at(0, 0), true});
    auto gun = ion();
    gun.cone_width = gun.cone_height = units(360);
    gun.randomize_between_fire_bones = true;
    gun.fire_a = at(-8, 2, -4); gun.fire_b = at(9, -7, 6);
    source.weapons = {gun};
    tactical::CombatState state;
    state.attack_target = 2; state.direct = true;
    state.weapons.resize(1); state.weapons[0].pulses_left = 2;
    detail::CombatUnit self, target;
    self.id = 1; self.owner = self.team = 1; self.profile = &source; self.combat = &state;
    // A 90-degree world rotation makes the X/Y draw-order error observable.
    self.transform = math::identity_matrix();
    self.transform.rows[0] = {Fixed{}, units(-1), Fixed{}, units(20)};
    self.transform.rows[1] = {units(1), Fixed{}, Fixed{}, units(30)};
    target.id = 2; target.owner = target.team = 2; target.visible_to = 1; target.profile = &victim;
    target.position = target.previous_position = at(200, 30);
    target.transform = math::to_matrix(math::identity_quat(), target.position).value();
    world.units = {self, target};
    expect(tactical::WeaponProfile{}.randomize_between_fire_bones, "WWP-22: profile default is randomized");
    for (const bool reversed : {false, true}) {
        source.weapons[0] = gun;
        if (reversed) std::swap(source.weapons[0].fire_a, source.weapons[0].fire_b);
        const auto step = detail::step_combat(world, world.units.front());
        expect(step && step.value().events.size() == 1, "WWP-22: a randomized hardpoint fires");
        if (!step || step.value().events.empty()) return;
        const auto a = math::transform_point(self.transform, gun.fire_a).value();
        const auto b = math::transform_point(self.transform, gun.fire_b).value();
        tactical::CombatRandom expected(world.seed, world.frame, 1, 0);
        const auto axis = [&](const Fixed low, const Fixed high) {
            const auto fraction = Fixed::from_ratio(expected.uniform(0, 32767), 32767).value();
            return math::add(low, math::multiply(math::subtract(high, low).value(), fraction).value()).value();
        };
        const auto x = axis(std::min(a.x, b.x), std::max(a.x, b.x));
        const auto y = axis(std::min(a.y, b.y), std::max(a.y, b.y));
        const auto z = axis(std::min(a.z, b.z), std::max(a.z, b.z));
        expect(step.value().events.front().origin == math::Vec3{x, y, z},
            "WWP-22: world box uses ordered X/Y/Z draws, including reversed endpoints");
        expect(step.value().events.front().origin != a && step.value().events.front().origin != b,
            "WWP-22: sampling can leave both endpoint positions");
    }
    const auto draws = [&](const bool randomized, const bool second, const bool equal,
                           const bool outside, const bool reject_cone) {
        source.weapons[0] = gun;
        auto& weapon = source.weapons[0];
        weapon.randomize_between_fire_bones = randomized; weapon.has_fire_b = second;
        if (equal) weapon.fire_b = weapon.fire_a;
        if (outside) weapon.range = units(1);
        if (reject_cone) weapon.cone_width = weapon.cone_height = Fixed{};
        tactical::CombatRandom random(world.seed, world.frame, 1, 0);
        detail::combat_detail::UnitCombat service(world, world.units.front());
        const bool fired = service.attempt(0, 2, random);
        expect(fired == (!outside && !reject_cone), "WWP-22: early range and late cone gates retain admission");
        return random.draws();
    };
    expect(draws(true, true, false, false, false) == 3, "WWP-22: one sample uses three draws");
    expect(draws(true, true, true, false, false) == 3, "WWP-22: coincident endpoints still use three draws");
    expect(draws(false, true, false, false, false) == 1, "WWP-22: explicit false retains one endpoint draw");
    expect(draws(true, false, false, false, false) == 0, "WWP-22: absent B keeps A without draws");
    expect(draws(false, false, false, false, false) == 0, "WWP-22: false without B keeps A without draws");
    expect(draws(true, true, false, true, false) == 0, "WWP-22: range rejection precedes muzzle draws");
    expect(draws(true, true, false, false, true) == 3, "WWP-22: late cone rejection follows muzzle draws");
    victim.hardpoints.clear();
    expect(draws(true, true, false, false, true) == 0,
        "WWP-19/R-10: no acceptable aim point rejects before muzzle selection");
    victim.hardpoints.push_back({0, at(0, 0), true});
    source.weapons[0] = gun;
    state.weapons[0].pulses_left = 1;
    const auto recharged = detail::step_combat(world, world.units.front());
    tactical::CombatRandom recharge_random(world.seed, world.frame, 1, 0);
    for (unsigned axis = 0; axis < 3; ++axis) static_cast<void>(recharge_random.uniform(0, 32767));
    const auto hundredths = recharge_random.uniform(gun.min_recharge_hundredths, gun.max_recharge_hundredths);
    expect(recharged && recharged.value().state.weapons[0].countdown == hundredths * 30U / 100U,
        "WWP-22: burst recharge follows the three muzzle draws on the existing key");
    state.weapons[0].pulses_left = 2;
    source.weapons[0].randomize_between_fire_bones = false;
    const auto endpoint = detail::step_combat(world, world.units.front());
    tactical::CombatRandom endpoint_random(world.seed, world.frame, 1, 0);
    const auto selected = endpoint_random.uniform(0, 99) >= 50U ? gun.fire_b : gun.fire_a;
    expect(endpoint && endpoint.value().events.size() == 1
        && endpoint.value().events.front().origin == math::transform_point(self.transform, selected).value(),
        "WWP-22: explicit false retains the original endpoint and transform bytes");

    // Multiple pulses and entities exercise the partitioned session and ordered commits.
    auto content = table();
    auto& weapon = content.profiles.front().weapons.front();
    weapon = gun; weapon.pulse_delay_frames = 1;
    weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 1;
    const auto initial = setup({unit(1, shooter_type, 1, at(0, 0)),
        unit(2, bomber_type, 2, at(200, 0)), unit(3, shooter_type, 1, at(0, 20))});
    std::vector<std::string> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto value = session(initial, content);
        expect(static_cast<bool>(value.submit({{0, 1, 1}, {1, 3}, tactical::AttackPayload{2}})),
            "WWP-22: randomized pulse fixture receives an order");
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        std::vector<math::Vec3> origins;
        for (unsigned tick = 0; tick < 24; ++tick) {
            const auto step = value.step(executor);
            expect(static_cast<bool>(step), "WWP-22: partitioned pulse step succeeds");
            if (!step) return;
            hashes.push_back(step.value().state_sha256 + step.value().snapshot->sha256());
            for (const auto& event : step.value().snapshot->combat_events())
                if (event.shooter == 1 && event.kind == tactical::CombatEventKind::weapon_fired)
                    origins.push_back(event.origin);
        }
        expect(origins.size() > 2 && origins[0] != origins[1], "WWP-22: each pulse takes a fresh sample");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "WWP-22: randomized fire is identical on 1/2/4/8 workers");
    }
}

void test_zero_cone() {
    // W-07: an unauthored (zero) Fire_Cone_Width/Height on a fixed hardpoint accepts only a point
    // exactly dead ahead of the weapon midpoint, as FoC's half-width comparison does.
    auto zero = table();
    zero.profiles[0].weapons[0].cone_width = Fixed{};
    zero.profiles[0].weapons[0].cone_height = Fixed{};
    auto ahead = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(300, 0), true)}), zero);
    const auto shots = run(ahead, 150);
    expect(std::any_of(shots.begin(), shots.end(), [](const Shot& shot) {
        return shot.kind == tactical::CombatEventKind::weapon_fired && shot.target == 2;
    }), "zero cone: a target dead ahead is fired at");
    auto off_axis = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(300, 20), true)}), zero);
    expect(run(off_axis, 150).empty(), "zero cone: a target off the axis is never fired at");
    auto behind = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(-300, 0), true)}), zero);
    expect(run(behind, 150).empty(), "zero cone: a target behind is never fired at");
}

void test_fire_bone_cone() {
    // W-07 (#361): a fixed hardpoint's cone opens along Fire_Bone_A's x axis, not the unit's.
    const auto fired_at = [](const std::vector<Shot>& shots, const eawr::sim::EntityId target) {
        return std::any_of(shots.begin(), shots.end(), [&](const Shot& shot) {
            return shot.kind == tactical::CombatEventKind::weapon_fired && shot.target == target;
        });
    };
    auto aft = table();
    aft.profiles[0].weapons[0].fire_axes = std::array<math::Vec3, 3>{at(-1, 0), at(0, -1), at(0, 0, 1)};
    auto astern = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(-300, 0), true)}), aft);
    expect(fired_at(run(astern, 150), 2), "an aft-facing fire bone fires at a target astern");
    auto ahead = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(300, 0), true)}), aft);
    expect(run(ahead, 150).empty(), "an aft-facing fire bone does not fire ahead");
    // A port broadside (x toward +Y) with FoC's 175-degree side cone reaches aft of the beam, not dead astern.
    auto broadside = table();
    broadside.profiles[0].weapons[0].cone_width = units(175);
    broadside.profiles[0].weapons[0].fire_axes =
        std::array<math::Vec3, 3>{at(0, 1), at(-1, 0), at(0, 0, 1)};
    auto quarter = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(-300, 50), true)}),
        broadside);
    expect(fired_at(run(quarter, 150), 2), "a 175-degree broadside fires at a target on its quarter");
    auto dead_astern = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(-300, 0), true)}),
        broadside);
    expect(run(dead_astern, 150).empty(), "a 175-degree broadside does not reach dead astern");
}

void test_launcher_cone() {
    // W-07, W-12 (#516): a missile or torpedo hardpoint passes the same cone test as a laser. The
    // Acclamator's torpedo launcher (130 x 130 along the bow) reaches 65 degrees either side of
    // the bow and never its beam; the Empire station's missile battery (360 x 360) reaches every
    // direction. Targets 300 units from the weapon midpoint (5, 0).
    const auto shoot = [](const std::int64_t width, const math::Vec3 at_point) {
        auto launcher = table();
        launcher.profiles[0].weapons[0].cone_width = units(width);
        launcher.profiles[0].weapons[0].cone_height = units(width);
        launcher.profiles[0].weapons[0].fire_axes = std::array<math::Vec3, 3>{at(1, 0), at(0, 1), at(0, 0, 1)};
        auto value =
            session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at_point, true)}), launcher);
        const auto shots = run(value, 150);
        return std::any_of(shots.begin(), shots.end(), [](const Shot& shot) {
            return shot.kind == tactical::CombatEventKind::weapon_fired && shot.target == 2;
        });
    };
    expect(shoot(130, at(155, 260)), "a 130-degree launcher fires 60 degrees off the bow");
    expect(!shoot(130, at(108, 282)), "a 130-degree launcher does not fire 70 degrees off the bow");
    expect(!shoot(130, at(5, 300)), "a 130-degree launcher does not fire on the beam");
    expect(!shoot(130, at(-295, 0)), "a 130-degree launcher does not fire astern");
    expect(shoot(360, at(5, 300)), "a 360-degree battery fires on the beam");
    expect(shoot(360, at(-295, 0)), "a 360-degree battery fires astern");
    expect(shoot(180, at(5, 300)), "a 180-degree battery reaches its beam");

    // W-07, WAD-37: asymmetric cones keep yaw and pitch independent, also on SPECIAL.
    // Positions are relative to the midpoint (5, 0); the 30/60-degree pairs are rounded.
    for (const bool special : {false, true}) {
        const auto asymmetric = [&](const math::Vec3 position) {
            auto content = table();
            auto& gun = content.profiles.front().weapons.front();
            gun.special = special;
            gun.cone_width = units(special ? 40 : 130);
            gun.cone_height = units(special ? 180 : 30);
            gun.fire_axes = std::array<math::Vec3, 3>{at(1, 0), at(0, 1), at(0, 0, 1)};
            gun.shot.emplace(); gun.shot->speed = units(25); gun.shot->damage = units(1);
            auto value = session(setup({unit(1, shooter_type, 1, at(0, 0)),
                unit(2, bomber_type, 2, position, true)}), content);
            expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})),
                "asymmetric cone receives a directed attack");
            const auto events = run(value, 150);
            return std::any_of(events.begin(), events.end(), [](const Shot& shot) {
                return shot.kind == tactical::CombatEventKind::weapon_fired && shot.shooter == 1;
            });
        };
        expect(asymmetric(at(305, 0)), "asymmetric cone fires forward");
        expect(asymmetric(at(265, 150)) == !special, "asymmetric cone at horizontal 30 degrees");
        expect(asymmetric(at(155, 260)) == !special, "asymmetric cone at horizontal 60 degrees");
        expect(!asymmetric(at(5, 300)), "asymmetric cone rejects horizontal 90 degrees");
        expect(asymmetric(at(265, 0, 150)) == special, "asymmetric cone at vertical 30 degrees");
        expect(asymmetric(at(155, 0, 260)) == special, "asymmetric cone at vertical 60 degrees");
        expect(asymmetric(at(5, 0, 300)) == special, "asymmetric cone at vertical 90 degrees");
    }
}

// WDF-14 (#712): a turreted gun reaches for the held squadron's container too, and points at a craft of it.
void test_object_turret_squadron_reach() {
    tactical::detail::CombatWorld world;
    const std::vector<tactical::Player> owners{{1, 1, 1, tactical::player_flag_commandable},
        {2, 2, 2, tactical::player_flag_commandable}};
    const std::vector<tactical::SnapshotPlayer> relationships{{1, 1, false}, {2, 2, false}};
    world.players = owners;
    world.relationships = relationships;
    tactical::CombatProfile source, victim;
    source.max_attack_distance = units(100);
    auto weapon = ion();
    weapon.hardpoint = tactical::object_weapon;
    weapon.pulse_count = 1;
    weapon.cone_width = weapon.cone_height = units(360);
    weapon.object_turret_required = true;
    auto& turret = weapon.object_turret.emplace();
    turret.axes = {at(1, 0), at(0, 1), at(0, 0, 1)};
    turret.speed = units(10);
    turret.yaw_extent = units(360);
    turret.pitch_extent = units(90);
    weapon.muzzles = {at(0, 0)};
    source.weapons = {weapon};
    const auto fires = [&](const std::int64_t squadron, const std::int64_t craft) {
        auto state = tactical::initial_combat(source, 1, 0, 1);
        state.attack_target = 20; state.direct = true;
        state.weapons[0].countdown = 0;
        state.weapons[0].pulses_left = 1;
        tactical::detail::CombatUnit self, container, member;
        self.id = 1; self.owner = self.team = 1; self.profile = &source; self.combat = &state;
        self.transform = math::identity_matrix();
        container.id = 20; container.owner = container.team = 2; container.visible_to = 1;
        container.position = container.previous_position = at(squadron, 0);
        container.transform = math::to_matrix(math::identity_quat(), container.position).value();
        member = container; member.id = 21; member.profile = &victim;
        member.position = member.previous_position = at(craft, 0);
        member.transform = math::to_matrix(math::identity_quat(), member.position).value();
        world.units = {self, container, member};
        world.teams = {{20, {21}}};
        ++world.frame;
        const auto step = tactical::detail::step_combat(world, world.units.front());
        expect(static_cast<bool>(step), "WDF-14: turret step against a squadron succeeds");
        if (!step) return false;
        const auto& events = step.value().events;
        expect(events.empty() || events.front().target == 21, "WWP-49: the turreted gun fires at a craft of the squadron");
        expect(events.empty() != step.value().state.weapons[0].turret->ready, "UA-05: readiness admits the shot");
        return !events.empty();
    };
    expect(fires(100, 130), "WDF-14: a turret is ready while the squadron is in reach although its nearest craft is not");
    expect(!fires(130, 90), "WDF-14: a turret holds while the squadron is out of reach although a craft of it is in range");
    source.min_attack_distance = units(50);
    expect(!fires(49, 90) && fires(50, 40), "WDF-14: a turret's minimum attack distance runs to the squadron too");
}

void test_object_turret() {
    tactical::detail::CombatWorld world;
    const std::vector<tactical::Player> owners{{1, 1, 1, tactical::player_flag_commandable},
        {2, 2, 2, tactical::player_flag_commandable}};
    const std::vector<tactical::SnapshotPlayer> relationships{{1, 1, false}, {2, 2, false}};
    world.players = owners;
    world.relationships = relationships;
    tactical::CombatProfile source, victim;
    source.max_attack_distance = units(1000);
    auto weapon = ion();
    weapon.hardpoint = tactical::object_weapon;
    weapon.pulse_count = 1;
    weapon.cone_width = weapon.cone_height = units(360);
    weapon.object_turret_required = true;
    auto& profile = weapon.object_turret.emplace();
    profile.axes = {at(1, 0), at(0, 1), at(0, 0, 1)};
    profile.speed = Fixed::from_raw(7 * one / 2);
    profile.yaw_extent = units(360);
    profile.pitch_extent = units(90);
    weapon.muzzles = {at(10, 0)};
    source.weapons = {weapon};
    auto state = tactical::initial_combat(source, 1, 0, 1);
    state.attack_target = 2;
    state.direct = true;
    tactical::detail::CombatUnit self, target;
    self.id = 1; self.owner = self.team = 1; self.profile = &source; self.combat = &state;
    self.transform = math::identity_matrix();
    target.id = 2; target.owner = target.team = 2; target.visible_to = 1; target.profile = &victim;
    target.position = target.previous_position = at(0, 200, 200);
    target.transform = math::to_matrix(math::identity_quat(), target.position).value();
    world.units = {self, target};
    const auto point = [&]() {
        state.attack_target = 2; state.direct = true;
        state.weapons[0].countdown = 0;
        state.weapons[0].pulses_left = 1;
        ++world.frame;
        auto result = tactical::detail::step_combat(world, world.units.front());
        expect(static_cast<bool>(result), "UA-05: ordinary turret step succeeds");
        if (result) state = result.value().state;
        return result;
    };
    const auto first = point();
    expect(first && first.value().events.empty() && state.weapons[0].turret->yaw == profile.speed
        && state.weapons[0].turret->pitch == Fixed::from_raw(-profile.speed.raw())
        && !state.weapons[0].turret->ready, "UA-05: simultaneous rate-limited yaw/pitch gates shots");
    for (unsigned count = 1; count < 25; ++count) {
        const auto step = point();
        expect(step && step.value().events.empty(), "UA-05: no firing before yaw has reached its target");
    }
    const auto ready = point();
    expect(ready && !ready.value().events.empty() && state.weapons[0].turret->ready
        && state.weapons[0].turret->target == 2 && state.weapons[0].turret->yaw == units(90),
        "UA-05: the 26th pointing call reaches 90 degrees and releases firing");
    if (ready && !ready.value().events.empty()) {
        const auto& origin = ready.value().events.front().origin;
        expect(std::llabs(origin.x.raw()) < one / 100 && origin.y.raw() > 7 * one && origin.z.raw() > 7 * one,
            "UA-05: no-barrel pitch and yaw rotate the firing muzzle together");
    }
    state.weapons[0].turret->yaw = units(179); state.weapons[0].turret->pitch = {};
    world.units.back().position = at(-200, -3);
    static_cast<void>(point());
    expect(state.weapons[0].turret->yaw.raw() < -179 * one && state.weapons[0].turret->ready, "UA-05: yaw crosses the wrap by the shortest step");
    source.weapons[0].object_turret->yaw_extent = units(45);
    state.weapons[0].turret->yaw = {};
    world.units.back().position = at(0, 200);
    const auto outside = point();
    expect(outside && outside.value().events.empty() && state.weapons[0].turret->yaw.raw() == 0 && !state.weapons[0].turret->ready,
        "UA-05: an out-of-extent target is rejected without clamping toward it");
    source.weapons[0].object_turret->yaw_extent = units(360);
    source.weapons[0].object_turret->pitch_extent = units(10);
    world.units.back().position = at(200, 0, 200);
    const auto high = point();
    expect(high && high.value().events.empty() && !state.weapons[0].turret->ready, "UA-05: pitch extent also gates firing");
    source.weapons[0].object_turret->xy_only = true;
    expect(point() && state.weapons[0].turret->ready, "UA-05: XY-only turrets omit the pitch admission and pose");
    source.weapons[0].object_turret.reset();
    const auto absent = point();
    expect(absent && absent.value().events.empty() && !state.weapons[0].turret->ready, "UA-05: missing required bone profile cannot fire");
    source.weapons[0] = weapon;
    state = tactical::initial_combat(source, 1, 0, 1);
    state.attack_target = 2; state.direct = true;
    state.weapons[0].countdown = 100;
    world.units.back().position = at(0, 200);
    const auto delayed = tactical::detail::step_combat(world, world.units.front());
    expect(delayed && delayed.value().state.weapons[0].turret->yaw == profile.speed
        && delayed.value().state.weapons[0].countdown == 99 && delayed.value().events.empty(),
        "UA-05: targeting advances during recharge without releasing a shot");
    world.units.back().position = at(5000, 0);
    state.weapons[0].turret->yaw = units(14);
    const auto distant = tactical::detail::step_combat(world, world.units.front());
    expect(distant && distant.value().state.weapons[0].turret->yaw == units(14)
        && !distant.value().state.weapons[0].turret->ready,
        "FC-60: retained range loss holds a nonzero pose without pointing");
    if (distant) state = distant.value().state;
    for (const auto frame : {100U, 161U, 1000U}) {
        world.frame = frame;
        const auto held = tactical::detail::step_combat(world, world.units.front());
        expect(held && held.value().state.weapons[0].turret->yaw == units(14)
            && held.value().state.weapons[0].turret->target == 2
            && !held.value().state.weapons[0].turret->rest_started_frame
            && !held.value().state.weapons[0].turret->returning_to_rest,
            "FC-60: retained out-of-range target starts no idle timer even after the default hold duration");
        if (held) state = held.value().state;
    }
    world.units.back().position = at(0, 200);
    const auto reentered = point();
    expect(reentered && state.weapons[0].turret->yaw == Fixed::from_raw(35 * one / 2)
        && state.weapons[0].turret->target == 2 && !state.weapons[0].turret->rest_started_frame,
        "FC-60: re-entry resumes tracking from the held angle");
    source.min_attack_distance = units(300);
    world.units.back().position = at(0, 200);
    const auto too_near = tactical::detail::step_combat(world, world.units.front());
    expect(too_near && too_near.value().state.weapons[0].turret->yaw == Fixed::from_raw(35 * one / 2)
        && !too_near.value().state.weapons[0].turret->ready, "FS-33: minimum distance excludes pointing");
    source.min_attack_distance = {};
    source.weapons[0].object_turret_rest_delay = Fixed::from_raw(one / 30);
    state = tactical::initial_combat(source, 1, 0, 1);
    state.weapons[0].turret->yaw = units(14);
    world.frame = 100;
    const auto idle_step = [&]() {
        auto step = tactical::detail::step_combat(world, world.units.front());
        expect(static_cast<bool>(step), "FC-61: idle step succeeds");
        if (step) state = step.value().state;
    };
    idle_step();
    expect(state.weapons[0].turret->yaw == units(14) && state.weapons[0].turret->rest_started_frame == 100,
        "FSC-54: target loss holds pose and starts the idle delay");
    ++world.frame; idle_step();
    expect(state.weapons[0].turret->yaw == units(14), "FSC-54: equality with the idle delay holds");
    ++world.frame; idle_step();
    expect(state.weapons[0].turret->yaw == Fixed::from_raw(21 * one / 2), "FSC-54: strict expiry releases one rest step");
    for (unsigned tick = 0; tick < 3; ++tick) { ++world.frame; idle_step(); }
    expect(state.weapons[0].turret->yaw.raw() == 0 && !state.weapons[0].turret->returning_to_rest,
        "FC-61: subsequent calls reach rest without overshoot");
    state.weapons[0].turret->yaw = units(14);
    ++world.frame; idle_step();
    world.units.back().position = at(0, 200);
    static_cast<void>(point());
    expect(!state.weapons[0].turret->rest_started_frame && !state.weapons[0].turret->returning_to_rest,
        "FC-60: reacquisition cancels the idle hold");
    source.weapons[0] = weapon; // FC-61/EFSB-06: default two-second idle hold.
    state = tactical::initial_combat(source, 1, 0, 1);
    state.weapons[0].turret->yaw = units(14);
    world.frame = 200; idle_step();
    world.frame = 260; idle_step();
    expect(state.weapons[0].turret->yaw == units(14), "FC-61: stock default holds through exactly two seconds");
    ++world.frame; idle_step();
    expect(state.weapons[0].turret->yaw == Fixed::from_raw(21 * one / 2),
        "FC-61: stock default returns on the first admitted turn after two seconds");
    // FC-61, BP-01: with the power back the return to rest waits for the power-up clip; aiming does not.
    source.weapons[0].object_turret_power_up_frames = 39;
    state = tactical::initial_combat(source, 1, 0, 1);
    state.weapons[0].turret->yaw = units(14);
    world.units.front().unpowered = true;
    for (unsigned tick = 0; tick < 100; ++tick) { ++world.frame; idle_step(); }
    expect(state.weapons[0].turret->yaw == units(14) && state.weapons[0].turret->power_up_left == 39
        && !state.weapons[0].turret->returning_to_rest, "FC-61: without base power the turret holds and no rest delay starts");
    world.units.front().unpowered = false;
    const auto off = state;
    for (unsigned tick = 0; tick < 39; ++tick) {
        ++world.frame; idle_step();
        expect(!state.weapons[0].turret->returning_to_rest, "FC-61: no rest delay starts while the power-up clip runs");
    }
    ++world.frame; idle_step();
    expect(state.weapons[0].turret->rest_started_frame == world.frame && state.weapons[0].turret->yaw == units(14),
        "FC-61: the rest delay starts once the clip stands on its last shown frame");
    state = off;
    static_cast<void>(point());
    expect(state.weapons[0].turret->yaw == Fixed::from_raw(35 * one / 2) && state.weapons[0].turret->power_up_left == 38,
        "BP-01: the gun turns to a target while the power-up clip runs");
    source.weapons[0].object_turret_power_up_frames = 0;
    auto cases = table();
    cases.profiles.back().weapons = {weapon};
    const auto initial = setup({unit(1, gunship_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(0, 200, 200))});
    for (const bool xy_only : {false, true}) for (const bool barrel : {false, true}) {
        auto variant = cases;
        auto& turret_profile = *variant.profiles.back().weapons.front().object_turret;
        turret_profile.xy_only = xy_only;
        turret_profile.barrel = barrel;
        turret_profile.barrel_axes = turret_profile.axes;
        auto value = session(initial, variant);
        const eawr::platform::ThreadWorkerAdapter executor(1);
        for (unsigned tick = 0; tick < 20; ++tick) {
            const auto step = value.step(executor);
            expect(static_cast<bool>(step), "UA-05: static turret-profile variant steps");
            if (!step) return;
            const auto& instance = step.value().snapshot->instances().front();
            expect(instance.object_turret && instance.object_turret_xy_only == xy_only
                && instance.object_turret_barrel == barrel,
                "UA-05: snapshot carries the same validated XY-only and barrel admission as the sim");
            if (xy_only) expect(instance.object_turret->pitch.raw() == 0,
                "UA-05: XY-only picture flags correspond to omitted simulated pitch");
        }
    }
    auto original = session(initial, cases);
    expect(static_cast<bool>(original.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})),
        "OTUR: tracking order is recorded");
    std::vector<std::string> recorded_hashes;
    std::vector<tactical::WeaponState::TurretState> recorded_turrets;
    std::vector<std::string> recorded_snapshots;
    const eawr::platform::ThreadWorkerAdapter replay_executor(1);
    for (unsigned tick = 0; tick < 120; ++tick) {
        const auto step = original.step(replay_executor);
        expect(static_cast<bool>(step), "OTUR: original replay steps");
        if (!step) return;
        recorded_hashes.push_back(step.value().state_sha256);
        recorded_snapshots.push_back(step.value().snapshot->sha256());
        recorded_turrets.push_back(*step.value().snapshot->instances().front().object_turret);
    }
    // The order takes its target in tick 1, with no scan due yet (FC-06); the turret turns from then on.
    expect(recorded_turrets[2].yaw.raw() != 0 && recorded_turrets.back().ready,
        "OTUR: round-trip covers moving nonzero angles and firing readiness");
    const auto recording = original.record();
    const auto encoded = tactical::write_replay(recording);
    expect(static_cast<bool>(encoded), "OTUR: replay encodes");
    if (!encoded) return;
    const auto decoded = tactical::parse_replay(encoded.value());
    expect(decoded && decoded.value() == recording, "OTUR: replay encode/decode round-trips");
    if (!decoded) return;
    auto replayed = tactical::TacticalSession::from_replay(decoded.value(), sensors(), {}, {}, std::nullopt, cases);
    expect(static_cast<bool>(replayed), "OTUR: decoded replay creates the same session");
    if (!replayed) return;
    for (unsigned tick = 0; tick < 120; ++tick) {
        const auto step = replayed.value().step(replay_executor);
        expect(step && step.value().state_sha256 == recorded_hashes[tick]
            && step.value().snapshot->sha256() == recorded_snapshots[tick]
            && step.value().snapshot->instances().front().object_turret == recorded_turrets[tick],
            "OTUR: decoded replay reproduces canonical state, snapshot and every turret field at each tick");
        if (!step) return;
    }
    std::vector<std::string> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto value = session(setup({unit(1, gunship_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(0, 200, 200))}), cases);
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        bool published = false;
        for (unsigned tick = 0; tick < 120; ++tick) {
            auto result = value.step(executor);
            expect(static_cast<bool>(result), "UA-05: partitioned turret session steps");
            if (!result) break;
            hashes.push_back(result.value().state_sha256);
            for (const auto& instance : result.value().snapshot->instances()) {
                if (instance.entity_id == 1 && instance.object_turret) {
                    published = published || (instance.object_turret->target == 2 && instance.object_turret->yaw.raw() != 0);
                }
            }
        }
        expect(published, "UA-05: snapshot publishes the ordinary target and moving angles");
        if (reference.empty()) reference = std::move(hashes);
        else expect(reference == hashes, "UA-05: ordinary turret canonical state equals on 1/2/4/8 workers");
    }
}

// FC-61, BP-01: a battle in which a turret loses its power and its target and gets the power back, saved at each stage.
void test_object_turret_power_up() {
    constexpr std::uint64_t off = 40, kill = 50, on = 80, end = 200;
    constexpr std::uint32_t clip = 39;
    auto guns = table();
    auto weapon = ion();
    weapon.hardpoint = tactical::object_weapon;
    weapon.pulse_count = 1;
    weapon.cone_width = weapon.cone_height = units(360);
    weapon.object_turret_required = true;
    auto& turret = weapon.object_turret.emplace();
    turret.axes = {at(1, 0), at(0, 1), at(0, 0, 1)};
    turret.speed = Fixed::from_raw(7 * one / 2);
    turret.yaw_extent = units(360);
    turret.pitch_extent = units(90);
    weapon.muzzles = {at(10, 0)};
    weapon.object_turret_power_up_frames = clip;
    for (auto& profile : guns.profiles) if (profile.type_id == gunship_type) profile.weapons = {weapon};
    tactical::DurabilityTable health;
    for (const auto type : {bomber_type, transport_type, gunship_type}) {
        tactical::DurabilityProfile profile;
        profile.type_id = type;
        profile.max_hull = units(1000000);
        profile.requires_base_power = type == gunship_type;
        profile.provides_base_power = type == transport_type;
        health.profiles.push_back(profile);
    }
    const auto create = [&] {
        auto created = tactical::TacticalSession::create(setup({unit(1, gunship_type, 1, at(0, 0)),
            unit(2, bomber_type, 2, at(0, 200)), unit(3, transport_type, 1, at(-500, 0))}), sensors(2000), health, {}, std::nullopt, guns);
        expect(static_cast<bool>(created), "FC-61: the power-up session is created");
        return std::move(created).value();
    };
    std::vector<std::string> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto value = create();
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        std::optional<std::uint64_t> powered, resting;
        const auto submit = [&](const std::uint64_t tick, const tactical::PlayerId player, const std::uint32_t sequence,
            const eawr::sim::EntityId id, const tactical::CommandPayload& payload) {
            expect(static_cast<bool>(value.submit({{tick, player, sequence}, {id}, payload})), "FC-61: a command is submitted");
        };
        for (std::uint64_t tick = 0; tick < end; ++tick) {
            if (tick == 0) submit(tick, 1, 0, 1, tactical::AttackPayload{2});
            if (tick == off) submit(tick, 1, 1, 3, tactical::ScriptChangeOwnerPayload{2});
            if (tick == kill) submit(tick, 2, 0, 2, tactical::DamagePayload{units(2000000), tactical::hull_target});
            if (tick == on) submit(tick, 2, 1, 3, tactical::ScriptChangeOwnerPayload{1});
            const auto stepped = value.step(executor);
            expect(static_cast<bool>(stepped), "FC-61: the power-up session steps");
            if (!stepped) return;
            hashes.push_back(stepped.value().state_sha256);
            const auto& instance = stepped.value().snapshot->instances().front();
            const auto& gun = *instance.object_turret;
            if (tick >= on && gun.power_up_left != clip && !powered) powered = tick; // the first turret turn with power
            if (tick > off + 1 && gun.returning_to_rest && !resting) resting = tick;
            if (tick == kill + 10) expect(instance.unpowered && gun.power_up_left == clip && gun.yaw.raw() != 0,
                "FC-61: a turned gun without power holds its pose and owes the whole clip");
            if (tick == 20 || tick == kill + 10 || tick == on + 10) {
                const auto saved = value.save_checkpoint_state();
                expect(static_cast<bool>(saved), "FC-61: a checkpoint saves");
                if (!saved) return;
                const auto& bytes = saved.value();
                const auto domain = bytes[0] | bytes[1] << 8 | bytes[2] << 16 | bytes[3] << 24;
                expect((((domain - 38) & 2097152) != 0) == (tick != 20), "FC-61: only a waiting turret selects the wider turret record");
                auto reserved = bytes;
                reserved[2] = static_cast<std::uint8_t>(reserved[2] | 16U);
                expect(!create().load_checkpoint_state(reserved), "FC-61: the reserved domain bit is refused");
                auto fresh = create();
                expect(fresh.load_checkpoint_state(bytes).has_value()
                    && fresh.canonical_state_bytes() == value.canonical_state_bytes(), "FC-61: the checkpoint restores the wait");
                value = std::move(fresh);
            }
        }
        expect(powered && resting && *resting == *powered + clip,
            "FC-61: the rest delay starts one power-up clip after the power is back");
        if (reference.empty()) reference = std::move(hashes);
        else expect(reference == hashes, "FC-61: the power-up wait is equal on 1/2/4/8 workers");
    }
}

void test_hardpoint_turret() {
    tactical::detail::CombatWorld world;
    const std::vector<tactical::Player> owners{{1, 1, 1, tactical::player_flag_commandable},
        {2, 2, 2, tactical::player_flag_commandable}};
    const std::vector<tactical::SnapshotPlayer> relationships{{1, 1, false}, {2, 2, false}};
    world.players = owners; world.relationships = relationships;
    tactical::CombatProfile source, victim;
    auto gun = ion();
    gun.fire_a = at(0, -10); gun.has_fire_b = false;
    gun.cone_width = units(20); gun.cone_height = units(1);
    gun.pulse_count = 1; gun.manual_turret_required = true;
    auto& authored = gun.manual_turret.emplace();
    authored.axes = {at(0, -1), at(1, 0), at(0, 0, 1)};
    authored.coordinate_axes = {at(1, 0), at(0, 1), at(0, 0, 1)};
    authored.speed = units(5); authored.yaw_extent = units(180); authored.pitch_extent = units(30);
    auto validation = table();
    validation.profiles.front().weapons = {gun};
    expect(static_cast<bool>(tactical::validate_combat(validation)),
        "HPT-C01: an ordinary turret with its mechanical flag is valid");
    validation.profiles.front().weapons.front().manual_turret_required = false;
    expect(static_cast<bool>(tactical::validate_combat(validation)),
        "inert turret geometry without either mechanical flag is legal");
    // Retail keeps weapons in a growable list: the old 255-per-type cap is gone (our bound is 65535).
    validation.profiles.front().weapons.assign(300, gun);
    expect(static_cast<bool>(tactical::validate_combat(validation)), "a type with 300 weapons is valid");
    validation.profiles.front().weapons.assign(tactical::max_weapons_per_type, gun);
    expect(static_cast<bool>(tactical::validate_combat(validation)), "a type at the weapon bound is valid");
    validation.profiles.front().weapons.assign(tactical::max_weapons_per_type + 1, gun);
    expect(!tactical::validate_combat(validation), "a type above the weapon bound is refused");
    validation.profiles.front().weapons = {gun};
    auto inert = table();
    inert.profiles.front().weapons.front().manual_turret = authored;
    auto ordinary = table();
    const auto fixture = setup({unit(1, shooter_type, 1, at(0, 0)),
        unit(2, bomber_type, 2, at(300, 0), true)});
    const eawr::platform::ThreadWorkerAdapter executor(1);
    auto inert_session = session(fixture, inert);
    auto ordinary_session = session(fixture, ordinary);
    bool fired = false;
    for (unsigned tick = 0; tick < 150; ++tick) {
        const auto left = inert_session.step(executor);
        const auto right = ordinary_session.step(executor);
        expect(left && right, "inert turret and ordinary weapon sessions step");
        if (!left || !right) break;
        expect(left.value().state_sha256 == right.value().state_sha256
            && left.value().snapshot->sha256() == right.value().snapshot->sha256(),
            "inert turret preserves ordinary firing, canonical state and snapshots");
        for (const auto& event : left.value().snapshot->combat_events())
            fired = fired || event.kind == tactical::CombatEventKind::weapon_fired;
    }
    expect(fired, "weapon with inert authored turret fires as an ordinary weapon");
    auto mechanical = table();
    mechanical.profiles.front().weapons = {gun};
    {
        tactical::DurabilityTable hull;
        auto& host = hull.profiles.emplace_back();
        host.type_id = shooter_type;
        host.max_hull = units(1000);
        expect(!tactical::TacticalSession::create(fixture, sensors(), hull, {}, std::nullopt, mechanical),
            "HPT-C06: a durable space turret cannot bypass a missing hardpoint");
        auto& part = host.hardpoints.emplace_back();
        part.role = tactical::HardpointRole::weapon;
        part.destroyable = true;
        part.max_health = units(100);
        auto wrong_slot = mechanical;
        wrong_slot.profiles.front().weapons.front().hardpoint = 1;
        expect(!tactical::TacticalSession::create(fixture, sensors(), hull, {}, std::nullopt, wrong_slot),
            "HPT-C06: an out-of-range space turret slot is refused even with another live part");
        auto bound = tactical::TacticalSession::create(fixture, sensors(), hull, {}, std::nullopt, mechanical);
        expect(static_cast<bool>(bound), "HPT-C06: space turret binds to its weapon part");
        if (bound) {
            const auto published = [&](const bool available) {
                const auto snapshot = bound.value().snapshot();
                const auto instances_rows = snapshot->instances(); // named: clang -Wdangling-gsl
                const auto& views = instances_rows.front().hardpoint_turrets;
                return views.size() == 1 && views.front().available == available;
            };
            expect(published(true) && bound.value().submit({{0, 1, 0}, {1}, tactical::DamagePayload{units(100), 0}})
                && bound.value().step(executor) && published(false),
                "HPT-C06: destroying the weapon part disables the published space turret");
            const auto unbound = session(fixture, mechanical).save_checkpoint_state();
            expect(unbound && !bound.value().load_checkpoint_state(unbound.value()),
                "HPT-C06: a restore cannot drop the turret's bound durability state");
        }
    }
    auto sheared = mechanical;
    auto& frame = *sheared.profiles.front().weapons.front().manual_turret;
    for (auto* axes : {&frame.coordinate_axes, &frame.axes}) {
        const auto& x = (*axes)[0];
        auto& y = (*axes)[1];
        y = {Fixed::from_raw(y.x.raw() + x.x.raw() / 1024),
            Fixed::from_raw(y.y.raw() + x.y.raw() / 1024),
            Fixed::from_raw(y.z.raw() + x.z.raw() / 1024)};
        y = math::normalize(y).value();
        const auto corrected = eawr::units::detail::condition_turret_frame(*axes);
        expect(corrected && corrected.value(), "HPT-09: second-band frame is conditioned");
    }
    expect(frame == *mechanical.profiles.front().weapons.front().manual_turret,
        "HPT-09: invented sheared frame recovers the same axes and authored angles");
    auto corrected_session = session(fixture, sheared);
    auto mechanical_session = session(fixture, mechanical);
    {
        const auto saved = mechanical_session.save_checkpoint_state();
        auto fixed = session(fixture, ordinary);
        expect(saved && !fixed.load_checkpoint_state(saved.value()),
            "HPT-C07: a fixed gun refuses turret state even when the weapon count matches");
    }
    // Give both side-facing turrets the same directed target so they turn and fire.
    for (auto* live : {&corrected_session, &mechanical_session})
        expect(static_cast<bool>(live->submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})),
            "HPT-09: matched directed attack queues for both turret sessions");
    fired = false;
    for (unsigned tick = 0; tick < 150; ++tick) {
        const auto left = corrected_session.step(executor);
        const auto right = mechanical_session.step(executor);
        expect(left && right, "HPT-09: corrected and orthonormal turret sessions step");
        if (!left || !right) break;
        expect(left.value().state_sha256 == right.value().state_sha256
            && left.value().snapshot->sha256() == right.value().snapshot->sha256(),
            "HPT-09: corrected turret aims/fires with identical directions, state and snapshot hashes");
        for (const auto& event : left.value().snapshot->combat_events())
            fired = fired || event.kind == tactical::CombatEventKind::weapon_fired;
    }
    expect(fired, "HPT-09: corrected ordinary turret fires");
    auto within_tolerance = authored.coordinate_axes;
    within_tolerance[1].x = Fixed::from_raw(tactical::frame_tolerance_raw / 2);
    within_tolerance[1] = math::normalize(within_tolerance[1]).value();
    const auto unchanged = within_tolerance;
    const auto preserved = eawr::units::detail::condition_turret_frame(within_tolerance);
    expect(preserved && !preserved.value() && within_tolerance == unchanged,
        "HPT-09: original tolerance band is retained byte-for-byte");
    auto malformed = inert;
    malformed.profiles.front().weapons.front().manual_turret->axes = {};
    expect(!tactical::validate_combat(malformed), "inert turret still rejects invalid axes");
    malformed = inert;
    malformed.profiles.front().weapons.front().manual_turret->coordinate_pivot.x = units(tactical::max_combat_distance + 1);
    expect(!tactical::validate_combat(malformed), "inert turret still rejects out-of-bounds geometry");
    validation.profiles.front().weapons.front().requires_manual_target = true;
    expect(static_cast<bool>(tactical::validate_combat(validation)),
        "HPT-C01: manual-only turret geometry retains its existing admission");
    source.weapons = {gun};
    auto state = tactical::initial_combat(source, 1, 0, 1);
    state.attack_target = 2; state.direct = true;
    tactical::detail::CombatUnit self, target;
    self.id = 1; self.owner = self.team = 1; self.profile = &source; self.combat = &state;
    self.transform = math::identity_matrix();
    target.id = 2; target.owner = target.team = 2; target.visible_to = 1; target.profile = &victim;
    target.position = target.previous_position = at(300, 0);
    target.transform = math::to_matrix(math::identity_quat(), target.position).value();
    world.units = {self, target};
    const auto step = [&]() {
        ++world.frame;
        state.weapons[0].countdown = 0; state.weapons[0].pulses_left = 1;
        auto result = tactical::detail::step_combat(world, world.units.front());
        expect(static_cast<bool>(result), "HPT-C01: ordinary hardpoint step succeeds");
        if (result) state = result.value().state;
        return result;
    };
    auto first = step();
    expect(first && first.value().events.empty() && state.weapons[0].manual->yaw == units(10),
        "HPT-C01: old pose gates the shot; authored speed advances yaw through two steps");
    for (unsigned tick = 1; tick < 8; ++tick) {
        auto result = step();
        if (tick < 7) expect(result && result.value().events.empty(), "HPT-C01: unaligned turret holds fire");
    }
    expect(state.weapons[0].manual->yaw == units(80), "HPT-C01: ordinary yaw is rate limited per admitted tick");
    const auto cone = step();
    expect(cone && !cone.value().events.empty() && cone.value().events.back().origin.x.raw() > 0,
        "HPT-C02: full-width cone fires before exact alignment, using the posed muzzle");
    for (const int extent : {800, 999}) {
        auto wide = mechanical;
        auto& weapon = wide.profiles.front().weapons.front();
        weapon.manual_turret->yaw_extent = units(extent);
        weapon.manual_turret->pitch_extent = units(extent);
        expect(static_cast<bool>(tactical::validate_combat(wide)),
            "HPT-10: ordinary multi-turn runtime profile validates");
        auto wide_session = session(fixture, wide);
        expect(static_cast<bool>(wide_session.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})),
            "HPT-10: ordinary multi-turn session creates and admits a directed attack");
        expect(static_cast<bool>(wide_session.step(executor)), "HPT-10: multi-turn session steps");
        weapon.requires_manual_target = true;
        expect(!tactical::validate_combat(wide), "HPT-10: manual multi-turn runtime profile refuses");
        source.weapons[0].manual_turret->yaw_extent = units(extent);
        source.weapons[0].manual_turret->pitch_extent = units(extent);
        source.weapons[0].manual_turret->offset = at(0, 13, 13);
        const auto aimed = step();
        expect(aimed && !aimed.value().events.empty()
            && state.weapons[0].manual->desired_yaw == units(90)
            && state.weapons[0].manual->desired_pitch == Fixed{},
            "HPT-10: multi-turn extents admit fire and retain wrapped desire without clamp or offset");
    }
    source.weapons[0].manual_turret->offset = {};
    source.weapons[0].manual_turret->pitch_extent = units(30);
    source.weapons[0].manual_turret->yaw_extent = units(45);
    const auto outside = step();
    expect(outside && outside.value().events.empty() && state.weapons[0].manual->desired_yaw == units(45),
        "HPT-C03: out-of-arc directed target never fires and desire clamps");
    source.weapons[0].manual_turret->yaw_extent = units(180);
    source.weapons[0].manual_turret->offset.z = units(13);
    (void)step();
    expect(state.weapons[0].manual->desired_yaw == units(90), "HPT-C04: 180-degree extent omits offset/clamp");
    source.weapons[0].manual_turret->yaw_extent = {};
    (void)step();
    expect(state.weapons[0].manual->desired_yaw == units(90), "HPT-C04: zero extent does not clamp desire");
    source.weapons[0].manual_turret->yaw_extent = units(-1);
    (void)step();
    expect(state.weapons[0].manual->desired_yaw == units(90), "HPT-C04: negative extent does not clamp desire");
    source.weapons[0].manual_turret->yaw_extent = units(180);
    state.direct = false; state.attack_target = 0;
    state.weapons[0].manual->target = 0; state.weapons[0].opportunity.target = 0;
    source.weapons[0].opportunity_when_idle = false;
    (void)step();
    expect(state.weapons[0].manual->desired_yaw == units(13), "HPT-C04: no reference returns toward offset");
    source.weapons[0].manual_turret->offset = at(0, 270, 270);
    (void)step();
    expect(state.weapons[0].manual->desired_yaw == units(270)
        && state.weapons[0].manual->desired_pitch == units(270),
        "HPT-C04: no-reference offsets retain authored values before the asymmetric stepping rule");
    source.weapons[0].manual_turret->offset = at(0, 0, 13);
    state.weapons[0].manual->target = 2;
    (void)step();
    expect(state.weapons[0].manual->desired_yaw == units(90), "HPT-C05: retained last-fired reference supplies aim");
    auto other = target;
    other.id = 3; other.position = other.previous_position = at(0, 300);
    other.transform = math::to_matrix(math::identity_quat(), other.position).value();
    world.units.push_back(other);
    state.direct = true; state.attack_target = 2;
    state.weapons[0].opportunity.target = 3;
    state.weapons[0].countdown = 50;
    source.weapons[0].manual_turret->yaw_extent = units(45);
    auto fallback = tactical::detail::step_combat(world, world.units.front());
    expect(fallback && fallback.value().state.weapons[0].manual->desired_yaw == units(58),
        "HPT-C05: last-fired reference replaces opportunity after directed arc rejection");
    state.weapons[0].manual->target = 0;
    auto opportunity = tactical::detail::step_combat(world, world.units.front());
    expect(opportunity && opportunity.value().state.weapons[0].manual->desired_yaw == units(-32),
        "HPT-C05: opportunity reference supplies clamped desire without a last-fired reference");
    state.direct = false; state.attack_target = 0;
    source.weapons[0].manual_turret->yaw_extent = units(180);
    state.weapons[0].manual->target = 0;
    state.weapons[0].opportunity.target = 2;
    state.weapons[0].countdown = 50;
    auto held = tactical::detail::step_combat(world, world.units.front());
    expect(held && held.value().state.weapons[0].manual->desired_yaw == units(90),
        "HPT-C05: opportunity reference supplies aim during weapon recharge");
    for (const int extent : {180, 800, 999}) {
        source.weapons[0].manual_turret->yaw_extent = units(extent);
        source.weapons[0].manual_turret->pitch_extent = units(extent);
        state.weapons[0].manual->yaw = units(179);
        state.weapons[0].manual->desired_yaw = units(-179);
        source.weapons[0].manual_turret->offset.z = units(-179);
        state.weapons[0].opportunity.target = 0;
        auto wrapped = tactical::detail::step_combat(world, world.units.front());
        expect(wrapped && wrapped.value().state.weapons[0].manual->yaw == units(179),
            "HPT-C04/HPT-10: linear and wrapped residual yaw steps cancel with multi-turn extents too");
    }
    tactical::DurabilityProfile durability;
    durability.hardpoints.push_back({});
    durability.hardpoints[0].max_health = units(100);
    durability.hardpoints[0].destroyable = true;
    tactical::DurabilityState health;
    health.hardpoints.push_back({});
    world.units[0].durability_profile = &durability; world.units[0].durability = &health;
    const auto destroyed = tactical::detail::step_combat(world, world.units.front());
    expect(destroyed && destroyed.value().state.weapons[0].manual->yaw == state.weapons[0].manual->yaw,
        "HPT-C06: destroyed turret freezes mechanical state");
    world.units[0].durability_profile = nullptr; world.units[0].durability = nullptr;
    source.weapons[0].manual_turret.reset();
    expect(step().value().events.empty(), "HPT-C06: required missing bone profile cannot fire");

    // A multi-capital fixture exercises authoritative state, snapshots, checkpoints and worker partitioning.
    auto content = table();
    auto& shooter = content.profiles.front();
    gun.min_recharge_hundredths = gun.max_recharge_hundredths = 100;
    gun.opportunity_when_idle = gun.opportunity_when_targeting = false;
    shooter.weapons.assign(12, gun);
    for (std::uint32_t index = 0; index < shooter.weapons.size(); ++index) shooter.weapons[index].hardpoint = index;
    std::vector<tactical::UnitState> units_in;
    for (unsigned id = 1; id <= 4; ++id) units_in.push_back(unit(id, shooter_type, 1, at(0, static_cast<int>(id) * 10)));
    units_in.push_back(unit(20, bomber_type, 2, at(300, 0)));
    std::vector<std::string> hashes;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        auto live = session(setup(units_in), content);
        expect(static_cast<bool>(live.submit({{0, 1, 0}, {1, 2, 3, 4}, tactical::AttackPayload{20}})),
            "HPT-C07: capital fixture accepts ordinary attack");
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        for (unsigned tick = 0; tick < 8; ++tick) expect(static_cast<bool>(live.step(pool)), "HPT-C07: turret session steps");
        const auto& pose = live.snapshot()->instances().front();
        expect(pose.manual_weapons.empty() && pose.hardpoint_turrets.size() == 12 && pose.hardpoint_turrets.front().yaw.raw() != 0,
            "HPT-C07: ordinary poses publish separately from commandable manual guns");
        const auto saved = live.save_checkpoint_state();
        auto fresh = tactical::TacticalSession::from_replay(live.record(), sensors(), {}, {}, std::nullopt, content);
        expect(saved && fresh, "HPT-C07: checkpoint and replay session create");
        if (!saved || !fresh) return;
        auto restored = std::move(fresh.value());
        expect(static_cast<bool>(restored.load_checkpoint_state(saved.value())), "HPT-C07: turret checkpoint loads");
        expect(restored.canonical_state_bytes() == live.canonical_state_bytes(), "HPT-C07: checkpoint retains angles/references");
        for (unsigned tick = 0; tick < 12; ++tick) {
            const auto a = live.step(pool), b = restored.step(pool);
            expect(a && b && a.value().state_sha256 == b.value().state_sha256, "HPT-C07: restored continuation equals live");
            if (!a) return;
            if (workers == 1) hashes.push_back(a.value().state_sha256);
            else expect(hashes[tick] == a.value().state_sha256, "HPT-C07: 1/2/4/8 worker hashes equal");
        }
    }
}

void test_fire_bone_pole() {
    // W-07 (#384): a point on the fire bone's z axis has no planar part; FoC's facing gives it yaw 0
    // and pitch 90 degrees instead of an undefined atan2 (research WA-14). A frame like
    // Corellian_Gunboat's HP_Corellian_Gunship_04 (z horizontal); the target sits on +z from the
    // weapon midpoint (5, 0, 0).
    const auto fired_at = [](const std::vector<Shot>& shots, const eawr::sim::EntityId target) {
        return std::any_of(shots.begin(), shots.end(), [&](const Shot& shot) {
            return shot.kind == tactical::CombatEventKind::weapon_fired && shot.target == target;
        });
    };
    auto gunboat = table();
    gunboat.profiles[0].weapons[0].fire_axes = std::array<math::Vec3, 3>{at(1, 0), at(0, 0, -1), at(0, 1)};
    // run() also fails the case when a step fails (EAWR-SIM-0310 before the fix).
    auto narrow = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(5, 300), true)}), gunboat);
    expect(run(narrow, 150).empty(), "the pole's 90-degree pitch is outside a 45-degree cone height");
    auto tall = gunboat;
    tall.profiles[0].weapons[0].cone_height = units(180);
    auto upright = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(5, 300), true)}), tall);
    expect(fired_at(run(upright, 150), 2), "the pole is inside a 180-degree cone height (yaw 0, pitch 90)");
    auto below = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(5, -300), true)}), tall);
    expect(fired_at(run(below, 150), 2), "the opposite pole is inside a 180-degree cone height");
    // The weapon midpoint itself: yaw and pitch 0, inside any cone.
    auto midpoint = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(5, 0), true)}), gunboat);
    expect(fired_at(run(midpoint, 150), 2), "a target at the weapon midpoint is pointable");
}

// W-09 (#388): an object weapon with turret extents (a TIE's 20 degrees of yaw, 40 of pitch) fires
// only at an aim point within them about the unit's facing, each compared whole.
void test_object_weapon_cone() {
    const auto fired_at = [](const std::vector<Shot>& shots, const eawr::sim::EntityId target) {
        return std::any_of(shots.begin(), shots.end(), [&](const Shot& shot) {
            return shot.kind == tactical::CombatEventKind::weapon_fired && shot.target == target;
        });
    };
    auto turret = table();
    turret.profiles[4].weapons[0].cone_width = units(20);
    turret.profiles[4].weapons[0].cone_height = units(40);
    const auto shoot = [&](const math::Vec3 at_point) {
        auto value = session(setup({unit(1, gunship_type, 1, at(0, 0)), unit(2, bomber_type, 2, at_point, true)}), turret);
        return fired_at(run(value, 150), 2);
    };
    expect(shoot(at(300, 80)), "W-09: 15 degrees of yaw is inside a 20-degree extent (compared whole)");
    expect(!shoot(at(300, 150)), "W-09: 27 degrees of yaw is outside a 20-degree extent");
    expect(shoot(at(300, 0, 200)), "W-09: 34 degrees of pitch is inside a 40-degree extent");
    expect(!shoot(at(300, 0, 300)), "W-09: 45 degrees of pitch is outside a 40-degree extent");
    expect(!shoot(at(-300, 0)), "W-09: a craft does not fire at a target behind it");
    auto open = session(setup({unit(1, gunship_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(-300, 0), true)}));
    expect(fired_at(run(open, 150), 2), "W-09: an object weapon without extents fires in any direction");
}

// WDP-01..05 (#7840): a weapon bone a SPOILER_LOCK clip has moved is where the shot leaves, and a hardpoint whose
// fire bone is parked beyond its range does not fire until the clip brings the bone in. The parked bone is the bind
// point (the model's rest pose); the clip frames come from the unit's deploy state, held at the last frame.
void test_deploy_pose_weapon_bones() {
    const auto frames_per_tick = Fixed::from_raw(one);
    // The state machine: the clip shows its start frame plus the frames elapsed, held at the last playable frame.
    tactical::DeployPoseClip clip;
    clip.frames = 50;
    clip.frames_per_tick = frames_per_tick;
    expect(tactical::deploy_pose_frame(clip, {true, 100, 0}, 100) == 0 && tactical::deploy_pose_frame(clip, {true, 100, 0}, 107) == 7
        && tactical::deploy_pose_frame(clip, {true, 100, 3}, 107) == 10 && tactical::deploy_pose_frame(clip, {true, 100, 0}, 5000) == 49,
        "WDP-03: start frame plus elapsed clip frames, held at the last playable frame");
    clip.frames_per_tick = Fixed::from_raw(one / 2);
    expect(tactical::deploy_pose_frame(clip, {true, 100, 0}, 110) == 5, "WDP-03: a slower clip advances half a frame per logical frame");
    tactical::DeployPoseTable machine;
    machine.deploy.frames = machine.undeploy.frames = 50;
    machine.deploy.frames_per_tick = machine.undeploy.frames_per_tick = frames_per_tick;
    const auto first = tactical::deploy_pose_switch(machine, std::nullopt, true, 40);
    expect(first.on && first.since == 40 && first.start_frame == 0, "WDP-03: the first switch starts the clip at its first frame");
    const auto back = tactical::deploy_pose_switch(machine, first, false, 50);
    expect(!back.on && back.since == 50 && back.start_frame == 39, "WDP-03: switching back mirrors the running clip's remaining frames (50 - 10 - 1)");
    const auto done = tactical::deploy_pose_switch(machine, tactical::DeployPoseState{true, 40, 0}, false, 400);
    expect(done.start_frame == 0, "WDP-03: a finished clip switches back from the end");

    tactical::detail::CombatWorld world;
    const std::vector<tactical::Player> owners{{1, 1, 1, tactical::player_flag_commandable},
        {2, 2, 2, tactical::player_flag_commandable}};
    const std::vector<tactical::SnapshotPlayer> relationships{{1, 1, false}, {2, 2, false}};
    world.players = owners;
    world.relationships = relationships;
    world.seed = 31;
    const auto parked = at(0, 5000);
    const auto hull = at(5, 0);
    const auto pose = [&](const math::Vec3 point, const bool object) {
        tactical::WeaponBonePose result;
        result.fire_a = result.fire_b = object ? math::Vec3{} : point;
        if (object) result.muzzles = {point};
        return result;
    };
    // The clip steps the bone in at frame 10 on DEPLOY and out again at frame 1 on UNDEPLOY, like a parked-bone barrage.
    const auto table_for = [&](const bool object) {
        tactical::DeployPoseTable result;
        result.deploy.frames = result.undeploy.frames = 50;
        result.deploy.frames_per_tick = result.undeploy.frames_per_tick = frames_per_tick;
        result.deploy.segments = {{0, {pose(parked, object)}}, {10, {pose(hull, object)}}};
        result.undeploy.segments = {{0, {pose(hull, object)}}, {1, {pose(parked, object)}}};
        return result;
    };
    tactical::CombatProfile target_profile;
    tactical::detail::CombatUnit target;
    target.id = 2;
    target.owner = target.team = 2;
    target.visible_to = 1;
    target.position = target.previous_position = at(300, 0);
    target.transform = math::to_matrix(math::identity_quat(), target.position).value();
    target.profile = &target_profile;
    for (const bool object : {false, true}) {
        tactical::CombatProfile shooter_profile;
        shooter_profile.max_attack_distance = units(1000);
        auto weapon = ion();
        weapon.has_fire_b = false;
        weapon.pulse_count = 1;
        weapon.cone_width = weapon.cone_height = units(360);
        if (object) {
            weapon.hardpoint = tactical::object_weapon;
            weapon.fire_a = {};
            weapon.fire_b = {};
            weapon.muzzles = {parked};
        } else {
            weapon.fire_a = parked;
            weapon.fire_b = parked;
        }
        shooter_profile.weapons = {weapon};
        shooter_profile.deploy_poses = table_for(object);
        tactical::CombatState state;
        state.attack_target = 2;
        state.direct = true;
        state.weapons.resize(1);
        tactical::detail::CombatUnit self;
        self.id = 1;
        self.owner = self.team = 1;
        self.profile = &shooter_profile;
        self.combat = &state;
        self.transform = math::identity_matrix();
        world.units = {self, target};
        const auto shoot = [&](const std::uint64_t frame, const std::optional<tactical::DeployPoseState> deploy) {
            state.weapons[0].countdown = 0;
            state.weapons[0].pulses_left = 1;
            state.weapons[0].next_muzzle = 0;
            world.frame = frame;
            world.units.front().deploy_pose = deploy;
            const auto step = tactical::detail::step_combat(world, world.units.front());
            expect(static_cast<bool>(step), "WDP-05: the posed weapon's step succeeds");
            if (!step) return std::optional<tactical::CombatEvent>{};
            state = step.value().state;
            if (step.value().events.empty()) return std::optional<tactical::CombatEvent>{};
            return std::optional<tactical::CombatEvent>{step.value().events.front()};
        };
        const std::string what = object ? "object weapon muzzle: " : "hardpoint fire bone: ";
        const tactical::DeployPoseState deploying{true, 100, 0};
        if (object) {
            const auto rest = shoot(300, std::nullopt);
            expect(rest && rest->origin == parked, what + "WDP-05: with no clip state the shot leaves the bind point");
            const auto early = shoot(105, deploying);
            expect(early && early->origin == parked, what + "WDP-05: before the clip frame that moves the bone the shot leaves the parked point");
            const auto late = shoot(110, deploying);
            expect(late && late->origin == hull, what + "WDP-05: from the clip frame that moves the bone the shot leaves the moved point");
            const auto held = shoot(900, deploying);
            expect(held && held->origin == hull, what + "WDP-05: the clip holds its last frame");
            const auto out = shoot(300, tactical::DeployPoseState{false, 300, 0});
            expect(out && out->origin == hull, what + "WDP-05: UNDEPLOY starts with the bone in");
            const auto gone = shoot(301, tactical::DeployPoseState{false, 300, 0});
            expect(gone && gone->origin == parked, what + "WDP-05: UNDEPLOY puts the bone out one frame later");
        } else {
            expect(!shoot(300, std::nullopt), what + "WDP-05: a fire bone parked beyond the range does not fire at the bind pose");
            expect(!shoot(105, deploying), what + "WDP-05: nor before the clip frame that brings it in");
            const auto in_range = shoot(110, deploying);
            expect(in_range && in_range->origin == hull, what + "WDP-05: it fires from the moved bone once the clip has brought it into range");
            expect(!shoot(301, tactical::DeployPoseState{false, 300, 0}), what + "WDP-05: and stops when UNDEPLOY parks it again");
        }
    }
}

// WDP-02 (#7840): a unit deployed mid-clip survives a checkpoint: the saved state loads into a fresh session, both
// continue with identical canonical bytes and the same shots from the same places, and the new domain's refusals hold.
void test_deploy_pose_checkpoint() {
    const auto parked = at(5000, 0);
    auto combat = table();
    auto& weapon = combat.profiles[0].weapons[0];
    const auto bind_a = weapon.fire_a, bind_b = weapon.fire_b;
    weapon.fire_a = weapon.fire_b = parked;
    tactical::DeployPoseTable clips;
    clips.deploy.frames = clips.undeploy.frames = 50;
    clips.deploy.frames_per_tick = clips.undeploy.frames_per_tick = Fixed::from_raw(one);
    const tactical::WeaponBonePose out{parked, parked, {}}, in{bind_a, bind_b, {}};
    clips.deploy.segments = {{0, {out}}, {10, {in}}};
    clips.undeploy.segments = {{0, {in}}, {1, {out}}};
    combat.profiles[0].deploy_poses = clips;
    tactical::AbilityProfile lock;
    lock.kind = tactical::AbilityKind::spoiler_lock;
    tactical::UnitAbilityProfile unit_abilities{shooter_type, {lock}, false};
    unit_abilities.deploy_poses = true;
    tactical::AbilityTable abilities;
    abilities.profiles = {unit_abilities};
    const auto start = setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(300, 0), true)});
    const auto make = [&]() {
        auto created = tactical::TacticalSession::create(start, sensors(2000), {}, {}, std::nullopt, combat, {}, abilities);
        expect(static_cast<bool>(created), "WDP-02: the deployable session is created");
        return std::move(created).value();
    };
    const eawr::sim::InlineExecutor executor;
    const auto fires = [&](tactical::TacticalSession& session, const std::uint64_t until, std::vector<tactical::CombatEvent>& shots) {
        while (session.completed_tick() < until) {
            auto stepped = session.step(executor);
            expect(static_cast<bool>(stepped), "WDP-02: a step succeeds");
            if (!stepped) return;
            for (const auto& event : stepped.value().snapshot->combat_events()) {
                if (event.kind == tactical::CombatEventKind::weapon_fired && event.shooter == 1) shots.push_back(event);
            }
        }
    };
    auto session = make();
    std::vector<tactical::CombatEvent> before;
    fires(session, 40, before);
    expect(before.empty(), "WDP-02: parked at the bind pose, the weapon does not fire");
    expect(static_cast<bool>(session.submit({{40, 1, 0}, {1},
        tactical::AbilityPayload{tactical::AbilityKind::spoiler_lock, tactical::AbilityAction::activate}})),
        "WDP-02: the SPOILER_LOCK order is accepted");
    fires(session, 46, before);
    expect(before.empty(), "WDP-02: mid-clip the bone is still parked");
    const auto state = session.ability_state(1);
    expect(state && state->deploy_pose && state->deploy_pose->on, "WDP-02: the first switch creates the deploy clip state");
    const auto saved = session.save_checkpoint_state();
    expect(static_cast<bool>(saved), "WDP-02: a deployed unit checkpoints");
    if (!saved) return;
    auto restored = make();
    expect(static_cast<bool>(restored.load_checkpoint_state(saved.value())), "WDP-02: the checkpoint loads into a fresh session");
    expect(restored.ability_state(1) && restored.ability_state(1)->deploy_pose == state->deploy_pose,
        "WDP-02: the restored unit holds the same clip state");
    std::vector<tactical::CombatEvent> original, again;
    fires(session, 90, original);
    fires(restored, 90, again);
    expect(!original.empty() && original.front().origin != parked, "WDP-02: once the clip brings the bone in the weapon fires from the hull");
    expect(original.size() == again.size() && std::equal(original.begin(), original.end(), again.begin(),
        [](const tactical::CombatEvent& a, const tactical::CombatEvent& b) { return a.tick == b.tick && a.origin == b.origin && a.aim == b.aim; }),
        "WDP-02: the restored session fires the same shots from the same places");
    expect(session.canonical_state_bytes() == restored.canonical_state_bytes(), "WDP-02: identical canonical bytes after the restore");
    // The refusals: a version past the last domain, and the deploy-clip domain without a unit holding a clip.
    auto beyond = saved.value();
    beyond[0] = 54;
    auto fresh = make();
    expect(!fresh.load_checkpoint_state(beyond), "WDP-02: a domain above 53 is refused");
    auto idle = make();
    const auto idle_saved = idle.save_checkpoint_state();
    expect(static_cast<bool>(idle_saved) && idle_saved.value()[0] < 46, "WDP-02: a battle without a clip state keeps the earlier domain");
    if (idle_saved) {
        auto forged = idle_saved.value();
        forged[0] = static_cast<std::uint8_t>(forged[0] + 8);
        auto target = make();
        expect(!target.load_checkpoint_state(forged), "WDP-02: the deploy-clip domain without a unit holding a clip is refused");
    }
}

// OW-04: facing-only object fire bypasses aim selection, interception, scatter and cone rejection.
void test_fires_forward() {
    namespace detail = tactical::detail;
    detail::CombatWorld world;
    const std::vector<tactical::Player> owners{{1, 1, 1, tactical::player_flag_commandable},
        {2, 2, 2, tactical::player_flag_commandable}};
    const std::vector<tactical::SnapshotPlayer> relationships{{1, 1, false}, {2, 2, false}};
    world.players = owners; world.relationships = relationships; world.seed = 7652; world.frame = 11;
    tactical::CombatProfile source, victim;
    victim.category_bits = fighter_bit;
    victim.ranged_target_z_adjust = units(7);
    victim.target_bones = {at(0, 40), at(0, -40)};
    auto weapon = ion();
    weapon.hardpoint = tactical::object_weapon;
    weapon.fires_forward = true;
    weapon.cone_width = weapon.cone_height = units(1);
    weapon.has_fire_b = false;
    weapon.muzzles = {at(10, 5)};
    weapon.muzzle_axes = {at(-1, 0)}; // Distinct from the unit facing.
    weapon.shot.emplace();
    weapon.shot->speed = units(10); weapon.shot->max_travel = units(1000);
    weapon.shot->inaccuracy = {{fighter_bit, units(100)}};
    source.weapons = {weapon};
    tactical::CombatState state;
    state.attack_target = 2; state.direct = true;
    state.weapons.resize(1); state.weapons[0].pulses_left = 2;
    detail::CombatUnit self, target;
    self.id = 1; self.owner = self.team = 1; self.profile = &source; self.combat = &state;
    self.position = at(40, 50, 10);
    self.transform = math::identity_matrix();
    self.transform.rows[0] = {Fixed{}, units(-1), Fixed{}, self.position.x};
    self.transform.rows[1] = {units(1), Fixed{}, Fixed{}, self.position.y};
    self.transform.rows[2] = {Fixed{}, Fixed{}, units(1), self.position.z};
    target.id = 2; target.owner = target.team = 2; target.visible_to = 1; target.profile = &victim;
    target.position = at(300, 0, 30); target.previous_position = at(-700, 0, 30);
    target.transform = math::to_matrix(math::identity_quat(), target.position).value();
    world.units = {self, target};
    {
        tactical::CombatRandom random(world.seed, world.frame, 1, 0);
        detail::combat_detail::UnitCombat service(world, world.units.front());
        expect(service.attempt(0, 2, random), "OW-04: forward fire admits an off-axis target too fast to intercept");
        expect(random.draws() == 0, "OW-04: forward fire draws no target bone, scatter or recharge within a burst");
    }
    const auto shoot = [&]() -> std::optional<tactical::CombatEvent> {
        const auto result = detail::step_combat(world, world.units.front());
        expect(result && result.value().events.size() == 1, "OW-04: forward object weapon publishes one shot");
        if (!result || result.value().events.size() != 1) return std::nullopt;
        expect(result.value().aim_offsets.size() == 1 && result.value().aim_offsets[0] == math::Vec3{},
            "OW-04: no homing inaccuracy offset survives the facing-only branch");
        return result.value().events.front();
    };
    const auto event = shoot();
    if (!event) return;
    expect(event->facing_only && event->launch == at(0, 1), "OW-04: direct fire uses unit facing, not the muzzle axis");
    expect(event->origin == at(35, 60, 10) && event->aim == at(300, 0, 37),
        "OW-04: launch retains its muzzle and unled height-adjusted target for range accounting");
    auto projectile = detail::launch_projectile(*event, *weapon.shot, 1, true, 1, {}, units(3));
    expect(projectile && projectile.value().step == at(0, 10), "OW-04: direct projectile actually flies along the unit facing");
    expect(projectile && projectile.value().max_travel == units(1030), "OW-04: flight allowance still includes target radius and height");
    victim.hardpoints = {{7, at(0, 100), true}};
    state.attack_hardpoint = 7;
    const auto aimed_reference = shoot();
    expect(aimed_reference && aimed_reference->target_hardpoint == 7 && aimed_reference->aim == event->aim,
        "OW-04: an ordered live hardpoint reference survives without changing the facing-only aim");
    // The same live, targetable hardpoint without an order (a target the shooter took itself): the facing-only path picks no best
    // hardpoint, so the shot records none. This pins the remake; the original's reference for this case is unread (OW-04).
    state.direct = false; state.attack_hardpoint = tactical::no_hardpoint; state.weapons[0].pulses_left = 2;
    {
        const auto result = detail::step_combat(world, world.units.front());
        const auto* shot = result ? &result.value().events.back() : nullptr;
        expect(shot && shot->kind == tactical::CombatEventKind::weapon_fired && shot->facing_only
            && shot->target_hardpoint == tactical::no_hardpoint && shot->aim == event->aim,
            "OW-04: a facing-only shot at an unordered target records no hardpoint");
    }
    state.direct = true;
    victim.hardpoints.clear();
    auto homing = *weapon.shot; homing.homing = true; homing.turn_rate = units(1);
    projectile = detail::launch_projectile(*event, homing, 1, true, 2, {});
    expect(projectile && std::llabs(projectile.value().step.x.raw()) < 64
        && std::llabs(projectile.value().step.y.raw() - units(10).raw()) < 64 && projectile.value().locked,
        "OW-04: a missile starts along the facing and retains its target lock");
    tactical::FlightProfile flight;
    flight.kind = tactical::FlightKind::rocket;
    flight.authored_distance = units(1000); flight.straight_distance = units(40);
    flight.curve_distance = units(50); flight.curve_offset = units(30);
    source.weapons[0].shot->flight = flight;
    const auto rocket = shoot();
    expect(rocket && rocket->launch == at(0, -1), "OW-04/RFL-15: rocket muzzle-axis override remains independent of forward fire");
    {
        auto bomber = source;
        auto carrier = world.units.front();
        bomber.weapons[0].fires_forward = false;
        bomber.weapons[0].shot->flight = tactical::FlightProfile{};
        bomber.weapons[0].shot->flight->kind = tactical::FlightKind::falling_bomb;
        bomber.weapons[0].shot->flight->curve_distance = units(1);
        carrier.profile = &bomber;
        const auto dropped = detail::step_combat(world, carrier);
        expect(dropped && dropped.value().events.size() == 1 && dropped.value().events.front().launch == at(0, 1)
            && !dropped.value().events.front().facing_only, "WPJ-19: a bomb leaves along its carrier's facing, not toward the target");
    }
    if (rocket) {
        projectile = detail::launch_projectile(*rocket, *source.weapons[0].shot, 1, true, 3, {});
        expect(projectile && projectile.value().step == at(0, -10) && projectile.value().flight
            && projectile.value().flight->aim == math::Vec3{}, "OW-04: facing-only rocket preserves the untouched zero flight target");
    }
    source.weapons[0].shot->flight.reset(); source.weapons[0].fires_forward = false;
    tactical::CombatRandom ordinary_random(world.seed, world.frame, 1, 0);
    detail::combat_detail::UnitCombat ordinary(world, world.units.front());
    expect(!ordinary.attempt(0, 2, ordinary_random), "OW-04: false retains ordinary interception refusal");
    expect(ordinary_random.draws() == 1, "OW-04: false retains target-bone selection before interception");

    // A full session carries the new launch step through the partitioned commit on every worker count.
    auto combat = table();
    auto& forward = combat.profiles[4].weapons[0];
    forward.fires_forward = true; forward.cone_width = forward.cone_height = units(1);
    forward.shot.emplace(); forward.shot->speed = units(10); forward.shot->max_travel = units(1000);
    std::vector<std::string> reference;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        auto value = session(setup({unit(1, gunship_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(300, 300))}), combat);
        expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "OW-04: forward order accepted");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        bool fired = false;
        for (unsigned tick = 0; tick < 20; ++tick) {
            const auto stepped = value.step(executor);
            expect(static_cast<bool>(stepped), "OW-04: forward session steps");
            if (!stepped) break;
            hashes.push_back(stepped.value().state_sha256 + stepped.value().snapshot->sha256());
            for (const auto& shot : stepped.value().snapshot->combat_events()) {
                if (shot.kind != tactical::CombatEventKind::weapon_fired || shot.shooter != 1) continue;
                if (!fired) expect(shot.launch == at(1, 0), "OW-04: first off-axis session shot leaves along +X");
                fired = true;
            }
        }
        expect(fired, "OW-04: session fires despite its narrow off-axis cone");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "OW-04: forward state and snapshots agree on 1/2/4/8 workers");
    }
}

// WWP-47/49/50 (#710): the unit's own weapon aims at the hardpoint attached to its attack target
// (ordered, else the nearest standing one, G-W3), else a keyed draw over the target's Target_Bones,
// else the height-adjusted centre; and it leaves its muzzle bones in turn.
// DG-24: a type's fixed scatter radius (the Broadside's missiles) replaces the category rows, doubled in space.
void test_fixed_scatter_radius() {
    tactical::detail::CombatWorld world;
    const std::vector<tactical::Player> owners{{1, 1, 1, tactical::player_flag_commandable},
        {2, 2, 2, tactical::player_flag_commandable}};
    const std::vector<tactical::SnapshotPlayer> relationships{{1, 1, false}, {2, 2, false}};
    world.players = owners;
    world.relationships = relationships;
    world.seed = 10501;
    tactical::CombatProfile shooter_profile;
    auto weapon = ion();
    weapon.hardpoint = tactical::object_weapon;
    weapon.cone_width = weapon.cone_height = units(360);
    weapon.has_fire_b = false;
    weapon.fire_a = {};
    weapon.pulse_count = 1;
    weapon.shot.emplace();
    weapon.shot->speed = units(10);
    weapon.shot->max_travel = units(4000);
    shooter_profile.weapons = {weapon};
    tactical::CombatProfile target_profile;
    tactical::CombatState state;
    state.attack_target = 2;
    state.direct = true;
    state.weapons.resize(1);
    tactical::detail::CombatUnit self;
    self.id = 1;
    self.owner = self.team = 1;
    self.profile = &shooter_profile;
    self.combat = &state;
    self.transform = math::identity_matrix();
    tactical::detail::CombatUnit target;
    target.id = 2;
    target.owner = target.team = 2;
    target.visible_to = 1;
    target.position = target.previous_position = at(600, 0);
    target.transform = math::to_matrix(math::identity_quat(), target.position).value();
    target.profile = &target_profile;
    world.units = {self, target};
    const auto shoot = [&](const std::uint64_t frame) -> std::optional<math::Vec3> {
        state.weapons[0].countdown = 0;
        state.weapons[0].pulses_left = 1;
        world.frame = frame;
        const auto step = tactical::detail::step_combat(world, world.units.front());
        if (!step || step.value().events.empty()) return std::nullopt;
        state = step.value().state;
        return step.value().events.front().aim;
    };
    const auto exact = shoot(100);
    expect(exact && *exact == at(600, 0), "DG-24: without a radius or a row the shot goes to the aim point");
    shooter_profile.fire_inaccuracy_fixed_radius = units(120);
    std::array<std::int64_t, 3> widest{};
    for (std::uint64_t frame = 101; frame < 165; ++frame) {
        const auto aim = shoot(frame);
        expect(aim.has_value(), "DG-24: the scattered shot still fires");
        if (!aim) continue;
        const std::array<std::int64_t, 3> off{aim->x.raw() - units(600).raw(), aim->y.raw(), aim->z.raw()};
        for (std::size_t axis = 0; axis < 3; ++axis) widest[axis] = std::max<std::int64_t>(widest[axis], std::llabs(off[axis]));
    }
    for (const auto value : widest) {
        expect(value > units(120).raw() && value <= units(240).raw(),
            "DG-24: the draw covers up to twice the authored radius on each of the three axes");
    }
}

void test_immobile_kept_hardpoint() {
    // T-09: an object without a locomotor aims at the hardpoint it took with its scanned target
    // while it survives, targetable or not, even when another is nearer; once it is destroyed it
    // fires at no hardpoint. A ship keeps it too (T-10); a shooter that is neither aims at its best
    // standing one per shot (WCC-18, G-W3).
    tactical::detail::CombatWorld world;
    const std::vector<tactical::Player> owners{{1, 1, 1, tactical::player_flag_commandable},
        {2, 2, 2, tactical::player_flag_commandable}};
    const std::vector<tactical::SnapshotPlayer> relationships{{1, 1, false}, {2, 2, false}};
    world.players = owners;
    world.relationships = relationships;
    world.seed = 777;
    tactical::CombatProfile shooter_profile;
    auto weapon = ion();
    weapon.hardpoint = tactical::object_weapon;
    weapon.cone_width = weapon.cone_height = units(360);
    weapon.has_fire_b = false;
    weapon.fire_a = {};
    weapon.pulse_count = 1;
    shooter_profile.weapons = {weapon};
    tactical::CombatProfile target_profile;
    target_profile.ranged_target_z_adjust = units(35);
    target_profile.hardpoints = {{0, at(0, 30), true}, {1, at(-20, -10), true}};
    tactical::DurabilityProfile durability;
    durability.hardpoints.resize(2);
    for (auto& hardpoint : durability.hardpoints) {
        hardpoint.max_health = units(100);
        hardpoint.destroyable = true;
    }
    tactical::DurabilityState health;
    health.hull = units(1000);
    health.hardpoints = {units(100), units(100)};
    tactical::CombatState state;
    tactical::detail::CombatUnit self;
    self.id = 1;
    self.owner = self.team = 1;
    self.profile = &shooter_profile;
    self.combat = &state;
    self.transform = math::identity_matrix();
    self.immobile = true;
    tactical::detail::CombatUnit target;
    target.id = 2;
    target.owner = target.team = 2;
    target.visible_to = 1;
    target.position = target.previous_position = at(200, 0);
    target.transform = math::to_matrix(math::identity_quat(), target.position).value();
    target.profile = &target_profile;
    target.durability_profile = &durability;
    target.durability = &health;
    world.units = {self, target};
    const auto reset = [&](const std::uint32_t hardpoint) {
        state = tactical::CombatState{};
        state.attack_target = 2;
        state.attack_hardpoint = hardpoint;
        state.weapons.resize(1);
    };
    const auto shoot = [&](const std::uint64_t frame) -> std::optional<tactical::CombatEvent> {
        state.weapons[0].countdown = 0;
        state.weapons[0].pulses_left = 1;
        world.frame = frame;
        const auto step = tactical::detail::step_combat(world, world.units.front());
        expect(static_cast<bool>(step), "T-09: the step succeeds");
        if (!step) return std::nullopt;
        state = step.value().state;
        if (step.value().events.empty()) return std::nullopt;
        return step.value().events.front();
    };
    reset(0);
    for (std::uint64_t frame = 100; frame < 103; ++frame) {
        const auto event = shoot(frame);
        expect(event && event->target_hardpoint == 0 && event->aim == at(200, 30) && state.attack_hardpoint == 0,
            "T-09: the kept hardpoint is the aim, not the nearer one");
    }
    world.units.front().immobile = false;
    world.units.front().ship = true;
    reset(0);
    const auto ship = shoot(110);
    expect(ship && ship->target_hardpoint == 0 && state.attack_hardpoint == 0,
        "T-10: a ship keeps the hardpoint it took with its target as well");
    world.units.front().ship = false;
    reset(0);
    const auto neither = shoot(111);
    expect(neither && neither->target_hardpoint == 1 && state.attack_hardpoint == tactical::no_hardpoint,
        "G-W3: a shooter that is neither drops a hardpoint it was not ordered at and aims at its best one");
    world.units.front().immobile = true;
    target_profile.hardpoints[0].targetable = false;
    reset(0);
    const auto untargetable = shoot(120);
    expect(untargetable && untargetable->target_hardpoint == 0 && state.attack_hardpoint == 0,
        "T-09: a kept hardpoint is aimed at while it survives, targetable or not");
    target_profile.hardpoints[0].targetable = true;
    health.hardpoints[0] = math::Fixed{};
    reset(0);
    for (std::uint64_t frame = 130; frame < 133; ++frame) {
        const auto event = shoot(frame);
        expect(event && event->target_hardpoint == tactical::no_hardpoint && event->aim == at(200, 0, 35)
                && state.attack_hardpoint == tactical::no_hardpoint,
            "T-09: after the kept hardpoint is destroyed the object fires at no hardpoint, not at the standing one");
    }
}

void test_ship_formation_hardpoint() {
    // T-10: a ship keeps the hardpoint it took with its target; in a movement formation a lost one is
    // replaced by the formation's (while it stands) or the ship's best, and handed with the target to
    // every weapon hardpoint, which aims at it and fires at that target while it is the formation's.
    tactical::detail::CombatWorld world;
    const std::vector<tactical::Player> owners{{1, 1, 1, tactical::player_flag_commandable},
        {2, 2, 2, tactical::player_flag_commandable}};
    const std::vector<tactical::SnapshotPlayer> relationships{{1, 1, false}, {2, 2, false}};
    world.players = owners;
    world.relationships = relationships;
    world.seed = 777;
    tactical::CombatProfile shooter_profile;
    auto own = ion();
    own.hardpoint = tactical::object_weapon;
    own.cone_width = own.cone_height = units(360);
    own.has_fire_b = false;
    own.fire_a = {};
    own.pulse_count = 1;
    auto gun = ion();
    gun.cone_width = gun.cone_height = units(360);
    gun.pulse_count = 1;
    gun.opportunity_when_idle = false;
    gun.opportunity_when_targeting = false;
    shooter_profile.weapons = {own, gun};
    shooter_profile.hardpoints = {{0, at(5, 0), true}};
    tactical::CombatProfile target_profile;
    target_profile.ranged_target_z_adjust = units(35);
    // Hardpoint 1 is the nearer one to the shooter (the best: no priority set), 0 the farther.
    target_profile.hardpoints = {{0, at(0, 30), true}, {1, at(-20, -10), true}};
    tactical::DurabilityProfile durability;
    durability.hardpoints.resize(2);
    for (auto& hardpoint : durability.hardpoints) {
        hardpoint.max_health = units(100);
        hardpoint.destroyable = true;
    }
    tactical::DurabilityState health;
    tactical::CombatState state;
    tactical::detail::CombatUnit self;
    self.id = 1;
    self.owner = self.team = 1;
    self.profile = &shooter_profile;
    self.combat = &state;
    self.transform = math::identity_matrix();
    self.ship = true;
    tactical::detail::CombatUnit target;
    target.id = 2;
    target.owner = target.team = 2;
    target.visible_to = 1;
    target.position = target.previous_position = at(200, 0);
    target.transform = math::to_matrix(math::identity_quat(), target.position).value();
    target.profile = &target_profile;
    target.durability_profile = &durability;
    target.durability = &health;
    const auto reset = [&](const bool formation, const eawr::sim::EntityId attack, const std::uint32_t hardpoint) {
        health.hull = units(1000);
        health.hardpoints = {units(100), units(100)};
        state = tactical::CombatState{};
        state.attack_target = attack;
        state.attack_hardpoint = hardpoint;
        state.weapons.resize(2);
        self.ship_formation = formation;
        self.order_target = 0;
        self.order_hardpoint = tactical::no_hardpoint;
    };
    struct Shots {
        std::optional<tactical::CombatEvent> own, gun;
    };
    const auto shoot = [&](const std::uint64_t frame) {
        for (auto& weapon : state.weapons) {
            weapon.countdown = 0;
            weapon.pulses_left = 1;
        }
        world.frame = frame;
        world.units = {self, target};
        Shots shots;
        const auto step = tactical::detail::step_combat(world, world.units.front());
        expect(static_cast<bool>(step), "T-10: the step succeeds");
        if (!step) return shots;
        state = step.value().state;
        for (const auto& event : step.value().events) {
            if (event.kind != tactical::CombatEventKind::weapon_fired) continue;
            if (event.weapon == tactical::object_weapon) shots.own = event;
            else shots.gun = event;
        }
        return shots;
    };

    // Without a formation the ship keeps its scanned hardpoint, then fires at none; its weapon
    // hardpoints are handed nothing.
    reset(false, 2, 0);
    auto shots = shoot(100);
    expect(shots.own && shots.own->target_hardpoint == 0 && state.attack_hardpoint == 0,
        "T-10: a ship keeps the hardpoint it took with its target, not the nearer one");
    expect(!shots.gun && state.handed_target == 0, "T-10: a ship without a formation hands its weapons nothing");
    health.hardpoints[0] = math::Fixed{};
    shots = shoot(110);
    expect(shots.own && shots.own->target_hardpoint == tactical::no_hardpoint && state.attack_hardpoint == tactical::no_hardpoint,
        "T-10: without a formation a ship whose kept hardpoint is destroyed fires at no hardpoint");

    // In a formation the destroyed hardpoint is replaced by the ship's best and handed to the weapons.
    reset(true, 2, 0);
    health.hardpoints[0] = math::Fixed{};
    shots = shoot(120);
    expect(state.attack_hardpoint == 1 && state.handed_target == 2 && state.handed_hardpoint == 1,
        "T-10: in a formation the lost hardpoint is replaced by the best one and handed to the weapons");
    expect(shots.own && shots.own->target_hardpoint == 1, "T-10: the ship's own weapon aims at the replacement");
    expect(shots.gun && shots.gun->target == 2 && shots.gun->target_hardpoint == 1,
        "T-10: a weapon hardpoint fires at the handed target and hardpoint while it is the formation's target");

    // A handed hardpoint is aimed at while it stands, though another is nearer.
    reset(true, 2, 0);
    state.handed_target = 2;
    state.handed_hardpoint = 0;
    shots = shoot(130);
    expect(shots.gun && shots.gun->target_hardpoint == 0, "T-10: a weapon hardpoint aims at its handed hardpoint, not its nearest");
    health.hardpoints[0] = math::Fixed{};
    state.attack_hardpoint = 1;
    shots = shoot(140);
    expect(shots.gun && shots.gun->target_hardpoint == 1 && state.handed_hardpoint == 0,
        "T-10: once the handed hardpoint is destroyed the weapon aims at its nearest");

    // The formation's own hardpoint for the target wins over the ship's best while it stands.
    reset(true, 2, tactical::no_hardpoint);
    self.order_target = 2;
    self.order_hardpoint = 0;
    shots = shoot(150);
    expect(state.attack_hardpoint == 0 && state.handed_hardpoint == 0 && shots.gun && shots.gun->target_hardpoint == 0,
        "T-10: the formation's hardpoint for the target is taken while it stands");

    // A handed target that is no longer the formation's holds the weapon's fire, unless it may fire
    // when idle.
    reset(true, 0, tactical::no_hardpoint);
    state.handed_target = 2;
    state.handed_hardpoint = 0;
    shots = shoot(160);
    expect(!shots.gun && state.handed_target == 2, "T-10: a weapon holds fire at a handed target that is not the formation's");
    shooter_profile.weapons[1].opportunity_when_idle = true;
    reset(true, 0, tactical::no_hardpoint);
    state.handed_target = 2;
    state.handed_hardpoint = 0;
    shots = shoot(170);
    expect(shots.gun && shots.gun->target == 2 && shots.gun->target_hardpoint == 0,
        "T-10: a weapon that may fire when idle fires at its handed target");
    shooter_profile.weapons[1].opportunity_when_idle = false;

    // A dead handed target is dropped; a script-created ship leaves its missing formation behind
    // once it is in one.
    reset(true, 0, tactical::no_hardpoint);
    state.handed_target = 2;
    state.handed_hardpoint = 0;
    health.hull = math::Fixed{};
    static_cast<void>(shoot(180));
    expect(state.handed_target == 0 && state.handed_hardpoint == tactical::no_hardpoint, "T-10: a dead handed target is dropped");
    reset(false, 0, tactical::no_hardpoint);
    state.formationless = true;
    static_cast<void>(shoot(190));
    expect(state.formationless, "T-10: the missing formation stays until the ship is in one");
    self.ship_formation = true;
    static_cast<void>(shoot(191));
    expect(!state.formationless, "T-10: the missing formation is cleared once the ship is in one");
}

void test_ordered_hardpoint_split() {
    // A-02: a ship's weapon hardpoint without opportunity fire while targeting holds its attack order's target
    // whatever the ship's own target does; it loses it only to its death, the ship's stealth or the next hand-off
    // to every weapon hardpoint (T-10). The other hardpoints keep the ship's handed target meanwhile.
    tactical::detail::CombatWorld world;
    const std::vector<tactical::Player> owners{{1, 1, 1, tactical::player_flag_commandable},
        {2, 2, 2, tactical::player_flag_commandable}};
    const std::vector<tactical::SnapshotPlayer> relationships{{1, 1, false}, {2, 2, false}};
    world.players = owners;
    world.relationships = relationships;
    world.seed = 778;
    tactical::CombatProfile shooter_profile;
    auto own = ion();
    own.hardpoint = tactical::object_weapon;
    own.cone_width = own.cone_height = units(360);
    own.has_fire_b = false;
    own.fire_a = {};
    own.pulse_count = 1;
    auto held = ion();
    held.cone_width = held.cone_height = units(360);
    held.pulse_count = 1;
    held.opportunity_when_idle = false;
    held.opportunity_when_targeting = false;
    auto free = held;
    free.hardpoint = 1;
    free.opportunity_when_targeting = true;
    shooter_profile.weapons = {own, held, free};
    shooter_profile.hardpoints = {{0, at(5, 0), true}, {1, at(5, 0), true}};
    tactical::CombatProfile target_profile;
    target_profile.hardpoints = {{0, at(0, 30), true}, {1, at(-20, -10), true}};
    tactical::DurabilityProfile durability;
    durability.hardpoints.resize(2);
    for (auto& hardpoint : durability.hardpoints) {
        hardpoint.max_health = units(100);
        hardpoint.destroyable = true;
    }
    tactical::DurabilityState ordered_health;
    tactical::DurabilityState other_health;
    tactical::CombatState state;
    tactical::detail::CombatUnit self;
    self.id = 1;
    self.owner = self.team = 1;
    self.profile = &shooter_profile;
    self.combat = &state;
    self.transform = math::identity_matrix();
    self.ship = true;
    self.ship_formation = true;
    const auto enemy = [&](const eawr::sim::EntityId id, const math::Vec3 position, tactical::DurabilityState& health) {
        tactical::detail::CombatUnit target;
        target.id = id;
        target.owner = target.team = 2;
        target.visible_to = 1;
        target.position = target.previous_position = position;
        target.transform = math::to_matrix(math::identity_quat(), target.position).value();
        target.profile = &target_profile;
        target.durability_profile = &durability;
        target.durability = &health;
        return target;
    };
    auto ordered = enemy(2, at(200, 0), ordered_health);
    auto other = enemy(3, at(150, 60), other_health);
    // The ship holds target 3 of its own choice with a held hardpoint handed to every weapon hardpoint; its order
    // names target 2, handed only to the hardpoint without opportunity fire while targeting.
    const auto reset = [&] {
        ordered_health.hull = other_health.hull = units(1000);
        ordered_health.hardpoints = other_health.hardpoints = {units(100), units(100)};
        ordered.visible_to = 1;
        self.stealth_on = false;
        self.order_target = 2;
        self.order_hardpoint = tactical::no_hardpoint;
        state = tactical::CombatState{};
        state.attack_target = 3;
        state.attack_hardpoint = 1;
        state.handed_target = 3;
        state.handed_hardpoint = 1;
        state.ordered_split = true;
        state.ordered_target = 2;
        state.weapons.resize(3);
    };
    struct Shots {
        std::optional<tactical::CombatEvent> own, held, free;
    };
    const auto shoot = [&](const std::uint64_t frame) {
        for (auto& weapon : state.weapons) {
            weapon.countdown = 0;
            weapon.pulses_left = 1;
        }
        world.frame = frame;
        world.units = {self, ordered, other};
        Shots shots;
        const auto step = tactical::detail::step_combat(world, world.units.front());
        expect(static_cast<bool>(step), "A-02: the step succeeds");
        if (!step) return shots;
        state = step.value().state;
        for (const auto& event : step.value().events) {
            if (event.kind != tactical::CombatEventKind::weapon_fired) continue;
            if (event.weapon == tactical::object_weapon) shots.own = event;
            else if (event.weapon == 0) shots.held = event;
            else shots.free = event;
        }
        return shots;
    };

    reset();
    auto shots = shoot(100);
    expect(shots.held && shots.held->target == 2, "A-02: the hardpoint without opportunity fire while targeting fires at the order's target");
    expect(shots.free && shots.free->target == 3 && shots.own && shots.own->target == 3,
        "A-02: the ship and its other hardpoints keep the ship's own target");
    expect(state.ordered_split && state.ordered_target == 2 && state.handed_target == 3, "A-02: the split stays");

    // Fogged: the ship's targets drop nothing from the hardpoint, which holds fire until it sees the target again.
    reset();
    ordered.visible_to = 0;
    shots = shoot(110);
    expect(!shots.held && state.ordered_split && state.ordered_target == 2, "A-02: a fogged order's target stays with its hardpoint");
    ordered.visible_to = 1;
    shots = shoot(111);
    expect(shots.held && shots.held->target == 2, "A-02: the hardpoint fires at it again once it is seen");

    // Dead: the hardpoint loses it and does not fall back to the ship's handed target.
    reset();
    ordered_health.hull = math::Fixed{};
    shots = shoot(120);
    expect(state.ordered_split && state.ordered_target == 0 && state.ordered_hardpoint == tactical::no_hardpoint,
        "A-02: a dead order's target is dropped from its hardpoint");
    expect(!shots.held, "A-02: its hardpoint is left with no target, not the ship's handed one");
    expect(shots.free && shots.free->target == 3, "A-02: the other hardpoint keeps the ship's handed target");

    // A hand-off to every weapon hardpoint ends the split: the ship's held hardpoint is lost and replaced.
    reset();
    other_health.hardpoints = {units(100), math::Fixed{}};
    shots = shoot(130);
    expect(!state.ordered_split && state.ordered_target == 0 && state.handed_target == 3 && state.handed_hardpoint == 0,
        "T-10: the hand-off to every weapon hardpoint ends the split");
    expect(shots.held && shots.held->target == 3, "T-10: the hardpoint then fires at the handed target");

    // Stealth drops both.
    reset();
    self.stealth_on = true;
    static_cast<void>(shoot(140));
    expect(!state.ordered_split && state.ordered_target == 0 && state.handed_target == 0,
        "A-02: the ship's stealth drops every hardpoint's target");
}

void test_unit_weapon_targeting_and_muzzles() {
    tactical::detail::CombatWorld world;
    const std::vector<tactical::Player> owners{{1, 1, 1, tactical::player_flag_commandable},
        {2, 2, 2, tactical::player_flag_commandable}};
    const std::vector<tactical::SnapshotPlayer> relationships{{1, 1, false}, {2, 2, false}};
    world.players = owners;
    world.relationships = relationships;
    world.seed = 777;
    tactical::CombatProfile shooter_profile;
    auto weapon = ion();
    weapon.hardpoint = tactical::object_weapon;
    weapon.cone_width = weapon.cone_height = units(360);
    weapon.has_fire_b = false;
    weapon.fire_a = {};
    weapon.pulse_count = 1;
    weapon.muzzles = {at(5, 4), at(5, -4), at(-2, 7)};
    shooter_profile.weapons = {weapon};
    tactical::CombatProfile target_profile;
    target_profile.ranged_target_z_adjust = units(35);
    tactical::CombatState state;
    state.attack_target = 2;
    state.direct = true;
    state.weapons.resize(1);
    tactical::detail::CombatUnit self;
    self.id = 1;
    self.owner = self.team = 1;
    self.profile = &shooter_profile;
    self.combat = &state;
    self.transform = math::identity_matrix();
    tactical::detail::CombatUnit target;
    target.id = 2;
    target.owner = target.team = 2;
    target.visible_to = 1;
    target.position = target.previous_position = at(200, 0);
    target.transform = math::to_matrix(math::identity_quat(), target.position).value();
    target.profile = &target_profile;
    world.units = {self, target};
    // One shot per frame: the burst and the countdown are reset by hand, the muzzle index carries over.
    const auto shoot = [&](const std::uint64_t frame) -> std::optional<tactical::CombatEvent> {
        state.weapons[0].countdown = 0;
        state.weapons[0].pulses_left = 1;
        world.frame = frame;
        const auto step = tactical::detail::step_combat(world, world.units.front());
        expect(static_cast<bool>(step), "WWP-50: the unit weapon's step succeeds");
        if (!step) return std::nullopt;
        state = step.value().state;
        if (step.value().events.empty()) return std::nullopt;
        return step.value().events.front();
    };
    // WWP-47: the shot leaves the muzzle bones round robin.
    const std::array<math::Vec3, 5> expected{at(5, 4), at(5, -4), at(-2, 7), at(5, 4), at(5, -4)};
    for (std::size_t shot = 0; shot < expected.size(); ++shot) {
        const auto event = shoot(100 + shot);
        expect(event && event->origin == expected[shot], "WWP-47: successive shots leave the next muzzle bone in turn");
    }
    expect(state.weapons[0].next_muzzle == 2, "WWP-47: the round-robin index is kept in the weapon state");
    // WWP-50, G-W3: a target with standing hardpoints is aimed at its nearest one (the hardpoint the
    // targeting attached when it acquired the target), whatever bones it has.
    target_profile.hardpoints = {{0, at(0, 30), true}, {1, at(0, -30, 40), true}, {2, at(0, 5), false}};
    target_profile.target_bones = {at(0, 12)};
    const auto attached = shoot(150);
    expect(attached && attached->target_hardpoint == 0 && attached->aim == at(200, 30),
        "WWP-50: the nearest targetable hardpoint is the aim point (ties to the first), not a bone");
    // The ordered hardpoint wins over the nearest one.
    state.attack_hardpoint = 1;
    const auto ordered = shoot(151);
    expect(ordered && ordered->target_hardpoint == 1 && ordered->aim == at(200, -30, 40),
        "WWP-50: an ordered hardpoint is the aim point, with the hardpoint named");
    state.attack_hardpoint = tactical::no_hardpoint;
    // WWP-50: no standing targetable hardpoint left: the height-adjusted centre without bones.
    target_profile.target_bones.clear();
    target_profile.hardpoints = {{0, at(0, 5), false}};
    for (std::uint64_t frame = 0; frame < 6; ++frame) {
        const auto event = shoot(200 + frame);
        expect(event && event->aim == at(200, 0, 35) && event->target_hardpoint == tactical::no_hardpoint,
            "WWP-50: without a hardpoint or bones the unit weapon aims at the height-adjusted centre");
    }
    // WWP-50: with target bones, a keyed draw over them; never a hardpoint, and the same for the
    // same frame whatever else happened before.
    target_profile.target_bones = {at(0, 12), at(0, -12), at(0, 0, 9)};
    std::array<bool, 3> seen{};
    std::vector<math::Vec3> first;
    for (std::uint64_t frame = 0; frame < 60; ++frame) {
        const auto event = shoot(300 + frame);
        expect(event && event->target_hardpoint == tactical::no_hardpoint, "WWP-50: a bone aim names no hardpoint");
        if (!event) continue;
        first.push_back(event->aim);
        const std::array<math::Vec3, 3> points{at(200, 12), at(200, -12), at(200, 0, 9)};
        for (std::size_t bone = 0; bone < seen.size(); ++bone) {
            if (event->aim == points[bone]) seen[bone] = true;
        }
    }
    expect(seen[0] && seen[1] && seen[2], "WWP-50: the draw spreads the aim over every target bone");
    state = tactical::CombatState{};
    state.attack_target = 2;
    state.direct = true;
    state.weapons.resize(1);
    std::vector<math::Vec3> second;
    for (std::uint64_t frame = 0; frame < 60; ++frame) {
        state.weapons[0].next_muzzle = 0;
        const auto event = shoot(300 + frame);
        if (event) second.push_back(event->aim);
    }
    expect(first == second, "WWP-50: the draw depends on the seed, frame, unit and weapon only");
    // WWP-47, WWP-53: the cone opens at the muzzle, and a muzzle whose launch the cone rejects is still
    // used up: with a 2-degree yaw extent a target at (200, 10) is inside from the first and the third
    // muzzle (1.8 and 0.9 degrees) and outside from the second (4.1 degrees).
    shooter_profile.weapons[0].cone_width = units(2);
    target_profile.hardpoints.clear();
    target_profile.target_bones.clear();
    world.units.back().position = world.units.back().previous_position = at(200, 10);
    world.units.back().transform = math::to_matrix(math::identity_quat(), at(200, 10)).value();
    state = tactical::CombatState{};
    state.attack_target = 2;
    state.direct = true;
    state.weapons.resize(1);
    const auto first_cone = shoot(600);
    const auto second_cone = shoot(601);
    const auto third_cone = shoot(602);
    const auto fourth_cone = shoot(603);
    expect(first_cone && first_cone->origin == at(5, 4), "WWP-53: the first muzzle is inside the cone and fires");
    expect(!second_cone, "WWP-53: the second muzzle's launch is rejected by the cone");
    expect(third_cone && third_cone->origin == at(-2, 7), "WWP-47: the rejected shot used its muzzle up, the third fires");
    expect(fourth_cone && fourth_cone->origin == at(5, 4), "WWP-47: the round robin wraps to the first muzzle");
    shooter_profile.weapons[0].cone_width = units(360);
    world.units.back().position = world.units.back().previous_position = at(200, 0);
    world.units.back().transform = math::to_matrix(math::identity_quat(), at(200, 0)).value();
    // WWP-49: a lone shooter resolves a squadron's team container to the craft nearest the muzzle it
    // is about to fire from, so the nearer craft changes with the muzzle in turn.
    tactical::detail::CombatUnit container;
    container.id = 20;
    container.owner = container.team = 2;
    container.visible_to = 1;
    auto craft_a = world.units.back();
    craft_a.id = 21;
    craft_a.position = craft_a.previous_position = at(100, 10);
    craft_a.transform = math::to_matrix(math::identity_quat(), craft_a.position).value();
    auto craft_b = craft_a;
    craft_b.id = 22;
    craft_b.position = craft_b.previous_position = at(100, -10);
    craft_b.transform = math::to_matrix(math::identity_quat(), craft_b.position).value();
    world.units = {world.units.front(), container, craft_a, craft_b};
    world.teams = {{20, {21, 22}}};
    state = tactical::CombatState{};
    state.attack_target = 20;
    state.direct = true;
    state.weapons.resize(1);
    const std::array<eawr::sim::EntityId, 4> nearest{21, 22, 21, 21};
    // Muzzles (5, 4), (5, -4), (-2, 7), then (5, 4) again: the first and third are nearer craft 21 (y 10),
    // the second craft 22 (y -10).
    for (std::size_t shot = 0; shot < nearest.size(); ++shot) {
        const auto event = shoot(500 + shot);
        expect(event && event->target == nearest[shot],
            "WWP-49: the team container resolves to the craft nearest the muzzle in turn");
    }
    // WWP-43, WDF-14/16: the squadron's own position admits the shot, measured from the craft, not from its muzzle; the
    // weapon tests no range to the craft it hits.
    shooter_profile.weapons[0].range = units(100);
    std::uint64_t frame = 700;
    const auto place = [&](const std::int64_t squadron, const std::int64_t craft) {
        world.units[1].position = world.units[1].previous_position = at(squadron, 0);
        world.units[1].transform = math::to_matrix(math::identity_quat(), at(squadron, 0)).value();
        for (std::size_t index = 2; index < 4; ++index) {
            world.units[index].position = world.units[index].previous_position = at(craft, index == 2 ? 10 : -10);
            world.units[index].transform = math::to_matrix(math::identity_quat(), world.units[index].position).value();
        }
        return shoot(frame++).has_value();
    };
    expect(place(100, 160), "WDF-14: a squadron in reach is fired at although its nearest craft is beyond the weapon's range");
    expect(!place(101, 90), "WDF-14: a squadron out of reach is not fired at although a craft of it is in range");
    shooter_profile.min_attack_distance = units(50);
    expect(!place(49, 90), "WDF-14: inside the minimum attack distance the craft may not fire");
    expect(place(50, 90), "WDF-14: at the minimum attack distance it may");
    shooter_profile.min_attack_distance = {};
    // A single object extends the reach by its hard extent along the sight line: X toward its bow, Y at its beam.
    tactical::MotionTable extents;
    tactical::Footprint box;
    box.type_id = 77; box.x_extent = units(30); box.y_extent = units(10);
    extents.footprints = {box};
    world.motion = &extents;
    world.units.resize(2);
    world.teams.clear();
    world.units[1] = craft_a;
    world.units[1].id = 20;
    world.units[1].type_id = 77;
    const auto alone = [&](const std::int64_t x, const bool beam) {
        world.units[1].position = world.units[1].previous_position = at(x, 0);
        const auto half = Fixed::from_raw(11863283); // cos 45 = sin 45, Q24
        const auto turn = beam ? math::normalize(math::Quat{{}, {}, half, half}).value() : math::identity_quat();
        world.units[1].transform = math::to_matrix(turn, at(x, 0)).value();
        return shoot(frame++).has_value();
    };
    expect(alone(130, false) && !alone(131, false), "WDF-14: the X extent counts along the target's facing");
    expect(alone(110, true) && !alone(111, true), "WDF-14: the Y extent counts across it");
    world.motion = nullptr;
}

// RFL-15 (#4986): a ROCKET shot carries its firing bone's x axis, turned into the world by the unit's
// rotation, as its launch direction; the aim stays the scattered point. A rocket muzzle without a bone
// frame leaves along the unit's facing, a hardpoint rocket along Fire_Bone_A's x axis, and any other
// shot carries no launch direction.
void test_rocket_launch_axis() {
    tactical::detail::CombatWorld world;
    const std::vector<tactical::Player> owners{{1, 1, 1, tactical::player_flag_commandable},
        {2, 2, 2, tactical::player_flag_commandable}};
    const std::vector<tactical::SnapshotPlayer> relationships{{1, 1, false}, {2, 2, false}};
    world.players = owners;
    world.relationships = relationships;
    world.seed = 4986;
    tactical::FlightProfile rocket;
    rocket.kind = tactical::FlightKind::rocket;
    rocket.target_radius = true;
    rocket.authored_distance = units(5000);
    rocket.curve_distance = units(800);
    rocket.curve_offset = units(5);
    rocket.straight_distance = units(400);
    tactical::CombatProfile shooter_profile;
    auto weapon = ion();
    weapon.hardpoint = tactical::object_weapon;
    weapon.cone_width = weapon.cone_height = units(300);
    weapon.range = units(4250);
    weapon.has_fire_b = false;
    weapon.fire_a = {};
    weapon.pulse_count = 1;
    weapon.muzzles = {at(10, 70), at(10, -70), at(-2, 80)};
    // 0.342 / 0.940: 70 degrees off the bow, outward on each flank; the third bone has no frame.
    const auto part = [](const std::int64_t thousandths) { return Fixed::from_raw(thousandths * one / 1000); };
    const auto side = math::normalize(math::Vec3{part(342), part(940), {}}).value();
    const auto other = math::normalize(math::Vec3{part(342), part(-940), {}}).value();
    weapon.muzzle_axes = {side, other, {}};
    weapon.shot.emplace();
    weapon.shot->speed = units(25);
    weapon.shot->max_travel = units(5000);
    weapon.shot->flight = rocket;
    shooter_profile.weapons = {weapon};
    tactical::CombatProfile target_profile;
    tactical::CombatState state;
    state.weapons.resize(1);
    tactical::detail::CombatUnit self;
    self.id = 1;
    self.owner = self.team = 1;
    self.profile = &shooter_profile;
    self.combat = &state;
    // The shooter faces +y: a 90-degree yaw about z.
    const auto half = Fixed::from_raw(11863283); // cos 45 = sin 45, Q24
    self.transform = math::to_matrix(math::normalize(math::Quat{{}, {}, half, half}).value(), {}).value();
    tactical::detail::CombatUnit target;
    target.id = 2;
    target.owner = target.team = 2;
    target.visible_to = 1;
    target.position = target.previous_position = at(0, 3000);
    target.transform = math::to_matrix(math::identity_quat(), target.position).value();
    target.profile = &target_profile;
    world.units = {self, target};
    const auto shoot = [&](const std::uint64_t frame) -> std::optional<tactical::CombatEvent> {
        state.attack_target = 2;
        state.direct = true;
        state.weapons[0].countdown = 0;
        state.weapons[0].pulses_left = 1;
        world.frame = frame;
        const auto step = tactical::detail::step_combat(world, world.units.front());
        expect(static_cast<bool>(step), "RFL-15: the rocket weapon's step succeeds");
        if (!step) return std::nullopt;
        state = step.value().state;
        if (step.value().events.empty()) return std::nullopt;
        return step.value().events.front();
    };
    const auto near = [](const math::Vec3& a, const math::Vec3& b) {
        return std::llabs(a.x.raw() - b.x.raw()) < one / 1000 && std::llabs(a.y.raw() - b.y.raw()) < one / 1000
            && std::llabs(a.z.raw() - b.z.raw()) < one / 1000;
    };
    const auto turned = [&](const math::Vec3& v) { return math::Vec3{Fixed::from_raw(-v.y.raw()), v.x, v.z}; };
    const auto first = shoot(100);
    expect(first && near(first->launch, turned(side)), "RFL-15: a rocket leaves along its muzzle bone's x axis, rotated with the unit");
    expect(first && first->aim == at(0, 3000), "RFL-15: the aim stays the target point (no scatter here)");
    expect(first && first->origin == math::transform_point(self.transform, at(10, 70)).value(),
        "RFL-15: the muzzle position is unchanged");
    const auto second = shoot(101);
    expect(second && near(second->launch, turned(other)), "RFL-15: the next muzzle's own axis (the other flank)");
    const auto third = shoot(102);
    expect(third && near(third->launch, at(0, 1)), "RFL-15: a muzzle without a bone frame leaves along the unit's facing");
    // A rocket weapon without muzzles also leaves along the unit's facing.
    shooter_profile.weapons[0].muzzles.clear();
    shooter_profile.weapons[0].muzzle_axes.clear();
    const auto bare = shoot(103);
    expect(bare && near(bare->launch, at(0, 1)), "RFL-15: an object rocket without muzzle bones leaves along the unit's facing");
    // A hardpoint rocket leaves along Fire_Bone_A's x axis.
    auto hardpoint = shooter_profile.weapons[0];
    hardpoint.hardpoint = 0;
    hardpoint.fire_a = at(5, 2);
    hardpoint.fire_axes = std::array<math::Vec3, 3>{other, math::normalize(math::Vec3{part(940), part(342), {}}).value(), at(0, 0, 1)};
    shooter_profile.weapons[0] = hardpoint;
    const auto fixed = shoot(104);
    expect(fixed && near(fixed->launch, turned(other)), "RFL-15: a hardpoint rocket leaves along Fire_Bone_A's x axis");
    // Any other shot carries no launch direction (DG-22: it leaves toward its aim).
    shooter_profile.weapons[0].shot->flight.reset();
    const auto laser = shoot(105);
    expect(laser && laser->launch == math::Vec3{}, "RFL-15: a non-rocket shot carries no launch direction");
}

// W-10 (#409): a shot leads a moving target to the point where a projectile meets it.
void test_lead() {
    const auto near = [](const Fixed value, const std::int64_t thousandths) {
        const auto difference = value.raw() * 1000 / one - thousandths;
        return difference >= -2 && difference <= 2;
    };
    const auto still = tactical::lead_point(at(700, 0), at(0, 0), at(0, 0), units(25));
    expect(still && *still == at(700, 0), "W-10: a target that does not move is not led");
    // Head-on at 5 per frame: 700 = 30 t, t = 23.333, so the shots meet it 116.667 closer.
    const auto closing = tactical::lead_point(at(700, 0), at(0, 0), at(-5, 0), units(25));
    expect(closing && near(closing->x, 583333) && closing->y.raw() == 0, "W-10: a closing target is met nearer");
    // Crossing at 5 per frame: 700^2 + 25 t^2 = 625 t^2, t = 28.577, 142.887 along its path.
    const auto crossing = tactical::lead_point(at(700, 0), at(0, 0), at(0, 5), units(25));
    expect(crossing && crossing->x == units(700) && near(crossing->y, 142887), "W-10: a crossing target is led");
    // The aim point is measured from the shot's origin, not the shooter.
    const auto offset = tactical::lead_point(at(710, 20), at(10, 20), at(0, 5), units(25));
    expect(offset && near(offset->y, 162887), "W-10: the lead starts at the muzzle and keeps the aim offset");
    expect(!tactical::lead_point(at(100, 0), at(0, 0), at(30, 0), units(25)),
        "W-10: no shot meets a target that outruns it; the attempt fails");
    // WWP-51: these three points lie on a circle of radius 100. From its centre,
    // a speed-100 projectile meets the target after one frame, at angle sqrt(0.8).
    const auto arc = tactical::detail::lead_history(at(100, 0), at(60, -80), at(-28, -96),
        at(100, 0), at(0, 0), units(100));
    expect(arc && near(arc->x, 62597) && near(arc->y, 77985),
        "WWP-51: a turning target is met on its circle, rather than its tangent");
    const auto reversed = tactical::detail::lead_history(at(100, 0), at(60, 80), at(-28, 96),
        at(100, 0), at(0, 0), units(100));
    expect(reversed && arc && reversed->x == arc->x && reversed->y.raw() == -arc->y.raw(),
        "WWP-51: mirrored history reverses the predicted arc");
    const auto raised = tactical::detail::lead_history(at(100, 0), at(60, -80), at(-28, -96),
        at(100, 0, 20), at(0, 0), units(100));
    expect(raised && arc && raised->x == arc->x && raised->y == arc->y && raised->z == units(20),
        "WWP-51: a selected aim offset is retained after predicting the centre");
    const auto line = tactical::detail::lead_history(at(700, 0), at(705, 0), at(710, 0),
        at(700, 0), at(0, 0), units(25));
    expect(line == closing, "WWP-51: aligned history retains linear interception");
    const auto repeated = tactical::detail::lead_history(at(700, 0), at(700, 0), at(700, 0),
        at(700, 0), at(0, 0), units(25));
    expect(repeated == still, "WWP-51: a stationary history retains its aim");
    const auto broad = tactical::detail::lead_history(at(5000, 0), at(3000, -4000), at(-1400, -4800),
        at(5000, 0), at(0, 0), units(5000));
    expect(broad == tactical::lead_point(at(5000, 0), at(0, 0), at(2000, 4000), units(5000)),
        "WWP-51: a circle above the radius limit uses linear interception");
    auto retained = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(300, 0))}));
    const auto initial_bytes = retained.canonical_state_bytes();
    const std::array<std::uint8_t, 4> history_tag{'P', 'H', 'S', 'T'};
    expect(std::search(initial_bytes.begin(), initial_bytes.end(), history_tag.begin(), history_tag.end())
        == initial_bytes.end(), "PHST: a fresh session has no position-history block");
    (void)run(retained, 1);
    const auto stationary_bytes = retained.canonical_state_bytes();
    expect(std::search(stationary_bytes.begin(), stationary_bytes.end(), history_tag.begin(), history_tag.end())
        == stationary_bytes.end(), "PHST: stationary targets keep history absent");
    tactical::MotionTable motion;
    motion.rules.arc_degrees = units(15);
    motion.rules.expansion_distance = units(300);
    tactical::MotionProfile moving;
    moving.type_id = bomber_type;
    moving.max_speed = moving.acceleration = moving.deceleration = units(80);
    moving.rate_of_turn = units(90);
    moving.turn_in_place_slowdown = units(1);
    motion.profiles.push_back(moving);
    auto created = tactical::TacticalSession::create(
        setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(300, 0))}),
        sensors(), {}, motion, std::nullopt, table());
    expect(static_cast<bool>(created), "PHST: a moving-target session is created");
    if (!created) return;
    auto tracked = std::move(created).value();
    expect(static_cast<bool>(tracked.submit({{0, 2, 0}, {2}, tactical::MovePayload{at(300, 1000)}})),
        "PHST: the target's move is queued");
    (void)run(tracked, 10);
    const auto history_bytes = tracked.canonical_state_bytes();
    constexpr auto block_size = std::size_t{20 + 56};
    expect(history_bytes.size() >= block_size && std::equal(history_tag.begin(), history_tag.end(),
        history_bytes.end() - block_size), "PHST: the moving target appends its versioned history block");
    tracked.scramble_storage_for_testing();
    expect(tracked.canonical_state_bytes() == history_bytes, "PHST: registry reconstruction preserves history");
}

// PHST is part of the checkpoint (review of the WWP-51 change): a target with history, saved while
// it is shot at, restores with its two preceding positions and the run then continues byte for byte
// like the live one. A restored session without them would lead the target linearly again.
void test_history_checkpoint() {
    tactical::MotionTable motion;
    motion.rules.arc_degrees = units(15);
    motion.rules.expansion_distance = units(300);
    tactical::MotionProfile moving;
    moving.type_id = bomber_type;
    moving.max_speed = moving.acceleration = moving.deceleration = units(80);
    moving.rate_of_turn = units(90);
    moving.turn_in_place_slowdown = units(1);
    motion.profiles.push_back(moving);
    const std::array<std::uint8_t, 4> history_tag{'P', 'H', 'S', 'T'};
    std::vector<std::string> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const auto label = "PHST checkpoint (" + std::to_string(workers) + " workers): ";
        auto created = tactical::TacticalSession::create(
            setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(300, 0))}),
            sensors(), {}, motion, std::nullopt, table());
        expect(static_cast<bool>(created), label + "the session is created");
        if (!created) return;
        auto live = std::move(created).value();
        expect(static_cast<bool>(live.submit({{0, 2, 0}, {2}, tactical::MovePayload{at(300, 1000)}})),
            label + "the target's move is queued");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto step = [&](tactical::TacticalSession& value) {
            const auto stepped = value.step(executor);
            expect(static_cast<bool>(stepped), label + "the step succeeds");
            return stepped ? stepped.value().state_sha256 : std::string{};
        };
        for (int tick = 0; tick < 10; ++tick) (void)step(live);
        const auto live_bytes = live.canonical_state_bytes();
        expect(std::search(live_bytes.begin(), live_bytes.end(), history_tag.begin(), history_tag.end())
            != live_bytes.end(), label + "the moving target has history at the save");
        const auto saved = live.save_checkpoint_state();
        auto fresh = tactical::TacticalSession::from_replay(live.record(), sensors(), {}, motion, std::nullopt, table());
        expect(saved && fresh, label + "the save and a fresh session exist");
        if (!saved || !fresh) return;
        auto restored = std::move(fresh).value();
        expect(static_cast<bool>(restored.load_checkpoint_state(saved.value())), label + "the checkpoint loads");
        expect(restored.canonical_state_bytes() == live_bytes, label + "the restored state keeps the history");
        const auto resaved = restored.save_checkpoint_state();
        expect(resaved && resaved.value() == saved.value(), label + "the checkpoint round-trips");
        std::vector<std::string> hashes;
        for (int tick = 0; tick < 30; ++tick) {
            const auto expected = step(live);
            expect(step(restored) == expected, label + "the restored run follows the live run");
            hashes.push_back(expected);
        }
        if (workers == 1U) reference = hashes;
        else expect(hashes == reference, label + "the continuation hashes like one worker");
    }
}


// --- Turning toward an ordered target (A-04 to A-07, #361) --------------------------------------

// The shooter turns in place at 1.5 degrees per frame with a slowdown of 2 (0.75 per frame).
[[nodiscard]] tactical::MotionTable turning_motion() {
    tactical::MotionTable motion;
    motion.rules.arc_degrees = units(15);
    motion.rules.expansion_distance = units(300);
    tactical::MotionProfile profile;
    profile.type_id = shooter_type;
    profile.max_speed = units(3);
    profile.acceleration = Fixed::from_raw(one / 20);
    profile.deceleration = Fixed::from_raw(one / 20);
    profile.rate_of_turn = Fixed::from_raw(3 * one / 2);
    profile.turn_in_place_slowdown = units(2);
    motion.profiles.push_back(profile);
    return motion;
}

[[nodiscard]] tactical::TacticalSession turning_session(
    const tactical::TacticalSetup& value, const tactical::CombatTable& combat = table()) {
    auto created = tactical::TacticalSession::create(value, sensors(), {}, turning_motion(), std::nullopt, combat);
    expect(static_cast<bool>(created), "turning session is created");
    return std::move(created).value();
}

[[nodiscard]] double yaw_of(const tactical::TacticalSession& value, const eawr::sim::EntityId id) {
    for (const auto& state : value.units()) {
        if (state.entity_id != id) continue;
        const auto yaw = tactical::yaw_degrees(state.rotation);
        return yaw ? static_cast<double>(yaw.value().raw()) / static_cast<double>(one) : 1000.0;
    }
    return 1000.0;
}

void test_banked_fire() {
    // WWP-73/74: an off-axis gun follows the hull bank for hardpoint, own, SPECIAL and missile fire.
    // A level muzzle is several units away by the time the narrow yaw cone admits this turn.
    for (const unsigned kind : {0U, 1U, 2U, 3U}) {
        auto content = table();
        auto& gun = content.profiles.front().weapons.front();
        gun.fire_a = at(5, 20, 40);
        gun.has_fire_b = false;
        gun.fire_axes = std::array<math::Vec3, 3>{at(1, 0), at(0, 1), at(0, 0, 1)};
        gun.cone_width = units(40); gun.cone_height = units(180);
        gun.min_recharge_hundredths = gun.max_recharge_hundredths = 10;
        gun.pulse_count = 1;
        gun.special = kind == 2;
        if (kind == 1) {
            gun.hardpoint = tactical::object_weapon;
            gun.muzzles = {gun.fire_a};
        }
        gun.shot.emplace();
        gun.shot->speed = units(25); gun.shot->damage = units(1); gun.shot->max_travel = units(700);
        gun.shot->homing = kind == 3;
        if (kind == 3) gun.shot->turn_rate = units(1);
        auto motion = turning_motion();
        motion.profiles.front().bank_angle = units(20);
        motion.profiles.front().roll_rate = Fixed::from_raw(24 * one / 100);
        tactical::DurabilityTable health;
        health.damage.emplace();
        health.damage->shield_recharge_frames = 1;
        const auto initial = setup({unit(1, shooter_type, 1, at(0, 0)),
            unit(2, bomber_type, 2, at(0, 300), true)});
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto created = tactical::TacticalSession::create(initial, sensors(), health, motion, std::nullopt, content);
            expect(static_cast<bool>(created), "WWP-73: synthetic banked combat session creates");
            if (!created) continue;
            auto& value = created.value();
            expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})),
                "WWP-73: banked turn receives attack");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            bool witnessed = false;
            for (unsigned tick = 0; tick < 125; ++tick) {
                const auto stepped = value.step(executor);
                expect(static_cast<bool>(stepped), "WWP-73: banked turn steps");
                if (!stepped) break;
                hashes.push_back(stepped.value().state_sha256);
                const auto& snapshot = *stepped.value().snapshot;
                const auto source = std::find_if(snapshot.instances().begin(), snapshot.instances().end(),
                    [](const auto& entry) { return entry.entity_id == 1; });
                expect(source != snapshot.instances().end(), "WWP-73: banked shooter is published");
                if (source == snapshot.instances().end()) continue;
                const auto roll = value.roll_degrees(1).value_or(Fixed{});
                expect(value.tick_work().banked_matrix_builds <= 1U,
                    "WWP-73: combat and snapshot reuse at most one banked matrix per rolling unit");
                for (const auto& event : snapshot.combat_events()) {
                    if (event.kind != tactical::CombatEventKind::weapon_fired || event.shooter != 1) continue;
                    const auto muzzle = math::transform_point(source->fixed_transform, gun.fire_a).value();
                    expect(math::length(math::Vec3{Fixed::from_raw(muzzle.x.raw() - event.origin.x.raw()),
                        Fixed::from_raw(muzzle.y.raw() - event.origin.y.raw()),
                        Fixed::from_raw(muzzle.z.raw() - event.origin.z.raw())}).value().raw() <= 64,
                        "WWP-73: projectile release aligns with the drawn banked gun");
                    const auto projectile = std::find_if(snapshot.projectiles().rbegin(), snapshot.projectiles().rend(),
                        [&](const auto& entry) { return entry.shooter == 1 && entry.position == event.origin; });
                    expect(projectile != snapshot.projectiles().rend(), "WWP-74: released projectile begins at banked muzzle");
                    if (projectile != snapshot.projectiles().rend()) {
                        const auto ray = math::Vec3{Fixed::from_raw(event.aim.x.raw() - event.origin.x.raw()),
                            Fixed::from_raw(event.aim.y.raw() - event.origin.y.raw()),
                            Fixed::from_raw(event.aim.z.raw() - event.origin.z.raw())};
                        const auto direction = math::normalize(ray).value();
                        const auto flight = math::normalize(projectile->step).value();
                        expect(math::dot(direction, flight).value() > Fixed::from_raw(one - 64),
                            "WWP-74: launch flies toward the aim point from the banked muzzle");
                    }
                    witnessed = witnessed || std::llabs(roll.raw()) > units(10).raw();
                }
            }
            expect(witnessed, "WWP-73: synthetic gun fires during a substantial bank");
            if (reference.empty()) reference = hashes;
            expect(hashes == reference, "WWP-73/74: banked firing hashes agree on 1/2/4/8 workers");
        }
    }
}

void test_banked_command_and_staged_frames() {
    // WWP-73/74: commanded planetary pulse one, manual admission and staged publication
    // must agree with the same drawn bone. The manual cone is deliberately narrow in pitch:
    // rolling its broadside axis admits the banked target and excludes the level target.
    for (const unsigned route : {0U, 1U, 2U}) {
        const bool planetary = route == 0;
        auto content = table();
        auto& profile = content.profiles.front();
        profile.star_base = !planetary;
        profile.special_weapon = planetary;
        if (planetary) profile.planetary_weapon = tactical::PlanetaryWeaponProfile{0, 1, 200, 2, bomber_bit};
        auto& gun = profile.weapons.front();
        gun.special = true;
        gun.opportunity_when_idle = gun.opportunity_when_targeting = false;
        gun.requires_manual_target = !planetary;
        gun.hardpoint = planetary ? tactical::object_weapon : 0;
        gun.fire_a = at(5, 20, 40); gun.has_fire_b = false;
        if (planetary) gun.muzzles = {gun.fire_a};
        gun.fire_axes = std::array<math::Vec3, 3>{at(0, 1), at(-1, 0), at(0, 0, 1)};
        gun.cone_width = units(360); gun.cone_height = units(planetary ? 180 : 4);
        gun.pulse_count = planetary ? 2 : 1;
        gun.min_recharge_hundredths = gun.max_recharge_hundredths = 10;
        gun.shot.emplace(); gun.shot->speed = units(25); gun.shot->damage = units(1);
        gun.shot->max_travel = units(1000);
        auto motion = turning_motion();
        motion.profiles.front().bank_angle = units(20);
        motion.profiles.front().roll_rate = Fixed::from_raw(48 * one / 100);
        tactical::DurabilityTable health;
        health.damage.emplace(); health.damage->shield_recharge_frames = 1;
        tactical::EconomyRules economy;
        economy.players = {{1, units(100), 20, false}, {2, units(100), 20, false}};
        tactical::BuildOption option{90, tactical::BuildKind::upgrade, tactical::BuildQueue::upgrades,
            units(1), 1, 1, 0, true};
        economy.menus = {{shooter_type, 1, {option}}};
        tactical::UpgradeProfile unlock;
        unlock.type = 90; unlock.special_unlocks = {{false, false}};
        auto bonus_option = option;
        bonus_option.type = 91;
        economy.menus.front().options.push_back(bonus_option);
        tactical::UpgradeProfile upgrade;
        upgrade.type = 91;
        tactical::UpgradeBonus bonus;
        bonus.applicable = {shooter_type}; bonus.percentages[1] = Fixed::from_raw(one / 4);
        upgrade.bonuses = {bonus};
        economy.upgrades = {unlock, upgrade};
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const auto initial = setup({unit(1, shooter_type, 1, at(0, 0)),
                unit(3, transport_type, 1, at(-500, 0))});
            auto created = tactical::TacticalSession::create(initial, sensors(), health, motion,
                std::nullopt, content, {}, {}, economy);
            expect(static_cast<bool>(created), "WWP-73: banked command fixture creates");
            if (!created) {
                std::cerr << "WWP-73 banked command setup: " << created.error().message << '\n';
                continue;
            }
            auto& value = created.value();
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::BuyPayload{90}})),
                "WWP-73: banked command unlock submits");
            expect(static_cast<bool>(value.submit({{0, 1, 1}, {1}, tactical::FacePayload{at(0, 10000)}})),
                "WWP-73: banked command turn submits");
            std::vector<std::string> hashes;
            for (unsigned tick = 0; tick < 50; ++tick) {
                const auto stepped = value.step(executor);
                expect(static_cast<bool>(stepped), "WWP-73: banked command warmup steps");
                if (!stepped) break;
                hashes.push_back(stepped.value().state_sha256 + stepped.value().snapshot->sha256());
            }
            expect(std::llabs(value.roll_degrees(1).value_or(Fixed{}).raw()) > units(10).raw(),
                "WWP-73: commanded fixture has a substantial bank");
            const auto source_frame = value.snapshot()->instances().front().fixed_transform;
            const auto source_state = value.units().front();
            const auto level_frame = math::to_matrix(source_state.rotation, source_state.position).value();
            const auto position = math::transform_point(route == 2 ? level_frame : source_frame, at(5, 320, 40)).value();
            const auto target = value.stage_spawn(unit(2, bomber_type, 2, position));
            expect(static_cast<bool>(target), "WWP-73: banked command target stages");
            if (!target) continue;
            expect(value.snapshot()->instances().front().fixed_transform == source_frame,
                "WWP-73: stage add preserves the rolling hull's published frame");
            expect(static_cast<bool>(value.stage_remove(3)), "WWP-73: unrelated staged unit removes");
            expect(value.snapshot()->instances().front().fixed_transform == source_frame,
                "WWP-73: stage remove preserves the rolling hull's published frame");
            // Frozen banked and level admission must disagree, independently of the command result.
            if (!planetary) {
                auto own = value.snapshot()->instances().front();
                const auto& enemy = value.snapshot()->instances().back();
                const auto banked = tactical::manual_special_fire_admission(value.snapshot()->players(), own, enemy, false, 0);
                own.fixed_transform = level_frame;
                const auto level = tactical::manual_special_fire_admission(value.snapshot()->players(), own, enemy, false, 0);
                expect(banked && banked.value().has_value() == (route == 1)
                    && level && level.value().has_value() == (route == 2),
                    "WWP-73: manual fixture distinguishes rolled and level cone admission");
            }
            expect(static_cast<bool>(value.submit({{50, 1, 2}, {1}, tactical::SpecialFirePayload{target.value()}})),
                "WWP-73: banked SPECIAL command submits");
            expect(static_cast<bool>(value.submit({{50, 1, 3}, {1}, tactical::BuyPayload{91}})),
                "WWP-73: rolling hull receives an upgrade-bonus purchase");
            unsigned accepted = 0, rejected = 0, shots = 0, pulses = 0;
            for (unsigned tick = 50; tick < 56; ++tick) {
                const auto stepped = value.step(executor);
                expect(static_cast<bool>(stepped), "WWP-73: banked SPECIAL command steps");
                if (!stepped) break;
                hashes.push_back(stepped.value().state_sha256 + stepped.value().snapshot->sha256());
                const auto& snapshot = *stepped.value().snapshot;
                const auto& own = snapshot.instances().front();
                const auto state = value.units().front();
                const auto drawn = math::to_matrix(tactical::banked_rotation(state.rotation,
                    value.roll_degrees(1).value_or(Fixed{})).value(), state.position).value();
                expect(own.fixed_transform == drawn, "WWP-73: next step republishes the same banked rule");
                if (tick == 55) {
                    expect(std::any_of(value.ledgers().front().completed.begin(), value.ledgers().front().completed.end(),
                        [](const auto& held) { return held.type == 91; }),
                        "WWP-73: upgrade-bonus republish is exercised while the hull remains banked");
                    expect(std::llabs(value.roll_degrees(1).value_or(Fixed{}).raw()) > units(10).raw(),
                        "WWP-73: bonus publication occurs during a substantial bank");
                }
                for (const auto& event : snapshot.events()) {
                    if (event.order == tactical::OrderKind::special_fire) {
                        accepted += event.kind == tactical::EventKind::order_accepted ? 1U : 0U;
                        rejected += event.kind == tactical::EventKind::order_rejected ? 1U : 0U;
                    }
                    pulses += event.kind == tactical::EventKind::special_weapon_fired ? 1U : 0U;
                }
                for (const auto& event : snapshot.combat_events()) {
                    if (event.kind != tactical::CombatEventKind::weapon_fired || event.shooter != 1) continue;
                    ++shots;
                    const auto muzzle = math::transform_point(drawn, gun.fire_a).value();
                    expect(math::length(math::Vec3{Fixed::from_raw(muzzle.x.raw() - event.origin.x.raw()),
                        Fixed::from_raw(muzzle.y.raw() - event.origin.y.raw()),
                        Fixed::from_raw(muzzle.z.raw() - event.origin.z.raw())}).value().raw() <= 64,
                        "WWP-73/74: commanded first and later releases leave the drawn banked gun");
                    expect(std::any_of(snapshot.projectiles().begin(), snapshot.projectiles().end(),
                        [&](const auto& projectile) { return projectile.shooter == 1 && projectile.position == event.origin; }),
                        "WWP-74: commanded projectile starts at its banked release");
                }
            }
            expect(accepted == (route == 2 ? 0U : 1U) && rejected == (route == 2 ? 1U : 0U)
                && shots == (planetary ? 2U : route == 1 ? 1U : 0U) && pulses == (planetary ? 2U : 0U),
                "WWP-73: planetary pulses and manual admission agree with banked combat firing");
            if (reference.empty()) reference = hashes;
            expect(hashes == reference, "WWP-73/74: command and staged snapshots agree on 1/2/4/8 workers");
        }
    }
}

void test_attack_turn() {
    test_banked_fire();
    test_banked_command_and_staged_frames();
    const auto fired_at = [](const std::vector<Shot>& shots, const eawr::sim::EntityId target) {
        return std::any_of(shots.begin(), shots.end(), [&](const Shot& shot) {
            return shot.kind == tactical::CombatEventKind::weapon_fired && shot.target == target;
        });
    };
    // A bomber on the starboard quarter, outside the 45-degree forward cone: -170.54 degrees.
    const auto quarter = [] {
        return setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(-300, -50), true)});
    };
    const double bearing = -180.0 + 9.462322208025617;
    // Idle (A-05): an acquired target does not turn the unit, and nothing fires.
    auto idle = turning_session(quarter());
    expect(run(idle, 120).empty() && yaw_of(idle, 1) == 0.0, "idle: the unit keeps its heading and holds fire");
    // Auto_Rotate_For_Space_Targeting set (A-05): the scanned target turns the unit as an order would.
    auto rotating = table();
    rotating.auto_rotate_for_targeting = true;
    auto scanned = turning_session(quarter(), rotating);
    const auto scanned_shots = run(scanned, 300);
    expect(std::abs(yaw_of(scanned, 1) - bearing) < 1e-3 && fired_at(scanned_shots, 2),
        "A-05: with Auto_Rotate_For_Space_Targeting an idle unit turns to its scanned target and fires");
    // Ordered (A-04): the order of tick 0 reaches targeting at tick 1; the turn starts at frame 2
    // and first moves the unit at frame 3, the short way at 0.75 degrees per frame.
    auto ordered = turning_session(quarter());
    expect(static_cast<bool>(ordered.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "attack order is queued");
    static_cast<void>(run(ordered, 2));
    expect(yaw_of(ordered, 1) == 0.0, "ordered: the heading is unchanged through frame 2");
    const auto plan = ordered.motion_state(1);
    expect(plan && plan->kind == tactical::MotionKind::turn && plan->start_tick == 2, "ordered: a turn in place from frame 2");
    static_cast<void>(run(ordered, 1));
    expect(std::abs(yaw_of(ordered, 1) + 0.75) < 1e-4, "ordered: frame 3 turns 0.75 degrees to starboard");
    const auto shots = run(ordered, 300);
    expect(std::abs(yaw_of(ordered, 1) - bearing) < 1e-3, "ordered: the turn ends on the bearing to the target");
    expect(fired_at(shots, 2), "ordered: the forward weapon fires once the target is ahead");
    expect(ordered.units().front().position == at(0, 0), "ordered: the unit turns without moving");
    // Within 10 degrees (A-07) the unit does not turn; the target is outside the 45-degree cone's
    // half width only when more than 22.5 degrees off, so it also fires.
    auto near = turning_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(300, 50), true)}));
    expect(static_cast<bool>(near.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "attack order is queued");
    const auto near_shots = run(near, 120);
    expect(yaw_of(near, 1) == 0.0 && fired_at(near_shots, 2), "within 10 degrees: no turn, the weapon fires");
    // Beyond Targeting_Max_Attack_Distance the unit does not turn in place: it closes on the target
    // (space-orders OR-05, #452) with a move to the slot 900 units short of it.
    auto far = turning_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(-1200, -50), true)}));
    expect(static_cast<bool>(far.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "attack order is queued");
    static_cast<void>(run(far, 1));
    const auto closing = far.motion_state(1);
    expect(closing && closing->kind == tactical::MotionKind::path && closing->start_tick == 1,
        "out of attack range: a move from frame 1, not a turn in place");
    expect(closing && std::abs(static_cast<double>(closing->target.x.raw()) / one + 300.8) < 0.5
            && std::abs(static_cast<double>(closing->target.y.raw()) / one + 12.5) < 0.5,
        "out of attack range: the slot 900 units short of the target");
    // A-06: a port broadside with more AI combat power than the forward weapon puts the target
    // on the left beam: heading = bearing - 90 = 99.46 degrees.
    auto broadside = table();
    auto port = ion();
    port.hardpoint = 1;
    port.cone_width = units(175);
    port.fire_axes = std::array<math::Vec3, 3>{at(0, 1), at(-1, 0), at(0, 0, 1)};
    port.ai_combat_power = units(2);
    port.shot = tactical::ShotProfile{units(10), tactical::no_type_index, units(20), units(700), true, true, {}};
    broadside.profiles[0].weapons[0].ai_combat_power = units(1);
    broadside.profiles[0].weapons[0].shot = port.shot;
    broadside.profiles[0].weapons.push_back(port);
    broadside.profiles[0].hardpoints.push_back({1, at(0, 5), true});
    auto beam = turning_session(quarter(), broadside);
    expect(static_cast<bool>(beam.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "attack order is queued");
    static_cast<void>(run(beam, 200));
    expect(std::abs(yaw_of(beam, 1) - (bearing - 90.0 + 360.0)) < 1e-3, "broadside: the port side turns to the target");
    // A projectile that does no hull damage does not count: the forward weapon wins again.
    auto harmless = broadside;
    harmless.profiles[0].weapons[1].shot->hitpoint_damage = false;
    auto ahead = turning_session(quarter(), harmless);
    expect(static_cast<bool>(ahead.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "attack order is queued");
    static_cast<void>(run(ahead, 300));
    expect(std::abs(yaw_of(ahead, 1) - bearing) < 1e-3, "no hull damage: the bow turns to the target");
    // The same turn and fire at 1, 2, 4 and 8 workers.
    std::vector<std::string> finals;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        auto value = turning_session(quarter(), broadside);
        expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "attack order is queued");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (int tick = 0; tick < 240; ++tick) {
            const auto stepped = value.step(executor);
            expect(static_cast<bool>(stepped), "worker step succeeds");
            if (!stepped) break;
        }
        finals.push_back(value.state_sha256());
    }
    expect(finals.size() == 4 && std::all_of(finals.begin(), finals.end(), [&](const std::string& hash) { return hash == finals[0]; }),
        "attack turn: 1, 2, 4 and 8 workers end on the same state");
}

// The turn motion with the bomber (fast, to leave the attack distance within a few frames) and the
// hardpoint-less gunship able to move too.
[[nodiscard]] tactical::MotionTable turning_motion_all() {
    auto motion = turning_motion();
    tactical::MotionProfile bomber;
    bomber.type_id = bomber_type;
    bomber.max_speed = units(80);
    bomber.acceleration = units(80);
    bomber.deceleration = units(80);
    bomber.rate_of_turn = units(90);
    bomber.turn_in_place_slowdown = units(1);
    tactical::MotionProfile gunship = motion.profiles.front();
    gunship.type_id = gunship_type;
    motion.profiles.push_back(bomber);
    motion.profiles.push_back(gunship);
    return motion;
}

[[nodiscard]] tactical::TacticalSession turning_session_all(const tactical::TacticalSetup& value,
    const tactical::CombatTable& combat = table(), const tactical::DurabilityTable& durability = {}) {
    auto created = tactical::TacticalSession::create(value, sensors(), durability, turning_motion_all(), std::nullopt, combat);
    expect(static_cast<bool>(created), "turning session is created");
    return std::move(created).value();
}

// A weapon on hardpoint `hardpoint` whose fire bone's x axis points to `side` (+1 port, -1
// starboard), covering only that beam, with hull damage and the given AI combat power.
[[nodiscard]] tactical::WeaponProfile beam_weapon(const std::uint32_t hardpoint, const std::int64_t side, const std::int64_t power) {
    auto weapon = ion();
    weapon.hardpoint = hardpoint;
    weapon.cone_width = units(175);
    weapon.fire_axes = std::array<math::Vec3, 3>{at(0, side), at(-side, 0), at(0, 0, 1)};
    weapon.ai_combat_power = units(power);
    weapon.shot = tactical::ShotProfile{units(10), tactical::no_type_index, units(20), units(700), true, true, {}};
    return weapon;
}

void test_attack_turn_edges() {
    // --- A-06 tie: nothing ahead, equal port and starboard power. FoC keeps +90 unless turning the
    // left beam onto the target (|90 - d|) is less than facing it (|d|), d the relative bearing.
    auto tie = table();
    tie.profiles[0].weapons = {beam_weapon(0, -1, 1), beam_weapon(1, 1, 1)};
    tie.profiles[0].hardpoints = {{0, at(0, -5), true}, {1, at(0, 5), true}};
    const auto tie_turn = [&](const math::Vec3 target) {
        auto value = turning_session_all(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, target, true)}), tie);
        expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "attack order is queued");
        static_cast<void>(run(value, 300));
        return yaw_of(value, 1);
    };
    // 20.07 degrees to the left: 69.93 is not less than 20.07, so +90 (heading 110.07), although
    // the left beam is the nearer one.
    const double left20 = std::atan2(103.0, 282.0) * 180.0 / 3.14159265358979323846;
    expect(std::abs(tie_turn(at(282, 103)) - (left20 + 90.0)) < 1e-3, "tie, target 20 degrees left: +90");
    // 60.02 degrees to the left: 29.98 is less than 60.02, so -90 (heading -29.98).
    const double left60 = std::atan2(260.0, 150.0) * 180.0 / 3.14159265358979323846;
    expect(std::abs(tie_turn(at(150, 260)) - (left60 - 90.0)) < 1e-3, "tie, target 60 degrees left: -90");

    // --- Every weapon hardpoint destroyed: no side has power, the adjustment is 0 and the bow
    // turns to the target (with the port broadside alive it would be -90).
    const double quarter_bearing = -180.0 + 9.462322208025617;
    auto broadside = table();
    broadside.profiles[0].weapons[0].ai_combat_power = units(1);
    broadside.profiles[0].weapons[0].shot = beam_weapon(1, 1, 2).shot;
    broadside.profiles[0].weapons.push_back(beam_weapon(1, 1, 2));
    broadside.profiles[0].hardpoints.push_back({1, at(0, 5), true});
    tactical::DurabilityTable durability;
    tactical::HardpointProfile weapon_hardpoint;
    weapon_hardpoint.role = tactical::HardpointRole::weapon;
    weapon_hardpoint.destroyable = true;
    weapon_hardpoint.max_health = units(100);
    durability.profiles.push_back({shooter_type, units(1000), units(3), false, {weapon_hardpoint, weapon_hardpoint}});
    const auto quarter = [] {
        return setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(-300, -50), true)});
    };
    auto intact = turning_session_all(quarter(), broadside, durability);
    expect(static_cast<bool>(intact.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "attack order is queued");
    static_cast<void>(run(intact, 300));
    expect(std::abs(yaw_of(intact, 1) - (quarter_bearing - 90.0 + 360.0)) < 1e-3, "intact broadside: the port side turns");
    auto wrecked = turning_session_all(quarter(), broadside, durability);
    expect(static_cast<bool>(wrecked.submit({{0, 1, 0}, {1}, tactical::DamagePayload{units(100), 0}})), "damage is queued");
    expect(static_cast<bool>(wrecked.submit({{0, 1, 1}, {1}, tactical::DamagePayload{units(100), 1}})), "damage is queued");
    expect(static_cast<bool>(wrecked.submit({{0, 1, 2}, {1}, tactical::AttackPayload{2}})), "attack order is queued");
    const auto wrecked_shots = run(wrecked, 300);
    expect(std::abs(yaw_of(wrecked, 1) - quarter_bearing) < 1e-3, "all weapon hardpoints destroyed: the bow turns");
    expect(std::none_of(wrecked_shots.begin(), wrecked_shots.end(), [](const Shot& shot) {
        return shot.kind == tactical::CombatEventKind::weapon_fired;
    }), "all weapon hardpoints destroyed: nothing fires");

    // --- A type without hardpoints (the gunship, an object weapon only) turns toward the target
    // it scans for itself, without an order, straight at the bearing.
    auto gunship = turning_session_all(setup({unit(1, gunship_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(-300, -50), true)}));
    static_cast<void>(run(gunship, 300));
    expect(gunship.combat_state(1)->attack_target == 2 && !gunship.combat_state(1)->direct,
        "hardpoint-less: the scan's target, not an order");
    expect(std::abs(yaw_of(gunship, 1) - quarter_bearing) < 1e-3, "hardpoint-less: it turns to face the bearing");

    // --- Orders during the turn. The ordered turn to the quarter lasts from frame 3 to about 230.
    const auto ordered = [&](std::vector<tactical::UnitState> extra = {}) {
        std::vector<tactical::UnitState> all{unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(-300, -50), true)};
        all.insert(all.end(), extra.begin(), extra.end());
        auto value = turning_session_all(setup(std::move(all)));
        expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "attack order is queued");
        static_cast<void>(run(value, 60));
        expect(yaw_of(value, 1) < -40.0 && yaw_of(value, 1) > -50.0, "mid-turn: about 43 degrees round at frame 60");
        return value;
    };
    // A face order replaces the turn and ends the attack (A-03): the unit ends facing the point.
    auto faced = ordered();
    expect(static_cast<bool>(faced.submit({{60, 1, 1}, {1}, tactical::FacePayload{at(0, 300)}})), "face order is queued");
    static_cast<void>(run(faced, 300));
    expect(std::abs(yaw_of(faced, 1) - 90.0) < 1e-3, "face mid-turn: the unit faces the ordered point");
    expect(!faced.combat_state(1)->direct, "face mid-turn: the attack order ends");
    // A new attack order retargets but the turn under way completes; the unit is checked again
    // at rest and then turns to the new target.
    auto retarget = ordered({unit(3, bomber_type, 2, at(0, 300), true)});
    expect(static_cast<bool>(retarget.submit({{60, 1, 1}, {1}, tactical::AttackPayload{3}})), "second attack order is queued");
    static_cast<void>(run(retarget, 100));
    expect(retarget.combat_state(1)->attack_target == 3 && retarget.combat_state(1)->direct, "attack mid-turn: the new target");
    // Frame 160: 118.5 degrees round, still turning away from the new target (bearing 90).
    expect(std::abs(yaw_of(retarget, 1) + 118.5) < 1e-3, "attack mid-turn: the first turn carries on");
    static_cast<void>(run(retarget, 400));
    expect(std::abs(yaw_of(retarget, 1) - 90.0) < 1e-3, "attack mid-turn: then it turns to the new target");
    // The target dies mid-turn: the target clears, the turn under way completes and nothing more.
    auto killed = ordered();
    expect(static_cast<bool>(killed.stage_remove(2)), "the target is removed");
    static_cast<void>(run(killed, 300));
    expect(killed.combat_state(1)->attack_target == 0, "target dies mid-turn: the target clears");
    expect(std::abs(yaw_of(killed, 1) - quarter_bearing) < 1e-3, "target dies mid-turn: the turn completes");
    // The target leaves the attack distance mid-turn and stays in sensor range (it flies to
    // (-300, 1800)); a target that leaves sensor range is dropped (T-01) and not followed.
    auto fled = ordered();
    expect(static_cast<bool>(fled.submit({{60, 2, 0}, {2}, tactical::MovePayload{at(-300, 1800)}})), "the target's move is queued");
    static_cast<void>(run(fled, 300));
    const auto fled_units = fled.units();
    const auto target_state = std::find_if(fled_units.begin(), fled_units.end(),
        [](const tactical::UnitState& state) { return state.entity_id == 2; });
    expect(target_state != fled_units.end() && target_state->position.y > units(1700), "the target has left the attack distance");
    // Within ten frames of it leaving, the unit plans an approach (space-orders OR-06, #452) and
    // closes to its slot, inside the attack distance.
    const auto chasing = fled.motion_state(1);
    expect(chasing && chasing->kind == tactical::MotionKind::path, "target leaves range: the unit closes on it");
    static_cast<void>(run(fled, 900));
    const auto closed = fled.units();
    const auto shooter_state = std::find_if(closed.begin(), closed.end(),
        [](const tactical::UnitState& state) { return state.entity_id == 1; });
    const auto dx = static_cast<double>(shooter_state->position.x.raw() - target_state->position.x.raw()) / one;
    const auto dy = static_cast<double>(shooter_state->position.y.raw() - target_state->position.y.raw()) / one;
    expect(std::hypot(dx, dy) <= 1000.0 && std::hypot(dx, dy) > 850.0 && fled.motion_state(1)->kind != tactical::MotionKind::path,
        "target leaves range: the unit stops at its slot, inside the attack distance");
}

// WCC-18 (walk 2 G-6): the best hardpoint of a target. With a priority set the candidates are the
// standing destroyable hardpoints, targetable or not, ranked by Hard_Point_Priorities with
// Hard_Point_Exclusions skipped, then strictly nearer (3D, from the height-adjusted attacker), then
// first in HardPoints order. Without a set: the nearest standing targetable hardpoint.
void test_best_hardpoint() {
    constexpr std::uint8_t laser = 1; // units::HardpointType ordinals
    constexpr std::uint8_t shield = 5;
    constexpr std::uint8_t engine = 6;
    const auto unlisted = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
    tactical::CombatTable table;
    table.priority_sets.resize(2);
    auto& rival = table.priority_sets[1]; // WTA-21: the set a Set_Targeting_Priorities override names; engines first
    rival.unlisted = unlisted;
    rival.hardpoint_ranks.assign(14, unlisted);
    rival.hardpoint_ranks[engine] = units(1);
    auto& set = table.priority_sets[0];
    set.unlisted = unlisted;
    set.hardpoint_ranks.assign(14, unlisted);
    set.hardpoint_ranks[shield] = units(1);
    set.hardpoint_ranks[engine] = units(2);
    tactical::CombatProfile attacker;
    attacker.priority_set = 0;
    tactical::CombatProfile target_profile;
    target_profile.hardpoints = {{0, at(-10, 0), true, laser}, {1, at(0, 30), true, engine},
        {2, at(40, 0), false, shield}, {3, at(-20, 0), true, shield}};
    tactical::DurabilityProfile health;
    for (const bool destroyable : {true, true, true, false}) {
        health.hardpoints.push_back({tactical::HardpointRole::other, destroyable, units(100), {}, {}});
    }
    tactical::DurabilityState hit;
    hit.hull = units(100);
    hit.hardpoints = {units(100), units(100), units(100), Fixed{}};
    tactical::detail::CombatUnit target;
    target.id = 2;
    target.position = at(200, 0);
    target.transform = math::to_matrix(math::identity_quat(), target.position).value();
    target.profile = &target_profile;
    target.durability_profile = &health;
    target.durability = &hit;
    const auto best = [&](const tactical::CombatProfile* who) {
        const auto* chosen = tactical::detail::best_hardpoint(&table, who, target, at(0, 0));
        return chosen != nullptr ? chosen->hardpoint : tactical::no_hardpoint;
    };
    expect(best(&attacker) == 2,
        "WCC-18: the first-listed type wins, targetable or not; a non-destroyable one is no candidate");
    {
        const auto* overridden = tactical::detail::best_hardpoint(&table, &attacker, target, at(0, 0), 1U);
        expect(overridden != nullptr && overridden->hardpoint == 1,
            "WTA-21: a Set_Targeting_Priorities override replaces the type's set for the best hardpoint");
        const auto* kept = tactical::detail::best_hardpoint(&table, &attacker, target, at(0, 0), std::nullopt);
        expect(kept != nullptr && kept->hardpoint == 2, "WTA-21: without an override the type's own set ranks the hardpoints");
        expect(tactical::detail::best_hardpoint(&table, &attacker, target, at(0, 0), 99U)
                == tactical::detail::best_hardpoint(nullptr, &attacker, target, at(0, 0)),
            "WTA-21: an override index the table lacks falls back to the nearest hardpoint");
    }
    expect(tactical::detail::ordered_aim_point(&table, &attacker, target, at(0, 0)) == at(240, 0),
        "WCC-19: the A-04 and approach aim point is the best hardpoint");
    expect(tactical::detail::ordered_aim_point(&table, &attacker, target, at(0, 0), 1) == at(200, 30),
        "OR-25: an ordered standing hardpoint still wins over the best one");
    hit.hardpoints[2] = Fixed{};
    expect(best(&attacker) == 1,
        "WCC-18: a destroyed hardpoint is skipped; the next-listed type wins over a nearer unlisted one");
    set.hardpoint_ranks[engine].reset();
    expect(best(&attacker) == 0, "WCC-18: an excluded type is skipped; an unlisted one ranks after the listed ones");
    set.hardpoint_ranks.assign(14, unlisted);
    hit.hardpoints[2] = units(100);
    expect(best(&attacker) == 0, "WCC-18: a set listing no hardpoints takes the nearest destroyable hardpoint");
    expect(best(nullptr) == 3, "WCC-18: without a priority set, the nearest standing targetable hardpoint");
    const tactical::CombatProfile no_set;
    expect(best(&no_set) == 3, "WCC-18: an attacker type without a set takes the nearest targetable hardpoint");
    set.hardpoint_ranks.clear();
    expect(best(&attacker) == 0, "WCC-18: a type past the rank table ranks unlisted");

    // Ties: equal rank and distance go to the first in HardPoints order; the attacker's
    // Ranged_Target_Z_Adjust raises the point the 3D distance starts from.
    target_profile.hardpoints = {{0, at(0, 10, -5), true, laser}, {1, at(0, -10, 5), true, laser}};
    target.durability_profile = nullptr;
    target.durability = nullptr;
    expect(best(&attacker) == 0, "WCC-18: an exact tie goes to the first hardpoint");
    attacker.ranged_target_z_adjust = units(5);
    expect(best(&attacker) == 1, "WCC-18: the distance starts at the attacker's height-adjusted position");
    attacker.ranged_target_z_adjust = Fixed{};

    // The weapon aim (OR-24, G-W3): an unordered hardpoint is the shooter's best one.
    target_profile.hardpoints = {{0, at(-10, 0), true, laser}, {1, at(0, 30), true, engine},
        {2, at(40, 0), false, shield}, {3, at(-20, 0), true, shield}};
    target.durability_profile = &health;
    target.durability = &hit;
    set.hardpoint_ranks.assign(14, unlisted);
    set.hardpoint_ranks[shield] = units(1);
    tactical::detail::CombatWorld world;
    const std::vector<tactical::Player> owners{{1, 1, 1, tactical::player_flag_commandable},
        {2, 2, 2, tactical::player_flag_commandable}};
    const std::vector<tactical::SnapshotPlayer> relationships{{1, 1, false}, {2, 2, false}};
    world.players = owners;
    world.relationships = relationships;
    world.table = &table;
    auto weapon = ion();
    weapon.hardpoint = tactical::object_weapon;
    weapon.cone_width = weapon.cone_height = units(360);
    weapon.has_fire_b = false;
    weapon.fire_a = {};
    weapon.pulse_count = 1;
    attacker.weapons = {weapon};
    tactical::CombatState state;
    state.attack_target = 2;
    state.direct = true;
    state.weapons.resize(1);
    tactical::detail::CombatUnit self;
    self.id = 1;
    self.owner = self.team = 1;
    self.profile = &attacker;
    self.combat = &state;
    self.transform = math::identity_matrix();
    target.owner = target.team = 2;
    target.visible_to = 1;
    target.previous_position = target.position;
    world.units = {self, target};
    const auto shoot = [&](const std::uint64_t frame) -> std::optional<tactical::CombatEvent> {
        state.weapons[0].countdown = 0;
        state.weapons[0].pulses_left = 1;
        world.frame = frame;
        const auto step = tactical::detail::step_combat(world, world.units.front());
        expect(static_cast<bool>(step), "WCC-18: the attacker's step succeeds");
        if (!step) return std::nullopt;
        state = step.value().state;
        if (step.value().events.empty()) return std::nullopt;
        return step.value().events.front();
    };
    const auto ranked = shoot(10);
    expect(ranked && ranked->target_hardpoint == 2 && ranked->aim == at(240, 0),
        "WCC-18: the weapon aims at the listed shield generator, though it is not targetable");
    attacker.priority_set.reset();
    const auto nearest = shoot(11);
    expect(nearest && nearest->target_hardpoint == 3 && nearest->aim == at(180, 0),
        "WCC-18: without a set the weapon aims at the nearest targetable hardpoint");

    // A-05 + WCC-19: a scanned unit with a weapon hardpoint turns only with auto-rotate,
    // and its facing uses WCC-18 even when the best hardpoint is not the nearest targetable one.
    attacker.priority_set = 0;
    attacker.max_attack_distance = units(1000);
    attacker.weapons[0].hardpoint = 0;
    set.rows = {{target.type_id, units(1)}};
    world.units.front().can_turn = true;
    world.units.back().position = world.units.back().previous_position = at(200, 200);
    world.units.back().transform = math::to_matrix(math::identity_quat(), at(200, 200)).value();
    world.index = tactical::SpaceIndex::build(std::array{
        tactical::SpaceBody{2, 2, at(200, 200)}}).value();
    const auto scanned_turn = [&] {
        state = tactical::CombatState{};
        state.weapons.resize(1);
        world.frame = 20;
        return tactical::detail::step_combat(world, world.units.front());
    };
    table.auto_rotate_for_targeting = false;
    const auto held_heading = scanned_turn();
    expect(held_heading && held_heading.value().state.attack_target == 2
            && !held_heading.value().state.direct && !held_heading.value().face,
        "A-05: a hardpoint unit scans the target but keeps its heading without auto-rotate");
    table.auto_rotate_for_targeting = true;
    const auto best_heading = scanned_turn();
    expect(best_heading && best_heading.value().state.attack_target == 2
            && !best_heading.value().state.direct && best_heading.value().face == at(240, 200),
        "A-05/WCC-19: a scanned hardpoint unit faces the ranked shield, not the nearer hardpoint or centre");
    attacker.priority_set.reset();
    const auto nearest_heading = scanned_turn();
    expect(nearest_heading && nearest_heading.value().face == at(180, 200),
        "A-05/WCC-19: without a priority set the scanned unit faces the nearest targetable hardpoint");
}

// --- Determinism and the golden pin -----------------------------------------------------------


} // namespace combat_test_support
