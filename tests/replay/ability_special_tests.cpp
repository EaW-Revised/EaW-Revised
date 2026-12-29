#include "ability_fixtures.hpp"
#include "../../src/sim/tactical/combat_internal.hpp"
#include "../../src/sim/tactical/session_store_abilities.hpp"
#include "eawr/presentation/console/battle.hpp"

#include <map>
#include <algorithm>
#include <cmath>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ability_tests {

void test_rocket_attack() {
    using Kind = tactical::AbilityKind;
    using Action = tactical::AbilityAction;
    expect(tactical::ability_kind("rocket_attack") == Kind::rocket_attack
        && tactical::to_string(Kind::rocket_attack) == "ROCKET_ATTACK", "WRA-01: modal kind binds by name");
    tactical::AbilityProfile rocket;
    rocket.kind = Kind::rocket_attack;
    rocket.expiration_frames = 60;
    rocket.recharge_frames = 90;
    rocket.supports_autofire = true;
    rocket.targeting_max_attack_distance = units(800);
    auto holder = unit_of(corvette_type, rocket);
    auto timer = tactical::initial_abilities(holder, true);
    expect(timer.slots.front().autofire && !timer.slots.front().active,
        "WRA-04: creation preference arms the toggle without activating the mode");
    expect(!tactical::ability_attack_distance(holder, timer), "WRA-03: inactive range is absent");
    expect(tactical::activate_ability(rocket, timer.slots.front(), open_gate, 10).changed,
        "WRA-01: ready mode activates");
    expect(tactical::ability_attack_distance(holder, timer) == units(800), "WRA-03: active range applies");
    expect(tactical::deactivate_ability(rocket, timer.slots.front(), 30, tactical::AbilityEndCause::switched_off).changed
        && timer.slots.front().ready_tick == 60, "WRA-01: one third of the duration gives one third recharge");
    auto untimed = rocket;
    untimed.expiration_frames = 0;
    auto untimed_state = tactical::initial_abilities(unit_of(corvette_type, untimed));
    expect(tactical::activate_ability(untimed, untimed_state.slots.front(), open_gate, 0).changed
        && untimed_state.slots.front().expires_tick == 0
        && tactical::deactivate_ability(untimed, untimed_state.slots.front(), 500, tactical::AbilityEndCause::switched_off).changed
        && untimed_state.slots.front().ready_tick == 0, "WRA-01: untimed stock-style mode cancels without recharge");
    for (const auto range : {std::optional<Fixed>{}, std::optional<Fixed>{Fixed{}}, std::optional<Fixed>{units(-1)}}) {
        holder.abilities.front().targeting_max_attack_distance = range;
        timer.slots.front().active = true;
        expect(!tactical::ability_attack_distance(holder, timer), "WRA-03: missing/nonpositive range leaves ordinary reach");
    }
    holder.abilities.front() = rocket;
    holder.abilities.push_back(rocket);
    holder.abilities.back().targeting_max_attack_distance = units(900);
    timer = tactical::initial_abilities(holder);
    timer.slots[0].active = true; timer.slots[1].active = true;
    expect(tactical::ability_attack_distance(holder, timer) == units(800), "WRA-03: authored active range precedence");
    holder.abilities.resize(1);
    tactical::AbilityTable ability_data;
    ability_data.profiles = {holder}; ability_data.humans = {1}; ability_data.autofire_defaults = {1};
    tactical::CombatProfile ship;
    ship.type_id = corvette_type; ship.category_bits = 1; ship.max_attack_distance = units(200);
    tactical::ShotProfile shot;
    shot.damage = units(1); shot.damage_type = 0; shot.speed = units(40); shot.max_travel = units(1500);
    for (std::uint32_t index = 0; index < 4; ++index) {
        tactical::WeaponProfile weapon;
        weapon.hardpoint = index; weapon.range = units(1000); weapon.shot = shot;
        weapon.min_recharge_hundredths = 10; weapon.max_recharge_hundredths = 10;
        weapon.pulse_count = 3; weapon.pulse_delay_frames = 2;
        weapon.cone_width = units(180); weapon.cone_height = units(180);
        weapon.opportunity_when_idle = true; weapon.opportunity_when_targeting = true;
        weapon.fire_in_normal_mode = index == 0 || index == 2;
        weapon.fire_in_rocket_mode = index == 1 || index == 2;
        ship.hardpoints.push_back({index, {}, true});
        ship.weapons.push_back(weapon);
    }
    tactical::CombatProfile target; target.type_id = plain_type; target.category_bits = 1;
    const std::vector<tactical::SensorProfile> sensors{{corvette_type, units(2000)}};
    for (const unsigned scenario : {0U, 1U, 2U}) {
        auto start = setup();
        start.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
            {3, plain_type, 2, at(scenario == 0 ? 80 : 600, 0), math::identity_quat(), {}}};
        tactical::CombatTable combat; combat.profiles = {ship, target};
        if (scenario == 2) for (auto& weapon : combat.profiles[0].weapons) weapon.range = units(500);
        std::vector<std::string> reference;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            auto created = tactical::TacticalSession::create(start, sensors, durability(), {}, std::nullopt,
                combat, {}, ability_data);
            expect(static_cast<bool>(created), "WRA-01: standalone modal holder session binds");
            if (!created) continue;
            auto session = std::move(created).value();
            if (scenario == 0) expect(static_cast<bool>(session.submit(command(0, 1, 0, 1,
                tactical::AttackPayload{3}))), "WRA-02: nearby ordinary attack submits");
            expect(static_cast<bool>(session.submit(command(5, 1, 5, 1,
                tactical::AbilityPayload{Kind::rocket_attack, Action::autofire_off}))), "WRA-04: toggle off submits");
            expect(static_cast<bool>(session.submit(command(10, 1, 10, 1,
                tactical::AbilityPayload{Kind::rocket_attack, Action::autofire_on}))), "WRA-04: toggle on submits");
            for (const auto tick : {30U, 95U, 180U})
                expect(static_cast<bool>(session.submit(command(tick, 1, tick, 1,
                    tactical::AbilityPayload{Kind::rocket_attack, Action::activate}))), "WRA-01: modal command submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::array<std::size_t, 4> normal{}, active{};
            std::size_t before{}, after{};
            std::vector<std::string> hashes;
            for (std::uint64_t tick = 0; tick < 250; ++tick) {
                // The documented targeting phase reads the mode before late commands/expiry.
                const auto firing_state = session.ability_state(1);
                const bool firing_rocket = firing_state && firing_state->slots.front().active;
                const auto frame = session.step(executor);
                expect(static_cast<bool>(frame), "WRA-01: modal session step succeeds");
                if (!frame) break;
                hashes.push_back(frame.value().state_sha256 + frame.value().snapshot->sha256());
                const auto state = session.ability_state(1);
                expect(state.has_value(), "WRA-01: holder keeps ability state");
                if (!state) break;
                const auto& slot = state->slots.front();
                if (tick == 5) expect(!slot.autofire && !slot.active, "WRA-04: toggle off stores the preference only");
                if (tick == 10) expect(slot.autofire && !slot.active, "WRA-04: toggle on stores the preference only");
                if (tick == 20) expect(slot.autofire && !slot.active, "WRA-04: armed toggle never self-activates");
                if (scenario != 0 && (tick == 20 || tick == 89)) {
                    const auto target_state = session.combat_state(1);
                    expect(target_state && target_state->attack_target == (tick == 20 ? eawr::sim::invalid_entity_id : 3U),
                        "WRA-03: the parent acquires the distant target only while its targeting range is expanded");
                }
                if (tick == 30) expect(slot.active && slot.expires_tick == 90, "WRA-01: duration starts at activation");
                if (tick == 90) expect(!slot.active && slot.ready_tick == 180, "WRA-01: expiry begins full recharge");
                if (tick == 95) expect(!slot.active && slot.ready_tick == 180, "WRA-01: recharge activation is refused");
                if (tick == 180) expect(slot.active, "WRA-01: exact ready boundary admits activation");
                for (const auto& event : frame.value().snapshot->combat_events()) {
                    if (event.shooter != 1 || event.kind != tactical::CombatEventKind::weapon_fired) continue;
                    expect(event.weapon < 4, "WRA-02: known hardpoint fires");
                    if (event.weapon >= 4) continue;
                    ++(firing_rocket ? active : normal)[event.weapon];
                    if (tick < 30) ++before;
                    if (tick >= 90 && tick < 180) ++after;
                }
            }
            expect(normal[1] == 0 && active[0] == 0 && normal[3] == 0 && active[3] == 0,
                "WRA-02: normal-only, rocket-only and disabled hardpoints obey the current mode, including pending pulses");
            if (scenario == 0) expect(before > 0 && after > 0 && normal[0] > 0 && normal[2] > 0
                && active[1] > 0 && active[2] > 0, "WRA-02: normal fire resumes through expiration/recharge");
            if (scenario == 1) expect(active[1] > 0 && active[2] > 0,
                "WRA-02/03: hardpoint opportunity fire retains its independent firing range");
            if (scenario == 2) expect(before == 0 && active[1] == 0 && active[2] == 0,
                "WRA-03: ability range never overrides hardpoint firing range");
            if (reference.empty()) reference = hashes;
            else expect(reference == hashes, "WRA-01/02/03: state and snapshots agree on 1/2/4/8 workers");
            const auto encoded = tactical::write_replay(session.record());
            const auto parsed = encoded ? tactical::parse_replay(encoded.value())
                : eawr::core::Result<tactical::TacticalReplay>::failure({});
            expect(parsed && parsed.value() == session.record(), "WRA-01: rocket commands round-trip in replay");
        }
    }
}

namespace {


struct SpecialProbe final : tactical::SpecialAbilityHandler {
    bool is_ready{true}, mode_ok{true}, target_ok{true}, is_available{true}, succeeds{true};
    std::vector<std::size_t> applied, serviced, terminated;
    std::vector<eawr::sim::EntityId> removed;
    std::size_t target_checks{};
    bool context_valid{true}, schedule_valid{true};
    bool ready(std::size_t, const tactical::SpecialActivationContext&) const override { return is_ready; }
    bool appropriate_mode(std::size_t, tactical::SpecialAbilityMode) const override { return mode_ok; }
    bool appropriate_target(std::size_t, const tactical::SpecialActivationContext&) const override { return target_ok; }
    bool available(std::size_t, const tactical::SpecialActivationContext&) const override { return is_available; }
    bool apply(const std::size_t slot, tactical::SpecialAbilitySlot& state, const tactical::SpecialActivationContext& context) override {
        applied.push_back(slot);
        context_valid = context_valid && state.context == context;
        return succeeds && slot != 0;
    }
    void service(const std::size_t slot, tactical::SpecialAbilitySlot& state, const std::uint64_t frame) override {
        serviced.push_back(slot);
        schedule_valid = schedule_valid && state.next_service_frame == frame + 1;
    }
    bool target_live(const eawr::sim::EntityId target) const override { return target != 99; }
    void remove_effect(std::size_t, const eawr::sim::EntityId target) override { removed.push_back(target); ++target_checks; }
    void terminate(const std::size_t slot) override { terminated.push_back(slot); }
};

} // namespace


void test_hero_damage_modes() {
    tactical::AbilityProfile falcon;
    falcon.kind = tactical::AbilityKind::invulnerability;
    falcon.expiration_frames = 180;
    falcon.recharge_frames = 1800;
    falcon.modifiers.take_damage = Fixed{};
    falcon.supports_autofire = true;
    auto profile = unit_of(corvette_type, falcon);
    auto state = tactical::initial_abilities(profile);
    expect(tactical::ability_multiplier(profile, state, tactical::AbilityModifier::take_damage) == units(1),
        "WHE-22: inactive Falcon takes ordinary damage");
    expect(tactical::activate_ability(falcon, state.slots[0], {}, 10).changed,
        "WHE-22: Falcon activation succeeds");
    expect(state.slots[0].expires_tick == 190
        && tactical::ability_multiplier(profile, state, tactical::AbilityModifier::take_damage) == Fixed{},
        "WHE-22: active Falcon authors six seconds of zero take damage");
    static_cast<void>(tactical::expire_abilities(profile, state, 189));
    expect(state.slots[0].active, "WHE-22: Falcon stays active until its expiry frame");
    static_cast<void>(tactical::expire_abilities(profile, state, 190));
    expect(!state.slots[0].active && state.slots[0].ready_tick == 1990
        && tactical::ability_multiplier(profile, state, tactical::AbilityModifier::take_damage) == units(1),
        "WHE-22: expiry restores ordinary damage and the generic sixty-second cooldown");
    expect(!tactical::ability_ready(falcon, state.slots[0], {}, 1989)
        && tactical::ability_ready(falcon, state.slots[0], {}, 1990), "WHE-22: exact cooldown boundary");

    auto table = durability();
    auto hull = table.profiles.front();
    hull.max_shields = Fixed{};
    // WHE-51: direct, area, environmental and privileged script delivery all take the mode.
    for (const unsigned kind : {0U, 1U, 2U, 3U}) {
        tactical::Hit hit;
        hit.amount = units(20);
        hit.projectile = kind < 2;
        hit.area = kind == 1;
        hit.kind = kind == 2 ? tactical::HitKind::asteroid : tactical::HitKind::ordinary;
        hit.take_damage_multiplier = Fixed{};
        auto health = tactical::full_durability(hull);
        const auto immune = tactical::apply_hit(hull, *table.damage, health, hit, 0);
        expect(immune && health.hull == hull.max_hull && !immune.value().cancelled,
            "WHE-51: zero mode prevents damage without canceling a projectile blast");
        hit.bypass_take_damage_mode = true;
        const auto bypassed = tactical::apply_hit(hull, *table.damage, health, hit, 1);
        expect(bypassed && health.hull == Fixed::from_raw(hull.max_hull.raw() - units(20).raw()),
            "WHE-51: only the explicit delivery bypass skips the take mode");
    }
    tactical::Hit hit;
    hit.amount = units(20);
    hit.projectile = true;
    hit.cause_damage_multiplier = decimal("2.5");
    hit.take_damage_multiplier = decimal("0.5");
    auto health = tactical::full_durability(hull);
    const auto boosted = tactical::apply_hit(hull, *table.damage, health, hit, 0);
    expect(boosted && health.hull == Fixed::from_raw(hull.max_hull.raw() - units(25).raw()),
        "WHE-51: take and cause are multiplicative modes, separate from fractional bonuses");

    std::vector<std::string> expiry_baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto raw_health = durability();
        raw_health.damage.reset();
        tactical::AbilityTable modes;
        modes.profiles = {unit_of(corvette_type, falcon)};
        modes.humans = {1};
        auto created = tactical::TacticalSession::create(setup(), {}, raw_health, {}, std::nullopt, {}, {}, modes);
        expect(static_cast<bool>(created), "WHE-52: raw-damage Falcon session creates");
        if (!created) continue;
        auto session = std::move(created).value();
        expect(static_cast<bool>(session.submit(command(0, 1, 0, 1,
            tactical::AbilityPayload{falcon.kind, tactical::AbilityAction::activate}))), "WHE-52: raw Falcon activates");
        for (const auto frame : {1U, 179U, 180U}) {
            expect(static_cast<bool>(session.submit(command(frame, 1, frame, 1,
                tactical::DamagePayload{units(10), tactical::hull_target}))), "WHE-52: raw scripted hit submits");
        }
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (unsigned frame = 0; frame <= 180; ++frame) {
            auto stepped = session.step(executor);
            expect(static_cast<bool>(stepped), "WHE-52: raw Falcon step succeeds");
            if (!stepped) break;
            hashes.push_back(stepped.value().state_sha256);
        }
        const auto final = session.durability_state(1);
        const auto ability = session.ability_state(1);
        expect(final && final->hull == units(3590) && ability && !ability->slots[0].active
            && ability->slots[0].ready_tick == 1980,
            "WHE-51/52: raw script damage is blocked until exact expiry, then restored with full recharge");
        if (expiry_baseline.empty()) expiry_baseline = hashes;
        else expect(hashes == expiry_baseline, "WHE-52: raw expiry hashes agree on 1/2/4/8 workers");
    }

    // An in-flight shot observes switches at delivery, rather than retaining launch modes.
    std::vector<std::string> baseline;
    for (const unsigned scenario : {0U, 1U, 2U, 3U}) {
        baseline.clear();
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            auto health_table = durability();
            for (auto& row : health_table.profiles) { row.max_shields = Fixed{}; row.shield_refresh = Fixed{}; }
            tactical::AbilityProfile assault;
            assault.kind = tactical::AbilityKind::power_to_weapons;
            assault.expiration_frames = 21;
            assault.recharge_frames = 50;
            assault.modifiers.cause_damage = units(2);
            tactical::AbilityTable modes;
            modes.profiles = {unit_of(corvette_type, assault), unit_of(frigate_type, falcon)};
            modes.humans = {1, 2};
            tactical::CombatTable combat;
            tactical::CombatProfile shooter;
            shooter.type_id = corvette_type;
            shooter.category_bits = 1;
            shooter.max_attack_distance = units(700);
            tactical::WeaponProfile weapon;
            weapon.range = units(700);
            weapon.min_recharge_hundredths = 0;
            weapon.max_recharge_hundredths = 0;
            weapon.pulse_count = 1;
            weapon.cone_width = units(175); weapon.cone_height = units(160);
            weapon.opportunity_when_idle = true; weapon.opportunity_when_targeting = true;
            weapon.shot = tactical::ShotProfile{units(10), 0, units(25), units(700), true, true, {}};
            shooter.weapons = {weapon};
            tactical::CombatProfile target;
            target.type_id = frigate_type; target.category_bits = 2;
            target.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
            combat.profiles = {shooter, target};
            auto initial = setup();
            initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
                {2, frigate_type, 2, at(300, 0), math::identity_quat(), {}}};
            auto created = tactical::TacticalSession::create(initial,
                std::vector<tactical::SensorProfile>{{corvette_type, units(1000)}, {frigate_type, units(1000)}},
                health_table, {}, std::nullopt, combat, {}, modes);
            expect(static_cast<bool>(created), "WHE-51: damage-mode projectile session creates");
            if (!created) continue;
            auto session = std::move(created).value();
            expect(static_cast<bool>(session.submit(command(0, 1, 0, 1,
                tactical::AttackPayload{2}))), "WHE-51: object weapon receives an attack order");
            expect(static_cast<bool>(session.submit(command(1, 1, 1, 1,
                tactical::AbilityPayload{assault.kind, tactical::AbilityAction::activate}))), "WHE-51: Assault submits");
            expect(static_cast<bool>(session.submit(command(1, 1, 2, 1,
                tactical::StopPayload{}))), "WHE-51: stop leaves just the first shot in flight");
            if (scenario == 1) expect(static_cast<bool>(session.submit(command(2, 1, 3, 1,
                tactical::AbilityPayload{assault.kind, tactical::AbilityAction::deactivate}))), "WHE-51: early switch submits");
            if (scenario == 2) {
                expect(static_cast<bool>(session.submit(command(1, 2, 0, 2,
                    tactical::AbilityPayload{falcon.kind, tactical::AbilityAction::activate}))), "WHE-22: Falcon submits");
                expect(static_cast<bool>(session.submit(command(2, 2, 1, 2,
                    tactical::DamagePayload{units(100), tactical::hull_target}))), "WHE-51: privileged script hit submits");
            }
            if (scenario == 3) expect(static_cast<bool>(session.submit(command(2, 1, 3, 1,
                tactical::DamagePayload{units(10000), tactical::hull_target}))), "WHE-51: source removal submits");
            std::vector<std::string> hashes;
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            unsigned hits = 0;
            for (unsigned tick = 0; tick < 40; ++tick) {
                auto stepped = session.step(executor);
                expect(static_cast<bool>(stepped), "WHE-51: projectile step succeeds");
                if (!stepped) break;
                hashes.push_back(stepped.value().state_sha256);
                for (const auto& event : stepped.value().snapshot->combat_events())
                    if (event.kind == tactical::CombatEventKind::projectile_hit) ++hits;
            }
            expect(hits == 1, "WHE-51: the fixture delivers exactly one in-flight hit");
            const auto final = session.durability_state(2);
            expect(final && final->hull == units(3600 - (scenario == 0 ? 20 : scenario == 2 ? 0 : 10)),
                "WHE-51: current Assault/Falcon modes affect projectile and script damage at delivery");
            if (baseline.empty()) baseline = hashes;
            else expect(hashes == baseline, "WHE-51: damage-mode hashes agree on 1/2/4/8 workers");
            const auto recorded = session.record();
            const auto bytes = tactical::write_replay(recorded);
            const auto parsed = bytes ? tactical::parse_replay(bytes.value()) : eawr::core::Result<tactical::TacticalReplay>::failure({});
            expect(parsed && parsed.value() == recorded, "WHE-22: invulnerability kind round-trips through replay commands");
        }
    }
}


void test_impact_shooter_bonus() {
    // WPR-51/WCC-44, EUS-16: instance damage, live shooter bonus and victim defense
    // are independent. Exercise both weapon fire and an explicit stationary launch.
    for (const unsigned route : {0U, 1U, 2U}) for (const unsigned scenario : {0U, 1U, 2U, 3U, 4U, 5U, 6U}) {
        const bool spawned = route != 0, delayed = route == 2;
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto health = durability();
            for (auto& row : health.profiles) { row.max_shields = {}; row.shield_refresh = {}; row.hardpoints.clear(); }
            tactical::CombatProfile shooter;
            shooter.type_id = corvette_type; shooter.max_attack_distance = units(700);
            tactical::WeaponProfile weapon;
            weapon.range = units(700); weapon.pulse_count = 1;
            weapon.cone_width = units(175); weapon.cone_height = units(160);
            weapon.opportunity_when_idle = true; weapon.opportunity_when_targeting = true;
            weapon.shot = tactical::ShotProfile{units(10), 0, units(25), units(700), true, true, {}};
            if (!spawned) shooter.weapons = {weapon};
            tactical::CombatProfile target;
            target.type_id = frigate_type;
            target.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
            tactical::CombatProfile provider; provider.type_id = plain_type;
            tactical::CombatTable combat; combat.profiles = {shooter, target, provider};
            tactical::AbilityTable abilities;
            if (spawned) {
                tactical::AbilityProfile bomb;
                bomb.kind = tactical::AbilityKind::harmonic_bomb; bomb.recharge_frames = 100;
                bomb.spawned = tactical::SpawnedAbilityProfile{};
                bomb.spawned->type = 99; bomb.spawned->countdown_frames = 5;
                bomb.spawned->damage_type = 0;
                bomb.spawned->blast.damage = units(10); bomb.spawned->blast.radius = units(400);
                bomb.spawned->blast.max_delay = delayed ? decimal("0.2") : Fixed{};
                abilities.profiles = {unit_of(corvette_type, bomb)};
            }
            tactical::EconomyRules economy;
            tactical::CommandBonusProfile bonus;
            bonus.type = plain_type; bonus.bonus.applicable = {corvette_type};
            bonus.bonus.percentages[1] = decimal("0.5");
            tactical::CommandBonusProfile defense;
            defense.type = plain_type; defense.slot = 1; defense.bonus.applicable = {frigate_type};
            defense.bonus.percentages[4] = decimal("0.25");
            economy.command_bonuses = {bonus, defense};
            auto initial = setup();
            initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
                {2, frigate_type, 2, at(300, 0), math::identity_quat(), {}}};
            if (scenario != 0 && scenario != 4)
                initial.units.push_back({3, plain_type, 1, at(3000, 0), math::identity_quat(), {}});
            if (scenario == 5 || scenario == 6)
                initial.units.push_back({4, plain_type, 2, at(3000, 1000), math::identity_quat(), {}});
            auto created = tactical::TacticalSession::create(initial,
                std::vector<tactical::SensorProfile>{{corvette_type, units(1000)}, {frigate_type, units(1000)}},
                health, {}, std::nullopt, combat, {}, abilities, economy);
            expect(static_cast<bool>(created), "EUS-16: impact bonus fixture creates");
            if (!created) { std::cerr << created.error().message << '\n'; continue; }
            auto world = std::move(created).value();
            if (spawned) expect(static_cast<bool>(world.submit(command(0, 1, 0, 1,
                tactical::AbilityPayload{tactical::AbilityKind::harmonic_bomb, tactical::AbilityAction::activate}))),
                "EUS-16: explicit launch submits");
            else {
                expect(static_cast<bool>(world.submit(command(0, 1, 0, 1, tactical::AttackPayload{2}))),
                    "EUS-16: ordinary launch submits");
                // FC-06: no scan is due yet, so the ordered shot launches in tick 1, once the order has its target.
                expect(static_cast<bool>(world.submit(command(2, 1, 1, 1, tactical::StopPayload{}))),
                    "EUS-16: fixture stops after one shot");
            }
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            unsigned hits = 0;
            for (unsigned frame = 0; frame < 30; ++frame) {
                if (frame == 2) {
                    if (scenario == 2 || scenario == 3 || scenario == 5)
                        expect(static_cast<bool>(world.stage_remove(scenario == 2 ? 3 : scenario == 3 ? 1 : 4)),
                            "EUS-16: source/bonus/defense removal before contact succeeds");
                    if (scenario == 4) expect(static_cast<bool>(world.stage_spawn(
                        {3, plain_type, 1, at(3000, 0), math::identity_quat(), {}})),
                        "EUS-16: new damage bonus before contact succeeds");
                }
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "EUS-16: impact bonus step succeeds");
                if (!step) break;
                hashes.push_back(step.value().state_sha256);
                if (frame == 1 && !spawned) {
                    const auto shots = step.value().snapshot->projectiles();
                    expect(shots.size() == 1 && shots.front().damage == units(10),
                        "EUS-16: projectile stores base instance damage without baking shooter bonus");
                }
                for (const auto& event : step.value().snapshot->combat_events())
                    if (event.kind == tactical::CombatEventKind::projectile_hit) ++hits;
            }
            const auto final = world.durability_state(2);
            // EUS-15/WAD-26: queued raw damage drops shooter modifiers; recipient defense
            // still resolves at delivery. EUS-16 keeps the current bonus for immediate hits.
            const bool boosted = !delayed && (scenario == 1 || scenario == 4 || scenario == 5 || scenario == 6);
            const auto amount = scenario == 6 ? decimal(delayed ? "7.5" : "11.25") : units(boosted ? 15 : 10);
            expect(final && final->hull == Fixed::from_raw(units(3600).raw() - amount.raw()) && (spawned || hits == 1),
                delayed ? "EUS-15/WAD-26: queued amount drops source bonus and reads current defense"
                    : "EUS-16: contact uses current bonus once, removed shooter contributes none, current defense survives");
            if (reference.empty()) reference = hashes;
            else expect(reference == hashes, "EUS-16: impact bonus hashes agree at 1/2/4/8 workers");
        }
    }
}


void test_fire_range_bonus() {
    // WFR-01: Combat_Bonus Fire_Range_Bonus_Percentage scales a weapon's fire range (the sum of the per-category
    // winners): a hardpoint's Fire_Range_Distance, the object weapon's distance, and the shot's travel with them.
    // Targeting reaches 1200 in every case, so only the fire gate and the travel separate the outcomes.
    for (const unsigned scenario : {0U, 1U, 2U, 3U, 4U, 5U}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto health = durability();
            for (auto& row : health.profiles) { row.max_shields = {}; row.shield_refresh = {}; row.hardpoints.clear(); }
            tactical::CombatProfile shooter;
            shooter.type_id = corvette_type; shooter.max_attack_distance = units(1200);
            tactical::WeaponProfile weapon;
            weapon.range = units(700); weapon.pulse_count = 1;
            if (scenario != 4) weapon.hardpoint = 0;
            weapon.cone_width = units(175); weapon.cone_height = units(160);
            weapon.opportunity_when_idle = true; weapon.opportunity_when_targeting = true;
            // The loader's travel limit: the hardpoint's Fire_Range_Distance; the object weapon's is the unit's distance.
            weapon.shot = tactical::ShotProfile{units(10), 0, units(25), units(700), true, true, {}};
            shooter.weapons = {weapon};
            tactical::CombatProfile target;
            target.type_id = frigate_type;
            target.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
            tactical::CombatProfile provider; provider.type_id = plain_type;
            tactical::CombatTable combat; combat.profiles = {shooter, target, provider};
            tactical::EconomyRules economy;
            // 0.15 and 0.05 share category 0 (the larger wins: x1.15); 0.10 in category 1 adds (x1.25).
            tactical::CommandBonusProfile first;
            first.type = plain_type; first.bonus.applicable = {corvette_type};
            first.bonus.percentages[6] = decimal("0.15");
            tactical::CommandBonusProfile second = first;
            second.slot = 1; second.bonus.percentages[6] = decimal("0.05");
            tactical::CommandBonusProfile third = first;
            third.slot = 2; third.bonus.stacking_category = 1; third.bonus.percentages[6] = decimal("0.10");
            if (scenario == 2 || scenario == 5) economy.command_bonuses = {first, second};
            else if (scenario == 3) economy.command_bonuses = {first, second, third};
            else if (scenario != 0) economy.command_bonuses = {first};
            auto initial = setup();
            // 790 is beyond 700 and within 805 (x1.15); 860 is beyond 805 and within 875 (x1.25).
            // 820 distinguishes the category winner (805) from incorrectly summing both (840).
            const auto distance = scenario == 5 ? 820 : scenario == 3 ? 860 : 790;
            initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
                {2, frigate_type, 2, at(distance, 0), math::identity_quat(), {}}};
            if (scenario != 0) initial.units.push_back({3, plain_type, 1, at(3000, 0), math::identity_quat(), {}});
            auto created = tactical::TacticalSession::create(initial,
                std::vector<tactical::SensorProfile>{{corvette_type, units(1500)}, {frigate_type, units(1500)}},
                health, {}, std::nullopt, combat, {}, {}, economy);
            expect(static_cast<bool>(created), "WFR-01: fire range fixture creates");
            if (!created) { std::cerr << created.error().message << '\n'; continue; }
            auto world = std::move(created).value();
            expect(static_cast<bool>(world.submit(command(0, 1, 0, 1, tactical::AttackPayload{2}))),
                "WFR-01: attack order submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            unsigned hits = 0;
            std::optional<tactical::TacticalSession> restored;
            for (unsigned frame = 0; frame < 80; ++frame) {
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "WFR-01: fire range step succeeds");
                if (!step) break;
                hashes.push_back(step.value().state_sha256);
                for (const auto& event : step.value().snapshot->combat_events())
                    if (event.kind == tactical::CombatEventKind::projectile_hit) ++hits;
                if (restored) {
                    const auto resumed = restored->step(executor);
                    expect(resumed && resumed.value().state_sha256 == step.value().state_sha256,
                        "WFR-01: checkpoint continuation agrees at 1/2/4/8 workers");
                }
                if (frame == 1) {
                    const auto checkpoint = world.save_checkpoint_state();
                    const auto domain = scenario == 0 ? 38U : 39U;
                    expect(checkpoint && checkpoint.value().size() >= 4
                        && checkpoint.value()[0] == domain && checkpoint.value()[1] == 0
                        && checkpoint.value()[2] == 0 && checkpoint.value()[3] == 0,
                        "WFR-01: zero range uses domain 38; nonzero range selects domain 39");
                    auto fresh = tactical::TacticalSession::from_replay(world.record(),
                        std::vector<tactical::SensorProfile>{{corvette_type, units(1500)}, {frigate_type, units(1500)}},
                        health, {}, std::nullopt, combat, {}, {}, economy);
                    expect(checkpoint && fresh, "WFR-01: saved session and checkpoint factory succeed");
                    if (checkpoint && fresh) {
                        restored.emplace(std::move(fresh).value());
                        const auto loaded = restored->load_checkpoint_state(checkpoint.value());
                        expect(static_cast<bool>(loaded), "WFR-01: checkpoint loads both range domains");
                        if (!loaded) { restored.reset(); continue; }
                        const auto recaptured = restored->save_checkpoint_state();
                        expect(recaptured && recaptured.value() == checkpoint.value(),
                            "WFR-01: checkpoint round-trip preserves canonical bytes");
                    }
                }
            }
            // 0: no bonus, 1: x1.15 hardpoint weapon, 2: same-category winner only, 3: categories add,
            // 4: the object weapon's range is scaled too; 5: the category winner cannot reach 820.
            const bool fired = scenario >= 1 && scenario <= 4;
            expect((hits > 0) == fired, scenario == 0 ? "WFR-01: no bonus leaves the target out of fire range"
                : scenario == 4 ? "WFR-01: the bonus extends the object weapon's reach and its shot's travel"
                : scenario == 5 ? "WFR-01: same-category bonuses take the largest rather than their sum"
                : "WFR-01: the fire-range bonus extends the hardpoint weapon's reach and its shot's travel");
            if (reference.empty()) reference = hashes;
            else expect(reference == hashes, "WFR-01: fire range hashes agree at 1/2/4/8 workers");
        }
    }
}


void test_targeting_range_bonus() {
    // A-07/T-05/OR-04/WFR-01: the targeting attack range is the attack distance x (1 + the fire-range bonus). A
    // corvette of distance 700 meets a frigate 790 away (hard extents 10): only the bonus (x1.15: 805) reaches it.
    namespace d = tactical::detail;
    const auto session_case = [](const bool bonus, const bool ordered, const std::size_t workers) {
        struct Outcome { bool targeted{}; bool fired{}; bool hit{}; Fixed moved{}; bool turned{}; std::vector<std::string> hashes; };
        Outcome outcome;
        auto health = durability();
        for (auto& row : health.profiles) { row.max_shields = {}; row.shield_refresh = {}; row.hardpoints.clear(); }
        tactical::CombatProfile shooter;
        shooter.type_id = corvette_type; shooter.max_attack_distance = units(700);
        tactical::WeaponProfile weapon;
        weapon.range = units(700); weapon.pulse_count = 1;
        weapon.cone_width = units(360); weapon.cone_height = units(360);
        weapon.opportunity_when_idle = true; weapon.opportunity_when_targeting = true;
        weapon.shot = tactical::ShotProfile{units(10), 0, units(25), units(700), true, true, {}};
        shooter.weapons = {weapon};
        tactical::CombatProfile target;
        target.type_id = frigate_type;
        target.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
        tactical::CombatProfile provider; provider.type_id = plain_type;
        tactical::CombatTable combat; combat.profiles = {shooter, target, provider};
        tactical::EconomyRules economy;
        if (bonus) {
            tactical::CommandBonusProfile range;
            range.type = plain_type; range.bonus.applicable = {corvette_type};
            range.bonus.percentages[6] = decimal("0.15");
            economy.command_bonuses = {range};
        }
        auto initial = setup();
        // Ordered: the frigate lies beam-on to the corvette's heading, so an in-range hold turns it in place (A-04).
        initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
            {2, frigate_type, 2, ordered ? at(0, 790) : at(790, 0), math::identity_quat(), {}},
            {3, plain_type, 1, at(-3000, 0), math::identity_quat(), {}}};
        const std::vector<tactical::SensorProfile> sensors{{corvette_type, units(1500)}, {frigate_type, units(1500)}};
        auto created = tactical::TacticalSession::create(initial, sensors, health,
            ordered ? motion() : tactical::MotionTable{}, std::nullopt, combat, {}, {}, economy);
        expect(static_cast<bool>(created), "WFR-01: targeting range fixture creates");
        if (!created) return outcome;
        auto world = std::move(created).value();
        if (ordered) expect(static_cast<bool>(world.submit(command(0, 1, 0, 1, tactical::AttackPayload{2}))),
            "OR-04: attack order submits");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (unsigned frame = 0; frame < 90; ++frame) {
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "WFR-01: targeting range step succeeds");
            if (!step) break;
            outcome.hashes.push_back(step.value().state_sha256);
            const auto state = world.combat_state(1);
            outcome.targeted = outcome.targeted || (state && state->attack_target == 2);
            for (const auto& event : step.value().snapshot->combat_events()) {
                outcome.fired = outcome.fired || (event.kind == tactical::CombatEventKind::weapon_fired && event.shooter == 1);
                outcome.hit = outcome.hit || event.kind == tactical::CombatEventKind::projectile_hit;
            }
        }
        for (const auto& unit : world.units()) {
            if (unit.entity_id != 1) continue;
            const auto x = unit.position.x.raw(), y = unit.position.y.raw();
            outcome.moved = Fixed::from_raw(std::max<std::int64_t>(x < 0 ? -x : x, y < 0 ? -y : y));
            outcome.turned = unit.rotation != math::identity_quat();
        }
        return outcome;
    };
    for (const bool bonus : {false, true}) {
        std::vector<std::string> scan_reference, order_reference;
        for (const auto workers : {1U, 8U}) {
            const auto scan = session_case(bonus, false, workers);
            expect(scan.targeted == bonus, bonus ? "T-05/WFR-01: the scan finds and takes a target inside the bonus range"
                : "T-05: without a bonus the scan leaves a target beyond the attack distance");
            expect(scan.fired == bonus, "WFR-01: the object weapon fires within the bonus-scaled range only");
            expect(scan.hit == bonus, "WWP-48/WFR-01: the object weapon's shot travels the bonus-scaled range");
            const auto order = session_case(bonus, true, workers);
            expect(bonus ? order.moved < units(1) : order.moved > units(5), bonus
                ? "OR-04/OR-05: a unit within the bonus range holds where it is"
                : "OR-04/OR-05: without a bonus the unit approaches the target");
            if (bonus) expect(order.turned, "A-04: the unit in range turns in place toward its ordered target");
            if (scan_reference.empty()) { scan_reference = scan.hashes; order_reference = order.hashes; }
            else expect(scan_reference == scan.hashes && order_reference == order.hashes,
                "WFR-01: targeting range hashes agree at 1/8 workers");
        }
    }

    // Unit level: the scan, the divert tests, adoption and a squadron's own reach.
    tactical::CombatProfile scanner_profile;
    scanner_profile.type_id = corvette_type; scanner_profile.max_attack_distance = units(700);
    tactical::WeaponProfile gun;
    gun.range = units(700); gun.pulse_count = 1; gun.cone_width = units(360); gun.cone_height = units(360);
    scanner_profile.weapons = {gun};
    tactical::CombatProfile target_profile;
    target_profile.type_id = frigate_type;
    target_profile.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
    tactical::CombatTable table;
    table.profiles = {scanner_profile, target_profile};
    const std::vector<tactical::Player> players{{1, 1, 1, tactical::player_flag_commandable},
        {2, 2, 2, tactical::player_flag_commandable}};
    const std::array<tactical::SnapshotPlayer, 2> relations{{{1, 1, false}, {2, 2, false}}};
    tactical::CombatState state;
    const auto world_of = [&](const bool bonus, const std::int64_t x, const bool own_scan = true) {
        d::CombatUnit scanner, candidate;
        scanner.id = 1; scanner.owner = 1; scanner.type_id = corvette_type; scanner.profile = &table.profiles[0];
        scanner.combat = &state;
        scanner.opportunity_fire_prevented = !own_scan; // POF-02: no scan of its own, so only adoption can take it
        if (bonus) scanner.range_bonus = decimal("1.15");
        candidate.id = 2; candidate.type_id = frigate_type; candidate.owner = 2;
        candidate.profile = &table.profiles[1]; candidate.visible_to = 1; candidate.position = at(x, 0);
        d::CombatWorld world;
        world.players = players; world.relationships = relations; world.table = &table;
        world.units = {scanner, candidate};
        const std::array<tactical::SpaceBody, 2> bodies{{{1, 1, scanner.position}, {2, 2, candidate.position}}};
        world.index = tactical::SpaceIndex::build(bodies).value();
        return world;
    };
    for (const bool bonus : {false, true}) {
        state = {};
        auto world = world_of(bonus, 790);
        expect((d::target_combat(world, world.units[0], {}, 0, {}).attack_target == 2) == bonus,
            "T-05/WFR-01: the scan square and own reach read the bonus-scaled range");
        // The no-formation divert: 100 from the anchor, the candidate 890 out: 790 from the circle's edge.
        state = {};
        world = world_of(bonus, 890);
        expect((d::target_combat(world, world.units[0], units(100), 0, at(0, 0)).attack_target == 2) == bonus,
            "WMV-17/WFR-01: the divert reach from the anchor reads the bonus-scaled range");
        d::FormationAttackContext formation;
        formation.present = true; formation.allows_divert = true; formation.leader = &world.units[0];
        const auto admitted = d::formation_can_attack(world, world.units[1], units(100), at(0, 0), formation);
        expect(admitted && admitted.value() == bonus, "WMV-17/WFR-01: the formation divert test reads the leader's bonus range");
        // WSQ-41 adoption and a squadron member's own reach (WDF-14) read the same range.
        state = {};
        world = world_of(bonus, 790, false);
        formation.leader = &world.units[0];
        formation.allows_divert = false;
        formation.base_attack_target = 2;
        expect((d::target_combat(world, world.units[0], {}, 0, {}, &formation).attack_target == 2) == bonus,
            "WSQ-41/WFR-01: the formation target is adopted within the bonus range only");
        tactical::CombatState held;
        held.attack_target = 2;
        formation.base_attack_target = eawr::sim::invalid_entity_id;
        const auto finished = d::finish_squadron_target(world, world.units[0], held, formation, 3, false);
        expect(finished && (held.attack_target == 2) == bonus, "WDF-14/WFR-01: a member keeps a target within its bonus reach");
    }

    // WFR-01: a hardpoint's scatter spreads over its bonus-scaled fire range.
    tactical::CombatProfile gunner;
    tactical::WeaponProfile hardpoint;
    hardpoint.hardpoint = 0; hardpoint.range = units(700); hardpoint.pulse_count = 1;
    hardpoint.cone_width = units(360); hardpoint.cone_height = units(360);
    hardpoint.shot.emplace();
    hardpoint.shot->speed = units(10); hardpoint.shot->max_travel = units(700);
    hardpoint.shot->inaccuracy = {tactical::InaccuracyRow{1, units(100)}};
    gunner.weapons = {hardpoint};
    tactical::CombatProfile aimed;
    aimed.category_bits = 1;
    const auto widest = [&](const bool bonus) {
        d::CombatWorld world;
        world.players = players; world.relationships = relations; world.seed = 10501;
        tactical::CombatState fire;
        fire.attack_target = 2; fire.direct = true; fire.weapons.resize(1);
        d::CombatUnit self, other;
        self.id = 1; self.owner = self.team = 1; self.profile = &gunner; self.combat = &fire;
        self.transform = math::identity_matrix();
        if (bonus) { self.fire_range = decimal("1.15"); self.range_bonus = decimal("1.15"); }
        other.id = 2; other.owner = other.team = 2; other.visible_to = 1; other.profile = &aimed;
        other.position = other.previous_position = at(600, 0);
        other.transform = math::to_matrix(math::identity_quat(), other.position).value();
        world.units = {self, other};
        std::int64_t most = 0;
        for (std::uint64_t frame = 100; frame < 164; ++frame) {
            fire.weapons[0].countdown = 0;
            fire.weapons[0].pulses_left = 1;
            world.frame = frame;
            const auto step = d::step_combat(world, world.units.front());
            if (!step || step.value().events.empty()) continue;
            fire = step.value().state;
            const auto aim = step.value().events.front().aim;
            for (const std::int64_t off : {aim.x.raw() - units(600).raw(), aim.y.raw(), aim.z.raw()})
                most = std::max<std::int64_t>(most, off < 0 ? -off : off);
        }
        return most;
    };
    // Twice the row x 600 over the range: 171.4 at 700, 149.1 at 805.
    const auto plain = widest(false);
    const auto boosted = widest(true);
    expect(plain > units(150).raw() && plain <= decimal("171.5").raw(), "DG-24: the spread over the bare fire range");
    expect(boosted > 0 && boosted <= decimal("149.2").raw(), "DG-24/WFR-01: the spread over the bonus-scaled fire range");
}

void test_script_cannot_be_killed() {
    // SCK-01: a lethal hit on a unit flagged by Lua Set_Cannot_Be_Killed leaves its hull at what it was before the hit (at least
    // 1); a hit that does not kill is applied whole; an unflagged unit dies. The flag command is idempotent, replays through
    // opcode 51 and gives the same hashes on 1 and 8 workers.
    auto table = durability();
    auto hull = table.profiles.front();
    hull.max_shields = Fixed{};
    for (const bool flagged : {false, true}) {
        tactical::Hit hit;
        hit.amount = units(10000);
        hit.target_cannot_be_killed = flagged;
        auto health = tactical::full_durability(hull);
        const auto before = health.hull;
        const auto applied = tactical::apply_hit(hull, *table.damage, health, hit, 0);
        expect(applied && applied.value().damage.unit_destroyed == !flagged && (health.hull == before) == flagged
                && (flagged || health.hull.raw() == 0),
            flagged ? "SCK-01: a lethal hit on a flagged unit leaves its hull at the value before the hit"
                    : "SCK-01: an unflagged unit is destroyed by the same hit");
        tactical::Hit light;
        light.amount = units(1);
        light.target_cannot_be_killed = flagged;
        auto scratched = tactical::full_durability(hull);
        const auto light_before = scratched.hull;
        const auto light_applied = tactical::apply_hit(hull, *table.damage, scratched, light, 0);
        expect(light_applied && scratched.hull.raw() < light_before.raw() && !light_applied.value().damage.unit_destroyed,
            "SCK-01: a hit that does not kill is applied whole, flag or not");
    }
    {
        // A unit already below 1 hull is put back to 1, not to its smaller health (max(1, before)).
        tactical::Hit hit;
        hit.amount = units(10000);
        hit.target_cannot_be_killed = true;
        auto health = tactical::full_durability(hull);
        health.hull = Fixed::from_raw(Fixed::scale / 2);
        const auto applied = tactical::apply_hit(hull, *table.damage, health, hit, 0);
        expect(applied && health.hull == units(1) && !applied.value().damage.unit_destroyed,
            "SCK-01: the restored health is at least 1");
    }

    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 8U}) {
        auto raw_health = durability();
        raw_health.profiles.front().max_shields = Fixed{};
        const auto run = [&](const unsigned scenario, std::vector<std::string>& hashes) -> bool {
            auto created = tactical::TacticalSession::create(setup(), {}, raw_health);
            expect(static_cast<bool>(created), "SCK-01: session creates");
            if (!created) return false;
            auto session = std::move(created).value();
            // Scenario 0: no flag. 1: set twice. 2: set then cleared. 3: set on a unit id that is not alive.
            std::uint64_t sequence = 0;
            if (scenario == 1 || scenario == 2) {
                expect(static_cast<bool>(session.submit(command(2, 1, sequence++, 1, tactical::ScriptCannotBeKilledPayload{true}))),
                    "SCK-01: the flag command submits");
                expect(static_cast<bool>(session.submit(command(3, 1, sequence++, 1, tactical::ScriptCannotBeKilledPayload{true}))),
                    "SCK-01: a second set submits");
            }
            if (scenario == 2) expect(static_cast<bool>(session.submit(command(6, 1, sequence++, 1, tactical::ScriptCannotBeKilledPayload{false}))),
                "SCK-01: the clear command submits");
            if (scenario == 3) expect(static_cast<bool>(session.submit(command(2, 1, sequence++, 99, tactical::ScriptCannotBeKilledPayload{true}))),
                "SCK-01: a command naming no live unit still submits");
            expect(static_cast<bool>(session.submit(command(8, 1, sequence++, 1,
                tactical::DamagePayload{units(10000), tactical::hull_target}))),
                "SCK-01: lethal script damage submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            for (unsigned frame = 0; frame < 12; ++frame) {
                const auto step = session.step(executor);
                expect(static_cast<bool>(step), "SCK-01: step succeeds");
                if (!step) return false;
                hashes.push_back(step.value().state_sha256);
            }
            const auto final = session.durability_state(1);
            // Only a unit that carries the flag when the damage lands survives it.
            const bool survives = scenario == 1;
            expect(survives ? (final && final->hull.raw() > 0) : !final || final->hull.raw() == 0,
                survives ? "SCK-01: a flagged unit survives lethal script damage"
                         : "SCK-01: an unflagged, cleared or unknown-target unit does not");
            if (scenario == 1) {
                const auto bytes = tactical::write_replay(session.record());
                expect(static_cast<bool>(bytes), "SCK-01: the replay with opcode 51 writes");
                if (bytes) {
                    const auto parsed = tactical::parse_replay(bytes.value());
                    bool found = false;
                    if (parsed) for (const auto& recorded : parsed.value().commands)
                        if (const auto* payload = std::get_if<tactical::ScriptCannotBeKilledPayload>(&recorded.payload))
                            found = found || (payload->enabled && recorded.units == std::vector<eawr::sim::EntityId>{1});
                    expect(found, "SCK-01: opcode 51 round-trips through the replay writer and parser");
                }
                const auto checkpoint = session.save_checkpoint_state();
                expect(static_cast<bool>(checkpoint), "SCK-01: a flagged session checkpoints");
                if (checkpoint) {
                    auto fresh = tactical::TacticalSession::from_replay(session.record(), {}, raw_health);
                    expect(static_cast<bool>(fresh), "SCK-01: the checkpoint factory succeeds");
                    if (fresh) {
                        auto restored = std::move(fresh).value();
                        expect(static_cast<bool>(restored.load_checkpoint_state(checkpoint.value())), "SCK-01: a flagged checkpoint loads");
                        const auto recaptured = restored.save_checkpoint_state();
                        expect(recaptured && recaptured.value() == checkpoint.value(),
                            "SCK-01: the checkpoint round trip keeps its canonical bytes");
                    }
                }
            }
            return true;
        };
        std::vector<std::string> flagged_hashes, plain_hashes;
        if (!run(1, flagged_hashes) || !run(0, plain_hashes)) return;
        std::vector<std::string> cleared_hashes, unknown_hashes;
        if (!run(2, cleared_hashes) || !run(3, unknown_hashes)) return;
        expect(flagged_hashes != plain_hashes, "SCK-01: the flag changes the world state it guards");
        if (baseline.empty()) baseline = flagged_hashes;
        else expect(baseline == flagged_hashes, "SCK-01: the flagged run agrees on 1 and 8 workers");
    }
}

void test_script_invulnerable() {
    // TL-03: the Lua Make_Invulnerable flag blocks combat and environment damage (DG-40), leaves privileged
    // script damage alone, is idempotent, and survives a checkpoint round trip in domain 19.
    auto table = durability();
    auto hull = table.profiles.front();
    hull.max_shields = Fixed{};
    for (const unsigned kind : {0U, 1U, 2U, 3U, 4U}) {
        for (const bool flagged : {false, true}) {
            tactical::Hit hit;
            hit.amount = units(20);
            hit.projectile = kind < 2;
            hit.area = kind == 1;
            hit.kind = kind == 2 ? tactical::HitKind::asteroid : tactical::HitKind::ordinary;
            hit.ability_damage = kind == 4; // a beam's own damage: not a projectile, combat all the same
            hit.target_script_invulnerable = flagged;
            auto health = tactical::full_durability(hull);
            const auto applied = tactical::apply_hit(hull, *table.damage, health, hit, 0);
            // Kind 3 is plain script damage (no projectile, ordinary): privileged, so the flag never stops it.
            const bool blocked = flagged && kind != 3;
            expect(applied && (health.hull == hull.max_hull) == blocked,
                blocked ? "TL-03: the flag blocks projectile, area, environmental and ability damage"
                        : "TL-03: unflagged units and privileged script damage still lose hull");
        }
    }

    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto raw_health = durability();
        raw_health.profiles.front().max_shields = Fixed{};
        const auto run = [&](const unsigned scenario, std::vector<std::string>& hashes,
            std::optional<tactical::TacticalSession>& keep) -> bool {
            auto created = tactical::TacticalSession::create(setup(), {}, raw_health);
            expect(static_cast<bool>(created), "TL-03: session creates");
            if (!created) return false;
            auto session = std::move(created).value();
            // Scenario 0: no flag. 1: set twice (idempotent). 2: set then cleared. 3: set on a dead unit id.
            std::uint64_t sequence = 0;
            if (scenario == 1 || scenario == 2) {
                expect(static_cast<bool>(session.submit(command(2, 1, sequence++, 1, tactical::ScriptInvulnerablePayload{true}))),
                    "TL-03: flag command submits");
                expect(static_cast<bool>(session.submit(command(3, 1, sequence++, 1, tactical::ScriptInvulnerablePayload{true}))),
                    "TL-03: a second set submits");
            }
            if (scenario == 2) expect(static_cast<bool>(session.submit(command(6, 1, sequence++, 1, tactical::ScriptInvulnerablePayload{false}))),
                "TL-03: clear command submits");
            if (scenario == 3) expect(static_cast<bool>(session.submit(command(2, 1, sequence++, 99, tactical::ScriptInvulnerablePayload{true}))),
                "TL-03: a command naming no live unit still submits");
            expect(static_cast<bool>(session.submit(command(8, 1, sequence++, 1, tactical::DamagePayload{units(10), tactical::hull_target}))),
                "TL-03: privileged script damage submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            for (unsigned frame = 0; frame < 12; ++frame) {
                const auto step = session.step(executor);
                expect(static_cast<bool>(step), "TL-03: step succeeds");
                if (!step) return false;
                hashes.push_back(step.value().state_sha256);
            }
            const auto final = session.durability_state(1);
            const auto full = raw_health.profiles.front().max_hull;
            expect(final && final->hull.raw() < full.raw(), "TL-03: privileged script damage reaches a flagged unit");
            const auto checkpoint = session.save_checkpoint_state();
            // The invulnerability bit selects the extended domain; the leading uint32 is little-endian.
            const unsigned domain = scenario == 1 ? 40U : 38U;
            expect(checkpoint && checkpoint.value().size() >= 4 && checkpoint.value()[0] == domain
                && checkpoint.value()[1] == 0 && checkpoint.value()[2] == 0 && checkpoint.value()[3] == 0,
                "TL-03: the flag selects domain 40; a cleared or absent flag keeps domain 38");
            if (scenario == 1) {
                // Opcode 34 survives write and parse with its flag and unit list intact.
                const auto bytes = tactical::write_replay(session.record());
                expect(static_cast<bool>(bytes), "TL-03: the replay with opcode 34 writes");
                if (bytes) {
                    const auto parsed = tactical::parse_replay(bytes.value());
                    bool found = false;
                    if (parsed) for (const auto& recorded : parsed.value().commands)
                        if (const auto* payload = std::get_if<tactical::ScriptInvulnerablePayload>(&recorded.payload))
                            found = found || (payload->enabled && recorded.units == std::vector<eawr::sim::EntityId>{1});
                    expect(found, "TL-03: opcode 34 round-trips through the replay writer and parser");
                }
            }
            if (checkpoint && scenario == 1) {
                auto fresh = tactical::TacticalSession::from_replay(session.record(), {}, raw_health);
                expect(static_cast<bool>(fresh), "TL-03: checkpoint factory succeeds");
                if (fresh) {
                    keep.emplace(std::move(fresh).value());
                    const auto loaded = keep->load_checkpoint_state(checkpoint.value());
                    expect(static_cast<bool>(loaded), "TL-03: a flagged checkpoint loads");
                    if (!loaded) { keep.reset(); return true; }
                    const auto recaptured = keep->save_checkpoint_state();
                    expect(recaptured && recaptured.value() == checkpoint.value(),
                        "TL-03: checkpoint round-trip preserves canonical bytes");
                    const auto resumed = keep->step(executor);
                    const auto original = session.step(executor);
                    expect(resumed && original && resumed.value().state_sha256 == original.value().state_sha256,
                        "TL-03: a restored session continues with the same hash");
                    // A flagged domain whose flag is gone is noncanonical and refused.
                    auto tampered = checkpoint.value();
                    tampered[0] = 16;
                    auto victim = tactical::TacticalSession::from_replay(session.record(), {}, raw_health);
                    if (victim) expect(!victim.value().load_checkpoint_state(tampered), "TL-03: a mismatched fire-range domain is refused");
                    // WSPL-08: a save written before the super laser use state (domains 21..28) is refused with a
                    // diagnostic, never read with the wider ability slot.
                    for (const std::uint8_t old_domain : {21, 22, 23, 24, 25, 26, 27, 28}) {
                        auto old = checkpoint.value();
                        old[0] = old_domain;
                        auto refused = tactical::TacticalSession::from_replay(session.record(), {}, raw_health);
                        if (!refused) continue;
                        const auto result = refused.value().load_checkpoint_state(old);
                        expect(!result && result.error().message.find("unsupported child state domain") != std::string::npos,
                            "WSPL-08: a pre-laser-state child domain (21..28) is refused with a diagnostic");
                    }
                }
            }
            return true;
        };
        std::vector<std::string> plain, once, cleared, ghost;
        std::optional<tactical::TacticalSession> restored, unused;
        if (!run(0, plain, unused) || !run(1, once, restored) || !run(2, cleared, unused) || !run(3, ghost, unused)) continue;
        expect(plain != once, "TL-03: the flag enters the state hash");
        expect(ghost.size() == plain.size() && cleared.size() == plain.size(), "TL-03: a missing unit and a cleared flag both step normally");
        if (baseline.empty()) baseline = once;
        else expect(baseline == once, "TL-03: flagged hashes agree at 1/2/4/8 workers");
    }
}


void test_script_invulnerable_delivery() {
    // TL-03/DG-40: each way combat or a hazard delivers a hit reads the flag of the unit it lands on. Every route runs
    // without and with the flag on the unit that takes the hit; the unflagged run proves the hit arrives.
    using K = tactical::AbilityKind;
    enum class Route { projectile, blast, delayed_blast, beam, shared_beam, droids, asteroid };
    constexpr tactical::TypeId droid_type = 30, field_type = 99, escort = 23;
    const auto check = [](const bool condition, const std::string_view route, const std::string_view what) {
        expect(condition, "TL-03 " + std::string(route) + ": " + std::string(what));
    };
    for (const auto& [route, name] : {std::pair<Route, std::string_view>{Route::projectile, "projectile"}, {Route::blast, "blast"},
            {Route::delayed_blast, "delayed blast"}, {Route::beam, "beam"}, {Route::shared_beam, "shared beam"},
            {Route::droids, "buzz droids"}, {Route::asteroid, "asteroid field"}}) {
        for (const bool flagged : {false, true}) {
            std::vector<std::string> reference;
            for (const auto workers : {1U, 2U, 4U, 8U}) {
                eawr::sim::EntityId victim = 2;
                auto initial = setup();
                initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
                    {2, frigate_type, 2, at(300, 0), math::identity_quat(), {}}};
                auto health = durability();
                for (auto& row : health.profiles) { row.max_shields = {}; row.shield_refresh = {}; }
                tactical::CombatProfile source; source.type_id = corvette_type; source.category_bits = 1;
                source.max_attack_distance = units(700);
                tactical::CombatProfile target; target.type_id = frigate_type; target.category_bits = 2;
                target.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
                tactical::MotionTable movement;
                tactical::AbilityTable table; table.beam_damage_type = 0;
                tactical::CombatTable combat;
                std::optional<tactical::CommandPayload> order;

                if (route == Route::projectile) {
                    tactical::WeaponProfile weapon;
                    weapon.range = units(700); weapon.pulse_count = 1;
                    weapon.cone_width = units(175); weapon.cone_height = units(160);
                    weapon.opportunity_when_idle = true; weapon.opportunity_when_targeting = true;
                    weapon.shot = tactical::ShotProfile{units(10), 0, units(25), units(700), true, true, {}};
                    source.weapons = {weapon};
                    order = tactical::AttackPayload{2};
                } else if (route == Route::blast || route == Route::delayed_blast) {
                    tactical::AbilityProfile bomb;
                    bomb.kind = K::harmonic_bomb; bomb.recharge_frames = 100;
                    bomb.spawned = tactical::SpawnedAbilityProfile{};
                    bomb.spawned->type = field_type; bomb.spawned->countdown_frames = 5; bomb.spawned->damage_type = 0;
                    bomb.spawned->blast.damage = units(10); bomb.spawned->blast.radius = units(400);
                    bomb.spawned->blast.max_delay = route == Route::delayed_blast ? decimal("0.2") : Fixed{};
                    table.profiles = {unit_of(corvette_type, bomb)};
                    order = tactical::AbilityPayload{K::harmonic_bomb, tactical::AbilityAction::activate};
                } else if (route == Route::beam || route == Route::shared_beam) {
                    tactical::AbilityProfile ordinary;
                    ordinary.kind = K::energy_weapon; ordinary.recharge_frames = 20; ordinary.expiration_frames = 10;
                    ordinary.gui_activated_ability_name = "beam";
                    auto holder = unit_of(corvette_type, ordinary);
                    tactical::SpecialAbilityProfile nested;
                    nested.name = "beam"; nested.style = tactical::SpecialActivationStyle::user_input;
                    nested.kind = tactical::SpecialAbilityKind::energy_weapon;
                    nested.service_interval = 1; nested.beam_max_range = units(1000);
                    nested.damage_per_frame = units(6); nested.filter.applicable_categories = 2;
                    holder.special = {nested};
                    table.profiles = {holder};
                    movement = motion();
                    order = tactical::AbilityPayload{K::energy_weapon, tactical::AbilityAction::activate,
                        route == Route::beam ? 2U : 11U};
                } else if (route == Route::droids) {
                    tactical::DurabilityProfile droid_health;
                    droid_health.type_id = droid_type; droid_health.max_hull = units(20);
                    health.profiles.push_back(droid_health);
                    tactical::AbilityProfile buzz;
                    buzz.kind = K::buzz_droids; buzz.recharge_frames = 60;
                    buzz.buzz = tactical::BuzzDroidsProfile{droid_type, units(5), units(400), units(300), units(50),
                        units(5), units(1), units(20), 3, 2, 0};
                    table.profiles = {unit_of(corvette_type, buzz)};
                    movement = motion();
                    tactical::AbilityPayload launch{K::buzz_droids, tactical::AbilityAction::activate};
                    launch.position = at(270, 0);
                    order = launch;
                } else {
                    // Two fields overlap the unit and one hit is more than its hull.
                    initial.units.push_back({3, field_type, 2, at(300, 0), math::identity_quat(), {}});
                    initial.units.push_back({4, field_type, 2, at(300, 0), math::identity_quat(), {}});
                    health.profiles[1].max_hull = units(50);
                    health.damage->asteroid_damage = units(60); health.damage->asteroid_rate = units(1);
                    movement = motion();
                    movement.avoidance = tactical::AvoidanceRules{units(24), decimal("0.2"), units(100), decimal("0.8"), units(15),
                        decimal("0.66"), decimal("1.2"), decimal("0.25"), decimal("1.7"), decimal("0.5"), decimal("0.5"),
                        3500, 6, 90, 45, units(50)};
                    tactical::Footprint hull; hull.type_id = frigate_type; hull.asteroid_damage = true; hull.radius = units(3);
                    hull.layer = tactical::SpaceLayer::frigate;
                    tactical::Footprint field; field.type_id = field_type; field.layer = tactical::SpaceLayer::static_object;
                    field.asteroid_field = true; field.obstacle = true; field.radius = units(20);
                    movement.footprints = {hull, field};
                }
                combat.profiles = {source, target};
                if (route == Route::shared_beam) {
                    // WHE-64: the leader passes the beam's damage to its escorts; only escort 12 carries the flag.
                    victim = 12;
                    initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
                        {10, xwing_squadron, 2, at(300, 0), math::identity_quat(), {}},
                        {11, xwing_type, 2, at(300, 0), math::identity_quat(), {}},
                        {12, escort, 2, at(200, 0), math::identity_quat(), {}},
                        {13, escort, 2, at(400, 0), math::identity_quat(), {}}};
                    initial.squadrons = {{10, {11, 12, 13}}};
                    movement = hangar_motion(); movement.squadrons.spawners.clear();
                    auto wing = movement.squadrons.craft.front(); wing.type_id = escort;
                    movement.squadrons.craft.push_back(wing);
                    movement.squadrons.squadrons.front().members = {xwing_type, escort, escort};
                    movement.squadrons.squadrons.front().offsets = {at(0, 0), at(-100, 0), at(100, 0)};
                    health.profiles = {{corvette_type, units(1000), {}, false, {}}, {xwing_type, units(1000), {}, false, {}},
                        {escort, units(1000), {}, false, {}}};
                    auto leader = target; leader.type_id = xwing_type; leader.redirect_damage_to_teammates = true;
                    auto wingman = target; wingman.type_id = escort;
                    combat.profiles = {source, leader, wingman};
                }
                auto created = tactical::TacticalSession::create(initial,
                    std::vector<tactical::SensorProfile>{{corvette_type, units(1000)}}, health, movement, std::nullopt, combat, {}, table);
                check(static_cast<bool>(created), name, "fixture creates");
                if (!created) { std::cerr << created.error().message << '\n'; continue; }
                auto world = std::move(created).value();
                const auto full = world.durability_state(victim)->hull;
                std::uint64_t sequence = 0;
                if (flagged) check(static_cast<bool>(world.submit(command(0, 1, sequence++, victim,
                    tactical::ScriptInvulnerablePayload{true}))), name, "flag submits");
                if (order) check(static_cast<bool>(world.submit(command(0, 1, sequence++, 1, *order))), name, "order submits");
                const eawr::platform::ThreadWorkerAdapter executor(workers);
                std::vector<std::string> hashes;
                for (unsigned frame = 0; frame < 30; ++frame) {
                    const auto step = world.step(executor);
                    check(static_cast<bool>(step), name, "step succeeds");
                    if (!step) break;
                    hashes.push_back(step.value().state_sha256);
                    // WHZ-12: the forecast that ends a doomed unit's field checks early knows the flag too.
                    if (frame == 0 && route == Route::asteroid) check(step.value().asteroid_candidates == (flagged ? 2U : 1U), name,
                        "a flagged unit is checked against both fields, an unflagged one is destroyed by the first");
                }
                const auto after = world.durability_state(victim);
                if (flagged) check(after && after->hull == full, name, "the flagged unit keeps its whole hull");
                else check(!after || after->hull < full, name, "the unflagged unit is damaged");
                if (route == Route::shared_beam) {
                    const auto other = world.durability_state(13);
                    check(other && other->hull < full, name, "the unflagged escort takes its share either way");
                }
                if (reference.empty()) reference = hashes;
                else check(reference == hashes, name, "hashes agree at 1/2/4/8 workers");
            }
        }
    }

    // A checkpoint that says some unit holds the flag while none does is refused. Two saves that differ only in unit 1's
    // flag show where that flag is stored; clearing it in a save whose only flagged unit is unit 1 leaves none.
    const auto save = [](const bool first, const bool second) {
        auto created = tactical::TacticalSession::create(setup(), {}, durability());
        expect(static_cast<bool>(created), "TL-03 checkpoint: session creates");
        std::optional<std::pair<tactical::TacticalReplay, std::vector<std::uint8_t>>> result;
        if (!created) return result;
        auto world = std::move(created).value();
        expect(world.submit(command(0, 1, 0, 1, tactical::ScriptInvulnerablePayload{first}))
            && world.submit(command(0, 1, 1, 2, tactical::ScriptInvulnerablePayload{second})), "TL-03 checkpoint: flags submit");
        const eawr::platform::ThreadWorkerAdapter executor(1);
        expect(static_cast<bool>(world.step(executor)), "TL-03 checkpoint: step succeeds");
        const auto bytes = world.save_checkpoint_state();
        expect(static_cast<bool>(bytes), "TL-03 checkpoint: save succeeds");
        if (bytes) result.emplace(world.record(), bytes.value());
        return result;
    };
    const auto both = save(true, true), second = save(false, true), first = save(true, false);
    if (!both || !second || !first) return;
    std::vector<std::size_t> differing;
    for (std::size_t i = 0; i < std::min(both->second.size(), second->second.size()); ++i)
        if (both->second[i] != second->second[i]) differing.push_back(i);
    expect(both->second.size() == second->second.size() && both->second.size() == first->second.size() && differing.size() == 1,
        "TL-03 checkpoint: one byte holds unit 1's flag");
    if (differing.size() != 1 || first->second.size() != both->second.size()) return;
    for (const bool cleared : {false, true}) {
        auto bytes = first->second;
        if (cleared) bytes[differing.front()] = 0;
        auto fresh = tactical::TacticalSession::from_replay(first->first, {}, durability());
        expect(static_cast<bool>(fresh), "TL-03 checkpoint: factory succeeds");
        if (!fresh) return;
        const auto loaded = fresh.value().load_checkpoint_state(bytes);
        if (!cleared) expect(static_cast<bool>(loaded), "TL-03 checkpoint: the untouched save loads");
        else expect(!loaded && loaded.error().message.find("noncanonical empty script-invulnerable domain") != std::string::npos,
            "TL-03 checkpoint: a flagged domain without a flagged unit is refused");
    }
}

void test_script_hold_fire() {
    // Lua Prevent_All_Fire: while the flag is set none of the unit's weapons fire; clearing it lets them fire again;
    // the flag is checkpointed (child-state domain 54 with no other optional layout) and hashed, the command round-trips
    // through the replay as opcode 42, and every outcome agrees at 1/2/4/8 workers.
    for (const unsigned scenario : {0U, 1U, 2U, 3U}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto health = durability();
            for (auto& row : health.profiles) { row.max_shields = {}; row.shield_refresh = {}; row.hardpoints.clear(); }
            tactical::CombatProfile shooter;
            shooter.type_id = corvette_type; shooter.max_attack_distance = units(1200);
            tactical::WeaponProfile weapon;
            weapon.range = units(700); weapon.pulse_count = 1; weapon.hardpoint = 0;
            weapon.cone_width = units(175); weapon.cone_height = units(160);
            weapon.opportunity_when_idle = true; weapon.opportunity_when_targeting = true;
            weapon.shot = tactical::ShotProfile{units(10), 0, units(25), units(1500), true, true, {}};
            shooter.weapons = {weapon};
            tactical::CombatProfile target;
            target.type_id = frigate_type;
            target.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
            tactical::CombatTable combat; combat.profiles = {shooter, target};
            auto initial = setup();
            initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
                {2, frigate_type, 2, at(500, 0), math::identity_quat(), {}}};
            const std::vector<tactical::SensorProfile> sensors{{corvette_type, units(1500)}, {frigate_type, units(1500)}};
            auto created = tactical::TacticalSession::create(initial, sensors, health, {}, std::nullopt, combat);
            expect(static_cast<bool>(created), "Prevent_All_Fire: fixture creates");
            if (!created) continue;
            auto world = std::move(created).value();
            expect(static_cast<bool>(world.submit(command(0, 1, 0, 1, tactical::AttackPayload{2}))), "Prevent_All_Fire: attack order submits");
            // 0: never held. 1: held from the first tick. 2: held, then released at tick 30.
            if (scenario == 1 || scenario == 2) expect(static_cast<bool>(world.submit(command(0, 1, 1, 1, tactical::ScriptHoldFirePayload{true}))),
                "Prevent_All_Fire: hold command submits");
            if (scenario == 3) expect(static_cast<bool>(world.submit(command(0, 1, 1, 1, tactical::ScriptSuspendLocomotorPayload{true}))),
                "Suspend_Locomotor: hold command submits");
            if (scenario == 2) expect(static_cast<bool>(world.submit(command(30, 1, 2, 1, tactical::ScriptHoldFirePayload{false}))),
                "Prevent_All_Fire: release command submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            unsigned shots_before = 0, shots_after = 0;
            for (unsigned frame = 0; frame < 90; ++frame) {
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "Prevent_All_Fire: step succeeds");
                if (!step) break;
                hashes.push_back(step.value().state_sha256);
                for (const auto& event : step.value().snapshot->combat_events())
                    if (event.kind == tactical::CombatEventKind::weapon_fired) ++(frame < 30 ? shots_before : shots_after);
                if (frame == 10 && scenario == 1) {
                    const auto checkpoint = world.save_checkpoint_state();
                    expect(checkpoint && checkpoint.value().size() >= 4 && checkpoint.value()[0] == 54
                        && checkpoint.value()[1] == 0 && checkpoint.value()[2] == 0 && checkpoint.value()[3] == 0,
                        "Prevent_All_Fire: a held unit selects child-state domain 54");
                    auto fresh = tactical::TacticalSession::from_replay(world.record(), sensors, health, {}, std::nullopt, combat);
                    expect(checkpoint && fresh, "Prevent_All_Fire: checkpoint factory succeeds");
                    if (checkpoint && fresh) {
                        const auto loaded = fresh.value().load_checkpoint_state(checkpoint.value());
                        expect(static_cast<bool>(loaded), "Prevent_All_Fire: a held checkpoint loads");
                        if (loaded) {
                            const auto recaptured = fresh.value().save_checkpoint_state();
                            expect(recaptured && recaptured.value() == checkpoint.value(),
                                "Prevent_All_Fire: checkpoint round-trip preserves canonical bytes");
                        }
                    }
                    const auto bytes = tactical::write_replay(world.record());
                    expect(static_cast<bool>(bytes), "Prevent_All_Fire: the replay with opcode 42 writes");
                    if (bytes) {
                        const auto parsed = tactical::parse_replay(bytes.value());
                        bool found = false;
                        if (parsed) for (const auto& recorded : parsed.value().commands)
                            if (const auto* payload = std::get_if<tactical::ScriptHoldFirePayload>(&recorded.payload))
                                found = found || (payload->enabled && recorded.units == std::vector<eawr::sim::EntityId>{1});
                        expect(found, "Prevent_All_Fire: opcode 42 round-trips through the replay writer and parser");
                    }
                }
            }
            if (scenario == 0) expect(shots_before + shots_after > 0, "Prevent_All_Fire: an unheld shooter fires");
            if (scenario == 1) expect(shots_before + shots_after == 0, "Prevent_All_Fire: a held shooter never fires, hit or miss");
            if (scenario == 2) expect(shots_before == 0 && shots_after > 0, "Prevent_All_Fire: releasing the hold lets the weapons fire again");
            if (scenario == 3) expect(shots_before + shots_after > 0, "Suspend_Locomotor: holding movement leaves weapon fire enabled");
            if (reference.empty()) reference = hashes;
            else expect(reference == hashes, "Prevent_All_Fire: hashes agree at 1/2/4/8 workers");
        }
    }
}

void test_script_change_owner() {
    // Lua Change_Owner: the unit moves to the named player through the shared ownership transfer: its order and targets
    // drop, its hull is kept, the ownership census follows, it publishes one object_owner_changed event, and the fog masks
    // flip for both sides. A same-owner call, a missing unit and a player that is not in the battle change nothing. The
    // command is opcode 43 in the replay, the checkpoint round-trips, and every outcome agrees at 1/2/4/8 workers.
    for (const unsigned scenario : {0U, 1U}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto health = durability();
            for (auto& row : health.profiles) { row.max_shields = {}; row.shield_refresh = {}; row.hardpoints.clear(); }
            tactical::CombatProfile shooter;
            shooter.type_id = corvette_type; shooter.max_attack_distance = units(1200);
            tactical::WeaponProfile weapon;
            weapon.range = units(700); weapon.pulse_count = 1; weapon.hardpoint = 0;
            weapon.cone_width = units(175); weapon.cone_height = units(160);
            weapon.opportunity_when_idle = true; weapon.opportunity_when_targeting = true;
            weapon.shot = tactical::ShotProfile{units(10), 0, units(25), units(1500), true, true, {}};
            shooter.weapons = {weapon};
            tactical::CombatProfile target;
            target.type_id = frigate_type;
            target.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
            tactical::CombatTable combat; combat.profiles = {shooter, target};
            auto initial = setup();
            initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
                {2, frigate_type, 2, at(500, 0), math::identity_quat(), {}}};
            const std::vector<tactical::SensorProfile> sensors{{corvette_type, units(1500)}, {frigate_type, units(1500)}};
            auto created = tactical::TacticalSession::create(initial, sensors, health, {}, std::nullopt, combat);
            expect(static_cast<bool>(created), "Change_Owner: fixture creates");
            if (!created) continue;
            auto world = std::move(created).value();
            // The shooter attacks the frigate and takes 900 hull damage at tick 0; at tick 10 the script gives it to
            // player 2 (scenario 1). Extra calls: the frigate to its own owner, a missing unit and an unknown player.
            expect(static_cast<bool>(world.submit(command(0, 1, 0, 1, tactical::AttackPayload{2}))), "Change_Owner: attack order submits");
            expect(static_cast<bool>(world.submit(command(0, 1, 1, 1, tactical::DamagePayload{units(900), tactical::hull_target}))),
                "Change_Owner: damage submits");
            if (scenario == 1) {
                expect(static_cast<bool>(world.submit(command(10, 1, 2, 1, tactical::ScriptChangeOwnerPayload{2}))), "Change_Owner: change submits");
                expect(static_cast<bool>(world.submit(command(11, 2, 3, 2, tactical::ScriptChangeOwnerPayload{2}))), "Change_Owner: same-owner call submits");
                expect(static_cast<bool>(world.submit(command(12, 2, 4, 77, tactical::ScriptChangeOwnerPayload{1}))), "Change_Owner: missing unit submits");
                expect(static_cast<bool>(world.submit(command(13, 2, 5, 1, tactical::ScriptChangeOwnerPayload{9}))), "Change_Owner: unknown player submits");
            }
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            std::size_t owner_events = 0;
            std::optional<math::Fixed> hull_before;
            for (unsigned frame = 0; frame < 40; ++frame) {
                if (frame == 10) if (const auto state = world.durability_state(1)) hull_before = state->hull;
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "Change_Owner: step succeeds");
                if (!step) break;
                hashes.push_back(step.value().state_sha256);
                expect(world.ownership_census_matches_recount_for_testing(executor), "Change_Owner: the ownership census matches a recount every tick");
                for (const auto& event : step.value().snapshot->events()) if (event.kind == tactical::EventKind::object_owner_changed) {
                    ++owner_events;
                    expect(event.tick == 10 && event.player == 2 && event.sequence == 1 && event.unit == 1,
                        "Change_Owner: the event names the unit, the new owner and the previous owner");
                }
                if (frame == 20) {
                    const auto state = world.unit_state(1);
                    const auto combat_state = world.combat_state(1);
                    const auto health_after = world.durability_state(1);
                    expect(state && state->owner == (scenario == 1 ? 2U : 1U), "Change_Owner: the unit's owner follows the command");
                    if (scenario == 1) {
                        expect(combat_state && combat_state->attack_target == 0 && !combat_state->direct,
                            "Change_Owner: the attack target and the direct flag are cleared");
                        expect(state && state->order.kind == tactical::OrderKind::none, "Change_Owner: the order is dropped");
                        expect(hull_before && health_after && health_after->hull == *hull_before && hull_before->raw() == units(2700).raw(),
                            "Change_Owner: the damaged hull is kept (75 percent of 3600)");
                        const auto other = world.unit_state(2);
                        expect(other && other->owner == 2, "Change_Owner: the same-owner call left the frigate alone");
                        const auto checkpoint = world.save_checkpoint_state();
                        auto fresh = tactical::TacticalSession::from_replay(world.record(), sensors, health, {}, std::nullopt, combat);
                        expect(checkpoint && fresh, "Change_Owner: checkpoint factory succeeds");
                        if (checkpoint && fresh) {
                            expect(checkpoint.value().size() >= 4 && checkpoint.value()[0] == 38,
                                "Change_Owner: no new checkpoint state, the base child-state domain");
                            const auto loaded = fresh.value().load_checkpoint_state(checkpoint.value());
                            expect(static_cast<bool>(loaded), "Change_Owner: the checkpoint loads");
                            if (loaded) {
                                const auto recaptured = fresh.value().save_checkpoint_state();
                                expect(recaptured && recaptured.value() == checkpoint.value(), "Change_Owner: checkpoint round-trip preserves canonical bytes");
                                const auto resumed = fresh.value().step(executor);
                                const auto original = world.step(executor);
                                hashes.push_back(original ? original.value().state_sha256 : std::string{});
                                expect(resumed && original && resumed.value().state_sha256 == original.value().state_sha256,
                                    "Change_Owner: a restored session continues with the same hash");
                                frame += 1;
                            }
                        }
                        const auto bytes = tactical::write_replay(world.record());
                        expect(static_cast<bool>(bytes), "Change_Owner: the replay with opcode 43 writes");
                        if (bytes) {
                            const auto parsed = tactical::parse_replay(bytes.value());
                            bool found = false;
                            if (parsed) for (const auto& recorded : parsed.value().commands)
                                if (const auto* payload = std::get_if<tactical::ScriptChangeOwnerPayload>(&recorded.payload))
                                    found = found || (payload->owner == 2 && recorded.units == std::vector<eawr::sim::EntityId>{1});
                            expect(found, "Change_Owner: opcode 43 round-trips through the replay writer and parser");
                        }
                    }
                }
            }
            expect(owner_events == (scenario == 1 ? 1U : 0U), "Change_Owner: exactly one owner event, none without the command");
            if (reference.empty()) reference = hashes;
            else expect(reference == hashes, "Change_Owner: hashes agree at 1/2/4/8 workers");
        }
    }
    // Fog: a lone unit nobody else can see belongs to player 1; after the change player 2 sees it and player 1 does not.
    {
        auto initial = setup();
        initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
            {2, frigate_type, 2, at(9000, 0), math::identity_quat(), {}}};
        const std::vector<tactical::SensorProfile> sensors{{corvette_type, units(1500)}, {frigate_type, units(1500)}};
        auto created = tactical::TacticalSession::create(initial, sensors);
        expect(static_cast<bool>(created), "Change_Owner: fog fixture creates");
        if (created) {
            auto world = std::move(created).value();
            expect(static_cast<bool>(world.submit(command(5, 1, 0, 1, tactical::ScriptChangeOwnerPayload{2}))), "Change_Owner: fog change submits");
            const eawr::platform::ThreadWorkerAdapter executor(1);
            std::uint64_t before_mask = 0, after_mask = 0;
            for (unsigned frame = 0; frame < 12; ++frame) {
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "Change_Owner: fog step succeeds");
                if (!step) break;
                for (const auto& instance : step.value().snapshot->instances()) if (instance.entity_id == 1)
                    (frame < 5 ? before_mask : after_mask) = instance.visible_to;
            }
            expect(before_mask == 1U, "Change_Owner: before the change only its owner sees the unit");
            expect(after_mask == 2U, "Change_Owner: after the change the new owner sees it and the old owner does not");
        }
    }
}

void test_script_change_owner_edges() {
    // A unit that is already dead earlier in the same command stage is skipped: no owner change, no event.
    {
        auto initial = setup();
        initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
            {2, frigate_type, 2, at(9000, 0), math::identity_quat(), {}}};
        auto created = tactical::TacticalSession::create(initial, {}, durability());
        expect(static_cast<bool>(created), "Change_Owner: dead-unit fixture creates");
        if (created) {
            auto world = std::move(created).value();
            expect(static_cast<bool>(world.submit(command(4, 1, 0, 1, tactical::DamagePayload{units(10000), tactical::hull_target}))),
                "Change_Owner: lethal damage submits");
            expect(static_cast<bool>(world.submit(command(4, 1, 1, 1, tactical::ScriptChangeOwnerPayload{2}))),
                "Change_Owner: same-tick change submits");
            const eawr::platform::ThreadWorkerAdapter executor(1);
            std::size_t owner_events = 0;
            for (unsigned frame = 0; frame < 8; ++frame) {
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "Change_Owner: dead-unit step succeeds");
                if (!step) break;
                for (const auto& event : step.value().snapshot->events())
                    if (event.kind == tactical::EventKind::object_owner_changed) ++owner_events;
            }
            expect(owner_events == 0 && !world.unit_state(1),
                "Change_Owner: a unit killed earlier in the same command stage is skipped without an event");
        }
    }
    // Hull and shield percentages with different maxima: player 2 plays at half health and half shield, so the unit keeps
    // its fractions of the new maxima.
    {
        auto health = durability();
        health.difficulty = {tactical::DifficultyScale{2, decimal("0.5"), decimal("0.5"), decimal("1")}};
        auto initial = setup();
        initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
            {2, frigate_type, 2, at(9000, 0), math::identity_quat(), {}}};
        auto created = tactical::TacticalSession::create(initial, {}, health);
        expect(static_cast<bool>(created), "Change_Owner: scaled-maxima fixture creates");
        if (created) {
            auto world = std::move(created).value();
            expect(static_cast<bool>(world.submit(command(0, 1, 0, 1, tactical::DamagePayload{units(1000), tactical::hull_target}))),
                "Change_Owner: damage for the percentage case submits");
            expect(static_cast<bool>(world.submit(command(400, 1, 1, 1, tactical::ScriptChangeOwnerPayload{2}))),
                "Change_Owner: change for the percentage case submits");
            const eawr::platform::ThreadWorkerAdapter executor(1);
            std::optional<tactical::DurabilityState> before, after;
            for (unsigned frame = 0; frame < 402; ++frame) {
                if (frame == 400) before = world.durability_state(1);
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "Change_Owner: percentage step succeeds");
                if (!step) break;
            }
            after = world.durability_state(1);
            const auto close_to_half = [](const Fixed now, const Fixed was) {
                const auto want = was.raw() / 2;
                const auto delta = now.raw() > want ? now.raw() - want : want - now.raw();
                return delta <= Fixed::scale / 1000;
            };
            expect(before && after && before->hull.raw() > 0 && before->hull < units(3600) && before->shields.raw() > 0,
                "Change_Owner: the percentage fixture has a damaged hull and a recharged shield before the change");
            expect(before && after && close_to_half(after->hull, before->hull) && close_to_half(after->shields, before->shields),
                "Change_Owner: hull and shield fractions are kept against the new owner's smaller maxima");
        }
    }
    // A squadron: listing one craft moves the container and every craft, in ascending ID order, on any listing.
    for (const unsigned listed : {10U, 11U, 12U, 13U}) {
        auto initial = setup();
        initial.units = {{1, plain_type, 2, at(1000, 0), math::identity_quat(), {}},
            {10, xwing_squadron, 1, at(0, 0), math::identity_quat(), {}},
            {11, xwing_type, 1, at(0, 0), math::identity_quat(), {}},
            {12, xwing_type, 1, at(10, 0), math::identity_quat(), {}},
            {13, xwing_type, 1, at(20, 0), math::identity_quat(), {}}};
        initial.squadrons = {{10, {11, 12, 13}}};
        auto movement = hangar_motion();
        movement.squadrons.spawners.clear();
        movement.squadrons.squadrons.front().members = {xwing_type, xwing_type, xwing_type};
        movement.squadrons.squadrons.front().offsets = {at(0, 0), at(10, 0), at(20, 0)};
        auto health = durability();
        health.profiles = {{plain_type, units(1000), {}, false, {}}, {xwing_type, units(1000), {}, false, {}}};
        auto created = tactical::TacticalSession::create(initial, {}, health, movement);
        expect(static_cast<bool>(created), "Change_Owner: squadron fixture creates");
        if (!created) continue;
        auto world = std::move(created).value();
        expect(static_cast<bool>(world.submit(command(1, 1, 0, listed, tactical::ScriptChangeOwnerPayload{2}))),
            "Change_Owner: squadron change submits");
        const eawr::platform::ThreadWorkerAdapter executor(1);
        std::vector<eawr::sim::EntityId> moved;
        for (unsigned frame = 0; frame < 4; ++frame) {
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "Change_Owner: squadron step succeeds");
            if (!step) break;
            expect(world.ownership_census_matches_recount_for_testing(executor), "Change_Owner: squadron census matches a recount");
            for (const auto& event : step.value().snapshot->events())
                if (event.kind == tactical::EventKind::object_owner_changed) moved.push_back(event.unit);
        }
        expect(moved == std::vector<eawr::sim::EntityId>({10, 11, 12, 13}),
            "Change_Owner: a squadron container or one craft moves the whole squadron, in ascending ID order");
        for (const eawr::sim::EntityId id : {10U, 11U, 12U, 13U}) {
            const auto state = world.unit_state(id);
            expect(state && state->owner == 2, "Change_Owner: every squadron member belongs to the new owner");
        }
    }
}

void test_script_despawn_cleanup() {
    // #7886: a despawn is a silent removal that still updates the victory census and the star base list. Scenario 0 removes
    // the only enemy star base: the battle is not decided (no score), nothing is destroyed, and the checkpoint saves.
    // Scenario 1 removes a unit that another unit was ordered to attack: the attacker survives and keeps running. Every
    // outcome agrees at 1/2/4/8 workers.
    for (const unsigned scenario : {0U, 1U}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const tactical::VictoryRules victory{tactical::VictoryCondition::enemy_starbase_destroyed, {plain_type}, {1, 2}, {1}};
            auto created = tactical::TacticalSession::create(
                setup(), {}, durability(), motion(), std::nullopt, {}, victory, abilities({1}));
            expect(static_cast<bool>(created), "#7886: cleanup fixture creates");
            if (!created) continue;
            auto session = std::move(created).value();
            std::uint64_t sequence = 0;
            if (scenario == 1) expect(static_cast<bool>(session.submit(command(0, 1, sequence++, 1, tactical::AttackPayload{3}))),
                "#7886: attack on the doomed unit submits");
            expect(static_cast<bool>(session.submit(command(2, 2, sequence++, 3, tactical::ScriptDespawnPayload{}))),
                "#7886: the despawn command submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            bool destroyed = false;
            for (unsigned frame = 0; frame < 40; ++frame) {
                const auto step = session.step(executor);
                expect(static_cast<bool>(step), "#7886: cleanup step succeeds");
                if (!step) break;
                hashes.push_back(step.value().state_sha256);
                for (const auto& event : step.value().snapshot->events())
                    destroyed = destroyed || event.kind == tactical::EventKind::unit_destroyed;
            }
            expect(!session.unit_state(3), "#7886: the despawned unit is gone");
            expect(session.unit_state(1) && session.unit_state(2), "#7886: the other units stay");
            expect(!destroyed, "#7886: a despawn raises no destruction event");
            expect(!session.outcome().has_value(), "#7886: removing a star base or a target decides no battle");
            const auto checkpoint = session.save_checkpoint_state();
            expect(static_cast<bool>(checkpoint), "#7886: the checkpoint saves after a despawn");
            if (reference.empty()) reference = hashes;
            else expect(reference == hashes, "#7886: cleanup hashes agree at 1/2/4/8 workers");
        }
    }
}

void test_script_despawn_whole() {
    // TL-04: Despawn removes what the original removes. Listing a squadron container takes it and every craft; listing one
    // craft takes that craft alone, and the squadron goes with its last craft; a carrier takes its passengers with it. No
    // case raises a destruction event, and every case agrees at 1/2/4/8 workers. TL-22: a squadron whose craft hyperspace
    // away keeping their galactic link leaves after their flight, and the container and every craft are reported departed; so are a
    // departing carrier's passengers.
    enum class Case { container, one_craft, every_craft, carrier, departed, departed_carrier };
    for (const Case scenario : {Case::container, Case::one_craft, Case::every_craft, Case::carrier, Case::departed,
             Case::departed_carrier}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto initial = setup();
            auto movement = motion();
            auto health = durability();
            std::vector<eawr::sim::EntityId> listed;
            const bool carries = scenario == Case::carrier || scenario == Case::departed_carrier;
            if (carries) {
                tactical::CarriedObject rider;
                rider.entity_id = 50;
                rider.type_id = plain_type;
                expect(tactical::contain_object(initial.units.back(), rider, false), "TL-04: the carrier takes its passenger");
                initial.first_free_entity_id = 1000; // an initial carried object needs the shared allocator
                listed = {3};
            } else {
                initial.units = {{1, plain_type, 2, at(1000, 0), math::identity_quat(), {}},
                    {10, xwing_squadron, 1, at(0, 0), math::identity_quat(), {}},
                    {11, xwing_type, 1, at(0, 0), math::identity_quat(), {}},
                    {12, xwing_type, 1, at(10, 0), math::identity_quat(), {}},
                    {13, xwing_type, 1, at(20, 0), math::identity_quat(), {}}};
                initial.squadrons = {{10, {11, 12, 13}}};
                movement = hangar_motion();
                movement.squadrons.spawners.clear();
                movement.squadrons.squadrons.front().members = {xwing_type, xwing_type, xwing_type};
                movement.squadrons.squadrons.front().offsets = {at(0, 0), at(10, 0), at(20, 0)};
                health.profiles = {{plain_type, units(1000), {}, false, {}}, {xwing_type, units(1000), {}, false, {}}};
                if (scenario == Case::departed) initial.first_free_entity_id = 1000; // the return record needs the shared allocator
                if (scenario == Case::container) listed = {10};
                else if (scenario == Case::one_craft) listed = {12};
                else listed = {11, 12, 13};
            }
            auto created = tactical::TacticalSession::create(initial, {}, health, movement);
            expect(static_cast<bool>(created), "TL-04: the despawn fixture creates");
            if (!created) { std::cerr << created.error().message << '\n'; continue; }
            auto session = std::move(created).value();
            std::uint64_t sequence = 0;
            const tactical::PlayerId issuer = carries ? 2 : 1; // the listed units' owner
            const bool keeps_link = scenario == Case::departed || scenario == Case::departed_carrier;
            for (const auto id : listed)
                expect(static_cast<bool>(session.submit(command(1, issuer, sequence++, id,
                    tactical::ScriptDespawnPayload{keeps_link, keeps_link}))), "TL-04: the despawn command submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            std::vector<std::pair<eawr::sim::EntityId, tactical::PlayerId>> deaths;
            bool destroyed = false;
            std::map<eawr::sim::EntityId, math::Vec3> start_points;
            std::vector<tactical::BattleEconomyCue> jumps;
            for (unsigned frame = 0; frame < (keeps_link ? tactical::departure_frames : 0U) + 6U; ++frame) {
                const auto step = session.step(executor);
                expect(static_cast<bool>(step), "TL-04: the despawn step succeeds");
                if (!step) break;
                // The call's tick (1) still moves the units; the flight starts in the next tick.
                if (frame == 1)
                    for (const auto& unit : session.units()) start_points[unit.entity_id] = unit.position;
                jumps.clear();
                for (const auto& cue : step.value().snapshot->economy_cues())
                    if (cue.kind == tactical::BattleEconomyCue::Kind::departure_jump) jumps.push_back(cue);
                hashes.push_back(step.value().state_sha256);
                deaths.insert(deaths.end(), step.value().deaths.begin(), step.value().deaths.end());
                for (const auto& event : step.value().snapshot->events())
                    destroyed = destroyed || event.kind == tactical::EventKind::unit_destroyed;
            }
            std::vector<eawr::sim::EntityId> alive;
            bool rider_seen = false;
            for (const auto& unit : session.units()) {
                alive.push_back(unit.entity_id);
                for (const auto& rider : unit.contained) rider_seen = rider_seen || rider.entity_id == 50;
            }
            switch (scenario) {
            case Case::container:
                expect(alive == std::vector<eawr::sim::EntityId>{1}, "TL-04: a listed container leaves with every craft");
                break;
            case Case::one_craft:
                expect(alive == std::vector<eawr::sim::EntityId>({1, 10, 11, 13}),
                    "TL-04: a listed craft leaves alone and its squadron stays");
                break;
            case Case::every_craft:
                expect(alive == std::vector<eawr::sim::EntityId>{1}, "TL-04: the squadron goes with its last craft");
                break;
            case Case::carrier:
                expect(alive == std::vector<eawr::sim::EntityId>({1, 2}) && !rider_seen,
                    "TL-04: a carrier leaves with its passenger");
                break;
            case Case::departed: {
                using Death = std::pair<eawr::sim::EntityId, tactical::PlayerId>;
                const auto departed = tactical::departed_marker;
                expect(alive == std::vector<eawr::sim::EntityId>{1}, "TL-22: the container leaves with its departing craft");
                expect(deaths == std::vector<Death>{{10, departed}, {11, departed}, {12, departed}, {13, departed}},
                    "TL-22: the container and every craft are reported departed");
                bool craft_jumps = jumps.size() == 3;
                for (std::size_t index = 0; craft_jumps && index < jumps.size(); ++index) {
                    const auto id = static_cast<eawr::sim::EntityId>(11 + index);
                    craft_jumps = jumps[index].type == xwing_type && jumps[index].owner == 1 && jumps[index].tick == 2
                        && jumps[index].position.x == start_points[id].x && jumps[index].position.y == start_points[id].y;
                }
                expect(craft_jumps, "TL-22: each departing craft, not the container, jumps once in its first flight frame from where it stood");
                break;
            }
            case Case::departed_carrier: {
                using Death = std::pair<eawr::sim::EntityId, tactical::PlayerId>;
                const auto departed = tactical::departed_marker;
                expect(alive == std::vector<eawr::sim::EntityId>({1, 2}) && !rider_seen,
                    "TL-22: a departing carrier leaves with its passenger");
                expect(deaths == std::vector<Death>{{3, departed}, {50, departed}},
                    "TL-22: the carrier and its passenger are reported departed");
                expect(jumps.size() == 1 && jumps.front().type == plain_type && jumps.front().owner == 2 && jumps.front().tick == 2
                        && jumps.front().position.x == start_points[3].x && jumps.front().position.y == start_points[3].y,
                    "TL-22: the departing carrier jumps once, from where it stood; its passenger makes no jump of its own");
                break;
            }
            }
            expect(!destroyed, "TL-04: a despawn raises no destruction event");
            if (reference.empty()) reference = hashes;
            else expect(reference == hashes, "TL-04: despawn hashes agree at 1/2/4/8 workers");
        }
    }
}

void test_script_despawn() {
    // #7886: the Lua Object.Despawn() command removes a unit silently: no destruction event, no loss, no effect on the other
    // units, a dead or unknown unit is skipped, the removal is in the state hash and agrees at 1/2/4/8 workers, and opcode 40
    // round-trips through the replay writer and parser.
    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const auto run = [&](const bool despawn, const bool ghost, std::vector<std::string>& hashes,
            std::vector<tactical::Event>& events, std::vector<eawr::sim::EntityId>& alive,
            std::optional<tactical::TacticalSession>& keep) -> bool {
            auto created = tactical::TacticalSession::create(setup(), {}, durability());
            expect(static_cast<bool>(created), "#7886: session creates");
            if (!created) return false;
            auto session = std::move(created).value();
            std::uint64_t sequence = 0;
            if (despawn) expect(static_cast<bool>(session.submit(command(2, 2, sequence++, 3, tactical::ScriptDespawnPayload{}))),
                "#7886: the despawn command submits");
            if (ghost) expect(static_cast<bool>(session.submit(command(3, 2, sequence++, 99, tactical::ScriptDespawnPayload{}))),
                "#7886: a despawn naming no live unit still submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            for (unsigned frame = 0; frame < 10; ++frame) {
                const auto step = session.step(executor);
                expect(static_cast<bool>(step), "#7886: step succeeds");
                if (!step) return false;
                hashes.push_back(step.value().state_sha256);
                for (const auto& event : step.value().snapshot->events()) events.push_back(event);
            }
            for (const auto& unit : session.units()) alive.push_back(unit.entity_id);
            keep.emplace(std::move(session));
            return true;
        };
        std::vector<std::string> plain, removed, with_ghost;
        std::vector<tactical::Event> plain_events, removed_events, ghost_events;
        std::vector<eawr::sim::EntityId> plain_alive, removed_alive, ghost_alive;
        std::optional<tactical::TacticalSession> plain_session, removed_session, ghost_session;
        if (!run(false, false, plain, plain_events, plain_alive, plain_session)
            || !run(true, false, removed, removed_events, removed_alive, removed_session)
            || !run(true, true, with_ghost, ghost_events, ghost_alive, ghost_session)) continue;
        expect(plain_alive == std::vector<eawr::sim::EntityId>{1, 2, 3}, "#7886: without the command all three units stay");
        expect(removed_alive == std::vector<eawr::sim::EntityId>{1, 2},
            "#7886: the despawned unit leaves the battle and the other units stay");
        expect(std::none_of(removed_events.begin(), removed_events.end(), [](const auto& event) {
            return event.kind == tactical::EventKind::unit_destroyed; }),
            "#7886: a despawn raises no destruction event");
        expect(plain != removed, "#7886: the removal enters the state hash");
        expect(ghost_alive == removed_alive && with_ghost.size() == removed.size(),
            "#7886: a despawn naming no live unit changes nothing else");
        if (baseline.empty()) baseline = removed;
        else expect(baseline == removed, "#7886: despawn hashes agree at 1/2/4/8 workers");
        if (removed_session) {
            const auto bytes = tactical::write_replay(removed_session->record());
            expect(static_cast<bool>(bytes), "#7886: the replay with opcode 40 writes");
            if (bytes) {
                const auto parsed = tactical::parse_replay(bytes.value());
                bool found = false;
                if (parsed) for (const auto& recorded : parsed.value().commands)
                    if (std::holds_alternative<tactical::ScriptDespawnPayload>(recorded.payload))
                        found = found || recorded.units == std::vector<eawr::sim::EntityId>{3};
                expect(found, "#7886: opcode 40 round-trips through the replay writer and parser");
            }
        }
    }
}

void test_script_despawn_return_record() {
    // #8670: a campaign child hands the galaxy its removals. A despawn is listed after the deaths with the despawned marker
    // in place of a final-blow owner, so the return can tell a removal from a death; the record is tick output only and the
    // state hash is unchanged by it. A session without the shared allocator reports nothing.
    for (const bool shared : {false, true}) {
        auto initial = setup();
        if (shared) initial.first_free_entity_id = 1000;
        auto created = tactical::TacticalSession::create(initial, {}, durability());
        expect(static_cast<bool>(created), "#8670: the session creates");
        if (!created) continue;
        auto session = std::move(created).value();
        expect(static_cast<bool>(session.submit(command(2, 2, 0, 3, tactical::ScriptDespawnPayload{}))),
            "#8670: the despawn command submits");
        const eawr::platform::ThreadWorkerAdapter executor(1);
        std::vector<std::pair<eawr::sim::EntityId, tactical::PlayerId>> deaths;
        for (unsigned frame = 0; frame < 10; ++frame) {
            const auto step = session.step(executor);
            expect(static_cast<bool>(step), "#8670: the step succeeds");
            if (!step) break;
            deaths.insert(deaths.end(), step.value().deaths.begin(), step.value().deaths.end());
        }
        if (shared) expect(deaths == std::vector<std::pair<eawr::sim::EntityId, tactical::PlayerId>>{{3, tactical::despawned_marker}},
            "#8670: the despawned unit is reported once, with the despawned marker");
        else expect(deaths.empty(), "#8670: without the shared allocator no return record is kept");
    }
    // TL-22: Hyperspace_Away keeping the galactic link removes the unit the same way and reports it with the departed marker;
    // the flag round-trips through the replay (opcode 40's first word).
    auto initial = setup();
    initial.first_free_entity_id = 1000;
    auto created = tactical::TacticalSession::create(initial, {}, durability());
    expect(static_cast<bool>(created), "TL-22: the session creates");
    if (!created) return;
    auto session = std::move(created).value();
    expect(static_cast<bool>(session.submit(command(2, 2, 0, 3, tactical::ScriptDespawnPayload{true, true}))), "TL-22: the departure submits");
    const eawr::platform::ThreadWorkerAdapter executor(1);
    std::vector<std::pair<eawr::sim::EntityId, tactical::PlayerId>> deaths;
    for (unsigned frame = 0; frame < 100; ++frame) {
        const auto step = session.step(executor);
        if (!step) break;
        deaths.insert(deaths.end(), step.value().deaths.begin(), step.value().deaths.end());
    }
    expect(deaths == std::vector<std::pair<eawr::sim::EntityId, tactical::PlayerId>>{{3, tactical::departed_marker}},
        "TL-22: the departed unit is reported once, with the departed marker");
    auto cut = tactical::TacticalSession::create(initial, {}, durability());
    expect(static_cast<bool>(cut), "TL-22: the second session creates");
    if (!cut) return;
    expect(static_cast<bool>(cut.value().submit(command(0, 2, 0, 3, tactical::ScriptDespawnPayload{false, true}))), "TL-22: the cut departure submits");
    deaths.clear();
    for (unsigned frame = 0; frame < 100; ++frame) {
        const auto step = cut.value().step(executor);
        if (!step) break;
        deaths.insert(deaths.end(), step.value().deaths.begin(), step.value().deaths.end());
    }
    expect(deaths == std::vector<std::pair<eawr::sim::EntityId, tactical::PlayerId>>{{3, tactical::unlinked_marker}},
        "TL-22: a unit whose link was cut is reported with its own marker");
    const auto bytes = tactical::write_replay(session.record());
    const auto parsed = bytes ? tactical::parse_replay(bytes.value()) : eawr::core::Result<tactical::TacticalReplay>::failure(eawr::core::Diagnostic{});
    bool kept = false;
    if (parsed) for (const auto& recorded : parsed.value().commands)
        if (const auto* despawn = std::get_if<tactical::ScriptDespawnPayload>(&recorded.payload)) kept = kept || (despawn->keep_link && despawn->flight);
    expect(kept, "TL-22: the keep-link and flight flags round-trip through the replay writer and parser");
}

void test_script_departure_squadron() {
    // TL-22: a squadron container's locomotor does nothing with the call, so listing it alone changes nothing; each craft
    // flies out by itself, and the container leaves with the last one. The result agrees at 1/2/4/8 workers.
    for (const bool container : {true, false}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto initial = setup();
            initial.units = {{1, plain_type, 2, at(1000, 0), math::identity_quat(), {}},
                {10, xwing_squadron, 1, at(0, 0), math::identity_quat(), {}},
                {11, xwing_type, 1, at(0, 0), math::identity_quat(), {}},
                {12, xwing_type, 1, at(10, 0), math::identity_quat(), {}},
                {13, xwing_type, 1, at(20, 0), math::identity_quat(), {}}};
            initial.squadrons = {{10, {11, 12, 13}}};
            auto movement = hangar_motion();
            movement.squadrons.spawners.clear();
            movement.squadrons.squadrons.front().members = {xwing_type, xwing_type, xwing_type};
            movement.squadrons.squadrons.front().offsets = {at(0, 0), at(10, 0), at(20, 0)};
            auto health = durability();
            health.profiles = {{plain_type, units(1000), {}, false, {}}, {xwing_type, units(1000), {}, false, {}}};
            auto created = tactical::TacticalSession::create(initial, {}, health, movement);
            expect(static_cast<bool>(created), "TL-22: the squadron fixture creates");
            if (!created) return;
            auto session = std::move(created).value();
            std::uint64_t sequence = 0;
            for (const eawr::sim::EntityId id : container ? std::vector<eawr::sim::EntityId>{10} : std::vector<eawr::sim::EntityId>{11, 12, 13})
                expect(static_cast<bool>(session.submit(command(1, 1, sequence++, id, tactical::ScriptDespawnPayload{true, true}))),
                    "TL-22: the squadron departure submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            std::size_t during = 0;
            for (unsigned frame = 0; frame < 95; ++frame) {
                const auto step = session.step(executor);
                expect(static_cast<bool>(step), "TL-22: the squadron departure steps");
                if (!step) { std::cerr << step.error().message << '\n'; return; }
                hashes.push_back(step.value().state_sha256);
                if (frame == 60) during = session.units().size();
            }
            expect(during == 5, "TL-22: the squadron is in the battle during the flight");
            expect(session.units().size() == (container ? 5U : 1U),
                container ? "TL-22: a call on the container alone sends nothing away" : "TL-22: the craft leave and the container with the last");
            if (reference.empty()) reference = hashes;
            else expect(reference == hashes, "TL-22: the departure hashes agree at 1/2/4/8 workers");
        }
    }
}

void test_script_hold_fire_beam() {
    // Prevent_All_Fire also stops the beam weapon that deals damage (energy weapon): a held unit cannot start it, and a
    // beam already running deals nothing while the hold lasts. Scenario 0: no hold, the beam damages the target.
    // 1: held before activation, the activation is refused and the target is untouched. 2: held one tick after the
    // activation, no damage lands after the hold takes effect.
    using K = tactical::AbilityKind;
    for (const unsigned scenario : {0U, 1U, 2U}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto initial = setup();
            initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
                {2, frigate_type, 2, at(100, 0, 100), math::identity_quat(), {}}};
            auto health = durability();
            for (auto& row : health.profiles) { row.max_shields = {}; row.shield_refresh = {}; }
            tactical::AbilityProfile ordinary;
            ordinary.kind = K::energy_weapon; ordinary.recharge_frames = 20; ordinary.expiration_frames = 30;
            ordinary.gui_activated_ability_name = "beam";
            auto holder = unit_of(corvette_type, ordinary);
            tactical::SpecialAbilityProfile nested;
            nested.name = "beam"; nested.style = tactical::SpecialActivationStyle::user_input;
            nested.kind = tactical::SpecialAbilityKind::energy_weapon;
            nested.service_interval = 1; nested.beam_min_range = units(5); nested.beam_max_range = units(300);
            nested.damage_per_frame = units(5);
            nested.filter.applicable_categories = 2;
            holder.special = {nested};
            tactical::AbilityTable table; table.profiles = {holder}; table.beam_damage_type = 0;
            tactical::CombatProfile source; source.type_id = corvette_type; source.category_bits = 1;
            tactical::CombatProfile target; target.type_id = frigate_type; target.category_bits = 2;
            tactical::CombatTable combat; combat.profiles = {source, target};
            auto created = tactical::TacticalSession::create(initial, {}, health, motion(), std::nullopt, combat, {}, table);
            expect(static_cast<bool>(created), "Prevent_All_Fire beam: fixture creates");
            if (!created) continue;
            auto world = std::move(created).value();
            std::uint64_t sequence = 0;
            if (scenario == 1) expect(static_cast<bool>(world.submit(command(0, 1, sequence++, 1, tactical::ScriptHoldFirePayload{true}))),
                "Prevent_All_Fire beam: hold submits");
            expect(static_cast<bool>(world.submit(command(0, 1, sequence++, 1,
                tactical::AbilityPayload{K::energy_weapon, tactical::AbilityAction::activate, 2}))), "Prevent_All_Fire beam: activation submits");
            if (scenario == 2) expect(static_cast<bool>(world.submit(command(1, 1, sequence++, 1, tactical::ScriptHoldFirePayload{true}))),
                "Prevent_All_Fire beam: late hold submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            std::optional<Fixed> hull_after_hold, hull_end;
            for (unsigned frame = 0; frame < 12; ++frame) {
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "Prevent_All_Fire beam: step succeeds");
                if (!step) break;
                hashes.push_back(step.value().state_sha256);
                const auto state = world.durability_state(2);
                if (state && frame == 2) hull_after_hold = state->hull;
                if (state && frame == 11) hull_end = state->hull;
            }
            const auto full = health.profiles[1].max_hull;
            if (scenario == 0) expect(hull_end && *hull_end < full, "Prevent_All_Fire beam: an unheld beam damages the target");
            if (scenario == 1) {
                expect(hull_end && *hull_end == full, "Prevent_All_Fire beam: a held unit's beam deals no damage");
                const auto slot = world.ability_state(1);
                expect(slot && !slot->slots.front().active, "Prevent_All_Fire beam: a held unit cannot start the beam");
            }
            if (scenario == 2) expect(hull_after_hold && hull_end && *hull_after_hold == *hull_end,
                "Prevent_All_Fire beam: a beam running when the hold starts deals no further damage");
            if (reference.empty()) reference = hashes;
            else expect(reference == hashes, "Prevent_All_Fire beam: hashes agree at 1/2/4/8 workers");
        }
    }
}

void test_script_teleport() {
    // Lua Teleport_And_Face: the unit lands on the target's position with the target's facing and stops there; a missing
    // target moves nothing; the command round-trips as opcode 41 and agrees at 1/2/4/8 workers.
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto initial = setup();
        const auto turned = tactical::yaw_rotation(Fixed::from_integer(90).value());
        initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
            {2, frigate_type, 2, at(2400, 1200), turned ? turned.value() : math::identity_quat(), {}}};
        auto created = tactical::TacticalSession::create(initial);
        expect(static_cast<bool>(created), "Teleport_And_Face: fixture creates");
        if (!created) continue;
        auto world = std::move(created).value();
        // The unit first starts a move; the teleport at tick 4 must cancel it.
        expect(static_cast<bool>(world.submit(command(0, 1, 0, 1, tactical::MovePayload{at(-3000, 0)}))), "Teleport_And_Face: move submits");
        expect(static_cast<bool>(world.submit(command(4, 1, 1, 1, tactical::ScriptTeleportPayload{2}))), "Teleport_And_Face: teleport submits");
        expect(static_cast<bool>(world.submit(command(5, 1, 2, 2, tactical::ScriptTeleportPayload{99}))), "Teleport_And_Face: a missing target submits");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (unsigned frame = 0; frame < 12; ++frame) {
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "Teleport_And_Face: step succeeds");
            if (!step) break;
            hashes.push_back(step.value().state_sha256);
        }
        const auto moved = world.unit_state(1);
        const auto other = world.unit_state(2);
        expect(moved && other && moved->position == other->position && moved->rotation == other->rotation,
            "Teleport_And_Face: the unit takes the target's position and facing and stays there");
        expect(other && other->position == at(2400, 1200), "Teleport_And_Face: a teleport onto a missing target moved nothing");
        const auto bytes = tactical::write_replay(world.record());
        expect(static_cast<bool>(bytes), "Teleport_And_Face: the replay with opcode 41 writes");
        if (bytes) {
            const auto parsed = tactical::parse_replay(bytes.value());
            bool found = false;
            if (parsed) for (const auto& recorded : parsed.value().commands)
                if (const auto* payload = std::get_if<tactical::ScriptTeleportPayload>(&recorded.payload))
                    found = found || (payload->target == 2 && recorded.units == std::vector<eawr::sim::EntityId>{1});
            expect(found, "Teleport_And_Face: opcode 41 round-trips through the replay writer and parser");
        }
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "Teleport_And_Face: hashes agree at 1/2/4/8 workers");
    }
}

void test_script_teleport_marker_facing() {
    // TL-10, BHR-01: Teleport_And_Face onto a map marker is a point teleport that carries the marker's facing. The unit lands
    // on the point with that facing and stops; the command writes opcode 68 and parses back with its facing, while a point
    // teleport without one keeps opcode 44; a zero facing is refused; the outcome agrees at 1/2/4/8 workers.
    std::vector<std::string> reference;
    const auto turned = tactical::yaw_rotation(Fixed::from_integer(135).value());
    expect(static_cast<bool>(turned), "marker facing: the fixture facing converts");
    if (!turned) return;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto initial = setup();
        initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
            {2, frigate_type, 1, at(2400, 1200), math::identity_quat(), {}}};
        auto created = tactical::TacticalSession::create(initial);
        expect(static_cast<bool>(created), "marker facing: fixture creates");
        if (!created) continue;
        auto world = std::move(created).value();
        expect(static_cast<bool>(world.submit(command(0, 1, 0, 1, tactical::MovePayload{at(-3000, 0)}))), "marker facing: move submits");
        expect(static_cast<bool>(world.submit(command(4, 1, 1, 1, tactical::ScriptTeleportPositionPayload{at(500, -600, 0), turned.value()}))),
            "marker facing: the teleport with a facing submits");
        expect(static_cast<bool>(world.submit(command(4, 1, 2, 2, tactical::ScriptTeleportPositionPayload{at(-700, 800, 0)}))),
            "marker facing: a teleport without a facing submits");
        expect(!world.submit(command(5, 1, 3, 2, tactical::ScriptTeleportPositionPayload{at(1, 2, 0), math::Quat{}})),
            "marker facing: a zero facing is refused");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (unsigned frame = 0; frame < 12; ++frame) {
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "marker facing: step succeeds");
            if (!step) break;
            hashes.push_back(step.value().state_sha256);
        }
        const auto moved = world.unit_state(1);
        expect(moved && moved->position == at(500, -600, 0) && moved->rotation == turned.value(),
            "marker facing: the unit lands on the marker's point with the marker's facing and stays there");
        const auto kept = world.unit_state(2);
        expect(kept && kept->position == at(-700, 800, 0) && kept->rotation == math::identity_quat(),
            "marker facing: a point teleport without a facing keeps the unit's own facing");
        const auto bytes = tactical::write_replay(world.record());
        expect(static_cast<bool>(bytes), "marker facing: the replay writes");
        if (bytes) {
            const auto parsed = tactical::parse_replay(bytes.value());
            bool with_facing = false, without_facing = false;
            if (parsed) for (const auto& recorded : parsed.value().commands)
                if (const auto* payload = std::get_if<tactical::ScriptTeleportPositionPayload>(&recorded.payload)) {
                    with_facing = with_facing || (recorded.units == std::vector<eawr::sim::EntityId>{1} && payload->facing == turned.value());
                    without_facing = without_facing || (recorded.units == std::vector<eawr::sim::EntityId>{2} && !payload->facing);
                }
            expect(with_facing && without_facing, "marker facing: opcode 68 and opcode 44 round-trip through the replay writer and parser");
        }
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "marker facing: hashes agree at 1/2/4/8 workers");
    }
}

void test_script_teleport_layer_height() {
    // LZ-03, TL-10, TL-13: a script teleport lands an object on its point raised by its own type's Layer_Z_Adjust.
    // Teleport_And_Face onto a unit adds the caller's height to the target's height; Teleport adds it to the point's;
    // a type without a height keeps the point's. A squadron container takes its own height and each craft keeps its
    // offset from the container, raised again by the craft's own height. The replay reaches the same hash.
    tactical::EconomyRules economy;
    economy.players = {{1, {}, 0, true}, {2, {}, 0, true}};
    economy.footprints = {tactical::FootprintProfile{corvette_type, std::nullopt, units(-20)},
        tactical::FootprintProfile{frigate_type, std::nullopt, units(-290)},
        tactical::FootprintProfile{xwing_type, std::nullopt, units(30)},
        tactical::FootprintProfile{xwing_squadron, std::nullopt, units(5)}};
    auto initial = setup();
    const auto turned = tactical::yaw_rotation(Fixed::from_integer(90).value());
    initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
        {2, frigate_type, 2, at(2400, 1200, -290), turned ? turned.value() : math::identity_quat(), {}},
        {3, plain_type, 1, at(-2400, 0), math::identity_quat(), {}},
        {10, xwing_squadron, 1, at(0, 3000), math::identity_quat(), {}},
        {11, xwing_type, 1, at(0, 3000), math::identity_quat(), {}},
        {12, xwing_type, 1, at(10, 3000), math::identity_quat(), {}},
        {13, xwing_type, 1, at(20, 3000), math::identity_quat(), {}}};
    initial.squadrons = {{10, {11, 12, 13}}};
    auto movement = hangar_motion();
    movement.squadrons.spawners.clear();
    movement.squadrons.squadrons.front().members = {xwing_type, xwing_type, xwing_type};
    movement.squadrons.squadrons.front().offsets = {at(0, 0), at(10, 0), at(20, 0)};
    auto health = durability();
    health.profiles.push_back({xwing_type, units(1000), {}, false, {}});
    auto created = tactical::TacticalSession::create(initial, {}, health, movement, std::nullopt, {}, {}, {}, economy);
    expect(static_cast<bool>(created), "teleport height: fixture creates");
    if (!created) return;
    auto world = std::move(created).value();
    std::uint64_t sequence = 0;
    const auto submit = [&](const std::uint64_t tick, const tactical::PlayerId player, const eawr::sim::EntityId unit,
                            tactical::CommandPayload payload) {
        expect(static_cast<bool>(world.submit(command(tick, player, sequence++, unit, std::move(payload)))),
            "teleport height: command submits");
    };
    submit(1, 1, 1, tactical::ScriptTeleportPayload{2});
    submit(1, 1, 3, tactical::ScriptTeleportPositionPayload{at(100, 200, 50)});
    submit(1, 1, 10, tactical::ScriptTeleportPositionPayload{at(-1000, 600, 0)});
    submit(1, 2, 2, tactical::ScriptTeleportPositionPayload{at(-500, 600, 0)});
    const eawr::platform::ThreadWorkerAdapter executor(1);
    for (unsigned frame = 0; frame < 2; ++frame) expect(static_cast<bool>(world.step(executor)), "teleport height: step succeeds");
    const auto caller = world.unit_state(1);
    const auto target = world.unit_state(2);
    expect(caller && caller->position == at(2400, 1200, -310) && target && caller->rotation == target->rotation,
        "teleport height: Teleport_And_Face lands on the target's height raised by the caller's own");
    expect(target && target->position == at(-500, 600, -290), "teleport height: Teleport raises the point by the unit's height");
    const auto plain = world.unit_state(3);
    expect(plain && plain->position == at(100, 200, 50), "teleport height: a type without a height keeps the point's");
    // The craft fly on from where they land (and the container follows them), so the planar check allows a tick of flight.
    // Their height shows both raises: 0 (point) + 5 (container) + 0 (offset) + 30 (craft).
    const auto near = [](const Fixed value, const std::int64_t expected) {
        return std::llabs(value.raw() - units(expected).raw()) <= units(50).raw();
    };
    for (const auto& [craft, x] : {std::pair<eawr::sim::EntityId, std::int64_t>{11, -1000}, {12, -990}, {13, -980}}) {
        const auto moved = world.unit_state(craft);
        expect(moved && moved->position.z == units(35),
            "teleport height: a craft lands on the container's raised point plus its offset, raised by its own height");
        expect(moved && near(moved->position.x, x) && near(moved->position.y, 600),
            "teleport height: a craft keeps its planar offset from the container");
    }
    auto replay = tactical::TacticalSession::from_replay(world.record(), {}, health, movement, std::nullopt, {}, {}, {}, economy);
    expect(static_cast<bool>(replay), "teleport height: the recording parses");
    if (replay) {
        while (replay.value().completed_tick() < world.completed_tick())
            expect(static_cast<bool>(replay.value().step(executor)), "teleport height: the replay steps");
        expect(replay.value().state_sha256() == world.state_sha256(), "teleport height: the replay reaches the same hash");
    }
}

void test_script_teleport_squadron_hold() {
    // WSQ-58, TL-13 (#2389): a teleported squadron holds where it lands instead of flying back to the hold it had, whether it
    // was idle or on a move with a queued leg. A lone fighter is its own container (WHE-SQ-02) and is moved once. The craft fly circles around the hold, so the check allows a wide ring but not the way back.
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto initial = setup();
        initial.units.clear();
        for (const eawr::sim::EntityId container : {10U, 20U}) {
            const std::int64_t y = container == 10 ? 3000 : -3000;
            initial.units.push_back({container, xwing_squadron, 1, at(0, y), math::identity_quat(), {}});
            for (unsigned craft = 1; craft <= 3; ++craft)
                initial.units.push_back({container + craft, xwing_type, 1, at((craft - 1) * 10, y), math::identity_quat(), {}});
        }
        initial.squadrons = {{10, {11, 12, 13}}, {20, {21, 22, 23}}};
        initial.units.push_back({30, xwing_type, 1, at(3000, 3000), math::identity_quat(), {}});
        auto movement = hangar_motion();
        movement.squadrons.spawners.clear();
        movement.squadrons.squadrons.front().members = {xwing_type, xwing_type, xwing_type};
        movement.squadrons.squadrons.front().offsets = {at(0, 0), at(10, 0), at(20, 0)};
        auto lone = movement.squadrons.squadrons.front();
        lone.type_id = xwing_type;
        lone.members = {xwing_type};
        lone.offsets = {at(0, 0)};
        movement.squadrons.squadrons.push_back(lone);
        std::sort(movement.squadrons.squadrons.begin(), movement.squadrons.squadrons.end(),
            [](const auto& left, const auto& right) { return left.type_id < right.type_id; });
        movement.rules.max_waypoints = 6;
        auto health = durability();
        health.profiles.push_back({xwing_type, units(1000), {}, false, {}});
        auto created = tactical::TacticalSession::create(initial, {}, health, movement);
        expect(static_cast<bool>(created), "teleport hold: fixture creates");
        if (!created) return;
        auto world = std::move(created).value();
        std::uint64_t sequence = 0;
        const auto submit = [&](const std::uint64_t tick, const eawr::sim::EntityId unit, tactical::CommandPayload payload) {
            expect(static_cast<bool>(world.submit(command(tick, 1, sequence++, unit, std::move(payload)))), "teleport hold: command submits");
        };
        submit(5, 20, tactical::MovePayload{at(3000, -3000)}); // still under way when it is teleported
        submit(5, 20, tactical::MovePayload{at(3000, 3000), false, true}); // a queued leg, dropped by the teleport
        submit(20, 10, tactical::ScriptTeleportPositionPayload{at(-3000, -500, 0)});
        submit(20, 20, tactical::ScriptTeleportPositionPayload{at(-3000, 500, 0)});
        submit(20, 30, tactical::ScriptTeleportPositionPayload{at(-1000, 0, 0)});
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        const auto near = [&](const eawr::sim::EntityId unit, const std::int64_t x, const std::int64_t y) {
            const auto state = world.unit_state(unit);
            return state && std::llabs(state->position.x.raw() - units(x).raw()) <= units(700).raw()
                && std::llabs(state->position.y.raw() - units(y).raw()) <= units(700).raw();
        };
        for (unsigned frame = 0; frame < 900; ++frame) {
            auto step = world.step(executor);
            expect(static_cast<bool>(step), "teleport hold: step succeeds");
            if (!step) return;
            hashes.push_back(step.value().state_sha256);
            if (frame == 20) {
                const auto lone_fighter = world.unit_state(30);
                const auto* team = world.find_squadron_state(30);
                expect(lone_fighter && lone_fighter->position.z == Fixed{} && std::llabs(lone_fighter->position.x.raw() - units(-1000).raw()) <= units(10).raw()
                        && std::llabs(lone_fighter->position.y.raw()) <= units(10).raw() && team != nullptr && team->anchor == at(-1000, 0),
                    "teleport hold: a lone fighter lands on the point and holds it");
            }
        }
        for (const eawr::sim::EntityId unit : {10U, 11U, 12U, 13U})
            expect(near(unit, -3000, -500), "teleport hold: an idle squadron stays where it was teleported");
        for (const eawr::sim::EntityId unit : {20U, 21U, 22U, 23U})
            expect(near(unit, -3000, 500), "teleport hold: a moving squadron drops its move and stays where it was teleported");
        if (reference.empty()) {
            reference = hashes;
            auto replay = tactical::TacticalSession::from_replay(world.record(), {}, health, movement);
            expect(static_cast<bool>(replay), "teleport hold: the recording parses");
            if (replay) {
                while (replay.value().completed_tick() < world.completed_tick())
                    if (!replay.value().step(executor)) { expect(false, "teleport hold: the replay steps"); return; }
                expect(replay.value().state_sha256() == world.state_sha256(), "teleport hold: the replay reaches the same hash");
            }
        } else expect(reference == hashes, "teleport hold: hashes agree at 1/2/4/8 workers");
    }
}

void test_script_creation_reference() {
    // A direct creation of a data-defined unit: the ordered commit births the unit at the nearest free spot, tags it with the
    // command's script reference (and the next references for any further object it makes), and commands that name the
    // reference reach the unit in the same tick (queued after the creation) and in later ticks. The reference survives a
    // checkpoint, a replay and every worker count.
    constexpr tactical::TypeId made_type = corvette_type;
    constexpr std::uint64_t reference = tactical::script_creation_namespace | (7ULL << tactical::script_reference_member_bits);
    std::vector<std::string> reference_hashes;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        tactical::EconomyRules economy;
        economy.players = {{1, {}, 0, true}, {2, {}, 0, true}};
        economy.footprints = {tactical::FootprintProfile{made_type, std::nullopt, Fixed{}}};
        auto created = tactical::TacticalSession::create(setup(), {}, durability(), motion(), std::nullopt, {}, {}, {}, economy);
        expect(static_cast<bool>(created), "creation reference: fixture creates");
        if (!created) continue;
        auto world = std::move(created).value();
        tactical::PlayerCommand make;
        make.key = {0, 1, 0};
        make.payload = tactical::ScriptCreateObjectPayload{made_type, 1, at(900, 900), reference};
        expect(static_cast<bool>(world.submit(make)), "creation reference: the creation submits");
        // Same tick, after the creation in command order: the reference is not yet a live unit when the script queues this.
        expect(static_cast<bool>(world.submit(command(0, 1, 1, reference, tactical::ScriptTeleportPositionPayload{at(120, 340, 0)}))),
            "creation reference: a same-tick command naming the reference submits");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto step = world.step(executor);
        expect(static_cast<bool>(step), "creation reference: the creation tick steps");
        if (!step) continue;
        const auto references = world.script_references();
        expect(references.size() == 1 && references.front().first == reference, "creation reference: the unit carries the reference");
        if (references.empty()) continue;
        const auto born = world.unit_state(references.front().second);
        expect(born && born->type_id == made_type && born->owner == 1, "creation reference: the unit has the created type and owner");
        expect(born && born->position.x == units(120) && born->position.y == units(340),
            "creation reference: a command queued on the reference in the creation tick lands on the unit");
        // A later tick: the unit is live and the reference still reaches it.
        expect(static_cast<bool>(world.submit(command(2, 1, 2, reference, tactical::ScriptTeleportPositionPayload{at(-50, 60, 0)}))),
            "creation reference: a later command naming the reference submits");
        for (unsigned frame = 0; frame < 4; ++frame) expect(static_cast<bool>(world.step(executor)), "creation reference: later ticks step");
        const auto moved = world.unit_state(references.front().second);
        expect(moved && moved->position.x == units(-50) && moved->position.y == units(60),
            "creation reference: a later command naming the reference lands on the unit");
        // A reference nobody holds is skipped like an unknown unit, never an error.
        expect(static_cast<bool>(world.submit(command(5, 1, 3, reference + 9, tactical::ScriptTeleportPositionPayload{at(1, 2, 0)}))),
            "creation reference: an unheld reference submits");
        expect(static_cast<bool>(world.step(executor)), "creation reference: an unheld reference is skipped silently");
        const auto state = world.save_checkpoint_state();
        const auto log = world.record();
        auto replay = tactical::TacticalSession::from_replay(log, {}, durability(), motion(), std::nullopt, {}, {}, {}, economy);
        expect(static_cast<bool>(replay), "creation reference: the recording parses");
        if (replay) {
            while (replay.value().completed_tick() < world.completed_tick()) expect(static_cast<bool>(replay.value().step(executor)), "creation reference: the replay steps");
            expect(replay.value().state_sha256() == world.state_sha256(), "creation reference: the replay reaches the same hash");
            expect(replay.value().script_references() == world.script_references(), "creation reference: the replay holds the same reference");
        }
        auto resumed = tactical::TacticalSession::from_replay(log, {}, durability(), motion(), std::nullopt, {}, {}, {}, economy);
        expect(state && resumed && resumed.value().load_checkpoint_state(state.value()).has_value(),
            "creation reference: the checkpoint restores");
        if (resumed) expect(resumed.value().script_references() == world.script_references(), "creation reference: the checkpoint keeps the reference");
        if (reference_hashes.empty()) reference_hashes = {world.state_sha256()};
        else expect(reference_hashes.front() == world.state_sha256(), "creation reference: hashes agree at 1/2/4/8 workers");
    }
    // TL-20: a story battle's Reinforce_Unit marks its creation for the campaign return; the flags ride in opcode 39's
    // reserved word, so they round-trip through the replay and a creation without them keeps its bytes.
    tactical::EconomyRules economy;
    economy.players = {{1, {}, 0, true}, {2, {}, 0, true}};
    economy.footprints = {tactical::FootprintProfile{made_type, std::nullopt, Fixed{}}};
    auto marked = tactical::TacticalSession::create(setup(), {}, durability(), motion(), std::nullopt, {}, {}, {}, economy);
    expect(static_cast<bool>(marked), "TL-20: the reinforcement fixture creates");
    if (!marked) return;
    tactical::PlayerCommand make;
    make.key = {0, 1, 0};
    make.payload = tactical::ScriptCreateObjectPayload{made_type, 1, at(900, 900), reference,
        tactical::script_creation_reinforcement | tactical::script_creation_kept};
    const tactical::PlayerCommand poll{{0, 1, 1}, {reference}, tactical::ScriptPollCreationsPayload{}};
    expect(marked.value().submit(make) && marked.value().submit(poll) && marked.value().step(eawr::platform::ThreadWorkerAdapter(1)),
        "TL-20: a marked creation submits and steps");
    expect(marked.value().script_references().size() == 1, "TL-20: the marked creation makes its unit like any other");
    const auto bytes = tactical::write_replay(marked.value().record());
    const auto parsed = bytes ? tactical::parse_replay(bytes.value()) : eawr::core::Result<tactical::TacticalReplay>::failure(eawr::core::Diagnostic{});
    bool flagged = false;
    if (parsed) for (const auto& recorded : parsed.value().commands)
        if (const auto* payload = std::get_if<tactical::ScriptCreateObjectPayload>(&recorded.payload))
            flagged = flagged || payload->reinforcement == (tactical::script_creation_reinforcement | tactical::script_creation_kept);
    expect(flagged, "TL-20: the reinforcement flags round-trip through the replay writer and parser");

    // SSU-06: a Spawn_Unit creation (script_creation_faces_origin) faces the map origin; any other creation keeps the zero
    // facing, and a Spawn_Unit creation on the origin keeps the zero heading. The flag round-trips through the replay.
    auto facing = tactical::TacticalSession::create(setup(), {}, durability(), motion(), std::nullopt, {}, {}, {}, economy);
    expect(static_cast<bool>(facing), "SSU-06: the facing fixture creates");
    if (!facing) return;
    const auto at_reference = [](std::uint64_t index) {
        return tactical::script_creation_namespace | (index << tactical::script_reference_member_bits);
    };
    const std::array<tactical::ScriptCreateObjectPayload, 4> made{{
        {made_type, 1, at(900, 900), at_reference(11), tactical::script_creation_faces_origin},
        {made_type, 1, at(0, -600), at_reference(12), tactical::script_creation_faces_origin},
        {made_type, 1, at(900, 900), at_reference(13)},
        {made_type, 1, at(0, 0), at_reference(14), tactical::script_creation_faces_origin}}};
    for (std::uint32_t index = 0; index < made.size(); ++index) {
        tactical::PlayerCommand create;
        create.key = {0, 1, index};
        create.payload = made[index];
        expect(static_cast<bool>(facing.value().submit(create)), "SSU-06: the creation submits");
    }
    expect(static_cast<bool>(facing.value().step(eawr::platform::ThreadWorkerAdapter(1))), "SSU-06: the creations step");
    // The created unit's forward axis (the first column of its rotation), in the plane.
    const auto forward = [&](std::uint64_t reference) -> std::optional<std::array<double, 2>> {
        for (const auto& [held, unit] : facing.value().script_references()) {
            if (held != reference) continue;
            const auto state = facing.value().unit_state(unit);
            if (!state) return std::nullopt;
            const auto matrix = eawr::sim::math::to_matrix(state->rotation, {});
            if (!matrix) return std::nullopt;
            const auto real = [](Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); };
            return std::array<double, 2>{real(matrix.value().rows[0][0]), real(matrix.value().rows[1][0])};
        }
        return std::nullopt;
    };
    const auto diagonal = forward(at_reference(11));
    expect(diagonal && std::abs((*diagonal)[0] + std::sqrt(0.5)) < 1e-3 && std::abs((*diagonal)[1] + std::sqrt(0.5)) < 1e-3,
        "SSU-06: a Spawn_Unit creation at (900, 900) faces the origin, along (-1, -1)");
    const auto south = forward(at_reference(12));
    expect(south && std::abs((*south)[0]) < 1e-3 && std::abs((*south)[1] - 1.0) < 1e-3,
        "SSU-06: a Spawn_Unit creation at (0, -600) faces the origin, along +y");
    const auto plain = forward(at_reference(13));
    expect(plain && std::abs((*plain)[0] - 1.0) < 1e-6 && std::abs((*plain)[1]) < 1e-6,
        "SSU-06: a creation without the flag keeps the zero facing");
    const auto centre = forward(at_reference(14));
    expect(centre && std::abs((*centre)[0] - 1.0) < 1e-6 && std::abs((*centre)[1]) < 1e-6,
        "SSU-06: a Spawn_Unit creation on the origin keeps the zero heading");
    const auto facing_bytes = tactical::write_replay(facing.value().record());
    const auto facing_parsed = facing_bytes ? tactical::parse_replay(facing_bytes.value())
                                            : eawr::core::Result<tactical::TacticalReplay>::failure(eawr::core::Diagnostic{});
    std::size_t faced = 0;
    if (facing_parsed) for (const auto& recorded : facing_parsed.value().commands)
        if (const auto* payload = std::get_if<tactical::ScriptCreateObjectPayload>(&recorded.payload))
            faced += payload->reinforcement == tactical::script_creation_faces_origin ? 1U : 0U;
    expect(faced == 3, "SSU-06: the facing flag round-trips through the replay writer and parser");

    // TL-20/PU-34: a Reinforce_Unit creation arrives facing its owner's reinforcement facing (player 1 here faces 90
    // degrees, along +y); an owner without an economy account keeps the zero facing.
    tactical::EconomyRules turned_economy = economy;
    turned_economy.players = {{1, {}, 20, true, Fixed::from_integer(90).value()}, {2, {}, 0, true}};
    auto turned = tactical::TacticalSession::create(setup(), {}, durability(), motion(), std::nullopt, {}, {}, {}, turned_economy);
    expect(static_cast<bool>(turned), "TL-20: the reinforcement facing fixture creates");
    if (!turned) return;
    const std::array<tactical::ScriptCreateObjectPayload, 3> reinforced{{
        {made_type, 1, at(900, 900), at_reference(21), tactical::script_creation_reinforcement},
        {made_type, 1, at(-900, 900), at_reference(22), tactical::script_creation_reinforcement | tactical::script_creation_obey_rules},
        {made_type, 1, at(900, -900), at_reference(23)}}};
    for (std::uint32_t index = 0; index < reinforced.size(); ++index) {
        tactical::PlayerCommand create;
        create.key = {0, 1, index};
        create.payload = reinforced[index];
        expect(static_cast<bool>(turned.value().submit(create)), "TL-20: the facing creation submits");
    }
    const tactical::PlayerCommand poll_both{{0, 1, 3}, {at_reference(21), at_reference(22)}, tactical::ScriptPollCreationsPayload{}};
    expect(turned.value().submit(poll_both) && turned.value().step(eawr::platform::ThreadWorkerAdapter(1)),
        "TL-20: the facing creations poll and step");
    const auto turned_forward = [&](std::uint64_t reference) -> std::optional<std::array<double, 2>> {
        for (const auto& [held, unit] : turned.value().script_references()) {
            if (held != reference) continue;
            const auto state = turned.value().unit_state(unit);
            if (!state) return std::nullopt;
            const auto matrix = eawr::sim::math::to_matrix(state->rotation, {});
            if (!matrix) return std::nullopt;
            const auto real = [](Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); };
            return std::array<double, 2>{real(matrix.value().rows[0][0]), real(matrix.value().rows[1][0])};
        }
        return std::nullopt;
    };
    for (const auto reference : {at_reference(21), at_reference(22)}) {
        const auto along = turned_forward(reference);
        expect(along && std::abs((*along)[0]) < 1e-3 && std::abs((*along)[1] - 1.0) < 1e-3,
            "TL-20: a Reinforce_Unit creation faces its owner's reinforcement facing, along +y");
    }
    const auto unmarked = turned_forward(at_reference(23));
    expect(unmarked && std::abs((*unmarked)[0] - 1.0) < 1e-6 && std::abs((*unmarked)[1]) < 1e-6,
        "TL-20: a creation that is not a Reinforce_Unit's keeps the zero facing");

    // T-10: a ship that Spawn_Unit or Create_Generic_Object makes has no movement formation until its first order (here
    // a teleport, which stops it); a Reinforce_Unit's arrives in one.
    tactical::CombatTable armed;
    tactical::CombatProfile gunship;
    gunship.type_id = made_type;
    tactical::WeaponProfile cannon;
    cannon.range = Fixed::from_integer(500).value();
    gunship.weapons = {cannon};
    armed.profiles = {gunship};
    auto moving = motion();
    moving.hyperspace_cancel_types = {made_type}; // a ship has a space locomotor (T-08)
    auto formed = tactical::TacticalSession::create(setup(), {}, durability(), moving, std::nullopt, armed, {}, {}, economy);
    expect(static_cast<bool>(formed), "T-10: the formation fixture creates");
    if (!formed) return;
    const std::array<tactical::ScriptCreateObjectPayload, 3> spawned{{
        {made_type, 1, at(900, 900), at_reference(31), tactical::script_creation_faces_origin},
        {made_type, 1, at(-900, 900), at_reference(32)},
        {made_type, 1, at(900, -900), at_reference(33), tactical::script_creation_reinforcement}}};
    for (std::uint32_t index = 0; index < spawned.size(); ++index) {
        tactical::PlayerCommand create;
        create.key = {0, 1, index};
        create.payload = spawned[index];
        expect(static_cast<bool>(formed.value().submit(create)), "T-10: the creation submits");
    }
    const tactical::PlayerCommand poll_one{{0, 1, 3}, {at_reference(33)}, tactical::ScriptPollCreationsPayload{}};
    expect(formed.value().submit(poll_one) && formed.value().step(eawr::platform::ThreadWorkerAdapter(1)),
        "T-10: the creations step");
    const auto formationless = [&](const std::uint64_t reference) -> std::optional<bool> {
        for (const auto& [held, unit] : formed.value().script_references()) {
            if (held != reference) continue;
            const auto combat = formed.value().combat_state(unit);
            if (!combat) return std::nullopt;
            return combat->formationless;
        }
        return std::nullopt;
    };
    expect(formationless(at_reference(31)) == std::optional<bool>{true}, "T-10: a Spawn_Unit ship has no formation");
    expect(formationless(at_reference(32)) == std::optional<bool>{true}, "T-10: a Create_Generic_Object ship has no formation");
    expect(formationless(at_reference(33)) == std::optional<bool>{false}, "T-10: a Reinforce_Unit ship arrives in one");
    expect(static_cast<bool>(formed.value().submit(command(1, 1, 4, at_reference(31), tactical::ScriptTeleportPositionPayload{at(100, 100, 0)}))),
        "T-10: the teleport submits");
    for (unsigned frame = 0; frame < 3; ++frame)
        expect(static_cast<bool>(formed.value().step(eawr::platform::ThreadWorkerAdapter(1))), "T-10: later ticks step");
    expect(formationless(at_reference(31)) == std::optional<bool>{false}, "T-10: its first order gives the ship a formation");
    expect(formationless(at_reference(32)) == std::optional<bool>{true}, "T-10: an unordered ship stays without one");
}

void test_spawn_unit_open_position() {
    // SSU-13: a Spawn_Unit creation (script_creation_faces_origin) searches for an open point for each object it makes, a
    // single ship too: the point itself first, then rings 1.2 times the larger side of its placement box apart, each tried
    // from its facing less 45 degrees in 22.5-degree steps, while the radius is below 2500; nothing free puts it on the world
    // origin. A unit whose hyperspace arrival the same tick started still blocks where it stood. A Reinforce_Unit creation
    // keeps PL-08 (a single ship on the point). The search tests the object's box before Scale_Factor (here twice the
    // scaled one); every blocker, a ship the call made included, blocks with its scaled box. The expected points are worked
    // out here in floating point.
    constexpr tactical::TypeId made_type = corvette_type;
    using Box = std::array<double, 4>; // min x, min y, max x, max y
    const Box made_box{-100, -50, 100, 50};
    const Box made_model_box{-200, -100, 200, 100};
    const auto box = [](const Box& b) {
        const auto fixed = [](double value) { return Fixed::from_raw(static_cast<std::int64_t>(value) * Fixed::scale); };
        return tactical::PlacementBox{fixed(b[0]), fixed(b[1]), fixed(b[2]), fixed(b[3])};
    };
    const auto real = [](Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); };
    const auto first_free = [&](double x, double y, const Box& own, const std::vector<Box>& blockers) -> std::array<double, 2> {
        const double pi = 3.14159265358979323846;
        const double step = 1.2 * std::max(own[2] - own[0], own[3] - own[1]);
        const double start = (x == 0 && y == 0 ? 0.0 : std::atan2(-y, -x) * 180.0 / pi) - 45.0;
        for (double radius = 0; radius < 2500; radius += step) {
            for (int index = 0; index <= 16; ++index) {
                const double bearing = (start + 22.5 * index) * pi / 180.0;
                const double cx = x + radius * std::cos(bearing);
                const double cy = y + radius * std::sin(bearing);
                const bool open = std::none_of(blockers.begin(), blockers.end(), [&](const Box& other) {
                    return cx + own[0] < other[2] && other[0] < cx + own[2] && cy + own[1] < other[3] && other[1] < cy + own[3];
                });
                if (open) return {cx, cy};
                if (radius == 0) break;
            }
        }
        return {0, 0};
    };
    const auto reference_of = [](std::uint64_t index) {
        return tactical::script_creation_namespace | (index << tactical::script_reference_member_bits);
    };
    struct Case {
        std::string_view label;
        math::Vec3 point;
        Box frigate_box;
        std::vector<Box> blockers; // world boxes the expected point is worked out against
        std::uint32_t flags{tactical::script_creation_faces_origin};
        bool hyperspace{};
        std::optional<std::array<double, 2>> expected{};
    };
    // Unit 2 (a frigate facing +x) stands at (0, 2000), unit 3 (a plain object) at (4000, 4000); unit 1 is far from both.
    const Box plain_world{3850, 3850, 4150, 4150};
    std::vector<Case> cases{
        {"a free point keeps the ship on it", at(-3000, 3000), {-150, -150, 150, 150}, {}},
        {"a blocked point moves the ship to the first open ring point", at(4000, 4000), {-150, -150, 150, 150}, {plain_world}},
        {"no open point within 2500 puts the ship on the origin", at(0, 2000), {-3000, -3000, 3000, 3000},
            {{-3000, -1000, 3000, 5000}}},
        {"a unit sent into hyperspace in the same tick still blocks where it stood", at(0, 2000), {-150, -150, 150, 150},
            {{-150, 1850, 150, 2150}}, tactical::script_creation_faces_origin, true},
        // TL-20: it arrives through a reinforcement's hyperspace arrival, so in its first frame it is D behind its point along
        // its owner's facing (+x here, PU-35).
        {"a Reinforce_Unit single ship stays on the blocked point (PL-08)", at(4000, 4000), {-150, -150, 150, 150}, {},
            tactical::script_creation_reinforcement, false, std::array<double, 2>{4000 - real(tactical::arrival_tail(0)), 4000}},
    };
    for (auto& row : cases) {
        if (!row.expected) row.expected = first_free(real(row.point.x), real(row.point.y), made_model_box, row.blockers);
        std::vector<std::string> hashes;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            tactical::EconomyRules economy;
            economy.players = {{1, {}, 0, true}, {2, {}, 0, true}};
            economy.model_boxes = {{made_type, box(made_model_box)}};
            economy.footprints = {tactical::FootprintProfile{made_type, box(made_box), Fixed{}},
                tactical::FootprintProfile{frigate_type, box(row.frigate_box), Fixed{}},
                tactical::FootprintProfile{plain_type, box({-150, -150, 150, 150}), Fixed{}}};
            auto initial = setup();
            initial.units = {{1, corvette_type, 1, at(-6000, -6000), math::identity_quat(), {}},
                {2, frigate_type, 1, at(0, 2000), math::identity_quat(), {}},
                {3, plain_type, 2, at(4000, 4000), math::identity_quat(), {}}};
            auto created = tactical::TacticalSession::create(initial, {}, durability(), motion(), std::nullopt, {}, {}, {}, economy);
            expect(static_cast<bool>(created), "SSU-13: the fixture creates");
            if (!created) return;
            auto world = std::move(created).value();
            std::uint64_t sequence = 0;
            if (row.hyperspace)
                expect(static_cast<bool>(world.submit(command(0, 1, sequence++, 2, tactical::ScriptHyperspaceInPayload{1}))),
                    "SSU-13: the hyperspace command submits");
            tactical::PlayerCommand make;
            make.key = {0, 1, sequence++};
            make.payload = tactical::ScriptCreateObjectPayload{made_type, 1, row.point, reference_of(21), row.flags};
            expect(static_cast<bool>(world.submit(make)), "SSU-13: the creation submits");
            // TL-20: a Reinforce_Unit creation waits for its block's poll; every other creation is made when its command runs.
            if (tactical::script_creation_polled(row.flags))
                expect(static_cast<bool>(world.submit(tactical::PlayerCommand{{0, 1, sequence++}, {reference_of(21)},
                           tactical::ScriptPollCreationsPayload{}})),
                    "SSU-13: the poll submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            const auto stepped = world.step(executor);
            expect(static_cast<bool>(stepped), "SSU-13: the creation tick steps");
            if (!stepped) return;
            const auto references = world.script_references();
            expect(references.size() == 1, "SSU-13: the creation makes one ship");
            if (references.size() != 1) return;
            const auto born = world.unit_state(references.front().second);
            expect(born.has_value(), "SSU-13: the created ship stands in the world");
            if (!born) return;
            const double dx = real(born->position.x) - (*row.expected)[0];
            const double dy = real(born->position.y) - (*row.expected)[1];
            if (std::hypot(dx, dy) >= 0.01)
                std::cerr << "SSU-13 " << row.label << ": at " << real(born->position.x) << ", " << real(born->position.y)
                          << ", expected " << (*row.expected)[0] << ", " << (*row.expected)[1] << '\n';
            expect(std::hypot(dx, dy) < 0.01, std::string("SSU-13: ") + std::string(row.label));
            auto replay = tactical::TacticalSession::from_replay(world.record(), {}, durability(), motion(), std::nullopt, {}, {}, {}, economy);
            expect(replay && replay.value().step(executor) && replay.value().state_sha256() == world.state_sha256(),
                "SSU-13: the recording replays to the same state: " + std::string(row.label));
            hashes.push_back(world.state_sha256());
        }
        expect(std::all_of(hashes.begin(), hashes.end(), [&](const auto& hash) { return hash == hashes.front(); }),
            "SSU-13: hashes agree at 1/2/4/8 workers: " + std::string(row.label));
    }
    // A squadron's craft take the same search one by one: the first stands on the free point and the second, blocked by it,
    // starts at the creation's facing less 45 degrees (PL-08's reinforcement start is 0 degrees).
    auto squadrons = motion();
    const auto hangar = hangar_motion();
    squadrons.squadrons = hangar.squadrons;
    squadrons.squadrons.spawners.clear();
    const Box craft_box{-20, -10, 20, 10};
    tactical::EconomyRules economy;
    economy.players = {{1, {}, 0, true}, {2, {}, 0, true}};
    economy.footprints = {tactical::FootprintProfile{xwing_type, box(craft_box), Fixed{}}};
    auto created = tactical::TacticalSession::create(setup(), {}, durability(), squadrons, std::nullopt, {}, {}, {}, economy);
    expect(static_cast<bool>(created), "SSU-13: the squadron fixture creates");
    if (!created) return;
    auto world = std::move(created).value();
    tactical::PlayerCommand make;
    make.key = {0, 1, 0};
    make.payload = tactical::ScriptCreateObjectPayload{xwing_squadron, 1, at(-3000, 3000), reference_of(22),
        tactical::script_creation_faces_origin};
    expect(static_cast<bool>(world.submit(make)) && static_cast<bool>(world.step(eawr::platform::ThreadWorkerAdapter(1))),
        "SSU-13: the squadron creation steps");
    std::map<std::uint64_t, eawr::sim::EntityId> held;
    for (const auto& [reference, unit] : world.script_references()) held[reference] = unit;
    const auto lead = held.find(reference_of(22));
    const auto wing = held.find(reference_of(22) + 1);
    expect(lead != held.end() && wing != held.end(), "SSU-13: both craft are created");
    if (lead == held.end() || wing == held.end()) return;
    const auto first = world.unit_state(lead->second);
    const auto second = world.unit_state(wing->second);
    expect(first && real(first->position.x) == -3000 && real(first->position.y) == 3000, "SSU-13: the first craft stands on the free point");
    // The first craft faces the origin (315 degrees): its world box is its turned box's hull.
    const double half = (20 + 10) * std::sqrt(0.5);
    const auto expected = first_free(-3000, 3000, craft_box, {{-3000 - half, 3000 - half, -3000 + half, 3000 + half}});
    expect(second && std::hypot(real(second->position.x) - expected[0], real(second->position.y) - expected[1]) < 0.01,
        "SSU-13: the second craft takes the first open ring point from the facing less 45 degrees");
}

void test_console_spawn_identity() {
    // #9156: a console spawn is a journalled debug creation whose script reference carries the console's own instance bits, so a
    // peer that only receives the order (or plays the journal back) sees the created entity marked in its snapshot and draws it.
    // The issuer here is player 1 and the creation is for player 2: no faction decides the mark. A Lua host's reference is not
    // the console's.
    constexpr tactical::TypeId made_type = corvette_type;
    constexpr std::uint64_t console_reference = tactical::script_creation_namespace
        | (eawr::presentation::console::spawn_reference_instance << (20 + tactical::script_reference_member_bits))
        | (3ULL << tactical::script_reference_member_bits);
    constexpr std::uint64_t lua_reference = tactical::script_creation_namespace | (7ULL << tactical::script_reference_member_bits);
    expect(eawr::presentation::console::is_console_spawn_identity(console_reference)
            && !eawr::presentation::console::is_console_spawn_identity(lua_reference)
            && !eawr::presentation::console::is_console_spawn_identity(0),
        "console spawn identity: only the console's own references are recognised");
    tactical::EconomyRules economy;
    economy.players = {{1, {}, 0, true}, {2, {}, 0, true}};
    economy.footprints = {tactical::FootprintProfile{made_type, std::nullopt, Fixed{}}};
    auto initial = setup();
    initial.debug_permitted = true;
    auto created = tactical::TacticalSession::create(initial, {}, durability(), motion(), std::nullopt, {}, {}, {}, economy);
    expect(static_cast<bool>(created), "console spawn identity: fixture creates");
    if (!created) return;
    auto world = std::move(created).value();
    tactical::PlayerCommand make;
    make.key = {0, 1, 0};
    make.debug = true;
    make.payload = tactical::ScriptCreateObjectPayload{made_type, 2, at(900, 900), console_reference};
    expect(static_cast<bool>(world.submit(make)), "console spawn identity: the debug creation for the other player submits");
    const eawr::platform::ThreadWorkerAdapter executor(2);
    expect(static_cast<bool>(world.step(executor)), "console spawn identity: the creation tick steps");
    const auto log = world.record();
    // A peer that only has the journal: the replay path.
    auto replay = tactical::TacticalSession::from_replay(log, {}, durability(), motion(), std::nullopt, {}, {}, {}, economy);
    expect(static_cast<bool>(replay), "console spawn identity: the journal parses");
    if (!replay) return;
    expect(static_cast<bool>(replay.value().step(executor)), "console spawn identity: the journal's creation tick plays back");
    for (const auto* session : {&world, &replay.value()}) {
        const auto references = session->script_references();
        const auto snapshot = session->snapshot();
        expect(references.size() == 1 && snapshot != nullptr, "console spawn identity: the creation made one referenced unit");
        if (references.size() != 1 || !snapshot) return;
        const auto found = std::find_if(snapshot->instances().begin(), snapshot->instances().end(),
            [&](const auto& instance) { return instance.entity_id == references.front().second; });
        expect(found != snapshot->instances().end() && found->owner == 2 && found->type_id == made_type
                && eawr::presentation::console::is_console_spawn_identity(found->script_identity),
            "console spawn identity: the created entity is marked a console creation in the snapshot, live and on playback");
        const auto marked = std::count_if(snapshot->instances().begin(), snapshot->instances().end(),
            [](const auto& instance) { return eawr::presentation::console::is_console_spawn_identity(instance.script_identity); });
        expect(marked == 1, "console spawn identity: no other entity is marked");
    }
}

void test_debug_creation_without_ledger() {
    // A campaign battle keeps no tactical credit ledger. The console's spawn (a debug creation) needs the owner to be a player of the
    // battle, not a ledger: it is accepted and births the unit. The same creation without the debug marker keeps the old rule (a
    // ledger for the owner), and a debug creation for a player the battle does not have is refused when it is submitted.
    constexpr tactical::TypeId made_type = corvette_type;
    constexpr std::uint64_t reference = tactical::script_creation_namespace | (9ULL << tactical::script_reference_member_bits);
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        tactical::EconomyRules economy; // no players: no ledger
        economy.footprints = {tactical::FootprintProfile{made_type, std::nullopt, Fixed{}}};
        auto initial = setup();
        initial.debug_permitted = true;
        auto created = tactical::TacticalSession::create(initial, {}, durability(), motion(), std::nullopt, {}, {}, {}, economy);
        expect(static_cast<bool>(created), "debug creation without a ledger: fixture creates");
        if (!created) continue;
        auto world = std::move(created).value();
        tactical::PlayerCommand debug;
        debug.key = {0, 1, 0};
        debug.debug = true;
        debug.payload = tactical::ScriptCreateObjectPayload{made_type, 1, at(900, 900), reference};
        tactical::PlayerCommand foreign = debug;
        foreign.key = {1, 1, 1};
        foreign.payload = tactical::ScriptCreateObjectPayload{made_type, 9, at(900, -900), reference + (1ULL << tactical::script_reference_member_bits)};
        expect(static_cast<bool>(world.submit(debug)), "debug creation without a ledger: the player's creation submits");
        expect(!static_cast<bool>(world.submit(foreign)), "debug creation without a ledger: a creation for a non-player is refused at submission");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(static_cast<bool>(world.step(executor)), "debug creation without a ledger: the creation tick steps");
        const auto references = world.script_references();
        expect(references.size() == 1 && references.front().first == reference, "debug creation without a ledger: the player's creation births the unit");
        if (!references.empty()) {
            const auto born = world.unit_state(references.front().second);
            expect(born && born->type_id == made_type && born->owner == 1, "debug creation without a ledger: the unit has the created type and owner");
        }
    }
}

void test_script_layering() {
    // Lua Teleport(position), Hide, Set_Selectable, Cinematic_Hyperspace_In (opcodes 44, 45, 47 and 48):
    // the position teleport keeps the z and the unit's own facing and stops it; the hide and selectable flags are
    // checkpointed (child-state domain 102 while one is set, 38 once both are cleared) and hashed; a hyperspace-in starts
    // the shared arrival sequence at the unit's own position; a unit that cannot move and a
    // missing unit are left alone; every command round-trips through the replay and every outcome agrees at 1/2/4/8 workers.
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto initial = setup();
        initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
            {2, frigate_type, 1, at(2400, 1200), math::identity_quat(), {}},
            {3, plain_type, 2, at(-2400, 0), math::identity_quat(), {}}};
        auto created = tactical::TacticalSession::create(initial, {}, durability(), motion());
        expect(static_cast<bool>(created), "layering: fixture creates");
        if (!created) continue;
        auto world = std::move(created).value();
        std::uint64_t sequence = 0;
        const auto submit = [&](const std::uint64_t tick, const tactical::PlayerId player, const eawr::sim::EntityId unit, tactical::CommandPayload payload) {
            expect(static_cast<bool>(world.submit(command(tick, player, sequence++, unit, std::move(payload)))), "layering: command submits");
        };
        submit(0, 1, 1, tactical::MovePayload{at(-3000, 0)});
        submit(2, 1, 2, tactical::ScriptFaceImmediatePayload{at(2400, 2200, 40)});
        submit(4, 1, 1, tactical::ScriptTeleportPositionPayload{at(100, 200, 50)});
        submit(5, 1, 99, tactical::ScriptTeleportPositionPayload{at(1, 2, 3)});
        submit(10, 1, 2, tactical::ScriptFaceImmediatePayload{at(2400, 1200)});
        submit(14, 1, 3, tactical::ScriptHyperspaceInPayload{10});
        submit(16, 1, 2, tactical::ScriptHyperspaceInPayload{10});
        submit(16, 1, 1, tactical::ScriptHyperspaceInPayload{10});
        submit(18, 1, 1, tactical::ScriptCancelHyperspacePayload{});
        submit(18, 1, 2, tactical::ScriptCancelHyperspacePayload{});
        submit(18, 1, 1, tactical::ScriptHidePayload{true});
        submit(18, 1, 1, tactical::ScriptSelectablePayload{false});
        submit(18, 1, 1, tactical::ScriptPreventAiPayload{true});
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (unsigned frame = 0; frame < 26; ++frame) {
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "layering: step succeeds");
            if (!step) break;
            hashes.push_back(step.value().state_sha256);
            if (frame == 2) {
                const auto faced = world.unit_state(2);
                expect(faced && faced->position == at(2400, 1200)
                           && faced->rotation.y.raw() != 0 && faced->rotation.z.raw() != 0,
                    "Face_Immediate: rotates toward an elevated point without moving");
            }
            if (frame == 10) {
                const auto faced = world.unit_state(2);
                expect(faced && faced->rotation == math::identity_quat(), "Face_Immediate: coincident point resets facing");
            }
            if (frame == 8) {
                const auto moved = world.unit_state(1);
                expect(moved && moved->position == at(100, 200, 50), "layering: Teleport lands on the point with its z and stops there");
            }
            if (frame == 20) {
                // Every command is in the log by now, so a fresh session replays to the same cursors before the load.
                const auto checkpoint = world.save_checkpoint_state();
                expect(checkpoint && checkpoint.value().size() >= 4 && checkpoint.value()[0] == 102
                    && checkpoint.value()[1] == 0 && checkpoint.value()[2] == 0 && checkpoint.value()[3] == 0,
                    "layering: a flagged unit selects child-state domain 102");
                auto fresh = tactical::TacticalSession::from_replay(world.record(), {}, durability(), motion());
                expect(checkpoint && fresh, "layering: checkpoint factory succeeds");
                if (checkpoint && fresh) {
                    const auto loaded = fresh.value().load_checkpoint_state(checkpoint.value());
                    expect(static_cast<bool>(loaded), "layering: a flagged checkpoint loads");
                    if (loaded) {
                        const auto recaptured = fresh.value().save_checkpoint_state();
                        expect(recaptured && recaptured.value() == checkpoint.value(), "layering: checkpoint round-trip preserves canonical bytes");
                    }
                    // The script-view layout gained a per-unit creation reference: the earlier domain (101) is refused, never misparsed.
                    auto earlier = checkpoint.value();
                    earlier[0] = 101;
                    auto stale = tactical::TacticalSession::from_replay(world.record(), {}, durability(), motion());
                    expect(stale && !stale.value().load_checkpoint_state(earlier), "layering: the pre-reference script-view domain 101 is refused");
                }
                submit(22, 1, 1, tactical::ScriptHidePayload{false});
                submit(23, 1, 1, tactical::ScriptSelectablePayload{true});
                submit(23, 1, 1, tactical::ScriptPreventAiPayload{false});
            }
            if (frame == 20) {
                // TL-14/TL-15: the published snapshot carries both flags for the viewer, selection and orders to read.
                const auto published = world.snapshot();
                const auto find = [&](const eawr::sim::EntityId id) -> const tactical::TacticalInstance* {
                    if (!published) return nullptr;
                    for (const auto& row : published->instances()) if (row.entity_id == id) return &row;
                    return nullptr;
                };
                const auto flagged = find(1);
                const auto plain = find(2);
                expect(flagged && flagged->script_hidden && flagged->script_unselectable && flagged->script_ai_excluded
                           && plain && !plain->script_hidden && !plain->script_unselectable && !plain->script_ai_excluded,
                       "layering: the snapshot publishes the Hide and Set_Selectable flags of the flagged unit only");
            }
            if (frame == 22) {
                const auto checkpoint = world.save_checkpoint_state();
                expect(checkpoint && checkpoint.value()[0] == 102, "layering: one flag left keeps domain 102");
            }
            if (frame == 24) {
                const auto checkpoint = world.save_checkpoint_state();
                expect(checkpoint && checkpoint.value()[0] == 38, "layering: both flags cleared returns to domain 38");
                const auto cleared = world.snapshot();
                const tactical::TacticalInstance* unit_one = nullptr;
                if (cleared) for (const auto& row : cleared->instances()) if (row.entity_id == 1) unit_one = &row;
                expect(unit_one && !unit_one->script_hidden && !unit_one->script_unselectable && !unit_one->script_ai_excluded,
                       "layering: clearing the flags clears the published view");
            }
            if (frame == 20) {
                // TL-17: Cancel_Hyperspace ends the arrival of unit 2 at its exit point; a unit that is not arriving is left alone.
                expect(world.arrivals().contains(1), "TL-17: base locomotor ignores cancel during arrival");
                const auto landed = world.unit_state(2);
                expect(!world.arrivals().contains(2) && landed && landed->position == at(2400, 1200),
                    "layering: Cancel_Hyperspace ends the arrival at the exit point");
            }
            if (frame == 15) expect(!world.arrivals().contains(3), "layering: a unit that cannot move does not hyperspace in");
            if (frame == 17) {
                expect(world.arrivals().contains(2), "layering: Cinematic_Hyperspace_In starts the arrival sequence");
                const auto arriving = world.arrivals().find(2);
                expect(arriving != world.arrivals().end() && arriving->second.frame >= 15U && arriving->second.exit == at(2400, 1200),
                    "layering: the sequence starts 25 minus the argument frames in, at the unit's own position");
            }
        }
        const auto bytes = tactical::write_replay(world.record());
        expect(static_cast<bool>(bytes), "layering: the replay with opcodes 44 to 50 writes");
        if (bytes) {
            const auto parsed = tactical::parse_replay(bytes.value());
            bool point = false, hide = false, selectable = false, hyperspace = false, prevent = false, face = false;
            if (parsed) for (const auto& recorded : parsed.value().commands) {
                if (const auto* payload = std::get_if<tactical::ScriptTeleportPositionPayload>(&recorded.payload))
                    point = point || payload->position == at(100, 200, 50);
                if (const auto* payload = std::get_if<tactical::ScriptFaceImmediatePayload>(&recorded.payload))
                    face = face || payload->position == at(2400, 2200, 40);
                if (const auto* payload = std::get_if<tactical::ScriptHidePayload>(&recorded.payload)) hide = hide || payload->hidden;
                if (const auto* payload = std::get_if<tactical::ScriptSelectablePayload>(&recorded.payload)) selectable = selectable || !payload->selectable;
                if (const auto* payload = std::get_if<tactical::ScriptPreventAiPayload>(&recorded.payload)) prevent = prevent || payload->excluded;
                if (const auto* payload = std::get_if<tactical::ScriptHyperspaceInPayload>(&recorded.payload)) hyperspace = hyperspace || payload->frames == 10U;
            }
            expect(point && hide && selectable && hyperspace && prevent, "layering: opcodes 44, 45, 47, 48 and 50 round-trip through the replay writer and parser");
            expect(face, "Face_Immediate: opcode 61 preserves the three-dimensional target in replay");
        }
        {
            // Opcode 46 is reserved and unused: a body carrying it is refused.
            tactical::TacticalSetup reserved_setup = initial;
            const tactical::PlayerCommand hidden{{0, 1, 0}, {1}, tactical::ScriptHidePayload{true}};
            auto encoded = tactical::encode_command_body(hidden, reserved_setup);
            expect(static_cast<bool>(encoded), "layering: a hide command encodes");
            if (encoded) {
                expect(static_cast<bool>(tactical::decode_command_body(encoded.value(), reserved_setup)), "layering: opcode 45 decodes");
                encoded.value()[20] = 46;
                expect(!tactical::decode_command_body(encoded.value(), reserved_setup), "layering: reserved opcode 46 is refused");
            }
        }
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "layering: hashes agree at 1/2/4/8 workers");
    }
}

void test_script_hide_arrival_show() {
    // TL-14, TL-17, WR-37 (legacy #8799): a script Hide(true) hides the same model a hyperspace arrival hides and shows, so
    // the arrival's show frame clears it, and so does a Cancel_Hyperspace that ends the arrival. The eaw-layerz pattern:
    // Hide(true), Teleport(position), Cinematic_Hyperspace_In(1) in one tick; the ship is hidden while it arrives and seen
    // from the show frame on. A Hide(true) in the show frame itself, or after the arrival, stays. Checkpointed mid-arrival
    // (the load clears the flag at the same frame), replayed from the record, and equal at 1/2/4/8 workers.
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto initial = setup();
        initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
            {2, frigate_type, 1, at(2400, 1200), math::identity_quat(), {}},
            {3, plain_type, 2, at(-2400, 0), math::identity_quat(), {}},
            {4, frigate_type, 1, at(-2400, 2400), math::identity_quat(), {}},
            {5, frigate_type, 1, at(2400, -2400), math::identity_quat(), {}}};
        auto created = tactical::TacticalSession::create(initial, {}, durability(), motion());
        expect(static_cast<bool>(created), "hide show: fixture creates");
        if (!created) continue;
        auto world = std::move(created).value();
        std::optional<tactical::TacticalSession> loaded; // the mid-arrival checkpoint, stepped alongside
        std::uint64_t sequence = 0;
        const auto submit = [&](const std::uint64_t tick, const eawr::sim::EntityId unit, tactical::CommandPayload payload) {
            const auto order = command(tick, 1, sequence++, unit, std::move(payload));
            expect(static_cast<bool>(world.submit(order)), "hide show: command submits");
            if (loaded) expect(static_cast<bool>(loaded->submit(order)), "hide show: the loaded session takes the command");
        };
        submit(2, 2, tactical::ScriptHidePayload{true});
        submit(2, 2, tactical::ScriptHidePayload{true});
        submit(2, 2, tactical::ScriptTeleportPositionPayload{at(2400, 1200, 40)});
        submit(2, 2, tactical::ScriptHyperspaceInPayload{1});
        // Commands go in ascending (tick, player, sequence) order: the session refuses an earlier key after a later one.
        submit(2, 4, tactical::ScriptHyperspaceInPayload{1});
        submit(2, 5, tactical::ScriptHyperspaceInPayload{1});
        submit(3, 1, tactical::ScriptHidePayload{true});
        submit(4, 4, tactical::ScriptHidePayload{true});
        submit(6, 4, tactical::ScriptCancelHyperspacePayload{});
        const auto hidden = [](const tactical::TacticalSession& session, const eawr::sim::EntityId id) {
            const auto published = session.snapshot();
            if (published) for (const auto& row : published->instances()) if (row.entity_id == id) return row.script_hidden;
            return false;
        };
        // #9461: the snapshot marks an arrival that a script's Cinematic_Hyperspace_In started (the viewer skips the WR-37 light
        // fade for it); a unit the script never sent in does not carry the mark.
        const auto scripted = [](const tactical::TacticalSession& session, const eawr::sim::EntityId id) {
            const auto published = session.snapshot();
            if (published) for (const auto& row : published->instances()) if (row.entity_id == id) return row.arrival_scripted;
            return false;
        };
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        bool hidden_while_arriving = false, shown_at_frame = false, show_hide_kept = false, scripted_marked = false;
        std::optional<std::uint64_t> landed_tick;
        for (unsigned frame = 0; frame < 190; ++frame) {
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "hide show: step succeeds");
            if (!step) break;
            hashes.push_back(step.value().state_sha256);
            if (loaded) {
                const auto mirrored = loaded->step(executor);
                expect(mirrored && mirrored.value().state_sha256 == step.value().state_sha256,
                    "hide show: the checkpoint loaded mid-arrival steps to the same hashes");
                expect(hidden(*loaded, 2) == hidden(world, 2), "hide show: the loaded session shows the ship at the same frame");
                expect(scripted(*loaded, 2) == scripted(world, 2), "hide show (#9461): the checkpoint carries the scripted-arrival mark");
            }
            const auto next = world.completed_tick(); // the tick the next step runs
            const auto arriving = world.arrivals().find(2);
            if (arriving != world.arrivals().end()) {
                const auto at_frame = arriving->second.frame;
                if (at_frame < tactical::arrival_visible_frame && hidden(world, 2)) hidden_while_arriving = true;
                scripted_marked = scripted_marked || scripted(world, 2);
                expect(!scripted(world, 3), "hide show (#9461): a unit the script never sent in carries no scripted-arrival mark");
                if (at_frame >= tactical::arrival_visible_frame) {
                    expect(!hidden(world, 2), "hide show: the arrival's show frame shows the ship the script hid");
                    shown_at_frame = shown_at_frame || at_frame == tactical::arrival_visible_frame;
                }
                expect(arriving->second.exit == at(2400, 1200, 40), "hide show: the arrival ends at the teleported point");
                if (at_frame == 30 && !loaded) {
                    // Mid-arrival, still hidden: every command is in the log, so a fresh session replays to the same cursors.
                    const auto checkpoint = world.save_checkpoint_state();
                    auto fresh = tactical::TacticalSession::from_replay(world.record(), {}, durability(), motion());
                    expect(checkpoint && fresh && fresh.value().load_checkpoint_state(checkpoint.value()).has_value(),
                        "hide show: a checkpoint with the hidden arriving ship loads");
                    if (checkpoint && fresh) loaded.emplace(std::move(fresh).value());
                }
            } else if (hashes.size() > 4 && !landed_tick) {
                landed_tick = next;
                expect(!hidden(world, 2), "hide show: the landed ship stays shown");
                submit(next, 2, tactical::ScriptHidePayload{true});
            }
            if (landed_tick && next > *landed_tick)
                expect(hidden(world, 2), "hide show: a Hide(true) after the arrival stays hidden");
            // Unit 5 started with unit 2: the next tick is its show frame, and a Hide(true) issued in it stays.
            const auto fifth = world.arrivals().find(5);
            if (fifth != world.arrivals().end() && fifth->second.frame + 1 == tactical::arrival_visible_frame)
                submit(next, 5, tactical::ScriptHidePayload{true});
            if (fifth != world.arrivals().end() && fifth->second.frame == tactical::arrival_visible_frame)
                show_hide_kept = hidden(world, 5);
            if (next == 5) expect(hidden(world, 4) && world.arrivals().contains(4), "hide show: unit 4 is hidden while it arrives");
            if (next == 7) {
                expect(!world.arrivals().contains(4) && !hidden(world, 4), "TL-17: Cancel_Hyperspace ends the arrival and shows the ship");
                expect(hidden(world, 1), "hide show: a ship that is not arriving keeps its Hide(true)");
            }
        }
        expect(hidden_while_arriving, "hide show: the ship is hidden while it arrives");
        expect(scripted_marked, "hide show (#9461): a Cinematic_Hyperspace_In arrival is marked scripted in the snapshot");
        expect(shown_at_frame, "hide show: the hide clears at the show frame itself");
        expect(show_hide_kept, "hide show: a Hide(true) issued in the show frame stays");
        expect(landed_tick.has_value(), "hide show: the arrival ends");
        expect(loaded.has_value(), "hide show: the mid-arrival checkpoint ran");
        auto replayed = tactical::TacticalSession::from_replay(world.record(), {}, durability(), motion());
        expect(static_cast<bool>(replayed), "hide show: the record replays");
        if (replayed) {
            std::string last;
            for (std::size_t frame = 0; frame < hashes.size(); ++frame) {
                const auto step = replayed.value().step(executor);
                if (!step) break;
                last = step.value().state_sha256;
            }
            expect(!hashes.empty() && last == hashes.back(), "hide show: the replay reaches the same state");
        }
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "hide show: hashes agree at 1/2/4/8 workers");
    }
}

void test_script_hyperspace_delay_hold() {
    // TL-16 (Underworld Bespin piracy's convoys: 90 and 120): the original's arrival counter starts at 25 minus the delay and
    // the object stays hidden and in place while it is below 25, so every delay is the full wait before the flight. Delays
    // 10 (no hold), 90, 120 and 200 (past the arrival's 150 frames) sent in one tick leave their start 10, 90, 120 and 200
    // ticks after it and land as far apart. The hold is hashed and checkpointed (+262144 on the child-state domain only
    // while an arrival holds); a checkpoint loaded mid-hold steps to the same hashes, the record replays, and every outcome
    // agrees at 1 and 4 workers.
    const std::array<std::pair<eawr::sim::EntityId, std::uint32_t>, 4> sent{{{2, 10}, {4, 90}, {5, 120}, {6, 200}}};
    std::vector<std::string> reference;
    for (const auto workers : {1U, 4U}) {
        auto initial = setup();
        initial.units = {{2, frigate_type, 1, at(2400, 1200), math::identity_quat(), {}},
            {4, frigate_type, 1, at(-2400, 2400), math::identity_quat(), {}},
            {5, frigate_type, 1, at(2400, -2400), math::identity_quat(), {}},
            {6, frigate_type, 1, at(-2400, -2400), math::identity_quat(), {}}};
        auto created = tactical::TacticalSession::create(initial, {}, durability(), motion());
        expect(static_cast<bool>(created), "hyperspace hold: fixture creates");
        if (!created) continue;
        auto world = std::move(created).value();
        std::optional<tactical::TacticalSession> loaded;
        std::uint64_t sequence = 0;
        for (const auto& [unit, delay] : sent)
            expect(static_cast<bool>(world.submit(command(2, 1, sequence++, unit, tactical::ScriptHyperspaceInPayload{delay}))),
                "hyperspace hold: command submits");
        const auto hidden = [](const tactical::TacticalSession& session, const eawr::sim::EntityId id) {
            const auto published = session.snapshot();
            if (published) for (const auto& row : published->instances()) if (row.entity_id == id) return row.arrival_hidden();
            return false;
        };
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        std::map<eawr::sim::EntityId, math::Vec3> start;
        std::map<eawr::sim::EntityId, std::uint64_t> left, landed;
        bool domain_seen = false, domain_cleared = false;
        for (unsigned frame = 0; frame < 340; ++frame) {
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "hyperspace hold: step succeeds");
            if (!step) break;
            hashes.push_back(step.value().state_sha256);
            const auto done = world.completed_tick();
            if (loaded) {
                const auto mirrored = loaded->step(executor);
                expect(mirrored && mirrored.value().state_sha256 == step.value().state_sha256,
                    "hyperspace hold: the checkpoint loaded mid-hold steps to the same hashes");
            }
            for (const auto& [unit, delay] : sent) {
                const auto state = world.unit_state(unit);
                const auto arriving = world.arrivals().find(unit);
                if (!state) continue;
                if (arriving != world.arrivals().end() && !start.contains(unit)) start.emplace(unit, state->position);
                if (start.contains(unit) && !left.contains(unit) && state->position != start.at(unit)) left.emplace(unit, done);
                if (start.contains(unit) && arriving == world.arrivals().end() && !landed.contains(unit)) landed.emplace(unit, done);
                if (arriving != world.arrivals().end() && arriving->second.hold != 0) {
                    expect(arriving->second.frame == 0 && hidden(world, unit) && state->position == start.at(unit),
                        "hyperspace hold: a holding arrival stays hidden at frame 0 on its start");
                }
            }
            const bool holding = std::any_of(world.arrivals().begin(), world.arrivals().end(),
                [](const auto& entry) { return entry.second.hold != 0; });
            const auto checkpoint = world.save_checkpoint_state();
            expect(checkpoint && checkpoint.value().size() >= 4, "hyperspace hold: the checkpoint saves");
            if (!checkpoint || checkpoint.value().size() < 4) break;
            const auto domain = std::uint32_t{checkpoint.value()[0]} | std::uint32_t{checkpoint.value()[1]} << 8U
                | std::uint32_t{checkpoint.value()[2]} << 16U | std::uint32_t{checkpoint.value()[3]} << 24U;
            expect(((domain - 38U) >= 262144U) == holding, "hyperspace hold: +262144 on the domain exactly while an arrival holds");
            domain_seen = domain_seen || holding;
            domain_cleared = domain_cleared || (domain_seen && !holding);
            if (frame == 60) {
                expect(holding, "hyperspace hold: the long delays still hold at tick 60");
                auto fresh = tactical::TacticalSession::from_replay(world.record(), {}, durability(), motion());
                const bool restored = fresh && fresh.value().load_checkpoint_state(checkpoint.value()).has_value();
                expect(restored, "hyperspace hold: a checkpoint with holding arrivals loads");
                if (restored) {
                    const auto recaptured = fresh.value().save_checkpoint_state();
                    expect(recaptured && recaptured.value() == checkpoint.value(), "hyperspace hold: the checkpoint round-trips");
                    loaded.emplace(std::move(fresh).value());
                }
                for (const auto absent : {32768U, 131072U}) { // WPJ-08 and FC-78: this battle has neither
                    auto patched = checkpoint.value();
                    const auto word = domain + absent;
                    for (unsigned byte = 0; byte < 4; ++byte) patched[byte] = static_cast<std::uint8_t>((word >> (8U * byte)) & 0xffU);
                    auto other = tactical::TacticalSession::from_replay(world.record(), {}, durability(), motion());
                    expect(other && !other.value().load_checkpoint_state(patched).has_value(),
                        "hyperspace hold: a domain that claims an addition the state does not carry is refused");
                }
            }
        }
        expect(domain_seen && domain_cleared, "hyperspace hold: the domain addition comes and goes with the holds");
        for (const auto& [unit, delay] : sent) {
            expect(left.contains(unit) && landed.contains(unit), "hyperspace hold: every unit leaves its start and lands");
            if (!left.contains(unit) || !landed.contains(unit) || !left.contains(2) || !landed.contains(2)) continue;
            expect(left.at(unit) - left.at(2) == delay - 10U, "hyperspace hold: the flight starts the full delay after the call");
            expect(landed.at(unit) - landed.at(2) == delay - 10U, "hyperspace hold: the arrival lands the full delay after the call");
            expect(landed.at(unit) - left.at(unit) == landed.at(2) - left.at(2), "hyperspace hold: the flight itself is unchanged");
        }
        const auto bytes = tactical::write_replay(world.record());
        expect(static_cast<bool>(bytes), "hyperspace hold: the replay writes");
        if (bytes) {
            const auto parsed = tactical::parse_replay(bytes.value());
            bool longest = false;
            if (parsed) for (const auto& recorded : parsed.value().commands)
                if (const auto* payload = std::get_if<tactical::ScriptHyperspaceInPayload>(&recorded.payload))
                    longest = longest || payload->frames == 200U;
            expect(parsed && longest, "hyperspace hold: a delay past 150 frames round-trips through the replay");
        }
        auto replayed = tactical::TacticalSession::from_replay(world.record(), {}, durability(), motion());
        expect(static_cast<bool>(replayed), "hyperspace hold: the record replays");
        if (replayed) {
            std::string last;
            for (std::size_t frame = 0; frame < hashes.size(); ++frame) {
                const auto step = replayed.value().step(executor);
                if (!step) break;
                last = step.value().state_sha256;
            }
            expect(!hashes.empty() && last == hashes.back(), "hyperspace hold: the replay reaches the same state");
        }
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "hyperspace hold: hashes agree at 1 and 4 workers");
    }
}

void test_concentrate_damage() {
    for (const unsigned scenario : {0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U}) {
        const bool speed_case = scenario >= 6;
        std::vector<std::string> baseline;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto health = durability();
            for (auto& row : health.profiles) { row.max_shields = {}; row.shield_refresh = {}; }
            tactical::AbilityProfile ordinary;
            ordinary.kind = tactical::AbilityKind::concentrate_fire;
            ordinary.expiration_frames = 100;
            if (scenario == 6) ordinary.expiration_frames = 8;
            ordinary.recharge_frames = 20;
            ordinary.effective_radius = units(6000);
            ordinary.gui_activated_ability_name = "focus";
            auto hero = unit_of(plain_type, ordinary);
            tactical::SpecialAbilityProfile special;
            special.name = "focus"; special.kind = tactical::SpecialAbilityKind::concentrate_fire;
            special.style = tactical::SpecialActivationStyle::user_input; special.service_interval = 1;
            special.target_damage_increase = decimal("0.5"); special.filter.applicable_categories = 2;
            if (speed_case) special.target_speed_decrease = decimal("0.4");
            hero.special = {special};
            tactical::AbilityTable abilities;
            abilities.profiles = {hero};
            tactical::CombatTable combat;
            tactical::CombatProfile shooter;
            shooter.type_id = corvette_type; shooter.category_bits = 1; shooter.max_attack_distance = units(700);
            tactical::WeaponProfile weapon;
            weapon.range = units(700); weapon.pulse_count = 1;
            weapon.cone_width = units(175); weapon.cone_height = units(160);
            weapon.opportunity_when_idle = true; weapon.opportunity_when_targeting = true;
            weapon.shot = tactical::ShotProfile{units(10), 0, units(25), units(700), true, true, {}};
            shooter.weapons = {weapon};
            tactical::CombatProfile target;
            target.type_id = frigate_type; target.category_bits = 2;
            target.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
            tactical::CombatProfile source; source.type_id = plain_type; source.category_bits = 4;
            combat.profiles = {shooter, target, source};
            auto initial = setup();
            initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
                {2, frigate_type, 2, at(300, 0), math::identity_quat(), {}},
                {3, plain_type, 1, at(3000, 0), math::identity_quat(), {}}};
            tactical::EconomyRules economy;
            if (scenario == 4 || scenario == 5) {
                tactical::CommandBonusProfile bonus;
                bonus.type = frigate_type; bonus.apply_to_self = true;
                bonus.bonus.applicable = {frigate_type};
                bonus.bonus.stacking_category = scenario == 4 ? 0 : 1;
                bonus.bonus.percentages[4] = decimal("0.25");
                economy.command_bonuses = {bonus};
            }
            auto movement = speed_case ? motion() : tactical::MotionTable{};
            for (auto& row : movement.profiles) { row.acceleration = row.max_speed; row.deceleration = row.max_speed; }
            auto created = tactical::TacticalSession::create(initial,
                std::vector<tactical::SensorProfile>{{corvette_type, units(1000)}, {frigate_type, units(1000)}},
                health, movement, std::nullopt, combat, {}, abilities, economy);
            expect(static_cast<bool>(created), "WHE-25: concentrate-fire damage session creates");
            if (!created) continue;
            auto session = std::move(created).value();
            expect(static_cast<bool>(session.submit(command(0, 1, 0, 1, tactical::AttackPayload{2}))), "single-shot fixture attack submits");
            if (scenario != 0) expect(static_cast<bool>(session.submit(command(1, 1, 1, 3,
                tactical::AbilityPayload{ordinary.kind, tactical::AbilityAction::activate, 2}))), "concentrate fire locks target");
            expect(static_cast<bool>(session.submit(command(1, 1, 2, 1, tactical::StopPayload{}))), "single-shot fixture stops firing");
            if (scenario == 2) expect(static_cast<bool>(session.submit(command(2, 1, 3, 3,
                tactical::AbilityPayload{ordinary.kind, tactical::AbilityAction::deactivate}))), "release submits before impact");
            if (scenario == 3) expect(static_cast<bool>(session.submit(command(2, 1, 3, 3,
                tactical::DamagePayload{units(10000), tactical::hull_target}))), "source death submits before impact");
            if (scenario == 7) expect(static_cast<bool>(session.submit(command(8, 1, 3, 3,
                tactical::AbilityPayload{ordinary.kind, tactical::AbilityAction::deactivate}))), "speed effect releases before impact");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            if (speed_case) expect(static_cast<bool>(session.submit(command(0, 2, 0, 2,
                tactical::MovePayload{at(6000, 0)}))), "WHE-25: target moves through concentrate-fire speed changes");
            std::vector<std::string> hashes;
            unsigned hits = 0;
            for (unsigned frame = 0; frame < 30; ++frame) {
                const auto step = session.step(executor);
                expect(static_cast<bool>(step), "concentrate-fire damage step succeeds");
                if (!step) break;
                hashes.push_back(step.value().state_sha256);
                if (speed_case && (frame == 3 || frame == 12)) {
                    const auto* profile = movement.find(frigate_type);
                    const auto state = session.motion_state(2);
                    const auto sampled = state ? tactical::sample_motion(*state, session.completed_tick(),
                        state->start_position, state->start_yaw) : eawr::core::Result<tactical::MotionSample>::failure({});
                    const auto factor = frame == 3 ? Fixed::from_raw(one - decimal("0.4").raw()) : units(1);
                    const auto expected_speed = profile ? math::multiply(profile->max_speed, factor)
                        : eawr::core::Result<Fixed>::failure({});
                    expect(sampled && expected_speed && sampled.value().speed == expected_speed.value(),
                        "WHE-25: target slows by the authored fraction and regains speed when the effect expires; frame="
                            + std::to_string(frame) + ", scenario=" + std::to_string(scenario)
                            + ", expected=" + std::to_string(expected_speed ? expected_speed.value().raw() : -1)
                            + ", sampled=" + std::to_string(sampled ? sampled.value().speed.raw() : -1));
                }
                for (const auto& event : step.value().snapshot->combat_events()) if (event.kind == tactical::CombatEventKind::projectile_hit) ++hits;
            }
            const auto final = session.durability_state(2);
            const auto expected = scenario == 1 ? decimal("15") : scenario == 4 ? decimal("7.5")
                : scenario == 5 ? decimal("12.5") : units(10);
            expect(hits == 1 && final && final->hull == Fixed::from_raw(units(3600).raw() - expected.raw()),
                "WHE-25/55: target defense applies at delivery; release/death restore; same-category positive wins, distinct categories add");
            if (baseline.empty()) baseline = hashes;
            else expect(hashes == baseline, "concentrate-fire damage hashes equal at 1/2/4/8 workers");
            const auto record = session.record();
            const auto encoded = tactical::write_replay(record);
            const auto parsed = encoded ? tactical::parse_replay(encoded.value()) : eawr::core::Result<tactical::TacticalReplay>::failure({});
            expect(parsed && parsed.value() == record, "concentrate-fire targeted commands round-trip through the existing opcode");
        }
    }
}


void test_concentrate_fire() {
    using K = tactical::AbilityKind;
    tactical::AbilityProfile ordinary;
    ordinary.kind = K::concentrate_fire;
    ordinary.effective_radius = units(6000);
    ordinary.expiration_frames = 3;
    ordinary.recharge_frames = 6;
    ordinary.gui_activated_ability_name = "focus";
    tactical::SpecialAbilityProfile nested;
    nested.name = "focus";
    nested.kind = tactical::SpecialAbilityKind::concentrate_fire;
    nested.style = tactical::SpecialActivationStyle::user_input;
    nested.service_interval = 1;
    nested.filter.applicable_categories = 1;
    nested.target_damage_increase = decimal("0.5");
    auto hero = unit_of(corvette_type, ordinary);
    hero.special = {nested};
    tactical::AbilityTable abilities;
    abilities.profiles = {hero};
    tactical::CombatTable combat;
    for (const auto type : {corvette_type, frigate_type, plain_type, xwing_type}) {
        tactical::CombatProfile item;
        item.type_id = type;
        item.category_bits = 1;
        combat.profiles.push_back(item);
    }
    std::sort(combat.profiles.begin(), combat.profiles.end(), [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
    auto battle = setup();
    battle.players.push_back({3, 1, 1, tactical::player_flag_commandable});
    battle.units = {
        {1, corvette_type, 1, at(-20000, 0), math::identity_quat(), {}},
        {2, frigate_type, 1, at(10000, 100), math::identity_quat(), {}},
        {3, plain_type, 2, at(10000, 0), math::identity_quat(), {}},
        {4, frigate_type, 3, at(10000, 200), math::identity_quat(), {}},
        {5, frigate_type, 1, at(-19900, 0), math::identity_quat(), {}},
        {6, frigate_type, 1, at(16001, 0), math::identity_quat(), {}},
        {10, xwing_squadron, 1, at(10000, 300), math::identity_quat(), {}},
        {11, xwing_type, 1, at(10000, 300), math::identity_quat(), {}},
        {12, xwing_type, 1, at(10000, 310), math::identity_quat(), {}},
    };
    battle.squadrons = {{10, {11, 12}}};
    // Spread a large unrelated census across far-away cells: recruitment work stays local.
    for (unsigned i = 0; i < 512; ++i) battle.units.push_back({100 + i, frigate_type, 1,
        at(100000 + 1000 * i, 100000), math::identity_quat(), {}});
    auto movement = motion();
    movement.squadrons = hangar_motion().squadrons;
    movement.squadrons.spawners.clear();
    auto health = durability();
    health.profiles.push_back({xwing_type, units(90), units(5), false, {}});
    std::sort(health.profiles.begin(), health.profiles.end(), [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto created = tactical::TacticalSession::create(battle, {}, health, movement, std::nullopt, combat, {}, abilities);
        expect(static_cast<bool>(created), "WHE-24: concentrate-fire session creates");
        if (!created) continue;
        auto session = std::move(created).value();
        const auto activate = tactical::AbilityPayload{K::concentrate_fire, tactical::AbilityAction::activate, 3};
        expect(static_cast<bool>(session.submit(command(0, 1, 0, 1, activate))), "targeted concentrate command submits");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (unsigned tick = 0; tick < 5; ++tick) {
            const auto step = session.step(executor);
            expect(static_cast<bool>(step), "concentrate-fire step succeeds");
            if (!step) break;
            hashes.push_back(step.value().state_sha256);
            const auto state = session.ability_state(1);
            if (tick == 0) {
                expect(state && state->slots[0].active && state->slots[0].target == 3
                    && state->concentrate_recruits == std::vector<eawr::sim::EntityId>{2, 10},
                    "WHE-24: target-centred own units; source/allied owner/out-of-range excluded; craft promote once");
                const auto work = session.tick_work();
                expect(work.concentrate_queries == 1 && work.concentrate_candidates < 30 && work.concentrate_batches == 1,
                    "one bounded spatial recruitment query and one attack batch, independent of remote census");
                const auto live_units = session.units();
                const auto ordered = std::find_if(live_units.begin(), live_units.end(), [](const auto& unit) { return unit.entity_id == 2; });
                expect(ordered != live_units.end() && ordered->order.kind == tactical::OrderKind::attack && ordered->order.target == 3,
                    "recruited ships use the ordinary attack/approach path");
            } else {
                expect(session.tick_work().concentrate_queries == 0, "recruitment is activation-only");
                if (tick >= 3) expect(state && !state->slots[0].active && state->slots[0].target == 0
                    && state->concentrate_recruits.empty() && state->special.slots[0].targets.empty(),
                    "WHE-25: expiry releases the target and recruitment ledgers");
            }
        }
        if (workers == 1) baseline = hashes;
        else expect(hashes == baseline, "concentrate state/events equal at 1/2/4/8 workers");
    }
}


// B2 of the determinism audit: one source applying two kinds to one target in one stacking category tied on
// the old (target, category, source) key, so the stored order followed the input order. The key is now the
// whole record; both input orders must give the same vector and the same changed-target set.
void test_concentrate_effect_total_order() {
    using Store = tactical::session_detail::SessionStoreAbilityEffects;
    using Effect = Store::ConcentrateEffect;
    const Effect tractor{7, 5, 1, {}, units(-2), tactical::AbilityKind::tractor_beam, {}};
    const Effect focus{7, 5, 1, units(-1), units(-3), tactical::AbilityKind::concentrate_fire, {}};
    const Effect weaken{7, 5, 1, units(-4), {}, tactical::AbilityKind::weaken_enemy, units(-5)};
    const Effect other{3, 9, 0, units(-1), {}, tactical::AbilityKind::concentrate_fire, {}};
    const Effect stale{11, 2, 0, {}, units(-1), tactical::AbilityKind::tractor_beam, {}};
    const std::vector<Effect> forward{tractor, focus, weaken, other};
    std::vector<Effect> backward(forward.rbegin(), forward.rend());
    auto rotated = forward;
    std::rotate(rotated.begin(), rotated.begin() + 2, rotated.end());

    std::vector<Effect> sorted_forward = forward, sorted_backward = backward, sorted_rotated = rotated;
    Store::sort_concentrate_effects(sorted_forward);
    Store::sort_concentrate_effects(sorted_backward);
    Store::sort_concentrate_effects(sorted_rotated);
    expect(sorted_forward == sorted_backward && sorted_forward == sorted_rotated,
        "concentrate effects tying on (target, category, source) sort identically from any input order");
    expect(sorted_forward.size() == 4 && sorted_forward.front() == other,
        "concentrate effects keep every tied record and order by target first");

    Store left, right;
    left.concentrate_effects = {stale};
    right.concentrate_effects = {stale};
    left.commit_concentrate_effects(forward);
    right.commit_concentrate_effects(backward);
    expect(left.concentrate_effects == right.concentrate_effects,
        "concentrate commit stores the same vector from either input order");
    expect(left.concentrate_changed_targets == right.concentrate_changed_targets
        && left.concentrate_changed_targets == std::set<eawr::sim::EntityId>{3, 7, 11},
        "concentrate commit marks the same changed targets from either input order");

    // Recommitting the same effects in the other order is not a change.
    left.concentrate_changed_targets.clear();
    left.commit_concentrate_effects(backward);
    expect(left.concentrate_effects == sorted_forward && left.concentrate_changed_targets.empty(),
        "concentrate commit of an equal set in another order changes nothing");
}


void test_concentrate_sparse_lifecycle() {
    for (const unsigned scenario : {0U, 1U, 2U}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto initial = setup();
            initial.units = {{1, plain_type, 1, at(-2200, 0), math::identity_quat(), {}},
                {2, frigate_type, 2, at(0, 0), math::identity_quat(), {}},
                {3, corvette_type, 1, at(100, 600), math::identity_quat(), {}},
                {4, 99, 2, at(0, 0), math::identity_quat(), {}}};
            tactical::AbilityProfile ordinary;
            ordinary.kind = tactical::AbilityKind::concentrate_fire;
            ordinary.expiration_frames = 20; ordinary.recharge_frames = 20;
            ordinary.effective_radius = units(6000); ordinary.gui_activated_ability_name = "focus";
            auto source = unit_of(plain_type, ordinary);
            tactical::SpecialAbilityProfile nested;
            nested.name = "focus"; nested.kind = tactical::SpecialAbilityKind::concentrate_fire;
            nested.style = tactical::SpecialActivationStyle::user_input; nested.service_interval = 1;
            nested.target_damage_increase = decimal("0.5"); nested.filter.applicable_categories = 1;
            source.special = {nested};
            tactical::AbilityTable abilities; abilities.profiles = {source};
            tactical::CombatTable combat;
            for (const auto type : {corvette_type, frigate_type, plain_type}) {
                tactical::CombatProfile profile; profile.type_id = type; profile.category_bits = 1;
                combat.profiles.push_back(profile);
            }
            auto health = durability();
            for (auto& profile : health.profiles) { profile.max_shields = {}; profile.shield_refresh = {}; }
            auto movement = motion();
            if (scenario == 0) {
                movement.avoidance = tactical::AvoidanceRules{units(24), decimal("0.2"), units(100), decimal("0.8"), units(15),
                    decimal("0.66"), decimal("1.2"), decimal("0.25"), decimal("1.7"), decimal("0.5"), decimal("0.5"), 3500, 6, 90, 45, units(50)};
                tactical::Footprint victim; victim.type_id = frigate_type; victim.layer = tactical::SpaceLayer::frigate;
                victim.radius = units(10); victim.asteroid_damage = true; victim.locomotor = false;
                tactical::Footprint field; field.type_id = 99; field.layer = tactical::SpaceLayer::static_object;
                field.asteroid_field = true; field.obstacle = true; field.radius = units(100);
                movement.footprints = {victim, field};
                health.damage->asteroid_damage = units(20); health.damage->asteroid_rate = units(1);
            }
            tactical::EconomyRules economy;
            economy.players = {{1, units(100), 25, false, {}, 1, 3}};
            tactical::BuildOption option;
            option.type = scenario == 0 ? 90 : corvette_type;
            option.kind = scenario == 0 ? tactical::BuildKind::upgrade : tactical::BuildKind::unit;
            option.queue = scenario == 0 ? tactical::BuildQueue::upgrades : tactical::BuildQueue::units;
            option.price = units(10);
            option.build_frames = 2; option.ai_build_frames = 2; option.available = true;
            economy.menus = {{plain_type, 1, {option}}};
            economy.footprints = {{corvette_type, std::nullopt, {}}};
            if (scenario == 0) {
                tactical::UpgradeBonus bonus; bonus.applicable = {corvette_type}; bonus.percentages[5] = decimal("0.25");
                economy.upgrades = {{90, false, false, 0, {bonus}}};
            }
            auto created = tactical::TacticalSession::create(initial, {}, health, movement, std::nullopt,
                combat, {}, abilities, economy);
            expect(static_cast<bool>(created), "concentrate sparse lifecycle fixture creates");
            if (!created) { std::cerr << created.error().message << '\n'; continue; }
            auto session = std::move(created).value();
            expect(static_cast<bool>(session.submit(command(0, 1, 0, 1, tactical::BuyPayload{option.type}))), "lifecycle build submits");
            if (scenario != 2) expect(static_cast<bool>(session.submit(command(0, 1, 2, 1,
                tactical::AbilityPayload{ordinary.kind, tactical::AbilityAction::activate, 2}))), "lifecycle focus submits");
            if (scenario != 0) {
                tactical::PlayerCommand arrival{{3, 1, scenario == 2 ? 1U : 3U}, {}, tactical::ReinforcePayload{corvette_type,
                    {Fixed::from_raw(tactical::arrival_tail(0).raw() + units(100).raw()), units(200), {}}}};
                expect(static_cast<bool>(session.submit(arrival)), "same-frame arrival submits");
            }
            if (scenario == 2) expect(static_cast<bool>(session.submit(command(3, 1, 2, 1,
                tactical::AbilityPayload{ordinary.kind, tactical::AbilityAction::activate, 2}))), "lifecycle focus submits");
            if (scenario == 1) expect(static_cast<bool>(session.submit(command(3, 2, 0, 2,
                tactical::DamagePayload{units(10000)}))), "target death submits alongside birth");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            for (unsigned frame = 0; frame < 6; ++frame) {
                const auto step = session.step(executor);
                expect(static_cast<bool>(step), "sparse lifecycle step succeeds");
                if (!step) { std::cerr << step.error().message << '\n'; break; }
                hashes.push_back(step.value().state_sha256);
                if (scenario == 0 && frame >= 3) {
                    expect(step.value().asteroid_impacts.size() == 1 && session.durability_state(2)->hull == units(3600 - 30 * (frame + 1)),
                        "station bonus rebuild preserves active concentrate defense for cached asteroid damage");
                }
                if (frame == 3 && scenario != 0) {
                    const auto state = session.ability_state(1);
                    expect(session.arrivals().size() == 1, "fixture actually created a movement-locked reinforcement");
                    if (scenario == 1) expect(session.units().size() == initial.units.size() && state && !state->slots[0].active
                        && state->concentrate_recruits.empty() && state->special.slots[0].targets.empty(),
                        "target death plus birth at unchanged census releases concentrate in the same tick");
                    else expect(state && state->slots[0].active && state->concentrate_recruits == std::vector<eawr::sim::EntityId>{3},
                        "source inside radius and newly arriving movement-locked ship are excluded from the batch");
                }
            }
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "sparse lifecycle hashes equal at 1/2/4/8 workers");
        }
    }
}


void test_nested_special_handlers() {
    using Kind = tactical::SpecialAbilityKind;
    using Style = tactical::SpecialActivationStyle;
    tactical::SpecialAbilityProfile profile;
    profile.name = "typed-handler";
    profile.kind = Kind::tractor_beam;
    profile.style = Style::user_input;
    profile.initially_enabled = true;
    profile.service_interval = tactical::special_service_interval(profile.kind);
    auto profiles = std::vector(3, profile);
    profiles[1].causes_despawn = true;
    profiles[2].service_interval = 0;
    tactical::SpecialActivationContext context;
    context.owner = 7; context.target = 8;
    auto state = tactical::initial_special_abilities(profiles);
    SpecialProbe probe;
    expect(tactical::activate_special_abilities(profiles, state, Style::user_input, context, true, probe) == 1
        && probe.applied == std::vector<std::size_t>{0, 1} && state.slots[1].despawn_success,
        "WHE-10: first success follows declared order; successful despawn is recorded");
    expect(std::all_of(state.slots.begin(), state.slots.end(), [](const auto& slot) { return !slot.context; }),
        "WHE-10: activation context is cleared after failed and successful Apply");
    state = tactical::initial_special_abilities(profiles); probe.applied.clear();
    expect(tactical::activate_special_abilities(profiles, state, Style::user_input, context, false, probe) == 2
        && probe.applied == std::vector<std::size_t>{0, 1, 2}, "WHE-10: activate-all keeps visiting after success");
    for (unsigned gate = 0; gate < 7; ++gate) {
        state = tactical::initial_special_abilities(profiles); probe = SpecialProbe{};
        auto requested = Style::user_input;
        if (gate == 0) requested = Style::space_automatic;
        if (gate == 1) probe.is_ready = false;
        if (gate == 2) probe.mode_ok = false;
        if (gate == 3) for (auto& slot : state.slots) slot.enabled = false;
        if (gate == 4) probe.target_ok = false;
        if (gate == 5) probe.is_available = false;
        if (gate == 6) probe.succeeds = false;
        expect(tactical::activate_special_abilities(profiles, state, requested, context, false, probe) == 0
            && std::none_of(state.slots.begin(), state.slots.end(), [](const auto& slot) { return slot.despawn_success || slot.context; }),
            "WHE-10: each activation gate blocks success and despawn");
        if (gate != 6) expect(probe.applied.empty(), "WHE-10: failed gates do not reach Apply");
    }
    tactical::SpecialAbilityFilter filter;
    filter.applicable_types = {42}; filter.excluded_types = {42, 43};
    filter.applicable_categories = 1; filter.excluded_categories = 2;
    expect(tactical::special_type_matches(filter, 42, 2), "WHE-14: explicit type bypasses categories and both exclusions");
    expect(!tactical::special_type_matches(filter, 43, 1) && !tactical::special_type_matches(filter, 44, 3)
        && !tactical::special_type_matches(filter, 45, 0) && tactical::special_type_matches(filter, 45, 1),
        "WHE-14: category overlap is required, exclusions apply and named variants are not expanded");
    state = tactical::initial_special_abilities(profiles); probe = SpecialProbe{};
    state.slots[0].next_service_frame = 100; state.slots[1].enabled = false;
    expect(tactical::service_special_abilities(profiles, state, context, 99, probe) == 0, "WHE-09: not due means no call");
    expect(tactical::service_special_abilities(profiles, state, context, 900, probe) == 1
        && state.slots[0].next_service_frame == 901 && probe.serviced == std::vector<std::size_t>{0},
        "WHE-09: missed service invokes once and schedules current plus interval; disabled/zero interval skip");
    expect(tactical::service_special_abilities(profiles, state, context, 900, probe) == 0,
        "WHE-09: no second invocation at the same frame");
    for (unsigned exit = 0; exit < 5; ++exit) {
        state = tactical::initial_special_abilities(profiles); probe = SpecialProbe{};
        auto blocked = context;
        if (exit == 0) blocked.owner_exists = false;
        if (exit == 1) blocked.type_exists = false;
        if (exit == 2) blocked.death_clone = true;
        if (exit == 3) blocked.map_editor = true;
        if (exit == 4) for (auto& slot : state.slots) slot.cancelled = true;
        expect(tactical::service_special_abilities(profiles, state, blocked, 900, probe) == 0 && probe.serviced.empty(),
            "WHE-09: absent owner/type, clone, editor and all-cancelled exits");
    }
    state = tactical::initial_special_abilities(profiles); probe = SpecialProbe{};
    state.slots[0].targets = {8, 9, 99}; state.slots[1].despawn_success = true; state.slots[1].targets = {10};
    state.slots[2].enabled = false;
    tactical::delete_special_target(state, 9);
    tactical::delete_special_owner(profiles, state, context.mode, probe);
    expect(state.service_cancelled && state.slots[0].targets.empty() && state.slots[1].targets == std::vector<eawr::sim::EntityId>{10}
        && probe.removed == std::vector<eawr::sim::EntityId>{8} && probe.terminated == std::vector<std::size_t>{0},
        "WHE-12: target deletion forgets IDs; owner deletion removes live effects and skips disabled/successful-despawn handlers");
    expect(tactical::service_special_abilities(profiles, state, context, 901, probe) == 0, "WHE-12: deleted owner cancels service");
    state = tactical::initial_special_abilities(profiles); probe = SpecialProbe{}; probe.mode_ok = false;
    tactical::delete_special_owner(profiles, state, context.mode, probe);
    expect(probe.terminated.empty(), "WHE-12: owner termination requires an appropriate mode");

    // Immutable copied inputs and disjoint owner staging; commit encoded records in owner order.
    const std::vector inputs(64, tactical::initial_special_abilities(profiles));
    std::vector<std::uint8_t> baseline;
    std::vector<std::uint8_t> session_baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers, eawr::platform::ThreadWorkerAdapter::Dispatch::always_pool);
        auto staged = inputs;
        std::vector<std::size_t> calls(inputs.size());
        expect(static_cast<bool>(executor.execute_phase("nested-special-handlers", 16, [&](const std::size_t partition) {
            for (auto owner = partition; owner < staged.size(); owner += 16) {
                SpecialProbe local;
                auto local_context = context; local_context.owner = owner + 1;
                calls[owner] = tactical::service_special_abilities(profiles, staged[owner], local_context, 900, local);
                calls[owner] += tactical::activate_special_abilities(profiles, staged[owner], Style::user_input, local_context, false, local);
                if (!local.context_valid || !local.schedule_valid) calls[owner] = 0;
            }
        })), "nested handler partitioned phase succeeds");
        std::vector<std::uint8_t> bytes;
        for (const auto& owner : staged) tactical::append_special_abilities(bytes, owner);
        expect(std::all_of(calls.begin(), calls.end(), [](const auto count) { return count == 4; }),
            "nested handler work is bounded by two due and three declared activation slots per owner");
        if (workers == 1) baseline = bytes;
        else expect(bytes == baseline, "nested handler state is identical at 1/2/4/8 workers");
        auto table = abilities({1}); table.profiles.front().special = profiles;
        table.autofire_defaults = {1};
        table.profiles.front().abilities.front().supports_autofire = true;
        auto created = tactical::TacticalSession::create(setup(), {}, durability(), motion(), std::nullopt, {}, {}, table);
        expect(static_cast<bool>(created), "nested metadata session validates");
        if (!created) continue;
        auto world = std::move(created).value();
        const auto combined = world.ability_state(1);
        expect(combined && combined->slots.front().autofire && combined->special.slots.size() == 3,
            "AB-45 and WHE-09: creation initializes autofire and nested slots together");
        expect(static_cast<bool>(world.step(executor)), "nested metadata participates in staged session copies");
        const auto session_bytes = world.canonical_state_bytes();
        constexpr std::string_view tag = "SPAB";
        expect(std::search(session_bytes.begin(), session_bytes.end(), tag.begin(), tag.end()) != session_bytes.end()
            && world.ability_state(1)->special.slots.size() == 3, "SPAB binds nested owner state after ordered commit");
        if (workers == 1) session_baseline = session_bytes;
        else expect(session_bytes == session_baseline, "SPAB session state is identical at 1/2/4/8 workers");
    }
}


void test_barrage_proxy_and_override() {
    tactical::AbilityProfile barrage;
    barrage.kind = tactical::AbilityKind::barrage;
    barrage.expiration_frames = 300;
    barrage.recharge_frames = 1200;
    barrage.modifiers.fire_rate = units(3);
    barrage.fixed_inaccuracy = units(320);
    barrage.target_z_offset = units(-150);
    barrage.barrage_target_type = 77;
    const tactical::AbilityTable ability_data{{unit_of(corvette_type, barrage)}, {1}};
    tactical::CombatTable combat;
    tactical::CombatProfile ship;
    ship.type_id = corvette_type; ship.category_bits = 1;
    tactical::WeaponProfile weapon;
    weapon.range = units(1500); weapon.pulse_count = 5; weapon.pulse_delay_frames = 30;
    tactical::ShotProfile ordinary;
    ordinary.damage = units(5); ordinary.damage_type = 0;
    ordinary.speed = units(7); ordinary.max_travel = units(1500);
    ordinary.energy_per_shot = units(20);
    weapon.shot = ordinary;
    auto override_shot = ordinary;
    override_shot.energy_per_shot = {};
    override_shot.damage = units(9); override_shot.speed = units(12);
    override_shot.blast.damage = units(150); override_shot.blast.radius = units(200);
    override_shot.blast.dropoff = true; override_shot.blast.tiers = 5;
    tactical::FlightProfile flight;
    flight.kind = tactical::FlightKind::rocket; flight.target_radius = true;
    flight.authored_distance = units(3000); flight.curve_distance = units(500); flight.straight_distance = units(500);
    override_shot.flight = flight;
    weapon.barrage_shot = override_shot;
    ship.weapons.push_back(weapon);
    tactical::CombatProfile marker; marker.type_id = 77; marker.category_bits = 1;
    combat.profiles = {ship, marker};
    auto start = setup(); start.units[0].position = at(0, 0);
    const std::vector<tactical::SensorProfile> sensors{{corvette_type, units(2000)}};
    const auto activate = command(0, 1, 1, 1, tactical::AreaAbilityPayload{tactical::AbilityKind::barrage, at(500, 0)});
    for (const auto humans : {0U, 2U, 3U, 4U}) {
      std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto battle = start;
        tactical::EconomyRules money;
        if (humans != 0) {
            money.campaign = true;
            for (const auto owner : {1U, 2U}) {
                tactical::EconomyPlayer account;
                account.player = owner; account.credit_cap = Fixed{}; account.population_cap = 20;
                account.ai = owner == 2; money.players.push_back(account);
            }
            battle.first_free_entity_id = 4;
            battle.campaign.emplace(); battle.campaign->players = money.players;
            battle.controllers.emplace();
            battle.controllers->factions = {{1, tactical::FactionController::humans}, {2, tactical::FactionController::ai}};
            for (std::uint32_t seat = 1; seat <= humans; ++seat)
                battle.controllers->seats.push_back({{seat}, 1, eawr::sim::SeatKind::human, true});
            battle.controllers->seats.push_back({{humans + 1}, 2, eawr::sim::SeatKind::ai, true});
            for (auto& unit : battle.units) {
                unit.control = tactical::UnitControl::mobile;
                unit.controller_seat = {unit.owner == 1 ? humans : humans + 1};
            }
        }
        auto created = tactical::TacticalSession::create(battle, sensors, durability(), motion(), std::nullopt,
            combat, {}, ability_data, money);
        expect(static_cast<bool>(created), "WAD-38: barrage session binds");
        if (!created) return;
        auto session = std::move(created).value();
        const auto issue = [&](tactical::PlayerCommand input) {
            if (humans != 0) { input.origin = tactical::CommandOrigin::seat; input.issuing_seat = {humans}; }
            expect(static_cast<bool>(session.submit(input)), "WAD-38: point command submits");
        };
        issue(activate);
        issue(command(2, 1, 2, 1, tactical::AreaAbilityPayload{tactical::AbilityKind::barrage, at(700, 0)}));
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        std::optional<tactical::TacticalSession> restored;
        std::size_t override_fired = 0;
        for (std::uint64_t tick = 0; tick < 305; ++tick) {
            auto stepped = session.step(executor);
            expect(static_cast<bool>(stepped), "WAD-38: barrage step succeeds");
            if (!stepped) return;
            hashes.push_back(stepped.value().state_sha256);
            if (restored) {
                const auto resumed = restored->step(executor);
                expect(resumed && resumed.value().state_sha256 == stepped.value().state_sha256
                    && resumed.value().snapshot->canonical_bytes() == stepped.value().snapshot->canonical_bytes(),
                    "P3/WAD-38: co-op checkpoint continues exactly through barrage expiry");
            }
            if (humans != 0 && tick == 5) {
                auto state = battle; state.units = session.units();
                const auto runtime_marker = std::find_if(state.units.begin(), state.units.end(), [](const auto& unit) { return unit.barrage_source == 1; });
                expect(runtime_marker != state.units.end() && runtime_marker->control == tactical::UnitControl::none
                    && runtime_marker->controller_seat.value == 0 && tactical::validate_controllers(state),
                    "P3/WAD-38: enemy-owned artificial marker has an explicit controller-free invariant");
                if (runtime_marker != state.units.end()) {
                    const auto index = static_cast<std::size_t>(runtime_marker - state.units.begin());
                    auto invalid = state; invalid.units[index].controller_seat = {humans + 1};
                    invalid.units[index].control = tactical::UnitControl::mobile;
                    expect(!tactical::validate_controllers(invalid), "P3/WAD-38: a proxy cannot claim an enemy command seat");
                    invalid = state; invalid.units[index].owner = 1;
                    expect(!tactical::validate_controllers(invalid), "P3/WAD-38: a proxy must retain its hostile owner/source relation");
                    invalid = state; invalid.units[index].barrage_source = invalid.units[index].entity_id;
                    expect(!tactical::validate_controllers(invalid), "P3/WAD-38: a proxy cannot identify itself as its source");
                }
                const auto saved = session.save_checkpoint_state();
                auto fresh = tactical::TacticalSession::from_replay(session.record(), sensors, durability(), motion(),
                    std::nullopt, combat, {}, ability_data, money);
                expect(saved && fresh, "P3/WAD-38: mid-barrage checkpoint factory creates");
                if (saved && fresh) {
                    const auto loaded = fresh.value().load_checkpoint_state(saved.value());
                    expect(static_cast<bool>(loaded), "P3/WAD-38: controller-free proxy restores mid-barrage");
                    if (!loaded) { std::cerr << loaded.error().message << '\n'; return; }
                    const auto recaptured = fresh.value().save_checkpoint_state();
                    expect(recaptured && recaptured.value() == saved.value(), "P3/WAD-38: artificial marker checkpoint round-trips exactly");
                    restored.emplace(std::move(fresh).value());
                }
            }
            if (tick == 0 || tick == 2) {
                const auto units_now = session.units();
                const auto proxy = std::find_if(units_now.begin(), units_now.end(),
                    [](const tactical::UnitState& unit) { return unit.barrage_source == 1; });
                expect(proxy != units_now.end() && proxy->owner == 2 && proxy->position == at(500, 0, -150),
                    "WAD-38: enemy proxy retains Z offset; repeated activation does not replace it");
                expect(units_now.size() == start.units.size() + 1, "WAD-38: one live proxy");
                expect(proxy == units_now.end() || !session.durability_state(proxy->entity_id),
                    "WAD-38: immune marker has no damageable hull");
            }
            for (const auto& event : stepped.value().snapshot->combat_events()) {
                if (event.kind != tactical::CombatEventKind::weapon_fired || event.shooter != 1) continue;
                ++override_fired;
                expect(event.outcome == tactical::fired_barrage_shot, "WAD-38: override event uses ordinary fire");
                expect(std::abs(event.aim.x.raw() - units(500).raw()) <= units(320).raw()
                    && std::abs(event.aim.y.raw()) <= units(320).raw()
                    && std::abs(event.aim.z.raw() - units(-150).raw()) <= units(320).raw(),
                    "WAD-38: fixed scatter bounds are independent of travel range");
            }
            for (const auto& shot : stepped.value().snapshot->projectiles()) {
                expect(shot.damage == units(9) && shot.speed == units(12)
                    && shot.blast.damage == units(150) && shot.blast.radius == units(200)
                    && shot.blast.dropoff && shot.blast.tiers == 5 && shot.flight
                    && shot.flight->profile.authored_distance == units(3000),
                    "WAD-38: override keeps inherited area budget and separate authored flight distance");
            }
        }
        expect(override_fired > 0, "WAD-38: override uses its zero energy cost instead of the ordinary shot's cost");
        const auto state = session.ability_state(1);
        expect(state && !state->slots[0].active && state->slots[0].target == 0
            && state->slots[0].ready_tick == 1500, "WAD-38: expiry clears proxy/override and starts full recharge");
        expect(session.units().size() == start.units.size(), "WAD-38: expired proxy is removed");
        if (baseline.empty()) baseline = hashes;
        else expect(hashes == baseline, "WAD-38: proxy/override hashes match worker counts");
        auto encoded = tactical::write_replay(session.record());
        auto parsed = encoded ? tactical::parse_replay(encoded.value())
            : eawr::core::Result<tactical::TacticalReplay>::failure({});
        expect(parsed && parsed.value() == session.record(), "WAD-38: point commands round-trip without changing entity-target codec");
        if (parsed) {
            auto playback = tactical::TacticalSession::from_replay(parsed.value(), sensors, durability(), motion(),
                std::nullopt, combat, {}, ability_data, money);
            expect(static_cast<bool>(playback), "WAD-38: retained point replay binds");
            if (playback) {
                std::vector<std::string> replay_hashes;
                while (playback.value().completed_tick() < parsed.value().final_tick_count) {
                    const auto frame = playback.value().step(executor);
                    expect(static_cast<bool>(frame), "WAD-38: point replay step succeeds");
                    if (!frame) break;
                    replay_hashes.push_back(frame.value().state_sha256);
                }
        expect(replay_hashes == hashes, "WAD-38: recorded point activation/expiry reproduces every hash");
            }
        }
    }
    }
    {
        auto costly = combat;
        costly.profiles[0].weapons[0].shot->energy_per_shot = {};
        costly.profiles[0].weapons[0].barrage_shot->energy_per_shot = units(20);
        auto blocked = tactical::TacticalSession::create(start, sensors, durability(), motion(), std::nullopt,
            costly, {}, ability_data);
        expect(static_cast<bool>(blocked), "WAD-38: costly override session binds");
        if (blocked) {
            expect(static_cast<bool>(blocked.value().submit(activate)), "WAD-38: costly override activates");
            const eawr::platform::ThreadWorkerAdapter executor(1);
            for (std::uint64_t frame = 0; frame < 10; ++frame) {
                const auto stepped = blocked.value().step(executor);
                expect(static_cast<bool>(stepped), "WAD-38: costly override step succeeds");
                if (!stepped) break;
                expect(std::none_of(stepped.value().snapshot->combat_events().begin(),
                    stepped.value().snapshot->combat_events().end(), [](const tactical::CombatEvent& event) {
                        return event.shooter == 1 && event.kind == tactical::CombatEventKind::weapon_fired;
                    }), "WAD-38: a free ordinary shot cannot bypass the selected override's energy cost");
            }
        }
    }
    auto created = tactical::TacticalSession::create(start, sensors, durability(), motion(), std::nullopt,
        combat, {}, ability_data);
    if (!created) return;
    auto session = std::move(created).value();
    expect(static_cast<bool>(session.submit(command(0, 1, 1, 1,
        tactical::AreaAbilityPayload{tactical::AbilityKind::barrage, at(9000, 0)}))), "WAD-38: fogged command submits");
    const eawr::platform::ThreadWorkerAdapter executor(1);
    auto rejected = session.step(executor);
    expect(rejected && rejected.value().snapshot->events()[0].reason == tactical::RejectReason::invalid_position
        && session.units().size() == start.units.size(), "WAD-38: fogged point creates no proxy");
    expect(static_cast<bool>(session.submit(command(1, 1, 2, 1,
        tactical::AreaAbilityPayload{tactical::AbilityKind::barrage, at(500, 0)}))), "WAD-38: visible point submits");
    expect(static_cast<bool>(session.submit(command(2, 1, 3, 1,
        tactical::AbilityPayload{tactical::AbilityKind::barrage, tactical::AbilityAction::deactivate}))),
        "WAD-38: cancellation submits");
    expect(static_cast<bool>(session.step(executor)) && static_cast<bool>(session.step(executor)),
        "WAD-38: activation/cancellation step");
    const auto canceled = session.ability_state(1);
    expect(canceled && !canceled->slots[0].active && canceled->slots[0].target == 0
        && session.units().size() == start.units.size(), "WAD-38: cancellation removes proxy without a dangling override");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto mortal = tactical::TacticalSession::create(start, sensors, durability(), motion(), std::nullopt,
            combat, {}, ability_data);
        expect(static_cast<bool>(mortal), "WAD-38: source-death session binds");
        if (!mortal) continue;
        expect(static_cast<bool>(mortal.value().submit(activate)), "WAD-38: source activates before death");
        expect(static_cast<bool>(mortal.value().submit(command(1, 1, 2, 1,
            tactical::DamagePayload{units(10000)}))), "WAD-38: lethal source damage submits");
        const eawr::platform::ThreadWorkerAdapter death_executor(workers);
        expect(static_cast<bool>(mortal.value().step(death_executor))
            && static_cast<bool>(mortal.value().step(death_executor)), "WAD-38: lethal source damage steps");
        const auto survivors = mortal.value().units();
        expect(std::none_of(survivors.begin(), survivors.end(), [](const tactical::UnitState& unit) {
            return unit.entity_id == 1 || unit.barrage_source == 1;
        }), "WAD-38: source death removes its target proxy in the same ordered commit");
    }
}


// WFP-02 (#10210): a ping naming a game-object type (a mod's deployable pad) creates one owned object at the point.
// It is no projectile: it is a live unit that outlives the ping's first flight service. The stock ping keeps its
// projectile path (test_squadron_reveal_ping, test_cluster_bomb_and_reveal_ping).
void test_ping_creates_game_object() {
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        tactical::TacticalSetup initial;
        initial.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
        initial.units = {{2, xwing_type, 1, at(0, 0), math::identity_quat(), {}}};
        tactical::AbilityProfile ability;
        ability.kind = tactical::AbilityKind::fow_reveal_ping;
        ability.recharge_frames = 900;
        ability.spawned_object_type = station_type;
        tactical::AbilityTable table; table.profiles = {unit_of(xwing_type, ability)};
        expect(static_cast<bool>(tactical::validate_abilities(table)), "WFP-02: a game-object ping validates");
        auto health = hangar_durability(); health.damage = durability().damage;
        auto created = tactical::TacticalSession::create(initial, {}, health, hangar_motion(), std::nullopt, {}, {}, table);
        expect(static_cast<bool>(created), "WFP-02: game-object ping session creates");
        if (!created) { std::cerr << created.error().message << '\n'; continue; }
        auto world = std::move(created).value();
        const tactical::AbilityPayload ping{tactical::AbilityKind::fow_reveal_ping,
            tactical::AbilityAction::activate, 0, tactical::no_hardpoint, at(300, 0)};
        expect(static_cast<bool>(world.submit(command(0, 1, 0, 2, ping))), "WFP-02: ping queues");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (unsigned frame = 0; frame < 60; ++frame) {
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "WFP-02: game-object ping steps");
            if (!step) { std::cerr << "frame " << frame << ": " << step.error().message << '\n'; break; }
            hashes.push_back(step.value().state_sha256);
            expect(world.projectiles().empty(), "WFP-02: a game-object ping launches no projectile");
            if (frame == 0) expect(world.ability_state(2)->slots[0].ready_tick == 900, "WFP-02: the ping starts its recharge");
        }
        const auto live = world.units();
        const auto object = std::find_if(live.begin(), live.end(), [](const tactical::UnitState& unit) {
            return unit.type_id == station_type; });
        expect(live.size() == 2 && object != live.end() && object->owner == 1 && object->position == at(300, 0),
            "WFP-02: one owned object of the named type lives at the clicked point after its first flight service");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "WFP-02: game-object ping hashes equal on 1/2/4/8 workers");
    }
}

// WSD-14: a SELF_DESTRUCT naming a unit creates it for the dying unit's owner on its point (a mod's build-pad dummy),
// and the created object, which has no health, launches its squadrons and ends by its own countdown; they stay.
void test_self_destruct_creates_unit() {
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        tactical::TacticalSetup initial;
        initial.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
        initial.units = {{2, plain_type, 1, at(40, 50), math::identity_quat(), {}}};
        tactical::AbilityProfile ability;
        ability.kind = tactical::AbilityKind::self_destruct;
        ability.active_by_default = true;
        ability.expiration_frames = 1;
        ability.spawned_object_type = station_type;
        auto ending = ability;
        ending.expiration_frames = 300;
        ending.spawned_object_type = 0;
        ending.unresolved_spawn = std::string{};
        tactical::AbilityTable table; table.profiles = {unit_of(plain_type, ability), unit_of(station_type, ending)};
        std::sort(table.profiles.begin(), table.profiles.end(),
            [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
        expect(static_cast<bool>(tactical::validate_abilities(table)), "WSD-14: a self destruct naming a unit validates");
        auto health = hangar_durability(); health.damage = durability().damage;
        std::erase_if(health.profiles, [](const auto& profile) { return profile.type_id == station_type; });
        health.profiles.push_back({plain_type, units(1), std::nullopt, false, {}});
        std::sort(health.profiles.begin(), health.profiles.end(),
            [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
        auto created = tactical::TacticalSession::create(initial, {}, health, hangar_motion(), std::nullopt, {}, {}, table);
        expect(static_cast<bool>(created), "WSD-14: session creates");
        if (!created) { std::cerr << created.error().message << '\n'; continue; }
        auto world = std::move(created).value();
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        const auto count = [&](const tactical::TypeId type) {
            const auto live = world.units();
            return std::count_if(live.begin(), live.end(), [&](const tactical::UnitState& unit) {
                return unit.type_id == type && unit.owner == 1; });
        };
        for (unsigned frame = 0; frame < 450; ++frame) {
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "WSD-14: the session steps");
            if (!step) { std::cerr << "frame " << frame << ": " << step.error().message << '\n'; break; }
            hashes.push_back(step.value().state_sha256);
            if (frame != 10) continue;
            const auto live = world.units();
            expect(live.size() == 1 && live.front().type_id == station_type && live.front().owner == 1
                && live.front().position == at(40, 50), "WSD-14: the named unit replaces its creator");
        }
        expect(count(station_type) == 0, "WSD-14: the created object without health ends by its own countdown");
        expect(count(xwing_type) == 2, "WSD-14: the squadron it launched stays");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "WSD-14: hashes equal on 1/2/4/8 workers");
    }
}

void test_squadron_reveal_ping() {
    for (const bool blocked : {false, true}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            tactical::TacticalSetup initial;
            initial.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
            initial.units = {{2, xwing_type, 1, at(0, 0), math::identity_quat(), {}},
                {3, xwing_type, 1, at(-10, 10), math::identity_quat(), {}},
                {10, xwing_squadron, 1, at(0, 0), math::identity_quat(), {}}};
            initial.squadrons = {{10, {2, 3}}};
            tactical::AbilityProfile ability;
            ability.kind = tactical::AbilityKind::fow_reveal_ping;
            ability.recharge_frames = 900;
            ability.spawned = tactical::SpawnedAbilityProfile{};
            ability.spawned->type = 99;
            ability.spawned->damage_type = 0;
            ability.spawned->shield_damage = false;
            ability.spawned->reveal_range = units(1000);
            ability.spawned->hitpoint_damage = false;
            tactical::AbilityTable table; table.profiles = {unit_of(xwing_type, ability)};
            if (!blocked && workers == 1) {
                auto no_reveal = table;
                no_reveal.profiles.front().abilities.front().spawned->reveal_range.reset();
                expect(static_cast<bool>(tactical::validate_abilities(no_reveal)),
                    "WFP-02: an authored spawned object without REVEAL does not refuse the ability table");
            }
            auto health = hangar_durability(); health.damage = durability().damage;
            for (auto& profile : health.profiles) { profile.armor_type = 0; profile.shield_armor_type = 0; }
            tactical::FogRules fog; fog.map_left = units(-2000); fog.map_top = units(2000);
            fog.cell_size = units(100); fog.cells_wide = 80; fog.cells_tall = 40;
            fog.service_period = 16; fog.ramp_down_step = 21;
            tactical::CombatTable combat;
            tactical::CombatProfile box; box.type_id = xwing_type;
            box.collision = tactical::CollisionBox{at(-1, -1, -1), at(1, 1, 1)};
            combat.profiles = {box};
            auto created = tactical::TacticalSession::create(initial, {}, health, hangar_motion(), fog, combat, {}, table);
            expect(static_cast<bool>(created), "AB-15/WFP: squadron ping session creates");
            if (!created) { std::cerr << created.error().message << '\n'; continue; }
            auto world = std::move(created).value();
            const tactical::AbilityPayload ping{tactical::AbilityKind::fow_reveal_ping,
                tactical::AbilityAction::activate, 0, tactical::no_hardpoint, at(3000, 0)};
            expect(static_cast<bool>(world.submit(command(0, 1, 0, blocked ? 2 : 10, ping))), "AB-15/WFP: first ping queues");
            expect(static_cast<bool>(world.submit(command(1, 1, 1, 10, ping))), "AB-15/WFP: squadron repeat queues");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            for (unsigned frame = 0; frame < 211; ++frame) {
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "AB-15/WFP: squadron ping steps");
                if (!step) { std::cerr << "frame " << frame << ": " << step.error().message << '\n'; break; }
                hashes.push_back(step.value().state_sha256);
                if (frame == 0) {
                    expect(world.projectiles().size() == (blocked ? 1U : 2U), "AB-15/WFP: one ping per acting craft");
                    expect(world.ability_state(2)->slots[0].ready_tick == 900
                        && world.ability_state(3)->slots[0].ready_tick == (blocked ? 0U : 900U),
                        "AB-15/WFP: recharge belongs to acting craft, not container");
                    expect(world.fog_cells()->revealed(0, at(3000, 0)) && !world.fog_cells()->revealed(1, at(3000, 0)),
                        "WFP-01/02: squadron point reveals only to its owner");
                }
                if (frame == 1) {
                    expect(!step.value().diagnostics.empty(), "AB-15/WFP: any unready holder rejects the whole squadron");
                    expect(world.ability_state(3)->slots[0].ready_tick == (blocked ? 0U : 900U),
                        "AB-15/WFP: rejected squadron cannot partially recharge or spawn");
                    const auto terminals = std::count_if(step.value().snapshot->combat_events().begin(),
                        step.value().snapshot->combat_events().end(), [](const auto& event) {
                            return event.kind == tactical::CombatEventKind::projectile_expired && event.aim == at(3000, 0);
                        });
                    expect(terminals == (blocked ? 1 : 2), "WFP-03/WPJ-35: each craft ping publishes one point terminal");
                }
                if (frame >= 1) expect(world.projectiles().empty(), "WFP-03: squadron pings expire at first flight service");
                expect(world.fog_cells()->revealed(0, at(3000, 0)) == (frame < 209), "V-15: overlapping craft reveals regrow normally");
            }
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "AB-15/WFP: squadron ping hashes equal on 1/2/4/8 workers");
            const auto bytes = tactical::write_replay(world.record());
            const auto parsed = bytes ? tactical::parse_replay(bytes.value()) : eawr::core::Result<tactical::TacticalReplay>::failure({});
            expect(parsed && parsed.value() == world.record(), "AB-15/WFP: squadron point replay round-trips");
        }
    }
}


void test_cluster_bomb_and_reveal_ping() {
    using K = tactical::AbilityKind;
    for (const auto kind : {K::cluster_bomb, K::fow_reveal_ping}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto initial = setup();
            initial.units = {{1, plain_type, 1, at(0, 0), math::identity_quat(), {}}};
            tactical::AbilityProfile ability;
            ability.kind = kind; ability.recharge_frames = kind == K::cluster_bomb ? 1500 : 900;
            ability.supports_autofire = kind == K::cluster_bomb;
            ability.spawned = tactical::SpawnedAbilityProfile{};
            auto& spawn = *ability.spawned;
            spawn.type = 99; spawn.damage_type = 0; spawn.shield_damage = false;
            if (kind == K::cluster_bomb) {
                spawn.ring_count = 12; spawn.countdown_frames = 45; spawn.speed = units(12); spawn.max_travel = units(1000);
                spawn.blast.damage = units(150); spawn.blast.radius = units(150);
            } else {
                spawn.reveal_range = units(1000); spawn.hitpoint_damage = false;
                // WFP-03: stock motionless, zero-distance profile has no authored lifetime.
            }
            tactical::AbilityTable table; table.profiles = {unit_of(plain_type, ability)};
            tactical::FogRules fog; fog.map_left = units(-2000); fog.map_top = units(2000);
            fog.cell_size = units(100); fog.cells_wide = 80; fog.cells_tall = 40;
            fog.service_period = kind == K::fow_reveal_ping ? 16 : 1;
            fog.ramp_down_step = kind == K::fow_reveal_ping ? 21 : 238;
            tactical::CombatTable combat;
            tactical::CombatProfile collision; collision.type_id = plain_type;
            collision.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
            combat.profiles = {collision};
            auto created = tactical::TacticalSession::create(initial, {}, durability(), {}, fog, combat, {}, table);
            expect(static_cast<bool>(created), "WCB/WFP: session creates");
            if (!created) continue;
            auto world = std::move(created).value();
            tactical::AbilityPayload input{kind, tactical::AbilityAction::activate};
            if (kind == K::fow_reveal_ping) input.position = at(3000, 0);
            expect(static_cast<bool>(world.submit(command(0, 1, 0, 1, input))), "WCB/WFP: activation queues");
            expect(static_cast<bool>(world.submit(command(1, 1, 1, 1, input))), "WCB/WFP: recharge use queues");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            for (unsigned frame = 0; frame < (kind == K::fow_reveal_ping ? 211U : 47U); ++frame) {
                const auto stepped = world.step(executor);
                expect(static_cast<bool>(stepped), "WCB/WFP: step succeeds");
                if (!stepped) { std::cerr << stepped.error().message << '\n'; break; }
                hashes.push_back(stepped.value().state_sha256);
                if (frame == 0) {
                    const auto projectiles = world.projectiles();
                    expect(projectiles.size() == (kind == K::cluster_bomb ? 12U : 1U), "WCB/WFP: exact spawn count");
                    expect(world.ability_state(1)->slots[0].ready_tick == ability.recharge_frames
                        && !world.ability_state(1)->slots[0].active, "WCB/WFP: instant use starts full recharge");
                    if (kind == K::cluster_bomb && projectiles.size() == 12) {
                        for (std::size_t i = 0; i < projectiles.size(); ++i) {
                            expect(projectiles[i].id == i + 1 && projectiles[i].position == at(0, 0), "WCB-02: ordered launch at ship");
                            expect(projectiles[i].yaw == units(static_cast<std::int64_t>(i) * 30), "WCB-02: twelve 30-degree headings");
                        }
                    } else if (kind == K::fow_reveal_ping) {
                        expect(world.fog_cells()->revealed(0, at(3000, 0)), "WFP-01/02: unlimited click reveals for owner");
                        expect(!world.fog_cells()->revealed(1, at(3000, 0)), "WFP-01: enemy receives no reveal");
                        expect(!world.fog_cells()->revealed(0, at(4500, 0)), "WFP-01: reveal uses projectile radius");
                    }
                }
                if (frame == 1) {
                    expect(std::any_of(stepped.value().snapshot->events().begin(), stepped.value().snapshot->events().end(),
                        [](const auto& event) { return event.kind == tactical::EventKind::order_rejected; }), "WCB/WFP: recharge rejects repeat");
                    if (kind == K::cluster_bomb) expect(!world.projectiles().empty() && world.projectiles().front().position != at(0, 0), "WCB-02: bombs really fly");
                    else {
                        expect(world.projectiles().empty(), "WFP-03: stock ping expires on its first flight service");
                        const auto terminals = std::count_if(stepped.value().snapshot->combat_events().begin(), stepped.value().snapshot->combat_events().end(),
                            [](const auto& event) { return event.kind == tactical::CombatEventKind::projectile_expired
                                && event.aim == at(3000, 0); });
                        expect(terminals == 1, "WFP-03/WPJ-35: ping publishes one lifetime terminal at the clicked point");
                    }
                }
                if (kind == K::cluster_bomb && frame == 44) {
                    expect(world.projectiles().size() == 12, "WCB-02: bombs wait 45 frames before countdown detonation");
                }
                if (kind == K::cluster_bomb && frame == 45) expect(world.projectiles().empty(), "WCB-02: countdown detonates ring");
                if (kind == K::fow_reveal_ping && frame >= 1) {
                    expect(world.projectiles().empty(), "WFP-03: ping never returns after expiry");
                    // V-15: player 1's expiry-frame service precedes source release.
                    // First decay at 17 gives 238; the thirteenth at 209 gives 0.
                    expect(world.fog_cells()->revealed(0, at(3000, 0)) == (frame < 209),
                        "WFP-03/V-15: stock cadence keeps the released area revealed for 208 ticks");
                }
            }
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "WCB/WFP: 1/2/4/8 workers equal");
            const auto encoded = tactical::write_replay(world.record());
            const auto parsed = encoded ? tactical::parse_replay(encoded.value())
                : eawr::core::Result<tactical::TacticalReplay>::failure({});
            expect(parsed && parsed.value() == world.record(), "WCB/WFP: new kinds and position commands round-trip");
            if (parsed) {
                auto replay = tactical::TacticalSession::from_replay(parsed.value(), {}, durability(), {}, fog, combat, {}, table);
                expect(static_cast<bool>(replay), "WCB/WFP: replay binds");
                if (replay) {
                    std::vector<std::string> replay_hashes;
                    while (replay.value().completed_tick() < parsed.value().final_tick_count) {
                        const auto step = replay.value().step(executor);
                        if (!step) break;
                        replay_hashes.push_back(step.value().state_sha256);
                    }
                    expect(replay_hashes == hashes, "WCB/WFP: replay reproduces projectile and fog state");
                }
            }
        }
    }
}


// FSC-45/46: the previous sample, strict clock admission, and human state transition.
void test_mc30_object_script() {
    using K = tactical::AbilityKind;
    for (const bool human : {false, true}) for (const bool control : {false, true}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto initial = setup();
            initial.units = {{30, plain_type, 1, at(0, 0), math::identity_quat(), {}},
                {31, frigate_type, 2, at(200, 0), math::identity_quat(), {}},
                {32, frigate_type, 2, at(200, 100), math::identity_quat(), {}},
                {33, frigate_type, 2, at(200, -100), math::identity_quat(), {}}};
            if (!human) initial.units.resize(2);
            tactical::AbilityProfile ability;
            ability.kind = K::cluster_bomb; ability.recharge_frames = 1500; ability.supports_autofire = true;
            ability.spawned = tactical::SpawnedAbilityProfile{};
            auto& spawn = *ability.spawned;
            spawn.type = 99; spawn.ring_count = 12; spawn.countdown_frames = 45;
            spawn.speed = units(12); spawn.max_travel = units(1000);
            auto profile = unit_of(plain_type, ability); profile.mc30_script = true;
            tactical::AbilityTable table; table.profiles = {profile};
            table.combat_ratings = {{frigate_type, units(control && !human ? 999 : 1000)}};
            if (human) table.humans = {1};
            tactical::CombatTable combat;
            for (const auto type : {frigate_type, plain_type}) {
                tactical::CombatProfile collision; collision.type_id = type;
                collision.collision = tactical::CollisionBox{at(-1, -1, -1), at(1, 1, 1)};
                combat.profiles.push_back(collision);
            }
            auto movement = motion();
            for (auto& row : movement.profiles) {
                row.max_speed = units(100); row.acceleration = units(100); row.deceleration = units(100);
                row.rate_of_turn = units(360);
            }
            auto created = tactical::TacticalSession::create(initial, {}, durability(), movement, std::nullopt, combat, {}, table);
            expect(static_cast<bool>(created), "FSC-45/46: MC30 script session creates");
            if (!created) continue;
            auto world = std::move(created).value();
            if (human) {
                expect(static_cast<bool>(world.submit(command(30, 1, 0, 30,
                    tactical::AbilityPayload{K::cluster_bomb, tactical::AbilityAction::autofire_on}))), "FSC-46: arm before due turn");
                if (control) expect(static_cast<bool>(world.submit(command(32, 1, 1, 30,
                    tactical::AbilityPayload{K::cluster_bomb, tactical::AbilityAction::autofire_off}))), "FSC-46: disarm before next due turn");
            } else {
                expect(static_cast<bool>(world.submit(command(1, 2, 0, 31, tactical::MovePayload{at(2000, 0)}))),
                    "FSC-45: sampled enemy leaves before due update");
            }
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            for (unsigned frame = 0; frame < 64; ++frame) {
                const auto stepped = world.step(executor);
                expect(static_cast<bool>(stepped), "FSC-45/46: step succeeds");
                if (!stepped) break;
                hashes.push_back(stepped.value().state_sha256);
                const auto state = world.ability_state(30);
                expect(state && state->mc30_script, "FC-57: first pump initializes hashed script");
                if (!state || !state->mc30_script) break;
                const auto& script = *state->mc30_script;
                if (frame == 0) expect(state->slots[0].ready_tick == 0 && script.nearby == (human ? 3U : 1U),
                    "FD-47: first empty update does not fire; wrapper builds sample");
                if (frame == 30) expect(script.last_service == 0 && state->slots[0].ready_tick == 0,
                    "FSC-45: exactly one second skips and retains previous sample");
                if (frame == 31) {
                    expect(script.last_service > (std::int64_t{1} << 28), "FC-57: frame 31 admits update");
                    expect(state->slots[0].ready_tick == (!human && !control ? 1531U : 0U),
                        "FSC-45/46: old AI threat fires; arming clears human sample");
                    expect(world.projectiles().size() == (!human && !control ? 12U : 0U),
                        "FD-47: twelve bombs created directly in the admitted turn");
                    expect(script.nearby == (human ? 3U : 0U), "FD-47: new wrapper sample follows update");
                    if (!human && !control) for (const auto& projectile : world.projectiles())
                        expect(projectile.position == at(0, 0), "FD-47: creation precedes first flight service");
                }
                if (frame == 32) {
                    expect(script.last_service > (std::int64_t{1} << 28) && script.last_service < (std::int64_t{2} << 28),
                        "FC-57: one frame since last service skips");
                    if (!human && !control) expect(!world.projectiles().empty() && world.projectiles().front().position != at(0, 0),
                        "FD-47: record next-frame first projectile flight separately");
                }
                if (frame == 32 && human && control) expect(script.armed && script.nearby == 3 && !state->slots[0].autofire,
                    "FSC-46: disarming on an unadmitted frame retains the script sample and state");
                // FC-57: rounding makes this interval 30 frames; it is not a fixed 31-frame deadline.
                if (frame == 61 && human) {
                    expect(state->slots[0].ready_tick == (control ? 0U : 1561U), "FSC-46: staying armed uses retained count; disarming avoids use");
                    expect(world.projectiles().size() == (control ? 0U : 12U), "FSC-46: direct human activation at next due pump");
                }
            }
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "FSC-45/46: 1/2/4/8 worker hashes equal");
            auto playback = tactical::TacticalSession::from_replay(world.record(), {}, durability(), movement, std::nullopt, combat, {}, table);
            expect(static_cast<bool>(playback), "MSCR: object-script replay creates");
            if (playback) {
                std::vector<std::string> replay_hashes;
                while (playback.value().completed_tick() < world.completed_tick()) {
                    const auto step = playback.value().step(executor);
                    if (!step) break;
                    replay_hashes.push_back(step.value().state_sha256);
                }
                expect(replay_hashes == hashes, "MSCR: retained samples and stamps replay exactly");
            }
        }
    }
}


void test_mc30_proximity_sample() {
    using K = tactical::AbilityKind;
    // FC-58: lower distance uses promoted position; two collected craft count once.
    for (const bool squadron : {false, true}) for (const auto distance : {149, 150, 501, 502}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto initial = setup();
            initial.units = {{30, plain_type, 1, at(0, 0), math::identity_quat(), {}},
                {31, squadron ? xwing_squadron : frigate_type, 2, at(distance, 0), math::identity_quat(), {}}};
            auto movement = motion();
            auto health = durability();
            tactical::CombatTable combat;
            tactical::CombatProfile box; box.type_id = squadron ? xwing_type : frigate_type;
            box.collision = tactical::CollisionBox{at(-1, -1, -1), at(1, 1, 1)};
            combat.profiles = {box};
            if (squadron) {
                initial.units.push_back({32, xwing_type, 2, at(200, 0), math::identity_quat(), {}});
                initial.units.push_back({33, xwing_type, 2, at(200, 0), math::identity_quat(), {}});
                initial.squadrons = {{31, {32, 33}}};
                movement.squadrons = hangar_motion().squadrons;
                movement.squadrons.spawners.clear();
                // Keep the craft positions where the test stages them; only the collection and promotion matter.
                for (auto& craft : movement.squadrons.craft) { craft.min_speed = {}; craft.max_speed = units(1); }
                const auto extra = hangar_durability();
                for (const auto& row : extra.profiles) if (row.type_id == xwing_type) health.profiles.push_back(row);
                std::sort(health.profiles.begin(), health.profiles.end(), [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
            }
            tactical::AbilityProfile ability; ability.kind = K::cluster_bomb; ability.recharge_frames = 1500;
            ability.spawned = tactical::SpawnedAbilityProfile{};
            ability.spawned->type = 99; ability.spawned->ring_count = 12; ability.spawned->countdown_frames = 45;
            ability.spawned->speed = units(12);
            auto profile = unit_of(plain_type, ability); profile.mc30_script = true;
            tactical::AbilityTable table; table.profiles = {profile};
            table.combat_ratings = {{squadron ? xwing_squadron : frigate_type, units(1000)}};
            auto created = tactical::TacticalSession::create(initial, {}, health, movement, std::nullopt, combat, {}, table);
            expect(static_cast<bool>(created), "FC-58: proximity session creates");
            if (!created) continue;
            auto world = std::move(created).value();
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "FC-58: sample step succeeds");
            if (!step) continue;
            const auto state = world.ability_state(30);
            const bool eligible = distance >= 150 && (squadron || distance <= 501);
            expect(state && state->mc30_script && state->mc30_script->nearby == (eligible ? 1U : 0U)
                && state->mc30_script->threat == units(eligible ? 1000 : 0),
                "FC-58: exclude below 150, include exactly 150/bounds, deduplicate and rate promoted parent");
            if (reference.empty()) reference.push_back(step.value().state_sha256);
            else expect(reference.front() == step.value().state_sha256, "FC-58: promoted samples equal on 1/2/4/8 workers");
        }
    }
}


static void controller_delayed_spawn_attribution() {
    constexpr tactical::TypeId team_type = 40, craft_type = 41, droid_type = 42;
    for (const auto humans : {2U, 3U, 4U}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto initial = setup();
            initial.units = {{10, team_type, 1, at(0, 0)}, {11, craft_type, 1, at(0, 0)},
                {20, team_type, 1, at(0, 2000)}, {21, craft_type, 1, at(0, 2000)},
                {30, plain_type, 2, at(4000, 4000)}};
            initial.squadrons = {{10, {11}}, {20, {21}}};
            initial.first_free_entity_id = 31;
            tactical::EconomyRules money; money.campaign = true;
            for (const auto owner : {1U, 2U}) {
                tactical::EconomyPlayer account;
                account.player = owner; account.credit_cap = Fixed{}; account.population_cap = 20;
                account.ai = owner == 2; money.players.push_back(account);
            }
            initial.campaign.emplace(); initial.campaign->players = money.players;
            initial.controllers.emplace();
            initial.controllers->factions = {{1, tactical::FactionController::humans}, {2, tactical::FactionController::ai}};
            for (std::uint32_t seat = 1; seat <= humans; ++seat)
                initial.controllers->seats.push_back({{seat}, 1, eawr::sim::SeatKind::human, true});
            initial.controllers->seats.push_back({{humans + 1}, 2, eawr::sim::SeatKind::ai, true});
            for (auto& unit : initial.units) {
                unit.control = tactical::UnitControl::mobile;
                unit.controller_seat = {unit.owner == 1 ? humans : humans + 1};
            }
            auto health = durability();
            for (const auto type : {team_type, craft_type, droid_type}) {
                tactical::DurabilityProfile profile;
                profile.type_id = type; profile.max_hull = units(20);
                health.profiles.push_back(profile);
            }
            auto movement = motion();
            tactical::CraftProfile craft;
            craft.type_id = craft_type; craft.max_speed = units(3); craft.min_speed = units(2);
            craft.rate_of_turn = units(6); craft.lift = units(6); craft.thrust = units(1);
            craft.roll_rate = units(3); craft.bank_angle = units(70); craft.strafe_distance = units(500);
            movement.squadrons.craft = {craft};
            movement.squadrons.squadrons = {{team_type, {craft_type}, {at(0, 0)}, units(1000), units(200), units(300), units(25)}};
            tactical::AbilityProfile buzz;
            buzz.kind = tactical::AbilityKind::buzz_droids; buzz.recharge_frames = 60;
            buzz.buzz = tactical::BuzzDroidsProfile{droid_type, units(5), units(400), units(300), units(50),
                units(5), units(1), units(20), 1000, 2, 0};
            tactical::AbilityTable abilities; abilities.profiles = {unit_of(team_type, buzz)};
            auto made = tactical::TacticalSession::create(initial, {}, health, movement, std::nullopt, {}, {}, abilities, money);
            expect(static_cast<bool>(made), "P3: delayed ability output fixture creates for 2/3/4 humans");
            if (!made) continue;
            auto world = std::move(made).value();
            tactical::AbilityPayload request{tactical::AbilityKind::buzz_droids, tactical::AbilityAction::activate};
            request.position = at(500, 0);
            auto accepted = command(0, 1, 0, 10, request);
            accepted.origin = tactical::CommandOrigin::seat; accepted.issuing_seat = {humans};
            expect(static_cast<bool>(world.submit(accepted)), "P3: authenticated out-of-range request submits");
            request.position = at(5000, 2000);
            auto cancelled = command(0, 1, 1, 20, request);
            cancelled.origin = tactical::CommandOrigin::seat; cancelled.issuing_seat = {humans};
            expect(static_cast<bool>(world.submit(cancelled)), "P3: separately cancelled request submits");
            tactical::PlayerCommand stop{{1, 1, 2}, {20}, tactical::StopPayload{}};
            stop.origin = tactical::CommandOrigin::seat; stop.issuing_seat = {humans};
            expect(static_cast<bool>(world.submit(stop)), "P3: cancelling order submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::optional<tactical::TacticalSession> restored;
            std::vector<std::string> hashes;
            bool spawned{};
            for (unsigned frame = 0; frame < 120; ++frame) {
                if (workers != 1) world.scramble_storage_for_testing();
                const auto advanced = world.step(executor);
                expect(static_cast<bool>(advanced), "P3: pending ability attribution advances");
                if (!advanced) { std::cerr << advanced.error().message << '\n'; break; }
                hashes.push_back(advanced.value().state_sha256 + advanced.value().snapshot->sha256());
                if (restored) {
                    const auto resumed = restored->step(executor);
                    expect(resumed && resumed.value().state_sha256 == advanced.value().state_sha256
                        && resumed.value().snapshot->canonical_bytes() == advanced.value().snapshot->canonical_bytes(),
                        "P3: pending ability checkpoint equals live after appearance and cancellation");
                }
                if (frame == 0) {
                    const auto holder = world.ability_state(10);
                    expect(holder && holder->pending_buzz_position && holder->pending_buzz_controller.value == humans,
                        "P3: accepted pending request retains the authenticated caller before appearance");
                    const auto saved = world.save_checkpoint_state();
                    auto log = world.record(); const auto pending = world.pending_commands();
                    log.commands.insert(log.commands.end(), pending.begin(), pending.end()); log.final_tick_count = 120;
                    auto fresh = tactical::TacticalSession::from_replay(log, {}, health, movement, std::nullopt, {}, {}, abilities, money);
                    expect(saved && fresh, "P3: delayed request checkpoint factory creates");
                    if (saved && fresh) {
                        const auto loaded = fresh.value().load_checkpoint_state(saved.value());
                        expect(static_cast<bool>(loaded), "P3: pending ability caller loads");
                        if (!loaded) { std::cerr << loaded.error().message << '\n'; break; }
                        const auto recaptured = fresh.value().save_checkpoint_state();
                        expect(recaptured && recaptured.value() == saved.value(), "P3: pending ability caller round-trips exactly");
                        restored.emplace(std::move(fresh).value());
                    }
                }
                if (frame >= 1) {
                    const auto holder = world.ability_state(20);
                    expect(holder && !holder->pending_buzz_position && holder->pending_buzz_controller.value == 0,
                        "P3: cancelling a request retires its pending caller");
                }
                for (const auto& unit : world.units()) if (unit.type_id == droid_type) {
                    spawned = true;
                    expect(unit.control == tactical::UnitControl::mobile && unit.controller_seat.value == humans,
                        "P3: delayed ability output belongs to its retained initiating seat");
                }
            }
            expect(spawned, "P3: pending ability actually creates its attributed output");
            if (reference.empty()) reference = hashes;
            expect(hashes == reference, "P3: pending ability output equals on 1/2/4/8 workers");
        }
    }
}

// #10843, LR11-12/13, WLAB-25/28: TARGETED_INVULNERABILITY and AREA_EFFECT_HEAL are spawned-object abilities in space too. The
// invulnerability object is created at the ally and flags it for the authored frames; the heal object writes hull at once.
void test_space_spawned_object_abilities() {
    using K = tactical::AbilityKind;
    expect(tactical::ability_kind("TARGETED_INVULNERABILITY") == K::targeted_invulnerability
            && tactical::ability_kind("AREA_EFFECT_HEAL") == K::area_effect_heal,
        "#10843: the space kind table names both spawned-object kinds");
    for (const auto kind : {K::targeted_invulnerability, K::area_effect_heal}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto initial = setup();
            initial.units = {{1, plain_type, 1, at(0, 0), math::identity_quat(), {}},
                {2, frigate_type, 2, at(100, 0), math::identity_quat(), {}},
                {3, corvette_type, 1, at(100, 0), math::identity_quat(), {}},
                {4, corvette_type, 1, at(500, 0), math::identity_quat(), {}}};
            auto health = durability();
            for (auto& row : health.profiles) { row.max_shields = {}; row.shield_refresh = {}; }
            tactical::AbilityProfile ability;
            ability.kind = kind; ability.recharge_frames = 20;
            ability.spawned = tactical::SpawnedAbilityProfile{};
            auto& spawned = *ability.spawned;
            spawned.type = 0x1122334455667788ULL; spawned.damage_type = 0;
            if (kind == K::targeted_invulnerability) {
                spawned.invulnerability.on_detonation = true; spawned.invulnerability.duration_frames = 4;
                spawned.invulnerability.max_targets = 1; spawned.invulnerability.categories = 2;
                spawned.invulnerability.status_type = 0x77; spawned.invulnerability.status_frames = 9;
            } else {
                spawned.heal.on_detonation = true; spawned.heal.radius = units(120);
                spawned.heal.health_increase = units(5); spawned.heal.categories = 2;
                spawned.heal.status_type = 0x77; spawned.heal.status_frames = 9;
            }
            tactical::AbilityTable table; table.profiles = {unit_of(plain_type, ability)};
            tactical::CombatTable combat;
            for (const auto type : {corvette_type, frigate_type, plain_type}) {
                tactical::CombatProfile profile; profile.type_id = type; profile.category_bits = 2;
                profile.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
                combat.profiles.push_back(profile);
            }
            auto created = tactical::TacticalSession::create(initial,
                std::vector<tactical::SensorProfile>{{corvette_type, units(1000)}, {frigate_type, units(1000)}, {plain_type, units(1000)}},
                health, {}, std::nullopt, combat, {}, table);
            expect(static_cast<bool>(created), "#10843: spawned-object fixture creates");
            if (!created) continue;
            auto world = std::move(created).value();
            tactical::AbilityPayload input{kind, tactical::AbilityAction::activate};
            if (kind == K::targeted_invulnerability) input.target = 3;
            // Unit 3 (and the far unit 4) lose hull first, so the heal has something to restore.
            expect(static_cast<bool>(world.submit(command(0, 1, 0, 3, tactical::DamagePayload{units(20), tactical::hull_target}))),
                "#10843: setup damage to the ally");
            expect(static_cast<bool>(world.submit(command(0, 1, 1, 4, tactical::DamagePayload{units(20), tactical::hull_target}))),
                "#10843: setup damage to the far unit");
            expect(static_cast<bool>(world.submit(command(2, 1, 2, 1, input))), "#10843: the ability command submits");
            // An enemy target is refused for the friendly-only kind; for the heal this probe lands inside its recharge.
            tactical::AbilityPayload refused = input;
            if (kind == K::targeted_invulnerability) refused.target = 2;
            expect(static_cast<bool>(world.submit(command(10, 1, 3, 1, refused))), "#10843: the probe command submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            const auto full = health.profiles.front().max_hull;
            Fixed damaged_before{}, damaged_far{};
            bool flagged_seen = false, flag_released = false;
            std::map<eawr::sim::EntityId, unsigned> status_frames_seen; // published status particle entries per recipient
            for (unsigned frame = 0; frame < 40; ++frame) {
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "#10843: step succeeds");
                if (!step) break;
                hashes.push_back(step.value().state_sha256);
                for (const auto& delivery : step.value().snapshot->ability_spawns())
                    for (const auto& recipient : delivery.recipients)
                        if ((recipient.expires & tactical::status_particle_entry) != 0) ++status_frames_seen[recipient.target];
                const auto checkpoint = world.save_checkpoint_state();
                const bool flagged = checkpoint && !checkpoint.value().empty() && checkpoint.value()[0] == 40;
                if (frame == 1) { damaged_before = world.durability_state(3)->hull; damaged_far = world.durability_state(4)->hull; }
                if (kind == K::targeted_invulnerability) {
                    flagged_seen = flagged_seen || flagged;
                    if (flagged_seen && !flagged) flag_released = true;
                    if (frame == 2) {
                        const auto spawns = step.value().snapshot->ability_spawns();
                        expect(spawns.size() == 1 && spawns.front().position == at(100, 0)
                                && spawns.front().recipients == std::vector<tactical::WeakenRecipient>{{3, 0}},
                            "WLAB-25: the object is created at the target with it as the original target");
                    }
                }
            }
            expect(damaged_before.raw() < full.raw() && damaged_far.raw() < full.raw(), "#10843: the setup damage landed");
            if (kind == K::targeted_invulnerability)
                expect(flagged_seen && flag_released, "LR11-12: the ally is flagged for the object's frames, then released");
            else {
                expect(world.durability_state(3)->hull.raw() == damaged_before.raw() + units(5).raw(),
                    "LR11-13: a damaged ally in radius gains the authored health");
                expect(world.durability_state(4)->hull == damaged_far,
                    "LR11-13: an ally outside the radius is not healed");
            }
            expect(status_frames_seen.contains(3) && status_frames_seen[3] == 9 && !status_frames_seen.contains(4)
                    && !status_frames_seen.contains(2),
                "#10843: each recipient keeps its status particle for the particle's lifetime, others get none");
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "#10843: spawned-object abilities hash equal on 1/2/4/8 workers");
        }
    }
}

// #10843: two casts on one ally add their frames (Add_Invulnerability_Frames), so the second is not lost.
void test_overlapping_invulnerability() {
    using K = tactical::AbilityKind;
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        std::array<unsigned, 2> flagged_frames{};
        std::vector<std::string> hashes;
        for (const unsigned casts : {1U, 2U}) {
            auto initial = setup();
            initial.units = {{1, plain_type, 1, at(0, 0), math::identity_quat(), {}},
                {2, plain_type, 1, at(0, 100), math::identity_quat(), {}},
                {3, corvette_type, 1, at(100, 0), math::identity_quat(), {}}};
            tactical::AbilityProfile ability;
            ability.kind = K::targeted_invulnerability; ability.recharge_frames = 100;
            ability.spawned = tactical::SpawnedAbilityProfile{};
            ability.spawned->type = 0x1122334455667788ULL;
            ability.spawned->invulnerability.on_detonation = true;
            ability.spawned->invulnerability.duration_frames = 6;
            ability.spawned->invulnerability.max_targets = 1;
            tactical::AbilityTable table; table.profiles = {unit_of(plain_type, ability)};
            tactical::CombatTable combat;
            for (const auto type : {corvette_type, plain_type}) {
                tactical::CombatProfile profile; profile.type_id = type; profile.category_bits = 2;
                profile.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
                combat.profiles.push_back(profile);
            }
            auto created = tactical::TacticalSession::create(initial,
                std::vector<tactical::SensorProfile>{{corvette_type, units(1000)}, {plain_type, units(1000)}},
                durability(), {}, std::nullopt, combat, {}, table);
            expect(static_cast<bool>(created), "#10843: overlap fixture creates");
            if (!created) continue;
            auto world = std::move(created).value();
            tactical::AbilityPayload input{K::targeted_invulnerability, tactical::AbilityAction::activate};
            input.target = 3;
            expect(static_cast<bool>(world.submit(command(0, 1, 0, 1, input))), "#10843: the first cast submits");
            if (casts == 2) expect(static_cast<bool>(world.submit(command(3, 1, 1, 2, input))), "#10843: the second cast submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            for (unsigned frame = 0; frame < 30; ++frame) {
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "#10843: overlap step succeeds");
                if (!step) break;
                hashes.push_back(step.value().state_sha256);
                const auto checkpoint = world.save_checkpoint_state();
                if (checkpoint && !checkpoint.value().empty() && checkpoint.value()[0] == 40) ++flagged_frames[casts - 1];
            }
        }
        expect(flagged_frames[0] > 0 && flagged_frames[1] == flagged_frames[0] + 6,
            "LR11-12: the second cast's frames are added to the running countdown");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "#10843: overlapping invulnerability hashes equal on 1/2/4/8 workers");
    }
}

void test_spawned_hero_abilities() {
    controller_delayed_spawn_attribution();
    using K = tactical::AbilityKind;
    for (const auto kind : {K::harmonic_bomb, K::weaken_enemy, K::cluster_bomb, K::fow_reveal_ping}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto initial = setup();
            initial.units = {{1, plain_type, 1, at(0, 0), math::identity_quat(), {}}};
            tactical::AbilityProfile missing;
            missing.kind = kind; missing.recharge_frames = 20; missing.unresolved_spawn = "Missing_Object";
            auto holder = unit_of(plain_type, missing);
            holder.abilities.push_back(turbo());
            tactical::AbilityTable table; table.profiles = {holder};
            auto created = tactical::TacticalSession::create(initial, {}, durability(), {}, std::nullopt, {}, {}, table);
            expect(static_cast<bool>(created), "WHE-61: null-spawn session binds");
            if (!created) continue;
            auto world = std::move(created).value();
            tactical::AbilityPayload input{kind, tactical::AbilityAction::activate};
            if (kind == K::weaken_enemy || kind == K::fow_reveal_ping) input.position = at(0, 0);
            expect(static_cast<bool>(world.submit(command(0, 1, 0, 1, input))), "WHE-61: null-spawn command submits");
            expect(static_cast<bool>(world.submit(command(1, 1, 1, 1, input))), "WHE-61: cooldown probe submits");
            expect(static_cast<bool>(world.submit(command(1, 1, 2, 1,
                tactical::AbilityPayload{K::turbo, tactical::AbilityAction::activate}))), "WHE-61: sibling submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            for (unsigned tick = 0; tick < 3; ++tick) {
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "WHE-61: null-spawn tick succeeds");
                if (!step) break;
                hashes.push_back(step.value().state_sha256);
                expect(step.value().snapshot->ability_spawns().empty(), "WHE-61: null spawn creates no object");
                const auto state = world.ability_state(1);
                expect(state && state->slots.front().started_tick == 0 && state->slots.front().ready_tick == 20,
                    "WHE-61: ordinary recharge survives missing spawn");
                if (tick == 1) expect(state && state->slots[1].active, "WHE-61: sibling ability still works");
                const auto rejects = std::count_if(step.value().snapshot->events().begin(), step.value().snapshot->events().end(), [](const auto& event) {
                    return event.kind == tactical::EventKind::order_rejected;
                });
                expect(rejects == (tick == 1 ? 1 : 0), "WHE-61: success then ordinary cooldown rejection");
            }
            const auto checkpoint = world.save_checkpoint_state();
            auto restored = tactical::TacticalSession::from_replay(world.record(), {}, durability(), {}, std::nullopt, {}, {}, table);
            expect(checkpoint && restored, "WHE-61: null-spawn checkpoint fixture binds the same content");
            if (checkpoint && restored) {
                expect(static_cast<bool>(restored.value().load_checkpoint_state(checkpoint.value())),
                    "WHE-61: null-spawn slots restore without a legacy reader");
                const auto saved = restored.value().save_checkpoint_state();
                expect(saved && saved.value() == checkpoint.value(), "WHE-61: checkpoint state round-trips exactly");
                const auto a = world.step(executor), b = restored.value().step(executor);
                expect(a && b && a.value().state_sha256 == b.value().state_sha256,
                    "WHE-61: checkpoint continuation preserves recharge and sibling state");
            }
            const auto record = world.record();
            const auto encoded = tactical::write_replay(record);
            const auto parsed = encoded ? tactical::parse_replay(encoded.value())
                : eawr::core::Result<tactical::TacticalReplay>::failure({});
            expect(parsed && parsed.value() == record, "WHE-61: null-spawn command record round-trips");
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "WHE-61: null-spawn commands match on 1/2/4/8 workers");
        }
    }

    for (const auto reduction : {"0.2", "-0.15", "0", "-1.5", "1.5"})
    for (const auto kind : {K::harmonic_bomb, K::weaken_enemy}) for (const bool zero : {false, true}) {
        if (kind == K::harmonic_bomb && std::string_view(reduction) != "0.2") continue;
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto initial = setup();
            initial.units = {{1, plain_type, 1, at(0, 0), math::identity_quat(), {}},
                {2, frigate_type, 2, at(100, 0), math::identity_quat(), {}},
                {3, corvette_type, 1, at(100, 0), math::identity_quat(), {}}};
            auto health = durability();
            for (auto& row : health.profiles) { row.max_shields = {}; row.shield_refresh = {}; }
            tactical::AbilityProfile ordinary;
            ordinary.kind = kind; ordinary.recharge_frames = 20;
            ordinary.spawned = tactical::SpawnedAbilityProfile{};
            auto& spawned = *ordinary.spawned;
            spawned.type = 0x1122334455667788ULL; spawned.damage_type = 0;
            spawned.countdown_frames = kind == K::harmonic_bomb ? 3 : 0;
            spawned.reach = units(300);
            if (kind == K::harmonic_bomb) { spawned.blast.damage = units(50); spawned.blast.radius = units(120); spawned.blast.max_delay = {}; }
            else {
                spawned.weaken.on_detonation = true; spawned.weaken.radius = units(120);
                spawned.weaken.duration_frames = 3; spawned.weaken.categories = 2;
                spawned.weaken.take_damage_increase = decimal("0.5");
                spawned.weaken.cause_damage_reduction = decimal(reduction);
            }
            tactical::AbilityTable table; table.profiles = {unit_of(plain_type, ordinary)};
            tactical::CombatTable combat;
            for (const auto type : {corvette_type, frigate_type, plain_type}) {
                tactical::CombatProfile profile; profile.type_id = type; profile.category_bits = 2;
                profile.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
                if (type == frigate_type) {
                    profile.max_attack_distance = units(300);
                    tactical::WeaponProfile weapon; weapon.range = units(300); weapon.pulse_count = 1;
                    weapon.opportunity_when_idle = true; weapon.opportunity_when_targeting = true;
                    weapon.cone_width = units(360); weapon.cone_height = units(160);
                    weapon.shot = tactical::ShotProfile{units(1), 0, units(1), units(300), true, true, {}};
                    profile.weapons = {weapon};
                }
                combat.profiles.push_back(profile);
            }
            auto created = tactical::TacticalSession::create(initial,
                std::vector<tactical::SensorProfile>{{corvette_type, units(1000)}, {frigate_type, units(1000)}, {plain_type, units(1000)}},
                health, {}, std::nullopt, combat, {}, table);
            expect(static_cast<bool>(created), "spawned hero fixture creates");
            if (!created) continue;
            auto world = std::move(created).value();
            tactical::AbilityPayload input{kind, tactical::AbilityAction::activate};
            if (kind == K::weaken_enemy) input.position = zero ? math::Vec3{} : at(100, 0);
            // The spawn waits for the frigate's first scan (FC-06), so the frigate fires while the weaken holds it.
            constexpr unsigned lead = first_scan_done;
            expect(static_cast<bool>(world.submit(command(lead, 1, 0, 1, input))), "spawn input accepted");
            expect(static_cast<bool>(world.submit(command(lead + 1, 1, 1, 1, input))), "cooldown input queues for rejection");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            bool adjusted_shot = false;
            std::uint64_t spawned_projectile = 0;
            for (unsigned tick = 0; tick < lead; ++tick) {
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "spawned hero lead-in step succeeds");
                if (!step) break;
                hashes.push_back(step.value().state_sha256);
            }
            for (unsigned frame = 0; frame < 7; ++frame) {
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "spawned hero step succeeds");
                if (!step) { std::cerr << step.error().message << '\n'; break; }
                hashes.push_back(step.value().state_sha256);
                const auto spawns = step.value().snapshot->ability_spawns();
                if (frame == 0 && !spawns.empty()) spawned_projectile = spawns.front().id;
                expect(std::none_of(step.value().snapshot->combat_events().begin(),
                    step.value().snapshot->combat_events().end(), [&](const auto& event) {
                        return event.kind == tactical::CombatEventKind::projectile_expired
                            && event.target == spawned_projectile;
                    }), "WHE-62/WAD-07: a stationary ability spawn has only its hero detonation presentation");
                if (frame == 0) expect(spawns.size() == 1 && spawns.front().type == spawned.type
                    && spawns.front().position == (kind == K::harmonic_bomb || zero ? at(0, 0) : at(100, 0))
                    && !world.ability_state(1)->slots[0].active && world.ability_state(1)->slots[0].ready_tick == lead + 20,
                    "instant spawn retains type, position and cooldown without an active slot");
                if (frame == 1) expect(std::any_of(step.value().snapshot->events().begin(), step.value().snapshot->events().end(),
                    [](const auto& event) { return event.kind == tactical::EventKind::order_rejected; }), "recharge rejects another spawn");
                if (kind == K::weaken_enemy && frame == 1) expect(spawns.size() == 1 && spawns.front().detonated
                    && spawns.front().recipients == std::vector<tactical::WeakenRecipient>{{2, lead + 4}},
                    "weaken admits the different-owner collidable combat recipient and keeps its expiry");
                for (const auto& projectile : step.value().snapshot->projectiles()) if (projectile.shooter == 2
                    && projectile.source_damage_factor == math::Fixed::from_raw(std::max<std::int64_t>(0,
                        one - decimal(reduction).raw()))) adjusted_shot = true;
                if (frame >= 4) expect(spawns.empty(), "detonated metadata releases after countdown or final recipient expiry");
                if (kind == K::harmonic_bomb && frame == 2) expect(world.durability_state(2)->hull == units(3600), "bomb waits its authored countdown");
                if (kind == K::harmonic_bomb && frame == 3) expect(world.durability_state(2)->hull < units(3600), "bomb countdown delivers ordinary area damage");
            }
            if (kind == K::weaken_enemy) expect(adjusted_shot,
                "WHE-62: timed weaken negates signed reduction in outgoing projectile damage");
            const auto record = world.record();
            const auto encoded = tactical::write_replay(record);
            const auto parsed = encoded ? tactical::parse_replay(encoded.value()) : eawr::core::Result<tactical::TacticalReplay>::failure({});
            expect(parsed && parsed.value() == record, "world-point ability extension round-trips");
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "spawn and timed-status hashes equal on 1/2/4/8 workers");
        }
    }

    // WPCM-02/03: a projectile with a combat modifier puts one timed modifier on each enemy it detonates near.
    // Scenario 0: long modifier; 1: zero blast damage (the query gates on the radius only); 2: short modifier
    // that expires and is applied again; its re-application spacing shows the old expiry was not refreshed.
    // 3: both enemies are script-invulnerable. The shots cost them no hull, but they still receive the modifier.
    for (const unsigned scenario : {0U, 1U, 2U, 3U}) {
        std::vector<std::string> reference;
        const std::uint32_t modifier_frames = scenario == 2 ? 20 : 10000;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto initial = setup();
            initial.units = {{1, plain_type, 1, at(0, 0), math::identity_quat(), {}},
                {2, frigate_type, 2, at(100, 0), math::identity_quat(), {}},
                {3, corvette_type, 1, at(100, 0), math::identity_quat(), {}}};
            auto health = durability();
            for (auto& row : health.profiles) { row.max_shields = {}; row.shield_refresh = {}; }
            tactical::AbilityTable table;
            tactical::CombatTable combat;
            constexpr std::uint32_t key = 0x5a5a1234U;
            for (const auto type : {corvette_type, frigate_type, plain_type}) {
                tactical::CombatProfile profile; profile.type_id = type; profile.category_bits = 2;
                profile.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
                if (type == frigate_type) {
                    profile.max_attack_distance = units(300);
                    tactical::WeaponProfile weapon; weapon.range = units(300); weapon.pulse_count = 1;
                    weapon.opportunity_when_idle = true; weapon.opportunity_when_targeting = true;
                    weapon.cone_width = units(360); weapon.cone_height = units(160);
                    weapon.shot = tactical::ShotProfile{units(1), 0, units(1), units(300), true, true, {}};
                    weapon.shot->blast.damage = scenario == 1 ? math::Fixed{} : units(1);
                    weapon.shot->blast.radius = units(60);
                    weapon.shot->blast.max_delay = {};
                    weapon.shot->combat_mod.enabled = true;
                    weapon.shot->combat_mod.stat = static_cast<std::uint32_t>(tactical::CombatBonusStat::speed);
                    weapon.shot->combat_mod.value = decimal("-0.25");
                    weapon.shot->combat_mod.duration_frames = modifier_frames;
                    weapon.shot->combat_mod.categories = 2;
                    weapon.shot->combat_mod.key = key;
                    profile.weapons = {weapon};
                }
                combat.profiles.push_back(profile);
            }
            auto created = tactical::TacticalSession::create(initial,
                std::vector<tactical::SensorProfile>{{corvette_type, units(1000)}, {frigate_type, units(1000)}, {plain_type, units(1000)}},
                health, {}, std::nullopt, combat, {}, table);
            expect(static_cast<bool>(created), "combat modifier fixture creates");
            if (!created) continue;
            auto world = std::move(created).value();
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            if (scenario == 3) {
                expect(static_cast<bool>(world.submit(command(0, 1, 0, 1, tactical::ScriptInvulnerablePayload{true})))
                    && static_cast<bool>(world.submit(command(0, 1, 1, 3, tactical::ScriptInvulnerablePayload{true}))),
                    "TL-03: both enemies are made invulnerable");
            }
            const auto hull_loss = [&] {
                math::Fixed lost{};
                for (const auto id : {1U, 3U}) {
                    const auto* before = health.find(id == 1 ? plain_type : corvette_type);
                    const auto now = world.durability_state(id);
                    if (before && now) lost = math::Fixed::from_raw(lost.raw() + before->max_hull.raw() - now->hull.raw());
                }
                return lost;
            };
            std::vector<std::string> hashes;
            std::vector<eawr::sim::EntityId> targets;
            std::vector<std::pair<eawr::sim::EntityId, unsigned>> applied;
            std::vector<std::uint8_t> saved_state;
            std::vector<std::uint8_t> flight_state;
            std::vector<std::string> after_save;
            std::vector<std::string> after_flight;
            unsigned flight_frame = 0;
            if (scenario == 0) {
                const auto empty = world.save_checkpoint_state();
                expect(empty && empty.value().size() >= 4 && empty.value()[0] == 38,
                    "combat modifier: empty checkpoint uses the base domain");
                if (empty && empty.value().size() >= 4) {
                    auto tampered = empty.value();
                    tampered[0] += 128;
                    auto victim = tactical::TacticalSession::create(initial,
                        std::vector<tactical::SensorProfile>{{corvette_type, units(1000)}, {frigate_type, units(1000)}, {plain_type, units(1000)}},
                        health, {}, std::nullopt, combat, {}, table);
                    expect(static_cast<bool>(victim), "combat modifier empty-domain fixture creates");
                    if (victim) {
                        const auto refused = victim.value().load_checkpoint_state(tampered);
                        expect(!refused && refused.error().message.find("noncanonical empty combat-modifier domain") != std::string::npos,
                            "combat modifier: empty flagged domain is refused");
                    }
                }
            }
            // The frigate's opportunity fire starts with its first scan (FC-06).
            constexpr unsigned save_frame = first_scan_done + 40;
            const unsigned frame_count = first_scan_done + (scenario == 2 ? 240 : 120);
            for (unsigned frame = 0; frame < frame_count; ++frame) {
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "combat modifier step succeeds");
                if (!step) break;
                hashes.push_back(step.value().state_sha256);
                if (scenario == 0 && frame > save_frame) after_save.push_back(step.value().state_sha256);
                if (scenario == 0 && !flight_state.empty()) after_flight.push_back(step.value().state_sha256);
                if (scenario == 0 && flight_state.empty() && std::any_of(world.projectiles().begin(), world.projectiles().end(),
                    [](const auto& projectile) { return projectile.combat_mod.enabled; })) {
                    expect(targets.empty() && std::none_of(step.value().snapshot->combat_events().begin(),
                        step.value().snapshot->combat_events().end(), [](const auto& event) {
                            return event.kind == tactical::CombatEventKind::combat_modifier_applied;
                        }), "combat modifier projectile is in flight before the effect is applied");
                    const auto saved = world.save_checkpoint_state();
                    expect(saved && saved.value().size() >= 4 && saved.value()[0] == 166
                        && saved.value()[1] == 0 && saved.value()[2] == 0 && saved.value()[3] == 0,
                        "combat modifier projectile selects the +128 checkpoint domain");
                    if (saved) { flight_state = saved.value(); flight_frame = frame; }
                }
                for (const auto& event : step.value().snapshot->combat_events())
                    if (event.kind == tactical::CombatEventKind::combat_modifier_applied) {
                        expect(event.outcome == key, "the event carries the projectile type key");
                        targets.push_back(event.target);
                        applied.emplace_back(event.target, frame);
                    }
                if (scenario == 0 && frame == save_frame) {
                    const auto saved = world.save_checkpoint_state();
                    expect(static_cast<bool>(saved), "combat modifier checkpoints mid-effect");
                    if (saved) saved_state = saved.value();
                }
            }
            if (scenario == 0 && !saved_state.empty()) {
                // Save/load mid-effect: the restored session replays the rest of the run with the same hashes and
                // does not apply a second modifier to a target that still holds one.
                expect(!targets.empty(), "the modifier is live before the checkpoint");
                const auto before_load = targets.size();
                expect(static_cast<bool>(world.load_checkpoint_state(saved_state)), "combat modifier checkpoint restores");
                std::vector<std::string> replayed;
                for (unsigned frame = save_frame + 1; frame < frame_count; ++frame) {
                    const auto step = world.step(executor);
                    expect(static_cast<bool>(step), "combat modifier step after restore succeeds");
                    if (!step) break;
                    replayed.push_back(step.value().state_sha256);
                    for (const auto& event : step.value().snapshot->combat_events())
                        if (event.kind == tactical::CombatEventKind::combat_modifier_applied) targets.push_back(event.target);
                }
                expect(replayed == after_save, "checkpoint mid-effect: same hashes after restore");
                expect(targets.size() == before_load, "checkpoint mid-effect: a live modifier is not applied again");
            }
            if (scenario == 0) {
                expect(!flight_state.empty(), "combat modifier in-flight checkpoint was captured");
                if (!flight_state.empty()) {
                    const auto loaded = world.load_checkpoint_state(flight_state);
                    expect(static_cast<bool>(loaded), "combat modifier in-flight checkpoint restores");
                    if (loaded) {
                        const auto recaptured = world.save_checkpoint_state();
                        expect(recaptured && recaptured.value() == flight_state,
                            "combat modifier in-flight checkpoint preserves canonical bytes");
                        std::vector<std::string> replayed;
                        for (unsigned frame = flight_frame + 1; frame < frame_count; ++frame) {
                            const auto step = world.step(executor);
                            expect(static_cast<bool>(step), "combat modifier step after in-flight restore succeeds");
                            if (!step) break;
                            replayed.push_back(step.value().state_sha256);
                        }
                        expect(replayed == after_flight, "in-flight checkpoint continues with identical hashes");
                    }
                }
            }
            std::sort(targets.begin(), targets.end());
            expect(!targets.empty() && std::all_of(targets.begin(), targets.end(), [](const auto id) { return id == 1 || id == 3; }),
                "WPCM-02: only enemy objects receive the modifier");
            if (scenario == 1) expect(!targets.empty(), "WPCM-02: zero blast damage still applies the modifier");
            // Project reading: WPCM-02 names no exemption for an invulnerable recipient, so there is none here.
            if (scenario == 0) expect(hull_loss().raw() > 0, "the modifier fixture's shots damage an ordinary enemy");
            if (scenario == 3) {
                expect(hull_loss().raw() == 0, "TL-03: the shots cost invulnerable enemies no hull");
                expect(!targets.empty(), "WPCM-02: an invulnerable enemy still receives the modifier");
            }
            if (scenario == 2) {
                // Expiry: the modifier is applied again only after the old one ran out; while it was live a second
                // detonation did not refresh it (WPCM-03: old value and expiry stay).
                std::map<eawr::sim::EntityId, std::vector<unsigned>> per_target;
                for (const auto& [id, frame] : applied) per_target[id].push_back(frame);
                bool reapplied = false;
                for (const auto& [id, frames] : per_target) {
                    for (std::size_t i = 1; i < frames.size(); ++i) {
                        reapplied = true;
                        expect(frames[i] - frames[i - 1] >= modifier_frames, "WPCM-03: a live modifier keeps its expiry");
                    }
                }
                expect(reapplied, "an expired modifier is gone, so the next detonation applies it again");
            } else {
                // WPCM-03: a recipient that already holds the modifier gets neither a second one nor a second particle.
                expect(std::adjacent_find(targets.begin(), targets.end()) == targets.end(),
                    "WPCM-03: one live modifier per target and projectile type");
            }
            const auto record = world.record();
            const auto encoded = tactical::write_replay(record);
            const auto parsed = encoded ? tactical::parse_replay(encoded.value()) : eawr::core::Result<tactical::TacticalReplay>::failure({});
            expect(parsed && parsed.value() == record, "combat modifier run round-trips");
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "combat modifier hashes equal on 1/2/4/8 workers");
        }
    }
}


// WAB-36, WHE-24 (legacy #2997): CONCENTRATE_FIRE admits an enemy attack target, so a player the
// engine plays switches it on with no command; the command path's recruitment runs (the same-owner
// ally near the target gets the attack). The activation is engine-synthesised: no recorded command
// carries a bit-63 sequence, no order event announces it, and a replay re-derives it.
// Scenarios: 0 AI; 1 human disarmed; 2 human armed; 3 CF then beam; 4 beam then CF;
// 5 CF empty-query release then beam; 6 departed issuer without takeover;
// 7 explicitly disabled CF; 8 explicitly disabled beam.
void test_concentrate_autofire() {
    using K = tactical::AbilityKind;
    for (const unsigned scenario : {0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U}) {
        std::vector<std::string> baseline;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto initial = setup();
            initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
                {2, frigate_type, 2, at(100, 0, 100), math::identity_quat(), {}},
                {3, frigate_type, 1, at(150, 50), math::identity_quat(), {}}};
            auto health = durability();
            for (auto& row : health.profiles) { row.max_shields = {}; row.shield_refresh = {}; }
            tactical::AbilityProfile ordinary;
            ordinary.kind = K::concentrate_fire;
            ordinary.effective_radius = units(scenario == 5 ? 1 : 6000);
            ordinary.expiration_frames = 30;
            ordinary.recharge_frames = 60;
            ordinary.supports_autofire = true;
            ordinary.gui_activated_ability_name = "focus";
            tactical::SpecialAbilityProfile nested;
            nested.name = "focus";
            nested.kind = tactical::SpecialAbilityKind::concentrate_fire;
            nested.style = tactical::SpecialActivationStyle::user_input;
            nested.service_interval = 1;
            nested.filter.applicable_categories = 2;
            nested.target_damage_increase = decimal("0.5");
            auto holder = unit_of(corvette_type, ordinary);
            holder.special = {nested};
            if (scenario == 7 || scenario == 8) holder.special.front().initially_enabled = false;
            if ((scenario >= 3 && scenario <= 6) || scenario == 8) {
                tactical::AbilityProfile beam;
                beam.kind = K::tractor_beam;
                beam.recharge_frames = 20;
                beam.gui_activated_ability_name = "tractor";
                holder.abilities.push_back(beam);
                tactical::SpecialAbilityProfile tractor;
                tractor.name = "tractor";
                tractor.kind = tactical::SpecialAbilityKind::tractor_beam;
                tractor.style = tactical::SpecialActivationStyle::user_input;
                tractor.service_interval = 1;
                tractor.beam_max_range = units(300);
                tractor.filter.applicable_categories = 2;
                if (scenario == 8) tractor.initially_enabled = false;
                holder.special.push_back(tractor);
                if (scenario == 4) std::swap(holder.special[0], holder.special[1]);
            }
            tactical::AbilityTable table; table.profiles = {holder};
            if (scenario == 1 || scenario == 2 || scenario >= 9) table.humans = {1};
            tactical::CombatProfile source; source.type_id = corvette_type; source.category_bits = 1;
            tactical::WeaponProfile weapon;
            weapon.range = units(300); weapon.min_recharge_hundredths = 10; weapon.max_recharge_hundredths = 10;
            weapon.cone_width = units(360); weapon.cone_height = units(180);
            weapon.shot = tactical::ShotProfile{units(1), 0, units(1000), units(1000), true, true, {}};
            source.weapons = {weapon}; source.max_attack_distance = units(300);
            tactical::CombatProfile target; target.type_id = frigate_type; target.category_bits = 2;
            target.collision = tactical::CollisionBox{at(-5, -5, -5), at(5, 5, 5)};
            tactical::CombatTable combat; combat.profiles = {source, target};
            const std::vector<tactical::SensorProfile> sensors{{corvette_type, units(1000)}, {frigate_type, units(1000)}};
            const auto movement = motion();
            tactical::EconomyRules money;
            if (scenario >= 9) {
                initial.first_free_entity_id = 4; initial.campaign.emplace();
                initial.controllers = tactical::BattleControllerPolicy{
                    {{{1}, 1, eawr::sim::SeatKind::human, true}, {{2}, 1, eawr::sim::SeatKind::human, true},
                        {{3}, 2, eawr::sim::SeatKind::ai, true}},
                    {{1, tactical::FactionController::humans}, {2, tactical::FactionController::ai}}};
                for (const auto player : {1U, 2U}) {
                    tactical::EconomyPlayer account; account.player = player; account.credit_cap = Fixed{};
                    initial.campaign->players.push_back(account);
                }
                money.campaign = true; money.players = initial.campaign->players;
                for (auto& unit : initial.units) {
                    unit.control = tactical::UnitControl::mobile;
                    unit.controller_seat = {unit.entity_id == 1 ? 1U : unit.entity_id == 2 ? 3U : scenario == 10 ? 1U : 2U};
                }
            }
            auto created = tactical::TacticalSession::create(initial, sensors, health, movement, std::nullopt, combat, {}, table, money);
            expect(static_cast<bool>(created), "WAB-36: concentrate autofire fixture binds");
            if (!created) { std::cerr << created.error().message << '\n'; continue; }
            auto world = std::move(created).value();
            // FC-06: the holder's first target comes with its first scan, which its creation set.
            const auto first_scan = static_cast<unsigned>(world.combat_state(1)->next_scan_frame);
            if (scenario == 2 || scenario >= 9) {
                auto enable = command(0, 1, 0, 1, tactical::AbilityPayload{K::concentrate_fire, tactical::AbilityAction::autofire_on});
                if (scenario >= 9) { enable.origin = tactical::CommandOrigin::seat; enable.issuing_seat = {1}; }
                expect(static_cast<bool>(world.submit(enable)), "WAB-36/ADR-020: the human controller switches autofire on");
            }
            if (scenario >= 9) {
                auto stop = command(0, 1, 1, 3, tactical::StopPayload{});
                stop.origin = tactical::CommandOrigin::seat; stop.issuing_seat = {scenario == 9 ? 2U : 1U};
                expect(static_cast<bool>(world.submit(stop)), "ADR-020: the ally controller installs its own held order");
            }
            if (scenario == 6) expect(static_cast<bool>(world.submit({{first_scan, 1, 0}, {}, tactical::QuitPayload{}})),
                "WAB-36: the holder's issuer leaves without takeover");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            std::optional<unsigned> locked;
            bool announced = false;
            std::optional<unsigned> first_switch;
            std::optional<unsigned> first_target;
            std::optional<tactical::TacticalSession> restored;
            for (unsigned frame = 0; frame < first_scan + (scenario == 6 ? 100U : 8U); ++frame) {
                const auto stepped = world.step(executor);
                expect(static_cast<bool>(stepped), "WAB-36: concentrate autofire tick succeeds");
                if (!stepped) break;
                hashes.push_back(stepped.value().state_sha256);
                for (const auto& event : stepped.value().snapshot->events())
                    announced = announced || (event.sequence & (std::uint64_t{1} << 63)) != 0;
                if (restored) {
                    const auto resumed = restored->step(executor);
                    expect(resumed && resumed.value().state_sha256 == stepped.value().state_sha256,
                        "WAB-36: checkpoint continuation equals uninterrupted holder pass at 1/2/4/8 workers");
                }
                const auto attack_state = world.combat_state(1);
                if (!first_target && attack_state && attack_state->attack_target == 2) first_target = frame;
                const auto state = world.ability_state(1);
                if (scenario >= 3 && scenario <= 6 && state) {
                    const bool focus = state->slots[0].active;
                    const bool beam = state->slots[1].active;
                    if (!first_switch && (focus || beam)) {
                        first_switch = frame;
                        expect(first_target && frame == *first_target,
                            "WAB-36: the command-stage beam or concentrate activation keeps the first eligible tick");
                        expect(focus != beam, "WAB-36: only one handler switches on in the first eligible tick");
                        expect(focus == (scenario == 3 || scenario == 6), "WAB-36: authored order and actual switch-on choose the winner");
                    }
                    if (scenario == 5) expect(!focus, "WHE-24: empty same-owner query releases without consuming the pass");
                    if (scenario == 6) {
                        // WBF-48: quit commits at frame tail; the pass of the quit's tick may activate CF.
                        // Thereafter the ready beam and, later, the recharged CF remain refused.
                        expect(!beam && (!focus || state->slots[0].started_tick == first_scan),
                            "WAB-36: departed issuer cannot switch another handler on after the admitted quit tick");
                        expect(stepped.value().diagnostics.empty(), "WAB-36: departed holder is not requeued with rejected commands");
                    }
                }
                if (scenario == 7 || scenario == 8) {
                    expect(state && std::none_of(state->slots.begin(), state->slots.end(),
                        [](const auto& slot) { return slot.active; }),
                        "WAB-36: explicitly disabled CF and beam never switch on");
                    if (frame >= first_scan)
                        expect(attack_state && attack_state->attack_target == 2,
                            "WAB-36: disabled handlers still have an eligible attack target");
                }
                if (state && state->slots.front().active && !locked) {
                    locked = frame;
                    const auto attack = world.combat_state(1);
                    expect(attack && state->slots.front().target == attack->attack_target && state->slots.front().target == 2,
                        "WAB-36: concentrate fire locks the unit's own attack target");
                    expect(state->concentrate_recruits == (scenario == 9 ? std::vector<eawr::sim::EntityId>{} : std::vector<eawr::sim::EntityId>{3}),
                        "WHE-24/ADR-020: autofire recruits the same-owner ally only within the source controller's scope");
                    const auto live_units = world.units();
                    const auto ally = std::find_if(live_units.begin(), live_units.end(), [](const auto& unit) { return unit.entity_id == 3; });
                    expect(ally != live_units.end() && (scenario == 9 ? ally->order.kind == tactical::OrderKind::stop
                        : ally->order.kind == tactical::OrderKind::attack && ally->order.target == 2),
                        "WHE-24/ADR-020: an automatic batch cannot order another seat's mobile ally");
                }
                if (!restored && state && std::any_of(state->slots.begin(), state->slots.end(),
                        [](const auto& slot) { return slot.active; })) {
                    const auto checkpoint = world.save_checkpoint_state();
                    auto fresh = tactical::TacticalSession::from_replay(world.record(), sensors, health, movement, std::nullopt, combat, {}, table, money);
                    expect(checkpoint && fresh, "WAB-36: checkpoint between passes and fresh session create");
                    if (checkpoint && fresh) {
                        restored.emplace(std::move(fresh).value());
                        expect(static_cast<bool>(restored->load_checkpoint_state(checkpoint.value())),
                            "WAB-36: checkpoint between passes loads");
                        const auto recaptured = restored->save_checkpoint_state();
                        expect(recaptured && recaptured.value() == checkpoint.value(),
                            "WAB-36: checkpoint round-trip preserves canonical bytes");
                    }
                }
            }
            if (scenario == 3 || scenario == 4 || scenario == 5)
                expect(first_switch && restored, "WAB-36: ordered holder fixture exercises a switch and checkpoint continuation");
            expect(!announced, "WAB-36: a synthesised activation announces no order event");
            expect(locked.has_value() == (scenario != 1 && scenario != 5 && scenario != 7 && scenario != 8), scenario == 1
                ? "WAB-36: a human's concentrate fire stays off without autofire"
                : "WAB-36: an armed concentrate fire switches on without a command");
            const auto record = world.record();
            expect(std::none_of(record.commands.begin(), record.commands.end(), [](const auto& entry) {
                return (entry.key.sequence & (std::uint64_t{1} << 63)) != 0;
            }), "WAB-36: no recorded command carries a synthesised (bit-63) sequence");
            expect(std::none_of(record.commands.begin(), record.commands.end(), [](const auto& entry) {
                const auto* ability = std::get_if<tactical::AbilityPayload>(&entry.payload);
                return ability && ability->action == tactical::AbilityAction::activate;
            }), "WAB-36: no activation command is recorded");
            if (baseline.empty()) baseline = hashes;
            else expect(hashes == baseline, "WAB-36: concentrate autofire hashes equal at 1/2/4/8 workers");
            const auto bytes = tactical::write_replay(record);
            const auto parsed = bytes ? tactical::parse_replay(bytes.value()) : eawr::core::Result<tactical::TacticalReplay>::failure({});
            expect(parsed && parsed.value() == record, "WAB-36: the concentrate autofire record round-trips");
            if (parsed) {
                auto replayed = tactical::TacticalSession::from_replay(parsed.value(), sensors, health, movement, std::nullopt, combat, {}, table, money);
                expect(static_cast<bool>(replayed), "WAB-36: concentrate autofire replay binds");
                if (replayed) for (const auto& hash : hashes)
                    expect(replayed.value().step(executor).value().state_sha256 == hash,
                        "WAB-36: the replay re-derives the synthesised activation");
            }
        }
    }
}


void test_script_recharge() {
    // TL-23: Lua Force_Ability_Recharge. The order starts the named ability's recharge at its tick: with frames it lasts that
    // long, authored it lasts the ability's own recharge; a unit without the ability is left alone; the order replays.
    const auto table = abilities({1});
    const auto authored = table.profiles.front().abilities.front().recharge_frames;
    auto created = tactical::TacticalSession::create(setup(), {}, durability(), motion(), std::nullopt, {}, {}, table);
    expect(static_cast<bool>(created), "TL-23: session creates");
    if (!created) return;
    auto session = std::move(created).value();
    const eawr::sim::InlineExecutor executor;
    expect(static_cast<bool>(session.submit(command(0, 1, 0, 1, tactical::ScriptRechargePayload{tactical::AbilityKind::turbo, false, 600}))),
        "TL-23: a recharge with frames submits");
    expect(static_cast<bool>(session.submit(command(0, 1, 1, 2, tactical::ScriptRechargePayload{tactical::AbilityKind::turbo, false, 600}))),
        "TL-23: a recharge for a unit without the ability submits");
    expect(!session.submit(command(0, 1, 2, 1, tactical::ScriptRechargePayload{tactical::AbilityKind::turbo, true, 5})),
        "TL-23: an authored recharge that names frames is refused");
    expect(static_cast<bool>(session.step(executor)), "TL-23: the recharge tick steps");
    const auto first = session.ability_state(1);
    const auto other = session.ability_state(2);
    expect(first && first->slots.front().ready_tick == 600, "TL-23: the recharge lasts the given frames from the order's tick");
    expect(other && other->slots.front().ready_tick == 0, "TL-23: a unit without the ability is left alone");
    expect(static_cast<bool>(session.submit(command(1, 1, 3, 1, tactical::ScriptRechargePayload{tactical::AbilityKind::turbo, true, 0}))),
        "TL-23: an authored recharge submits");
    expect(static_cast<bool>(session.step(executor)), "TL-23: the authored tick steps");
    const auto again = session.ability_state(1);
    expect(again && again->slots.front().ready_tick == 1 + authored, "TL-23: the authored recharge lasts the ability's recharge");
    const auto recorded = session.record();
    const auto bytes = tactical::write_replay(recorded);
    const auto parsed = bytes ? tactical::parse_replay(bytes.value(), "recharge") : eawr::core::Result<tactical::TacticalReplay>::failure(eawr::core::Diagnostic{});
    expect(parsed && parsed.value().commands == recorded.commands, "TL-23: the recharge orders round-trip through the replay");
}

} // namespace ability_tests
