#include "ability_fixtures.hpp"
#include "eawr/sim/tactical/fighters.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ability_tests {

namespace {

[[nodiscard]] tactical::AbilityProfile tartan_power() {
    tactical::AbilityProfile profile;
    profile.kind = tactical::AbilityKind::power_to_weapons;
    profile.expiration_frames = 210;
    profile.recharge_frames = 1800;
    profile.modifiers.speed = decimal("0.5");
    profile.modifiers.shield_regen = units(-25);
    profile.modifiers.energy_regen = units(1);
    profile.modifiers.weapon_delay = decimal("0.2");
    return profile;
}

[[nodiscard]] tactical::AbilityProfile acclamator_power() {
    tactical::AbilityProfile profile;
    profile.kind = tactical::AbilityKind::power_to_weapons;
    profile.expiration_frames = 600;
    profile.recharge_frames = 1800;
    profile.modifiers.weapon_delay = decimal("0.5");
    profile.modifiers.shield_regen = units(-3);
    profile.modifiers.energy_regen = units(1);
    profile.modifiers.speed = decimal("0.5");
    return profile;
}

[[nodiscard]] tactical::AbilityProfile spoiler_lock() {
    tactical::AbilityProfile profile;
    profile.kind = tactical::AbilityKind::spoiler_lock;
    profile.modifiers.weapon_delay = units(3);
    profile.modifiers.shield_regen = units(3);
    profile.modifiers.energy_regen = units(3);
    profile.modifiers.speed = decimal("1.3");
    return profile;
}


// WST-01 to WST-11 (#1887): the Vengeance's STEALTH. One cloaked frigate (player 1) beside an
// enemy corvette that fires at anything it sees; a detector of the enemy's (Target_Stealth_Units)
// comes and goes. Scenario 0 runs the whole interplay, scenario 1 only the time limit.
[[nodiscard]] tactical::AbilityTable stealth_abilities(const std::uint32_t expiration) {
    tactical::AbilityProfile cloak;
    cloak.kind = tactical::AbilityKind::stealth;
    cloak.expiration_frames = expiration;
    cloak.recharge_frames = 90;
    cloak.gui_activated_ability_name = "Stealth_Test";
    tactical::SpecialAbilityProfile handler;
    handler.name = "Stealth_Test";
    handler.kind = tactical::SpecialAbilityKind::stealth;
    handler.style = tactical::SpecialActivationStyle::user_input;
    handler.service_interval = tactical::special_service_interval(tactical::SpecialAbilityKind::stealth);
    handler.stealth_transition = decimal("0.5");
    auto profile = unit_of(frigate_type, cloak);
    profile.special = {handler};
    tactical::AbilityTable table;
    table.profiles = {profile};
    return table;
}


// WST-03/10/11: a team attack must not reinstall member targets after cloak activation.
// Use the Phantom's 80-second duration with two independently armed members.
[[nodiscard]] eawr::core::Result<tactical::TacticalSession> squadron_stealth_fixture(const bool distant = false) {
    auto initial = setup();
    initial.units = {{2, plain_type, 2, at(distant ? 2000 : 300, 0), math::identity_quat(), {}},
        {10, xwing_squadron, 1, {}, math::identity_quat(), {}},
        {11, xwing_type, 1, {}, math::identity_quat(), {}},
        {12, xwing_type, 1, at(0, 10), math::identity_quat(), {}},
        {20, xwing_squadron, 1, at(-20000, 0), math::identity_quat(), {}},
        {21, xwing_type, 1, at(-20000, 0), math::identity_quat(), {}},
        {22, xwing_type, 1, at(-20000, 10), math::identity_quat(), {}}};
    initial.squadrons = {{10, {11, 12}}, {20, {21, 22}}};
    auto movement = hangar_motion();
    movement.squadrons.spawners.clear();
    movement.squadrons.craft.front().min_speed = {};
    movement.squadrons.craft.front().max_speed = units(1);
    tactical::DurabilityTable health;
    health.profiles = {{plain_type, units(1000000), {}, false, {}},
        {xwing_type, units(1000000), {}, false, {}}};
    tactical::WeaponProfile weapon;
    weapon.range = units(distant ? 500 : 10000);
    weapon.min_recharge_hundredths = 10; weapon.max_recharge_hundredths = 10;
    weapon.cone_width = units(360); weapon.cone_height = units(180);
    weapon.shot = tactical::ShotProfile{units(1), 0, units(10000), units(10000), true, true, {}};
    tactical::CombatProfile craft;
    craft.type_id = xwing_type; craft.max_attack_distance = weapon.range;
    craft.collision = tactical::CollisionBox{at(-5, -5, -5), at(5, 5, 5)};
    craft.weapons = {weapon};
    auto enemy = craft; enemy.type_id = plain_type;
    auto team = craft; team.type_id = xwing_squadron; team.weapons.clear();
    tactical::CombatTable combat;
    combat.profiles = {enemy, craft}; combat.unit_ai_types = {xwing_squadron};
    combat.retaliation_team_types = {team};
    auto abilities = stealth_abilities(2400);
    abilities.profiles.front().type_id = xwing_type;
    abilities.profiles.front().abilities.front().recharge_frames = 300;
    abilities.profiles.front().special.front().stealth_transition = decimal("0.8");
    const std::vector<tactical::SensorProfile> sensors{{plain_type, units(10000)}, {xwing_type, units(10000)}};
    return tactical::TacticalSession::create(initial, sensors, health, movement,
        std::nullopt, combat, {}, abilities);
}

} // namespace


void test_names_and_validation() {
    expect(tactical::ability_kind("invulnerability") == tactical::AbilityKind::invulnerability,
        "WHE-22: Falcon mode has an ordinary ability kind");
    expect(tactical::ability_kind("DEFEND") == tactical::AbilityKind::defend, "DEFEND");
    expect(tactical::ability_kind("power_to_weapons") == tactical::AbilityKind::power_to_weapons,
        "the Acclamator's lower-case spelling");
    expect(tactical::ability_kind("Spoiler_Lock") == tactical::AbilityKind::spoiler_lock, "any case");
    expect(tactical::ability_kind("HUNT") == tactical::AbilityKind::hunt, "WAB-50: HUNT is modelled");
    expect(tactical::ability_kind("ION_CANNON_SHOT") == tactical::AbilityKind::ion_cannon_shot,
        "ION_CANNON_SHOT is modelled since #561 (AB-60)");
    expect(tactical::to_string(tactical::AbilityKind::turbo) == "TURBO", "TURBO's name");

    tactical::AbilityTable table;
    table.profiles = {unit_of(7, turbo()), unit_of(9, defend(), true)};
    table.humans = {1};
    expect(static_cast<bool>(tactical::validate_abilities(table)), "an M2-shaped table is valid");
    auto unsorted = table;
    std::swap(unsorted.profiles[0], unsorted.profiles[1]);
    expect(!tactical::validate_abilities(unsorted), "type IDs must increase");
    auto doubled = table;
    doubled.profiles[0].abilities.push_back(turbo());
    expect(!tactical::validate_abilities(doubled), "two abilities of one kind are rejected");
    auto stalled = table;
    stalled.profiles[0].abilities[0].modifiers.speed = Fixed{};
    expect(static_cast<bool>(tactical::validate_abilities(stalled)), "a zero speed multiplier is accepted");
    stalled.profiles[0].abilities[0].modifiers.speed = units(-1);
    expect(!tactical::validate_abilities(stalled), "a negative speed multiplier is rejected");
    auto huge = table;
    huge.profiles[0].abilities[0].modifiers.shield_regen = units(2049);
    expect(!tactical::validate_abilities(huge), "a multiplier beyond the WAB-65 limit is rejected");
    // AB-22/AB-23 (#4868): an interval multiplier of 0 loads; a negative one and a too-large one still do not.
    auto interval_zero = table;
    interval_zero.profiles[0].abilities[0].modifiers.shield_regen_interval = Fixed{};
    interval_zero.profiles[0].abilities[0].modifiers.energy_regen_interval = Fixed{};
    expect(static_cast<bool>(tactical::validate_abilities(interval_zero)), "a zero regen interval multiplier is accepted");
    auto interval_negative = table;
    interval_negative.profiles[0].abilities[0].modifiers.shield_regen_interval = Fixed::from_raw(-1);
    expect(!tactical::validate_abilities(interval_negative), "a negative shield interval multiplier is rejected");
    interval_negative.profiles[0].abilities[0].modifiers.shield_regen_interval = Fixed{};
    interval_negative.profiles[0].abilities[0].modifiers.energy_regen_interval = Fixed::from_raw(-1);
    expect(!tactical::validate_abilities(interval_negative), "a negative energy interval multiplier is rejected");
    auto interval_huge = table;
    interval_huge.profiles[0].abilities[0].modifiers.energy_regen_interval = units(2049);
    expect(!tactical::validate_abilities(interval_huge), "an interval multiplier beyond the WAB-65 limit is rejected");
    expect(tactical::scaled_interval(90, Fixed{}) == 1, "AB-22: a zero interval multiplier floors at one frame");
    // WAB-70 (#4868): the buzz activation range has no ceiling in the debug build; a negative one is still refused.
    tactical::AbilityProfile buzz_ability;
    buzz_ability.kind = tactical::AbilityKind::buzz_droids; buzz_ability.recharge_frames = 60;
    buzz_ability.buzz = tactical::BuzzDroidsProfile{0x2008, units(0), units(500000), units(5000), units(5000),
        units(8), units(1), units(20), 30, 2, 0};
    tactical::AbilityTable buzz_table; buzz_table.profiles = {unit_of(7, buzz_ability)};
    expect(static_cast<bool>(tactical::validate_abilities(buzz_table)), "WAB-70: a 500000 buzz activation range is accepted");
    auto buzz_negative = buzz_table;
    buzz_negative.profiles[0].abilities[0].buzz->max_range = Fixed::from_raw(-1);
    expect(!tactical::validate_abilities(buzz_negative), "WAB-70: a negative buzz maximum range is rejected");
    buzz_negative = buzz_table;
    buzz_negative.profiles[0].abilities[0].buzz->min_range = Fixed::from_raw(-1);
    expect(!tactical::validate_abilities(buzz_negative), "WAB-70: a negative buzz minimum range is rejected");
    buzz_negative = buzz_table;
    buzz_negative.profiles[0].abilities[0].buzz->chase_radius = units(65537);
    expect(!tactical::validate_abilities(buzz_negative), "WAB-70: the chase radius keeps its 65536 bound");
    // WSH-09 (#4868): a negative automatic Heal_Amount is passive damage; it loads, but only within the health bound.
    tactical::SpecialAbilityProfile aura; aura.name = "Passive_Damage"; aura.kind = tactical::SpecialAbilityKind::force_healing;
    aura.style = tactical::SpecialActivationStyle::space_automatic; aura.initially_enabled = true;
    aura.heal_range = units(1000); aura.heal_amount = units(-30); aura.heal_interval_frames = 15;
    auto aura_table = table;
    aura_table.profiles[0].special.push_back(aura);
    expect(static_cast<bool>(tactical::validate_abilities(aura_table)), "WSH-09: a negative heal amount is accepted");
    aura_table.profiles[0].special.back().heal_amount = Fixed::from_raw(-(tactical::max_hit_damage + 1) * Fixed::scale);
    expect(!tactical::validate_abilities(aura_table), "WSH-09: a negative heal amount beyond the health bound is rejected");
    aura_table.profiles[0].special.back().heal_amount = units(-30);
    aura_table.profiles[0].special.back().heal_percent = Fixed::from_raw(-1);
    expect(!tactical::validate_abilities(aura_table), "WSH-09: a negative heal percent stays rejected");
    aura_table.profiles[0].special.back().heal_percent = Fixed::from_raw(Fixed::scale / 10);
    // #5696/#5704: retail adds percent x maximum and amount (WSH-04), so the table check accepts the combination; only a
    // strict ability_table() load refuses it (unit_tables_ability_limits_tests).
    expect(static_cast<bool>(tactical::validate_abilities(aura_table)), "WSH-09: a negative amount with a positive percent is a valid table");
    auto defaults = table;
    defaults.autofire_defaults = {1};
    expect(static_cast<bool>(tactical::validate_abilities(defaults)), "a human creation preference is valid");
    defaults.autofire_defaults = {2};
    expect(!tactical::validate_abilities(defaults), "an AI owner is not a local profile owner");
    defaults.autofire_defaults = {1, 1};
    expect(!tactical::validate_abilities(defaults), "duplicate creation preferences are rejected");
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}};
    expect(!tactical::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, unsorted),
        "a session rejects an invalid ability table");
}


void test_timers() {
    // WGEP-145: campaign entitlement is per owner and per authored ability identity.
    tactical::MarketAbilityPolicy market{{{10, {"Cloak"}}, {20, {"Salvo"}}, {30, {"CLOAK"}}},
        {{1, {10}}, {2, {20}}}};
    auto market_profile = turbo();
    market_profile.market_purchase_required = true;
    market_profile.gui_activated_ability_name = "cloak";
    tactical::AbilityGate campaign_gate;
    campaign_gate.market = &market;
    campaign_gate.market_owner = 1;
    expect(tactical::ability_ready(market_profile, {}, campaign_gate, 0), "market: owner one purchased cloak");
    campaign_gate.market_owner = 2;
    expect(!tactical::ability_ready(market_profile, {}, campaign_gate, 0), "market: owner two has not purchased cloak");
    campaign_gate.market_owner = 3;
    expect(!tactical::ability_ready(market_profile, {}, campaign_gate, 0), "market: absent owner has not purchased cloak");
    campaign_gate.market_owner = 2;
    market_profile.gui_activated_ability_name = "Salvo";
    expect(tactical::ability_ready(market_profile, {}, campaign_gate, 0), "market: second ability is independently purchased");
    market_profile.gui_activated_ability_name = "Unknown";
    expect(tactical::ability_ready(market_profile, {}, campaign_gate, 0), "market: unmatched identity defaults available");
    market_profile.gui_activated_ability_name = "Cloak";
    market.owners[1].purchased.push_back(10);
    expect(tactical::ability_ready(market_profile, {}, campaign_gate, 0), "market: purchase changes availability");
    tactical::UnitAbilityProfile nested;
    tactical::SpecialAbilityProfile handler;
    handler.name = "Cloak";
    handler.market_purchase_required = true;
    nested.special.push_back(handler);
    campaign_gate.market_profile = &nested;
    market_profile.market_purchase_required = false;
    market.owners[1].purchased = {20};
    expect(!tactical::ability_ready(market_profile, {}, campaign_gate, 0), "market: nested handler has its own gate");
    campaign_gate.market_profile = nullptr;
    market_profile.market_purchase_required = true;
    campaign_gate.market = nullptr;
    expect(tactical::ability_ready(market_profile, {}, campaign_gate, 0), "market: skirmish bypasses purchase gate");
    {
        auto battle = setup();
        battle.units[2].type_id = corvette_type;
        battle.first_free_entity_id = 4;
        battle.campaign.emplace();
        for (const auto id : {1U, 2U}) {
            tactical::EconomyPlayer account;
            account.player = id;
            account.credit_cap = Fixed{};
            battle.campaign->players.push_back(account);
        }
        battle.campaign->market_abilities = market;
        auto cloak = turbo();
        cloak.market_purchase_required = true;
        cloak.gui_activated_ability_name = "Cloak";
        auto salvo = tartan_power();
        salvo.market_purchase_required = true;
        salvo.gui_activated_ability_name = "Salvo";
        auto row = unit_of(corvette_type, cloak);
        row.abilities.push_back(salvo);
        tactical::AbilityTable table;
        table.profiles = {row};
        tactical::EconomyRules economy;
        economy.campaign = true;
        economy.players = battle.campaign->players;
        // Owner two's cloak is locked in this battle; owner one's salvo is locked.
        battle.campaign->market_abilities->owners[1].purchased = {20};
        auto made = tactical::TacticalSession::create(battle, {}, durability(), motion(), std::nullopt, {}, {}, table, economy);
        expect(static_cast<bool>(made), "market: campaign tactical session creates");
        if (made) {
            auto world = std::move(made).value();
            expect(world.submit(command(0, 1, 0, 1, tactical::AbilityPayload{cloak.kind, tactical::AbilityAction::activate}))
                && world.submit(command(0, 1, 1, 1, tactical::AbilityPayload{salvo.kind, tactical::AbilityAction::activate}))
                && world.submit(command(0, 2, 0, 3, tactical::AbilityPayload{cloak.kind, tactical::AbilityAction::activate}))
                && world.submit(command(0, 2, 1, 3, tactical::AbilityPayload{salvo.kind, tactical::AbilityAction::activate})),
                "market: both owners' commands submit");
            const eawr::platform::ThreadWorkerAdapter executor(1);
            expect(static_cast<bool>(world.step(executor)), "market: campaign battle advances");
            const auto first = world.ability_state(1);
            const auto second = world.ability_state(3);
            expect(first && second && first->slots[0].active && !first->slots[1].active
                && !second->slots[0].active && second->slots[1].active,
                "market: tactical activation follows each owner's purchase");
        }
        battle.campaign.reset();
        battle.first_free_entity_id.reset();
        economy.campaign = false;
        auto skirmish = tactical::TacticalSession::create(battle, {}, durability(), motion(), std::nullopt, {}, {}, table, economy);
        expect(static_cast<bool>(skirmish), "market: skirmish control creates");
        if (skirmish) {
            auto world = std::move(skirmish).value();
            expect(static_cast<bool>(world.submit(command(0, 2, 0, 3,
                tactical::AbilityPayload{cloak.kind, tactical::AbilityAction::activate}))), "market: skirmish command submits");
            const eawr::platform::ThreadWorkerAdapter executor(1);
            expect(static_cast<bool>(world.step(executor)), "market: skirmish advances");
            const auto state = world.ability_state(3);
            expect(state && state->slots[0].active, "market: skirmish bypasses the purchase gate");
        }
    }
    // AB-11, AB-12: TURBO lasts 600 frames, then recharges for 1500.
    const auto profile = turbo();
    tactical::AbilitySlot slot;
    expect(tactical::ability_ready(profile, slot, open_gate, 0), "a fresh ability is ready");
    const auto on = tactical::activate_ability(profile, slot, open_gate, 100);
    expect(on.changed && on.speed && slot.active && slot.expires_tick == 700, "TURBO switches on until tick 700");
    expect(!tactical::activate_ability(profile, slot, open_gate, 101).changed, "an active ability does not switch on again");
    expect(tactical::ability_ready(profile, slot, open_gate, 101), "an active ability reads as ready (AB-13)");
    tactical::UnitAbilityProfile unit = unit_of(7, profile);
    tactical::AbilityState state;
    state.slots = {slot};
    expect(!tactical::expire_abilities(unit, state, 699).changed && state.slots[0].active, "still on at tick 699");
    const auto expired = tactical::expire_abilities(unit, state, 700);
    expect(expired.changed && expired.speed && !state.slots[0].active && state.slots[0].ready_tick == 2200,
        "it runs out at tick 700 and recharges until tick 2200");
    expect(!tactical::ability_ready(profile, state.slots[0], open_gate, 2199), "recharging at tick 2199");
    expect(tactical::ability_ready(profile, state.slots[0], open_gate, 2200), "ready at tick 2200");

    // AB-12: DEFEND ended early recharges for the share of its 450 frames that ran.
    const auto shield = defend();
    tactical::AbilitySlot early;
    static_cast<void>(tactical::activate_ability(shield, early, open_gate, 1000));
    static_cast<void>(tactical::deactivate_ability(shield, early, 1150, tactical::AbilityEndCause::switched_off));
    expect(early.ready_tick == 1150 + 600, "150 of 450 frames: a third of 1800 (600 frames)");
    tactical::AbilitySlot odd;
    static_cast<void>(tactical::activate_ability(shield, odd, open_gate, 0));
    static_cast<void>(tactical::deactivate_ability(shield, odd, 1, tactical::AbilityEndCause::switched_off));
    expect(odd.ready_tick == 1 + 4, "1 of 450 frames: 1800 / 450 = 4 frames");
    // AB-51: the timer and each explicit end leave their cause and tick; a refused switch-off leaves the last one.
    expect(state.slots[0].ended.cause == tactical::AbilityEndCause::expired && state.slots[0].ended.tick == 700,
        "AB-51: the timer's end reads expired at tick 700");
    expect(odd.ended.cause == tactical::AbilityEndCause::switched_off && odd.ended.tick == 1,
        "AB-51: an early end keeps the caller's cause");
    static_cast<void>(tactical::deactivate_ability(shield, odd, 9, tactical::AbilityEndCause::stunned));
    expect(odd.ended.cause == tactical::AbilityEndCause::switched_off && odd.ended.tick == 1,
        "AB-51: switching off an ability that is off records nothing");
    for (std::uint8_t cause = 0; cause <= static_cast<std::uint8_t>(tactical::AbilityEndCause::unavailable); ++cause)
        expect(tactical::to_string(static_cast<tactical::AbilityEndCause>(cause)) != "unknown", "AB-51: every cause has a name");
    tactical::AbilitySlot instant;
    static_cast<void>(tactical::activate_ability(shield, instant, open_gate, 50));
    static_cast<void>(tactical::deactivate_ability(shield, instant, 50, tactical::AbilityEndCause::switched_off));
    expect(instant.ready_tick == 50, "ended in its first frame: no recharge");

    // SPOILER_LOCK has no time limit and no recharge: a free toggle (the owner's S-foil note).
    const auto foils = spoiler_lock();
    tactical::AbilitySlot lock;
    for (std::uint64_t tick = 10; tick < 20; tick += 2) {
        expect(tactical::activate_ability(foils, lock, open_gate, tick).changed && lock.expires_tick == 0,
            "the S-foils lock at once");
        expect(tactical::deactivate_ability(foils, lock, tick + 1, tactical::AbilityEndCause::switched_off).changed && lock.ready_tick <= tick + 1,
            "and open again at once");
    }

    // AB-14, AB-16: DEFEND needs an online shield outside its depletion effect; TURBO and
    // SPOILER_LOCK need engines.
    tactical::AbilitySlot gated;
    expect(!tactical::ability_ready(shield, gated, {false, true, false, true}, 0), "no shield: no DEFEND");
    expect(!tactical::ability_ready(shield, gated, {true, false, false, true}, 0), "generators lost: no DEFEND");
    expect(!tactical::ability_ready(shield, gated, {true, true, true, true}, 0), "depleted shield: no DEFEND");
    expect(!tactical::ability_ready(profile, gated, {true, true, false, false}, 0), "engines lost: no TURBO");
    expect(!tactical::ability_ready(foils, gated, {true, true, false, false}, 0), "engines lost: no S-foil lock");
    expect(tactical::ability_ready(tartan_power(), gated, {false, false, true, false}, 0), "POWER_TO_WEAPONS has no gate");
}


// WAB-66: the damage abilities (charged blast, shield leech, concentrate fire, weaken, full salvo) each accept a
// factor up to the representation bound on their own, and the hit pipeline saturates every factor product at its
// amount budget. At the limit the profile loads; one raw step beyond it is refused; above the budget the amount caps.
void test_damage_ability_limits() {
    const auto edge = tactical::max_damage_factor_raw;
    expect(edge == (std::int64_t{1} << 21) * one && edge > 64 * one, "WAB-66: the damage factor limit is above the old 64");
    // BLAST: the charged damage multiplier.
    const auto blast = [](const Fixed multiplier) {
        tactical::AbilityProfile ability;
        ability.kind = tactical::AbilityKind::blast;
        ability.gui_activated_ability_name = "charged_guns";
        ability.recharge_frames = 2700;
        ability.recharge_at_activation = true;
        ability.charged_blast = tactical::ChargedBlastProfile{150, multiplier, {}, {}, {}};
        tactical::UnitAbilityProfile profile{9, {ability}, false};
        tactical::SpecialAbilityProfile nested;
        nested.name = "charged_guns"; nested.kind = tactical::SpecialAbilityKind::blast;
        nested.style = tactical::SpecialActivationStyle::user_input; nested.service_interval = 1;
        nested.charged_blast = ability.charged_blast;
        profile.special = {nested};
        return profile;
    };
    expect(static_cast<bool>(tactical::validate_ability_profile(blast(Fixed::from_raw(edge)))), "WAB-66: a BLAST multiplier at the limit validates");
    expect(!tactical::validate_ability_profile(blast(Fixed::from_raw(edge + 1))), "WAB-66: a BLAST multiplier one raw step above the limit is refused");
    // Shield leech: the damage bonus the carrier adds to its own hits.
    const auto leech = [](const Fixed bonus) {
        tactical::AbilityProfile ability;
        ability.kind = tactical::AbilityKind::leech_shields;
        ability.expiration_frames = 4; ability.recharge_frames = 12; ability.recharge_at_activation = true;
        ability.gui_activated_ability_name = "leech";
        tactical::UnitAbilityProfile profile{9, {ability}, false};
        tactical::SpecialAbilityProfile nested;
        nested.kind = tactical::SpecialAbilityKind::leech_shields;
        nested.name = "leech"; nested.style = tactical::SpecialActivationStyle::user_input;
        nested.service_interval = 1; nested.beam_min_range = units(5); nested.beam_max_range = units(300);
        nested.damage_per_frame = units(3); nested.leech_damage_bonus = bonus; nested.leech_duration_frames = 4;
        nested.filter.applicable_categories = 2;
        profile.special = {nested};
        return profile;
    };
    expect(static_cast<bool>(tactical::validate_ability_profile(leech(Fixed::from_raw(edge)))), "WAB-66: a leech bonus at the limit validates");
    expect(!tactical::validate_ability_profile(leech(Fixed::from_raw(edge + 1))), "WAB-66: a leech bonus one raw step above the limit is refused");
    // Concentrate fire: the target contribution is capped where it is applied, so the limit is representation only.
    const auto concentrate = [](const Fixed increase) {
        tactical::AbilityProfile ability;
        ability.kind = tactical::AbilityKind::concentrate_fire;
        ability.recharge_frames = 20; ability.expiration_frames = 100;
        ability.effective_radius = units(6000);
        ability.gui_activated_ability_name = "focus";
        tactical::UnitAbilityProfile profile{9, {ability}, false};
        tactical::SpecialAbilityProfile nested;
        nested.name = "focus"; nested.kind = tactical::SpecialAbilityKind::concentrate_fire;
        nested.style = tactical::SpecialActivationStyle::user_input; nested.service_interval = 1;
        nested.target_damage_increase = increase; nested.filter.applicable_categories = 2;
        profile.special = {nested};
        return profile;
    };
    expect(static_cast<bool>(tactical::validate_ability_profile(concentrate(Fixed::from_raw(edge)))), "WAB-66: a concentrate-fire increase at the limit validates");
    expect(!tactical::validate_ability_profile(concentrate(Fixed::from_raw(edge + 1))), "WAB-66: a concentrate-fire increase one raw step above the limit is refused");
    // Weaken: the victim's cause-damage reduction. A positive value floors at zero (representation bound); a
    // negative one raises damage the carrier cannot see and keeps the 64 ceiling.
    const auto weaken = [](const Fixed reduction) {
        tactical::AbilityProfile ability;
        ability.kind = tactical::AbilityKind::weaken_enemy;
        ability.recharge_frames = 20;
        ability.spawned = tactical::SpawnedAbilityProfile{};
        auto& spawned = *ability.spawned;
        spawned.type = 0x1122334455667788ULL; spawned.damage_type = 0; spawned.reach = units(300);
        spawned.weaken.on_detonation = true; spawned.weaken.radius = units(120);
        spawned.weaken.duration_frames = 3; spawned.weaken.categories = 2;
        spawned.weaken.take_damage_increase = decimal("0.5");
        spawned.weaken.cause_damage_reduction = reduction;
        return tactical::UnitAbilityProfile{9, {ability}, false};
    };
    expect(static_cast<bool>(tactical::validate_ability_profile(weaken(Fixed::from_raw(edge)))), "WAB-66: a weaken reduction at the limit validates");
    expect(!tactical::validate_ability_profile(weaken(Fixed::from_raw(edge + 1))), "WAB-66: a weaken reduction one raw step above the limit is refused");
    expect(static_cast<bool>(tactical::validate_ability_profile(weaken(units(-64)))), "WAB-66: a negative weaken reduction keeps the 64 ceiling");
    expect(!tactical::validate_ability_profile(weaken(units(-65))), "WAB-66: a negative reduction beyond 64 is refused");
    // Full salvo: the weapon's delay factor accepts the ordinary limit; two limit-sized factors saturate the frame count.
    expect(tactical::ability_product(Fixed::from_raw(tactical::max_ability_value_raw), Fixed::from_raw(tactical::max_ability_value_raw)).has_value(),
        "WAB-66: two limit-sized delay factors still multiply inside int64");
    expect(tactical::scaled_weapon_delay(360'000, Fixed::from_raw(std::int64_t{1} << 46), false) == std::numeric_limits<std::uint32_t>::max(),
        "WAB-66: the product of the two largest delay factors saturates the pulse gap instead of wrapping");
    // The hit amount saturates at the pipeline budget: exact below it, capped above it, never an error.
    const auto cap = tactical::max_hit_amount_whole * one;
    expect(tactical::scale_hit_amount(units(1000), units(5)) == units(5000), "WAB-66: below the cap the product is exact");
    expect(tactical::scale_hit_amount(Fixed::from_raw(cap), Fixed::from_raw(one)) == Fixed::from_raw(cap), "WAB-66: an amount at the cap passes unchanged");
    expect(tactical::scale_hit_amount(units(1'000'000), units(5)).raw() == cap, "WAB-66: a blast multiplier on a saturated projectile caps at the budget");
    expect(tactical::scale_hit_amount(units(1'048'576), Fixed::from_raw(edge)).raw() == cap, "WAB-66: the largest hit times the largest damage factor caps, not fails");
    expect(tactical::scale_hit_amount(units(-1'048'576), Fixed::from_raw(edge)).raw() == -cap, "WAB-66: a negative amount keeps its sign when it saturates");
    // Values past the old 64 ceiling stay exact below the cap (the cap is just under 2^21 whole units).
    expect(tactical::max_hit_amount_whole == (std::int64_t{1} << 21) - 1, "WAB-66: the hit cap is 2^21 - 1 whole units");
    expect(tactical::scale_hit_amount(units(10), units(65)) == units(650), "WAB-66: a factor of 65 is exact");
    expect(tactical::scale_hit_amount(units(10), units(1000)) == units(10'000), "WAB-66: a factor of 1000 is exact");
    expect(tactical::scale_hit_amount(units(2000), units(1000)) == units(2'000'000), "WAB-66: a product just below the cap is exact");
    expect(tactical::scale_hit_amount(units(2100), units(1000)).raw() == cap, "WAB-66: a product just above the cap saturates");
    // Scripted damage at damage mode 1 keeps its full amount; only a differing mode saturates.
    expect(tactical::scale_by_mode(units(3'000'000), units(1)) == units(3'000'000), "WAB-66: mode 1 leaves a scripted amount above the cap exact");
    expect(tactical::scale_by_mode(units(3'000'000), units(2)).raw() == cap, "WAB-66: a mode other than 1 saturates a scripted amount");
    expect(tactical::scale_by_mode(units(10), units(65)) == units(650), "WAB-66: a mode of 65 is exact below the cap");
}

void test_multipliers() {
    // AB-20: one active ability's multipliers; none active: 1.
    tactical::UnitAbilityProfile corvette = unit_of(7, turbo());
    tactical::AbilityState state = tactical::initial_abilities(corvette);
    using M = tactical::AbilityModifier;
    expect(tactical::ability_multiplier(corvette, state, M::speed).raw() == one, "inactive: speed 1");
    static_cast<void>(tactical::activate_ability(corvette.abilities[0], state.slots[0], open_gate, 0));
    expect(tactical::ability_multiplier(corvette, state, M::speed).raw() == 2 * one, "TURBO: speed 2");
    expect(tactical::ability_multiplier(corvette, state, M::weapon_delay).raw() == 3 * one, "TURBO: weapon delay 3");
    expect(tactical::ability_multiplier(corvette, state, M::shield_regen).raw() == 0, "TURBO: no shield regen");
    expect(tactical::ability_multiplier(corvette, state, M::shield_regen_interval).raw() == one, "unauthored: 1");
    // Two abilities multiply (a primary and a secondary; no M2 type has two).
    tactical::UnitAbilityProfile both{8, {turbo(), spoiler_lock()}, false};
    tactical::AbilityState two = tactical::initial_abilities(both);
    static_cast<void>(tactical::activate_ability(both.abilities[0], two.slots[0], open_gate, 0));
    static_cast<void>(tactical::activate_ability(both.abilities[1], two.slots[1], open_gate, 0));
    expect(tactical::ability_multiplier(both, two, M::speed) == decimal("2.6"), "2 x 1.3 = 2.6");

    // WAB-24: a wide intermediate is necessary for 200 x 200 although the Q24 result fits.
    auto large = both;
    for (auto& ability : large.abilities) ability.modifiers.speed = units(200);
    expect(static_cast<bool>(tactical::validate_ability_profile(large)), "WAB-24: two 200x modes validate");
    expect(tactical::ability_multiplier(large, two, M::speed) == units(40000), "WAB-24: 200 x 200 is 40000");
    auto tiny = motion().profiles.front();
    tiny.max_speed = tiny.acceleration = tiny.deceleration = decimal("0.0125");
    const auto scaled = tactical::scaled_profile(tiny, units(200));
    const auto expected_speed = math::multiply(tiny.max_speed, units(200));
    expect(scaled && expected_speed && scaled.value().max_speed == expected_speed.value()
        && scaled.value().acceleration == expected_speed.value() && scaled.value().deceleration == expected_speed.value(),
        "WAB-24: 200x scales maximum speed, acceleration and deceleration without a clamp");

    // Keep both kinds of positive half ties byte-identical to the existing half-away result.
    for (const auto tail : {1, 3}) {
        large.abilities[0].modifiers.speed = Fixed::from_raw(one + tail);
        large.abilities[1].modifiers.speed = Fixed::from_raw(one / 2);
        expect(tactical::ability_multiplier(large, two, M::speed).raw() == one / 2 + (tail + 1) / 2,
            "WAB-24: even and odd truncated half ties round away from zero");
    }
    const auto limit = std::numeric_limits<std::int64_t>::max()
        / std::max(tactical::max_motion_rate, tactical::max_motion_coordinate);
    large.abilities[0].modifiers.speed = Fixed::from_raw(limit);
    large.abilities[1].modifiers.speed = units(1);
    expect(static_cast<bool>(tactical::validate_ability_profile(large)), "WAB-24: exact motion envelope edge validates");
    tiny.max_speed = tiny.acceleration = tiny.deceleration = units(tactical::max_motion_rate);
    expect(static_cast<bool>(tactical::scaled_profile(tiny, Fixed::from_raw(limit))),
        "WAB-24: the edge scales even the largest motion input in Q24");
    tactical::SquadronProfile formation;
    formation.formation_deceleration = units(tactical::max_motion_coordinate);
    formation.formation_type_max_speed = units(1);
    const auto formation_edge = tactical::formation_member_deceleration(formation, units(1), Fixed::from_raw(limit));
    expect(formation_edge && formation_edge.value().raw() == limit * tactical::max_motion_coordinate,
        "WAB-24: the edge exactly scales the largest admitted formation deceleration");
    large.abilities[0].modifiers.speed = Fixed::from_raw(limit + 1);
    expect(!tactical::validate_ability_profile(large)
        && !tactical::formation_member_deceleration(formation, units(1), Fixed::from_raw(limit + 1)),
        "WAB-24: the next raw factor overflows formation deceleration and is refused at load time");

    // All active subsets matter: a later zero cannot hide an unsafe earlier product.
    large.abilities[0].modifiers.speed = units(32768);
    large.abilities[1].modifiers.speed = units(32768);
    auto zero = defend();
    zero.modifiers.speed = Fixed{};
    large.abilities.insert(large.abilities.begin() + 1, zero);
    expect(!tactical::validate_ability_profile(large), "WAB-24: two large factors are refused even with a zero between them");
    for (auto& ability : large.abilities) ability.modifiers.speed = units(100);
    expect(static_cast<bool>(tactical::validate_ability_profile(large)), "WAB-24: three 100x factors validate");
    for (unsigned mask = 0; mask < 8; ++mask) {
        auto active = tactical::initial_abilities(large);
        std::int64_t expected = 1;
        for (unsigned index = 0; index < 3; ++index) {
            active.slots[index].active = (mask & (1U << index)) != 0;
            if (active.slots[index].active && index < tactical::mode_entry_count) expected *= 100;
        }
        expect(tactical::ability_multiplier(large, active, M::speed) == units(expected),
            "WAB-24: every subset of three speed modes has the exact product of the first two (AB-20)");
    }

    // WAB-65: the seven ordinary non-speed modifiers share a representation-derived limit and a per-modifier
    // combination envelope (the speed rule's method), instead of the old 64 ceiling.
    {
        struct Ordinary { Fixed tactical::AbilityModifiers::* member; M modifier; bool positive; };
        const std::array<Ordinary, 7> ordinary{{
            {&tactical::AbilityModifiers::weapon_delay, M::weapon_delay, true},
            {&tactical::AbilityModifiers::shield_regen, M::shield_regen, false},
            {&tactical::AbilityModifiers::shield_regen_interval, M::shield_regen_interval, false},
            {&tactical::AbilityModifiers::energy_regen, M::energy_regen, false},
            {&tactical::AbilityModifiers::energy_regen_interval, M::energy_regen_interval, false},
            {&tactical::AbilityModifiers::scatter_radius, M::scatter_radius, true},
            {&tactical::AbilityModifiers::fire_rate, M::fire_rate, false}}};
        const auto edge = tactical::max_ability_value_raw;
        expect(edge == std::numeric_limits<std::int64_t>::max() / (std::int64_t{1} << 28) && edge > 64 * one,
            "WAB-65: the limit is derived from the health bound and is above the old 64");
        for (const auto& row : ordinary) {
            tactical::UnitAbilityProfile wide{9, {turbo(), spoiler_lock()}, false};
            for (auto& ability : wide.abilities) ability.modifiers = tactical::AbilityModifiers{};
            wide.abilities[0].modifiers.*row.member = Fixed::from_raw(edge);
            expect(static_cast<bool>(tactical::validate_ability_profile(wide)), "WAB-65: the limit itself validates");
            auto active = tactical::initial_abilities(wide);
            active.slots[0].active = true;
            expect(tactical::ability_multiplier(wide, active, row.modifier).raw() == edge, "WAB-65: the limit is applied exactly");
            wide.abilities[0].modifiers.*row.member = Fixed::from_raw(edge + 1);
            expect(!tactical::validate_ability_profile(wide), "WAB-65: one raw step above the limit is refused");
            wide.abilities[0].modifiers.*row.member = units(45);
            wide.abilities[1].modifiers.*row.member = units(45);
            expect(static_cast<bool>(tactical::validate_ability_profile(wide)), "WAB-65: 45 x 45 is inside the limit");
            auto both_active = tactical::initial_abilities(wide);
            both_active.slots[0].active = both_active.slots[1].active = true;
            expect(tactical::ability_multiplier(wide, both_active, row.modifier) == units(2025),
                "WAB-65: the two-mode product is exact");
            wide.abilities[1].modifiers.*row.member = units(46);
            expect(!tactical::validate_ability_profile(wide), "WAB-65: 45 x 46 combination overflows the limit and is refused");
            // A later reduction or zero cannot hide an unsafe product (every active subset counts).
            wide.abilities[1].modifiers.*row.member = units(45);
            auto reduction = defend();
            reduction.modifiers = tactical::AbilityModifiers{};
            // The two positive-only rows refuse a zero by themselves, so a half keeps the product the only reason.
            reduction.modifiers.*row.member = row.positive ? Fixed::from_raw(one / 2) : Fixed{};
            wide.abilities.insert(wide.abilities.begin() + 1, reduction);
            wide.abilities[0].modifiers.*row.member = units(46);
            expect(!tactical::validate_ability_profile(wide), "WAB-65: a zero between two large factors does not hide the product");
        }
        // Negative regeneration keeps its sign and rounds ties away from zero, like the positive path.
        tactical::UnitAbilityProfile signed_profile{9, {turbo(), spoiler_lock()}, false};
        for (auto& ability : signed_profile.abilities) ability.modifiers = tactical::AbilityModifiers{};
        signed_profile.abilities[0].modifiers.shield_regen = units(-45);
        signed_profile.abilities[1].modifiers.shield_regen = units(45);
        expect(static_cast<bool>(tactical::validate_ability_profile(signed_profile)), "WAB-65: mixed-sign factors validate by magnitude");
        auto signed_active = tactical::initial_abilities(signed_profile);
        signed_active.slots[0].active = signed_active.slots[1].active = true;
        expect(tactical::ability_multiplier(signed_profile, signed_active, M::shield_regen) == units(-2025),
            "WAB-65: a negative factor keeps its sign in the product");
        signed_profile.abilities[0].modifiers.shield_regen = Fixed::from_raw(-(one + 1));
        signed_profile.abilities[1].modifiers.shield_regen = Fixed::from_raw(one / 2);
        expect(tactical::ability_multiplier(signed_profile, signed_active, M::shield_regen).raw() == -(one / 2 + 1),
            "WAB-65: negative half ties round away from zero");
        // The checked product the combat service uses for the full-salvo delay.
        expect(tactical::ability_product(Fixed::from_raw(edge), units(64)).has_value(), "WAB-65: the salvo product fits at both limits");
        // A two-factor product exactly at the limit is accepted, one raw step over is refused.
        {
            tactical::UnitAbilityProfile boundary{9, {turbo(), spoiler_lock()}, false};
            for (auto& ability : boundary.abilities) ability.modifiers = tactical::AbilityModifiers{};
            boundary.abilities[0].modifiers.shield_regen = units(2);
            boundary.abilities[1].modifiers.shield_regen = Fixed::from_raw(edge / 2);
            expect(static_cast<bool>(tactical::validate_ability_profile(boundary)), "WAB-65: 2 x half the limit validates");
            boundary.abilities[1].modifiers.shield_regen = Fixed::from_raw(edge / 2 + 1);
            const auto over = tactical::validate_ability_profile(boundary);
            expect(!over && over.error().message.find("SHIELD_REGEN_MULTIPLIER") != std::string::npos,
                "WAB-65: one raw step over the limit is refused and the message names the tag");
        }
        // The frame consumers saturate instead of wrapping or overflowing (frame edges).
        constexpr auto frame_max = std::numeric_limits<std::uint32_t>::max();
        expect(tactical::scaled_interval(frame_max, Fixed::from_raw(edge)) == frame_max, "WAB-65: a saturated frame count times the limit saturates");
        expect(tactical::scaled_interval(2'097'152, Fixed::from_raw(edge)) == frame_max, "WAB-65: 2^21 frames at the limit saturates, never wraps to zero");
        expect(tactical::scaled_interval(268'435'457, units(2047)) == frame_max, "WAB-65: the first int64-overflowing frame count saturates");
        expect(tactical::scaled_interval(90, units(3)) == 270 && tactical::scaled_interval(90, decimal("0.5")) == 45,
            "WAB-65: ordinary intervals are unchanged");
        expect(tactical::scaled_interval(3, decimal("0.5")) == 2 && tactical::scaled_interval(1, decimal("0.5")) == 1,
            "WAB-65: halves round up as before");
        expect(tactical::scaled_weapon_delay(360'000, units(131'072), false) == frame_max,
            "WAB-65: a pulse gap at the delay and salvo limits saturates");
        expect(tactical::scaled_weapon_delay(32'768, units(131'072), false) == frame_max,
            "WAB-65: 2^15 frames at 2^17 whole saturates (the exact 2^32 never wraps to zero)");
        expect(!tactical::ability_product(Fixed::from_raw(std::numeric_limits<std::int64_t>::max()), units(2)).has_value(),
            "WAB-65: an overflowing product is reported, never wrapped");
    }

    // AB-21: the weapon delay lengthens a burst's gap; the recharge after it only shortens.
    expect(tactical::scaled_weapon_delay(90, units(3), false) == 270, "S-foils locked: a 90-frame gap takes 270");
    expect(tactical::scaled_weapon_delay(90, units(3), true) == 90, "a full recharge is never lengthened");
    expect(tactical::scaled_weapon_delay(90, decimal("0.2"), true) == 18, "the Tartan's POWER_TO_WEAPONS: 90 -> 18");
    expect(tactical::scaled_weapon_delay(45, acclamator_power().modifiers.weapon_delay, true) == 23, "the Acclamator's: 45 -> 22.5, rounded up");
    expect(tactical::scaled_weapon_delay(7, decimal("0.5"), false) == 4, "half of 7 rounds half up");
    // AB-22, AB-23: DEFEND's 0.1 intervals: shields every 9 frames, energy every 15.
    expect(tactical::scaled_interval(90, decimal("0.1")) == 9, "90 x 0.1 = 9 frames");
    expect(tactical::scaled_interval(150, decimal("0.1")) == 15, "150 x 0.1 = 15 frames");
    expect(tactical::scaled_interval(3, decimal("0.1")) == 1, "at least one frame");

    // AB-26: recognized target modifiers are inert, including on a live targeted
    // ability. Keep real speed/damage modes and the beam's lifetime in the control.
    for (const bool release : {false, true}) {
        std::vector<std::string> reference;
        for (const unsigned variant : {0U, 1U, 2U, 3U}) {
            for (const auto workers : {1U, 2U, 4U, 8U}) {
                auto initial = setup();
                initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
                    {2, frigate_type, 2, at(100, 0), math::identity_quat(), {}}};
                auto health = durability();
                for (auto& row : health.profiles) { row.max_shields = units(30); row.shield_refresh = {}; }
                tactical::AbilityProfile beam;
                beam.kind = tactical::AbilityKind::energy_weapon;
                beam.gui_activated_ability_name = "target-modifier-control";
                beam.expiration_frames = 8;
                beam.recharge_frames = 20;
                beam.modifiers.speed = decimal("0.8");
                beam.modifiers.cause_damage = decimal("1.5");
                auto secondary = spoiler_lock();
                auto recipient_mode = tartan_power();
                recipient_mode.expiration_frames = 10;
                recipient_mode.modifiers.speed = decimal("1.25");
                recipient_mode.modifiers.take_damage = decimal("0.5");
                recipient_mode.modifiers.shield_regen = units(1);
                if (variant == 1 || variant == 3) {
                    beam.modifiers.target_speed = decimal("0.1");
                    secondary.modifiers.target_speed = units(3);
                    recipient_mode.modifiers.target_speed = {};
                }
                if (variant == 2 || variant == 3) {
                    beam.modifiers.target_take_damage = units(3);
                    secondary.modifiers.target_take_damage = {};
                    recipient_mode.modifiers.target_take_damage = units(7);
                }
                auto holder = unit_of(corvette_type, beam);
                holder.abilities.push_back(secondary);
                tactical::SpecialAbilityProfile handler;
                handler.name = beam.gui_activated_ability_name;
                handler.kind = tactical::SpecialAbilityKind::energy_weapon;
                handler.style = tactical::SpecialActivationStyle::user_input;
                handler.service_interval = 1;
                handler.beam_max_range = units(10000);
                handler.filter.applicable_categories = 2;
                handler.damage_per_frame = units(50);
                holder.special = {handler};
                tactical::AbilityTable table;
                table.profiles = {holder, unit_of(frigate_type, recipient_mode)};
                table.humans = {1, 2};
                table.beam_damage_type = 0;
                tactical::CombatProfile source;
                source.type_id = corvette_type; source.category_bits = 1;
                tactical::CombatProfile target;
                target.type_id = frigate_type; target.category_bits = 2;
                tactical::CombatTable combat;
                combat.profiles = {source, target};
                auto created = tactical::TacticalSession::create(initial, {}, health, motion(),
                    std::nullopt, combat, {}, table);
                expect(static_cast<bool>(created), "AB-26: ignored-target-modifier session creates");
                if (!created) continue;
                auto world = std::move(created).value();
                for (const auto& entry : {
                        command(0, 1, 0, 1, tactical::AbilityPayload{beam.kind, tactical::AbilityAction::activate, 2}),
                        command(1, 1, 1, 1, tactical::AbilityPayload{secondary.kind, tactical::AbilityAction::activate}),
                        // Start along its heading: a quarter-turn keeps this slow-turning
                        // fixture stationary for longer than the beam's short lifetime.
                        command(0, 2, 0, 2, tactical::MovePayload{at(600, 0)}),
                        command(0, 2, 1, 2, tactical::AbilityPayload{recipient_mode.kind, tactical::AbilityAction::activate})})
                    expect(static_cast<bool>(world.submit(entry)), "AB-26: target-modifier control command submits");
                if (release) expect(static_cast<bool>(world.submit(command(5, 1, 2, 1,
                    tactical::AbilityPayload{beam.kind, tactical::AbilityAction::deactivate}))),
                    "AB-26: early target-modifier control release submits");
                const eawr::platform::ThreadWorkerAdapter executor(workers);
                std::vector<std::string> hashes;
                bool moving_during_beam{};
                for (unsigned tick = 0; tick < 20; ++tick) {
                    const auto stepped = world.step(executor);
                    expect(static_cast<bool>(stepped), "AB-26: target-modifier control steps");
                    if (!stepped) break;
                    hashes.push_back(stepped.value().state_sha256);
                    if (tick == 0) expect(world.ability_state(1)->slots.front().active
                        && world.ability_state(1)->slots.front().target == 2,
                        "AB-26: inert target modifiers are tested with an active locked target");
                    moving_during_beam = moving_during_beam || (world.units()[1].position.x > units(100)
                        && world.ability_state(1)->slots.front().active);
                }
                const auto final = world.durability_state(2);
                expect(final && final->shields == Fixed{} && final->hull < units(3600),
                    "AB-26: target-modifier control exercises shield and hull damage");
                expect(moving_during_beam, "AB-26: target moves while the targeted ability is active");
                expect(!world.ability_state(1)->slots.front().active,
                    "AB-26: targeted ability releases or expires");
                if (reference.empty()) reference = hashes;
                else expect(hashes == reference,
                    "AB-26: each target modifier preserves every gameplay hash at 1/2/4/8 workers");
            }
        }
    }
}


void test_deployment_abilities() {
    using Kind = tactical::AbilityKind;
    using Action = tactical::AbilityAction;
    tactical::AbilityProfile well;
    well.kind = Kind::interdict;
    well.disable_movement = true;
    tactical::AbilityProfile shield;
    shield.kind = Kind::missile_shield;
    shield.effective_radius = units(750);
    shield.disable_movement = true;
    shield.supports_autofire = true;
    tactical::UnitAbilityProfile modes{corvette_type, {well, shield}};
    modes.gravity_well_hardpoints = {0};
    tactical::AbilityGate gate;
    gate.gravity_well_online = false;
    expect(!tactical::ability_ready(well, {}, gate, 0), "WIN-02: destroyed gravity well refuses INTERDICT");
    expect(tactical::ability_ready(shield, {}, gate, 0), "WMS-02: shield does not require the gravity well");
    auto timed = well;
    timed.expiration_frames = 20;
    timed.recharge_frames = 40;
    auto clock = tactical::initial_abilities({corvette_type, {timed}});
    expect(tactical::activate_ability(timed, clock.slots[0], {}, 10).changed, "WIN-02: optional timer starts");
    expect(tactical::expire_abilities({corvette_type, {timed}}, clock, 30).changed
        && !clock.slots[0].active && clock.slots[0].ready_tick == 70, "WIN-04: optional expiry releases deployment");
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto health = durability();
        health.profiles[0].hardpoints = {{tactical::HardpointRole::other, true, units(50)}};
        auto created = tactical::TacticalSession::create(setup(), {}, health, motion(), std::nullopt, {}, {},
            tactical::AbilityTable{{modes}, {1}});
        expect(static_cast<bool>(created), "WIN/WMS: deployment session creates");
        if (!created) continue;
        auto session = std::move(created).value();
        const auto submit = [&](std::uint64_t tick, tactical::CommandPayload payload) {
            expect(static_cast<bool>(session.submit(command(tick, 1, tick, 1, std::move(payload)))), "deployment command submits");
        };
        submit(0, tactical::MovePayload{at(3000, -1500)});
        submit(60, tactical::AbilityPayload{Kind::interdict, Action::activate});
        submit(70, tactical::AbilityPayload{Kind::missile_shield, Action::activate});
        submit(80, tactical::MovePayload{at(3000, -1500)});
        submit(90, tactical::FacePayload{at(-3000, -1500)});
        submit(100, tactical::AbilityPayload{Kind::interdict, Action::deactivate});
        submit(110, tactical::MovePayload{at(3000, -1500)});
        submit(120, tactical::AbilityPayload{Kind::missile_shield, Action::deactivate});
        submit(121, tactical::MovePayload{at(3000, -1500)});
        submit(130, tactical::AbilityPayload{Kind::interdict, Action::activate});
        submit(140, tactical::DamagePayload{units(10000), 0});
        submit(150, tactical::AbilityPayload{Kind::interdict, Action::activate});
        submit(155, tactical::AbilityPayload{Kind::missile_shield, Action::activate});
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        math::Vec3 stopped{};
        math::Quat facing{};
        std::vector<std::string> hashes;
        for (std::uint64_t tick = 0; tick < 170; ++tick) {
            const auto step = session.step(executor);
            expect(static_cast<bool>(step), "WIN/WMS: deployment step succeeds");
            if (!step) break;
            hashes.push_back(step.value().state_sha256);
            const auto units_now = session.units();
            const auto& ship = units_now.front();
            if (tick == 60) { stopped = ship.position; facing = ship.rotation; }
            if (tick > 60 && tick < 120)
                expect(ship.position == stopped && ship.rotation == facing, "WIN/WMS movement lock and inferred facing lock hold across overlapping modes");
            if (tick == 119) expect(session.ability_state(1)->slots[1].active,
                "WMS-01: zero duration persists until switched off");
            if (tick == 139) expect(ship.position != stopped, "WIN/WMS: last switch-off permits a new move");
            if (tick == 141) expect(!session.ability_state(1)->slots[0].active,
                "WHD-04: generator loss ends INTERDICT");
            if (tick == 151) {
                const auto& snapshot = step.value().snapshot;
                const auto& instance = snapshot->instances().front();
                const auto& status = instance.abilities.front();
                expect(!status.active && !status.ready, "WIN-02: lost generator gates command and HUD readiness");
            }
            if (tick == 156) expect(session.ability_state(1)->slots[1].active,
                "WMS-02: shield still works after generator destruction");
        }
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "WIN/WMS: deployment hashes equal at 1/2/4/8 workers");
    }
    auto unlocked = modes;
    unlocked.abilities[0].disable_movement = false;
    auto state = tactical::initial_abilities(unlocked);
    static_cast<void>(tactical::activate_ability(unlocked.abilities[0], state.slots[0], {}, 0));
    expect(!tactical::ability_movement_disabled(unlocked, state), "WIN-02: Disable_Movement is data-driven");
}


void test_turbo_session() {
    // WAB-24: exercise the live movement consumer, including deterministic partitioned ticks.
    std::vector<std::string> large_speed_hashes;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto limits = motion();
        // The authored maximum speed must sit at or above the motion table's 1/128 floor, which
        // the session would otherwise raise before the ability scales it.
        limits.profiles.front().max_speed = decimal("0.0625");
        limits.profiles.front().acceleration = limits.profiles.front().deceleration = decimal("0.0125");
        auto modes = abilities({});
        modes.profiles.front().abilities.front().modifiers.speed = units(200);
        auto created = tactical::TacticalSession::create(setup(), {}, durability(), limits, std::nullopt, {}, {}, modes);
        expect(static_cast<bool>(created), "WAB-24: a live 200x speed session is admitted");
        if (!created) continue;
        auto session = std::move(created).value();
        // MV-30 samples rounded Hermite nodes: a single position delta need not equal the
        // profile's speed exactly. Compare every tick with the established 2x TURBO path
        // on a 100x larger base, and check the live plan's cruise speed separately.
        const auto control_speed = math::multiply(decimal("0.0625"), units(100));
        const auto control_rate = math::multiply(decimal("0.0125"), units(100));
        const auto expected = math::multiply(decimal("0.0625"), units(200));
        expect(control_speed && control_rate && expected, "WAB-24: the equivalent control rates are representable");
        if (!control_speed || !control_rate || !expected) continue;
        auto control_limits = limits;
        control_limits.profiles.front().max_speed = control_speed.value();
        control_limits.profiles.front().acceleration = control_limits.profiles.front().deceleration = control_rate.value();
        auto control_created = tactical::TacticalSession::create(
            setup(), {}, durability(), control_limits, std::nullopt, {}, {}, abilities({}));
        expect(static_cast<bool>(control_created), "WAB-24: the equivalent 2x control session is admitted");
        if (!control_created) continue;
        auto control = std::move(control_created).value();
        expect(static_cast<bool>(session.submit(command(0, 1, 0, 1,
            tactical::AbilityPayload{tactical::AbilityKind::turbo, tactical::AbilityAction::activate}))),
            "WAB-24: the 200x ability is explicitly activated");
        expect(static_cast<bool>(session.submit(command(30, 1, 1, 1, tactical::MovePayload{at(3000, -1500)}))),
            "WAB-24: the boosted move is accepted");
        expect(static_cast<bool>(control.submit(command(0, 1, 0, 1,
            tactical::AbilityPayload{tactical::AbilityKind::turbo, tactical::AbilityAction::activate}))),
            "WAB-24: the control ability is activated");
        expect(static_cast<bool>(control.submit(command(30, 1, 1, 1, tactical::MovePayload{at(3000, -1500)}))),
            "WAB-24: the control move is accepted");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        bool trajectory_diverged = false;
        for (unsigned tick = 0; tick < 50; ++tick) {
            const auto stepped = session.step(executor);
            const auto control_step = control.step(executor);
            expect(static_cast<bool>(stepped), "WAB-24: the 200x movement tick succeeds");
            expect(static_cast<bool>(control_step), "WAB-24: the control movement tick succeeds");
            if (!stepped || !control_step) break;
            hashes.push_back(stepped.value().state_sha256);
            if (tick == 0) {
                const auto state = session.ability_state(1);
                expect(state && state->slots.size() == 1 && state->slots.front().active,
                    "WAB-24: the 200x ability is active before the move");
            }
            if (!trajectory_diverged && session.units().front().position != control.units().front().position) {
                trajectory_diverged = true;
                expect(false, "WAB-24: 200x movement exactly matches 2x movement on a 100x base every tick: tick "
                    + std::to_string(tick) + " x " + std::to_string(session.units().front().position.x.raw())
                    + " vs " + std::to_string(control.units().front().position.x.raw()));
            }
        }
        const auto movement = session.motion_state(1);
        const auto control_movement = control.motion_state(1);
        const auto start_x = setup().units.front().position.x;
        expect(hashes.size() == 50, "WAB-24: the 200x run completed every tick");
        expect(session.units().front().position.x > start_x,
            "WAB-24: the 200x unit advanced: x " + std::to_string(session.units().front().position.x.raw())
                + " from " + std::to_string(start_x.raw()));
        expect(control.units().front().position.x > start_x, "WAB-24: the 2x control unit advanced");
        std::int64_t top_node_speed = -1;
        if (movement) for (const auto& node : movement->nodes) top_node_speed = std::max(top_node_speed, node.speed.raw());
        std::int64_t control_top_speed = -1;
        if (control_movement) for (const auto& node : control_movement->nodes) control_top_speed = std::max(control_top_speed, node.speed.raw());
        expect(movement && std::any_of(movement->nodes.begin(), movement->nodes.end(),
                [&](const auto& node) { return node.speed == expected.value(); }),
            "WAB-24: a live move plans the exact authored base speed times 200: top node speed raw "
                + std::to_string(top_node_speed) + ", control " + std::to_string(control_top_speed)
                + ", expected " + std::to_string(expected.value().raw()));
        if (large_speed_hashes.empty()) large_speed_hashes = hashes;
        else expect(hashes == large_speed_hashes, "WAB-24: 200x movement hashes match at 1/2/4/8 workers");
    }
    // S-17 shape: a move at tick 30, TURBO at tick 60 (AB-24: the move plans again at once).
    const std::vector<tactical::PlayerCommand> plain{command(30, 1, 0, 1, tactical::MovePayload{at(3000, -1500)})};
    auto turbo_commands = plain;
    turbo_commands.push_back(command(60, 1, 1, 1, tactical::AbilityPayload{tactical::AbilityKind::turbo,
        tactical::AbilityAction::activate}));
    const auto slow = run(plain, {}, 1, 200);
    const auto fast = run(turbo_commands, {}, 1, 700);
    if (slow.corvette.size() < 200 || fast.corvette.size() < 700) return;
    expect(slow.corvette[60].x == fast.corvette[60].x, "TURBO leaves the ticks before it unchanged");
    const auto step = [](const Run& run, const std::size_t tick) {
        return Fixed::from_raw(run.corvette[tick].x.raw() - run.corvette[tick - 1].x.raw());
    };
    expect(step(slow, 199) == decimal("3.72"), "without TURBO the corvette cruises at 3.72");
    expect(step(fast, 199).raw() == 2 * step(slow, 199).raw(), "with TURBO it cruises at twice that");
    const auto state = fast.session->ability_state(1);
    expect(state && !state->slots[0].active && state->slots[0].ready_tick == 660 + 1500,
        "TURBO from tick 60 ran out at 660 and recharges to 2160");
    // AB-50: the snapshot's status.
    const auto snapshot = fast.session->snapshot();
    for (const auto& instance : snapshot->instances()) {
        if (instance.entity_id != 1) continue;
        expect(instance.abilities.size() == 1 && instance.abilities[0].kind == tactical::AbilityKind::turbo
                && !instance.abilities[0].active && !instance.abilities[0].ready
                && instance.abilities[0].total_frames == 1500 && instance.abilities[0].remaining_frames == 1460,
            "the snapshot shows TURBO recharging, 1460 of 1500 frames left");
    }
    // Every worker count and the recorded replay give the same hashes.
    for (const std::size_t workers : {2U, 4U, 8U}) {
        expect(run(turbo_commands, {}, workers, 700).hashes == fast.hashes,
            "TURBO hashes with " + std::to_string(workers) + " workers");
    }
    const auto replay = fast.session->record();
    auto bytes = tactical::write_replay(replay);
    auto parsed = bytes ? tactical::parse_replay(bytes.value()) : eawr::core::Result<tactical::TacticalReplay>::failure({});
    expect(parsed && parsed.value() == replay, "an ability command survives the replay format");
    if (parsed) {
        auto again = tactical::TacticalSession::from_replay(
            parsed.value(), {}, durability(), motion(), std::nullopt, {}, {}, abilities({}));
        expect(static_cast<bool>(again), "the replay session is created");
        if (again) {
            const eawr::platform::ThreadWorkerAdapter executor(2);
            std::vector<std::string> hashes;
            while (again.value().completed_tick() < replay.final_tick_count) {
                hashes.push_back(again.value().step(executor).value().state_sha256);
            }
            expect(hashes == fast.hashes, "the replay reproduces every tick hash");
        }
    }
}


// #13443: while a player's switch is on, a recharge of its units ends on the next tick (RCC-101). Off, or another player's switch,
// leaves the normal recharge. TURBO from tick 60 runs out at 660 and would recharge to 2160.
void test_instant_recharge() {
    struct Case { tactical::PlayerId issuer; std::optional<std::uint64_t> off; bool instant; };
    for (const auto& scenario : {Case{1, std::nullopt, true}, Case{1, 100, false}, Case{2, std::nullopt, false}}) {
        std::vector<std::string> reference;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            auto start = setup();
            start.debug_permitted = true;
            auto created = tactical::TacticalSession::create(start, {}, durability(), motion(), std::nullopt, {}, {}, abilities({}));
            expect(static_cast<bool>(created), "instant recharge: the session is created");
            if (!created) return;
            auto session = std::move(created).value();
            const auto cheat = [&](const std::uint64_t tick, const std::uint64_t sequence, const std::uint32_t value) {
                tactical::PlayerCommand order{{tick, scenario.issuer, sequence}, {},
                    tactical::BattleCheatPayload{tactical::BattleCheatKind::instant_recharge, value, 0}};
                order.debug = true;
                expect(static_cast<bool>(session.submit(order)), "instant recharge: the switch submits");
            };
            const tactical::AbilityPayload turbo_on{tactical::AbilityKind::turbo, tactical::AbilityAction::activate};
            cheat(0, 0, 1);
            expect(static_cast<bool>(session.submit(command(60, 1, 1, 1, turbo_on))), "instant recharge: TURBO submits");
            if (scenario.off) cheat(*scenario.off, 2, 0);
            expect(static_cast<bool>(session.submit(command(661, 1, 3, 1, turbo_on))), "instant recharge: TURBO submits again");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            while (session.completed_tick() < 670) {
                const auto stepped = session.step(executor);
                expect(static_cast<bool>(stepped), "instant recharge: a step succeeds");
                if (!stepped) return;
                hashes.push_back(stepped.value().state_sha256);
                if (session.completed_tick() != 661) continue;
                const auto spent = session.ability_state(1);
                expect(spent && !spent->slots[0].active && spent->slots[0].ready_tick == (scenario.instant ? 661U : 2160U),
                    "instant recharge: the expired ability is ready on the next tick only for the player whose switch is on");
            }
            const auto state = session.ability_state(1);
            expect(state && state->slots[0].active == scenario.instant && (!scenario.instant || state->slots[0].started_tick == 661),
                "instant recharge: the ability can be used again at once only with the switch on");
            if (reference.empty()) reference = hashes;
            expect(hashes == reference, "instant recharge: the same hashes with every worker count");
            const auto bytes = tactical::write_replay(session.record());
            const auto parsed = bytes ? tactical::parse_replay(bytes.value()) : eawr::core::Result<tactical::TacticalReplay>::failure({});
            expect(parsed && parsed.value() == session.record(), "instant recharge: the switch survives the replay format");
        }
    }
}

void test_expiry_snapshot_keeps_timed_duration() {
    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto table = abilities({1});
        table.profiles.front().abilities.front().expiration_frames = 3;
        table.profiles.front().abilities.front().recharge_frames = 7;
        auto created = tactical::TacticalSession::create(
            setup(), {}, durability(), motion(), std::nullopt, {}, {}, table);
        expect(static_cast<bool>(created), "the expiry boundary session is created");
        if (!created) continue;
        auto session = std::move(created).value();
        expect(static_cast<bool>(session.submit(command(0, 1, 0, 1,
            tactical::AbilityPayload{tactical::AbilityKind::turbo, tactical::AbilityAction::activate}))),
            "the short timed ability is accepted");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (std::uint32_t completed = 1; completed <= 4; ++completed) {
            const auto stepped = session.step(executor);
            expect(static_cast<bool>(stepped), "the expiry boundary step succeeds");
            if (!stepped) break;
            hashes.push_back(stepped.value().state_sha256);
            const auto& instances = stepped.value().snapshot->instances();
            const auto instance = std::find_if(instances.begin(), instances.end(), [](const auto& value) {
                return value.entity_id == 1;
            });
            expect(instance != instances.end() && instance->abilities.size() == 1,
                "the timed ability is published");
            if (instance == instances.end() || instance->abilities.size() != 1) continue;
            const auto& status = instance->abilities.front();
            if (completed <= 3) {
                expect(status.active && status.total_frames == 3 && status.remaining_frames == 3 - completed,
                    "CBA-05: every active snapshot retains its duration, including zero remaining");
            } else {
                expect(!status.active && status.total_frames == 7 && status.remaining_frames == 6,
                    "the next snapshot publishes the recharge countdown");
            }
        }
        if (baseline.empty()) baseline = hashes;
        else expect(hashes == baseline, "the expiry boundary hashes agree for 1/2/4/8 workers");
    }
}


// AB-51: each way an ability goes off leaves its cause and tick in the published status, and in nothing that is hashed.
void test_end_causes() {
    using Cause = tactical::AbilityEndCause;
    using Kind = tactical::AbilityKind;
    const auto use = [](const std::uint64_t tick, const std::uint64_t sequence, const eawr::sim::EntityId unit, const Kind kind,
                         const tactical::AbilityAction action) {
        return command(tick, 1, sequence, unit, tactical::AbilityPayload{kind, action});
    };
    // DEFEND without its object script, so nothing switches it on again; the corvette has one destroyable engine.
    auto table = abilities({1});
    table.profiles[1].defend_script = false;
    auto health = durability();
    tactical::HardpointProfile engine;
    engine.role = tactical::HardpointRole::engine;
    engine.destroyable = true;
    engine.max_health = units(100);
    health.profiles[0].hardpoints = {engine};

    struct Case {
        std::string_view name;
        std::vector<tactical::PlayerCommand> commands;
        eawr::sim::EntityId unit;
        std::uint64_t ticks;
        Cause cause;
        std::uint64_t ended;
    };
    const auto on = tactical::AbilityAction::activate;
    const std::vector<Case> cases{
        {"still on", {use(5, 0, 2, Kind::defend, on)}, 2, 40, Cause::none, 0},
        {"timer", {use(5, 0, 2, Kind::defend, on)}, 2, 460, Cause::expired, 455},
        {"empty shield", {use(5, 0, 2, Kind::defend, on), command(20, 2, 0, 2, tactical::DamagePayload{units(700)})}, 2, 40,
            Cause::shield_depleted, 20},
        {"second click", {use(5, 0, 2, Kind::defend, on), use(30, 1, 2, Kind::defend, tactical::AbilityAction::deactivate)}, 2, 40,
            Cause::switched_off, 30},
        // Enough for the shield and the engine. The command stage follows the ability phase, so the next tick sees the loss.
        {"lost engine", {use(5, 0, 1, Kind::turbo, on), command(20, 2, 0, 1, tactical::DamagePayload{units(900), 0})}, 1, 40,
            Cause::engines_lost, 21},
    };
    for (const auto& entry : cases) {
        std::vector<std::string> baseline;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            const std::string label = "AB-51: " + std::string(entry.name) + ", " + std::to_string(workers) + " worker(s)";
            auto created = tactical::TacticalSession::create(setup(), {}, health, motion(), std::nullopt, {}, {}, table);
            expect(static_cast<bool>(created), label + ": the session is created");
            if (!created) continue;
            auto session = std::move(created).value();
            for (const auto& order : entry.commands) expect(static_cast<bool>(session.submit(order)), label + ": a command submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            for (std::uint64_t tick = 0; tick < entry.ticks; ++tick) {
                const auto stepped = session.step(executor);
                expect(static_cast<bool>(stepped), label + ": a step succeeds");
                if (!stepped) break;
                hashes.push_back(stepped.value().state_sha256);
            }
            const auto snapshot = session.snapshot();
            const auto instance = std::find_if(snapshot->instances().begin(), snapshot->instances().end(),
                [&](const auto& value) { return value.entity_id == entry.unit; });
            expect(instance != snapshot->instances().end() && instance->abilities.size() == 1, label + ": the status is published");
            if (instance == snapshot->instances().end() || instance->abilities.size() != 1) continue;
            const auto& status = instance->abilities.front();
            expect(status.active == (entry.cause == Cause::none), label + ": it is off once it ended");
            expect(status.ended.cause == entry.cause && status.ended.tick == entry.ended,
                label + ": reads " + std::string(tactical::to_string(status.ended.cause)) + " at tick " + std::to_string(status.ended.tick));
            if (baseline.empty()) baseline = hashes;
            else expect(hashes == baseline, label + ": hashes match one worker");
        }
    }
    // A diagnostic never makes two states differ.
    tactical::AbilitySlot plain, marked;
    marked.ended = {Cause::stunned, 12};
    expect(plain == marked, "AB-51: the cause takes no part in state equality");
}

// WAB-34: a time limit that runs out and a recharge that ends signal the unit's plan; an early switch-off signals only its
// recharge's end, and one in the ability's first frame, which recharges 0 frames, signals nothing.
void test_plan_signals() {
    using Signals = std::vector<std::pair<std::uint64_t, tactical::EventKind>>;
    const auto on = tactical::AbilityAction::activate;
    const auto off = tactical::AbilityAction::deactivate;
    const auto play = [](const std::vector<std::pair<std::uint64_t, tactical::AbilityAction>>& switches, const std::size_t workers) {
        std::pair<Signals, std::vector<std::string>> result;
        auto table = abilities({1});
        table.profiles.front().abilities.front().expiration_frames = 4;
        table.profiles.front().abilities.front().recharge_frames = 8;
        auto created = tactical::TacticalSession::create(
            setup(), {}, durability(), motion(), std::nullopt, {}, {}, table);
        expect(static_cast<bool>(created), "WAB-34: the signal session is created");
        if (!created) return result;
        auto session = std::move(created).value();
        std::uint32_t sequence = 0;
        for (const auto& [tick, action] : switches) {
            expect(static_cast<bool>(session.submit(command(tick, 1, sequence++, 1,
                tactical::AbilityPayload{tactical::AbilityKind::turbo, action}))), "WAB-34: the switch is accepted");
        }
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (int tick = 0; tick < 40; ++tick) {
            const auto stepped = session.step(executor);
            expect(static_cast<bool>(stepped), "WAB-34: the signal step succeeds");
            if (!stepped) break;
            result.second.push_back(stepped.value().snapshot->sha256());
            for (const auto& event : stepped.value().snapshot->events()) {
                if (event.kind != tactical::EventKind::ability_ready && event.kind != tactical::EventKind::ability_finished) continue;
                expect(event.unit == 1 && event.player == 1
                    && event.sequence == static_cast<std::uint64_t>(tactical::AbilityKind::turbo),
                    "WAB-34: the signal names the unit, its owner and the ability");
                result.first.emplace_back(event.tick, event.kind);
            }
        }
        return result;
    };
    const auto finished = tactical::EventKind::ability_finished;
    const auto ready = tactical::EventKind::ability_ready;
    // The second switch-on is the one a plan makes on the ready signal of tick 14.
    const std::vector<std::pair<std::uint64_t, tactical::AbilityAction>> twice{{2, on}, {15, on}};
    const auto timed = play(twice, 1);
    expect(timed.first == Signals{{6, finished}, {14, ready}, {19, finished}, {27, ready}},
        "WAB-34: finished when the time runs out, ready when the recharge ends, and again after the next use");
    for (const std::size_t workers : {2U, 4U, 8U}) {
        expect(play(twice, workers) == timed, "WAB-34: the signals and snapshots agree with " + std::to_string(workers) + " workers");
    }
    expect(play({{2, on}, {4, off}}, 1).first == Signals{{8, ready}},
        "WAB-34: an early switch-off sends no finished signal, and ready after its share of the recharge");
    expect(play({{2, on}, {2, off}}, 1).first.empty(), "WAB-34: a switch-off in the first frame signals nothing");
}


void test_defend_stand_in() {
    // AB-41 to AB-43: 400 damage at tick 500 makes the next window's rate 400 > 20; a non-human
    // owner's frigate switches DEFEND on at tick 510 and its shield recharges from tick 511 every
    // 9 frames (the S-15 shape, G-D7).
    const std::vector<tactical::PlayerCommand> hit{command(500, 2, 0, 2, tactical::DamagePayload{units(400)})};
    const auto ai = run(hit, {}, 1, 560);
    if (ai.frigate_shield.size() < 560) return;
    expect(ai.frigate_shield[500] == units(300), "the hit takes 400 of the 700 shield");
    std::vector<std::uint64_t> gains;
    // Index i holds the shield after the step that ran tick i; the frigate's own recharge phase may add
    // one gain before DEFEND, so only gains from tick 510 on are compared.
    for (std::size_t index = 510; index < 559; ++index) {
        if (ai.frigate_shield[index] > ai.frigate_shield[index - 1]) gains.push_back(index);
    }
    expect(gains.size() >= 3 && gains[0] == 511 && gains[1] == 520 && gains[2] == 529,
        "DEFEND recharges the shield at 511, 520 and 529");
    const auto state = ai.session->ability_state(2);
    expect(state && state->slots[0].active && state->slots[0].expires_tick == 510 + 450, "DEFEND runs until tick 960");
    // AB-45: a human owner's supported ability starts armed, as a fresh retail profile does.
    const auto human_default = run(hit, {1}, 1, 560);
    const auto armed_default = human_default.session->ability_state(2);
    expect(armed_default && armed_default->slots[0].active && armed_default->slots[0].autofire,
        "a human owner's default DEFEND autofire needs no ability command");
    auto manual = hit;
    manual.push_back(command(10, 1, 0, 2, tactical::AbilityPayload{tactical::AbilityKind::defend,
        tactical::AbilityAction::autofire_off}));
    const auto human = run(manual, {1}, 1, 560);
    const auto idle = human.session->ability_state(2);
    expect(idle && !idle->slots[0].active, "a human owner's DEFEND stays off without autofire");
    auto armed = hit;
    armed.push_back(command(10, 1, 0, 2, tactical::AbilityPayload{tactical::AbilityKind::defend,
        tactical::AbilityAction::autofire_on}));
    const auto autofire = run(armed, {1}, 1, 560);
    const auto fired = autofire.session->ability_state(2);
    expect(fired && fired->slots[0].active && fired->slots[0].autofire, "with autofire on it fires like the AI's");
    for (const std::size_t workers : {2U, 4U, 8U}) {
        expect(run(hit, {}, workers, 560).hashes == ai.hashes, "DEFEND hashes with " + std::to_string(workers) + " workers");
        expect(run(hit, {1}, workers, 560).hashes == human_default.hashes,
            "human default autofire hashes with " + std::to_string(workers) + " workers");
    }
}


// Legacy #809: the ends an ability meets inside a session. `types` are the frigate's (DEFEND, no script)
// and the corvette's (TURBO or SPOILER_LOCK) with an engine; the commands run on one worker count.
struct EarlyEnd {
    std::vector<std::string> hashes;
    std::vector<tactical::AbilityState> states; // the watched unit's, index i after the step that ran tick i
    std::vector<Fixed> cruise;                  // the speed its plan cruises at, zero without a path
};

[[nodiscard]] EarlyEnd run_early_end(const std::vector<tactical::PlayerCommand>& commands, const tactical::AbilityTable& table,
    const eawr::sim::EntityId watched, const std::size_t workers, const std::uint64_t ticks) {
    EarlyEnd result;
    auto health = durability();
    auto& corvette = health.profiles.front();
    corvette.max_speed = motion().profiles.front().max_speed;
    tactical::HardpointProfile engine;
    engine.role = tactical::HardpointRole::engine;
    engine.destroyable = true;
    engine.max_health = units(100);
    corvette.hardpoints = {engine};
    corvette.max_shields = Fixed{}; // so that the damage reaches the engine
    corvette.shield_refresh = Fixed{};
    auto created = tactical::TacticalSession::create(setup(), {}, health, motion(), std::nullopt, {}, {}, table);
    expect(static_cast<bool>(created), "WAB-60/62: the early-end session is created");
    if (!created) return result;
    auto session = std::move(created).value();
    for (const auto& entry : commands) expect(static_cast<bool>(session.submit(entry)), "WAB-60/62: a command is accepted");
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    for (std::uint64_t tick = 0; tick < ticks; ++tick) {
        const auto stepped = session.step(executor);
        expect(static_cast<bool>(stepped), "WAB-60/62: an early-end step succeeds");
        if (!stepped) break;
        result.hashes.push_back(stepped.value().state_sha256);
        const auto state = session.ability_state(watched);
        expect(state.has_value(), "WAB-60/62: the watched unit keeps its abilities");
        if (!state) break;
        result.states.push_back(*state);
        // The node before the last is where the plan starts to brake.
        const auto plan = session.motion_state(watched);
        const bool moving = plan && plan->kind == tactical::MotionKind::path && plan->nodes.size() >= 2;
        result.cruise.push_back(moving ? plan->nodes[plan->nodes.size() - 2].speed : Fixed{});
    }
    return result;
}

[[nodiscard]] bool early_end_ran(const EarlyEnd& run, const std::uint64_t ticks) {
    expect(run.states.size() == ticks, "WAB-60/62: every tick ran");
    return run.states.size() == ticks;
}

// WAB-60 (AB-17): a hit that takes the shield to 0 ends DEFEND in that tick, early, so it recharges for the
// share it ran (AB-12); the speed plan follows a tick later (AB-U5). A shield left above 0 keeps it.
void test_defend_ends_without_shield() {
    constexpr std::uint64_t ticks = 560;
    const auto commands = [](const std::int64_t damage) {
        return std::vector<tactical::PlayerCommand>{
            command(20, 1, 0, 2, tactical::MovePayload{at(3000, 2000)}),
            command(100, 1, 1, 2, tactical::AbilityPayload{tactical::AbilityKind::defend, tactical::AbilityAction::activate}),
            command(150, 2, 0, 2, tactical::DamagePayload{units(damage)})};
    };
    auto table = abilities({1});
    table.profiles.back().defend_script = false; // the stand-in would switch it on again (AB-41)
    const auto emptied = run_early_end(commands(700), table, 2, 1, ticks);
    if (early_end_ran(emptied, ticks)) {
        expect(emptied.states[149].slots[0].active, "WAB-60: DEFEND runs until the hit");
        const auto& slot = emptied.states[150].slots[0];
        expect(!slot.active, "WAB-60: the hit that empties the shield ends DEFEND in its own tick");
        // round(50 / 450 x 1800) = 200 frames.
        expect(slot.ready_tick == 150 + 200, "WAB-60, AB-12: it recharges for the 50 of 450 frames it ran, ready at "
            + std::to_string(slot.ready_tick));
        const auto slowed = math::multiply(decimal("2.64"), decimal("0.8")).value();
        expect(emptied.states[150].replan_due && emptied.cruise[150] == slowed,
            "AB-U5: the tick of the end still flies the slowed plan");
        expect(!emptied.states[151].replan_due && emptied.cruise[151] == decimal("2.64"),
            "AB-U5: the next tick plans at full speed again");
    }
    const auto held = run_early_end(commands(699), table, 2, 1, ticks);
    if (early_end_ran(held, ticks)) {
        expect(held.states[150].slots[0].active && held.states[549].slots[0].active && !held.states[550].slots[0].active,
            "WAB-60: a shield left above 0 keeps DEFEND to its 450 frames");
    }
    for (const std::size_t workers : {2U, 4U, 8U}) {
        expect(run_early_end(commands(700), table, 2, workers, ticks).hashes == emptied.hashes,
            "WAB-60: the emptied shield hashes alike on " + std::to_string(workers) + " workers");
    }
}

// WAB-62, WCC-61 (AB-16, HD-11): losing the last engine ends a running TURBO or SPOILER_LOCK at the next
// ability service, which runs before a tick's damage and so a tick after the loss. TURBO recharges for its share; SPOILER_LOCK, without a limit, never recharges.
void test_engine_loss_ends_speed_modes() {
    constexpr std::uint64_t ticks = 200;
    for (const bool spoiler : {false, true}) {
        const auto kind = spoiler ? tactical::AbilityKind::spoiler_lock : tactical::AbilityKind::turbo;
        auto table = abilities({1});
        if (spoiler) {
            auto& ability = table.profiles.front().abilities.front();
            ability = tactical::AbilityProfile{};
            ability.kind = tactical::AbilityKind::spoiler_lock;
            ability.modifiers.speed = decimal("1.5");
        }
        const auto commands = [&](const std::int64_t damage) {
            return std::vector<tactical::PlayerCommand>{
                command(20, 1, 0, 1, tactical::MovePayload{at(3000, -1500)}),
                command(100, 1, 1, 1, tactical::AbilityPayload{kind, tactical::AbilityAction::activate}),
                command(150, 2, 0, 1, tactical::DamagePayload{units(damage), 0})};
        };
        const auto lost = run_early_end(commands(100), table, 1, 1, ticks);
        if (early_end_ran(lost, ticks)) {
            const auto& slot = lost.states[151].slots[0];
            expect(lost.states[150].slots[0].active && !slot.active,
                "WAB-62: the last engine's loss ends the mode at the next ability service");
            // TURBO: 51 / 600 x 1500 = 127.5 frames, rounded half up.
            if (!spoiler) expect(slot.ready_tick == 151 + 128, "WAB-62, AB-12: TURBO recharges for the 51 of 600 frames it ran, ready at "
                + std::to_string(slot.ready_tick));
            expect(lost.cruise[151] < lost.cruise[150], "WAB-62: the move is planned again without the mode's speed");
            expect(!lost.states[199].slots[0].active, "WAB-62: the mode stays off without engines");
        }
        const auto standing = run_early_end(commands(99), table, 1, 1, ticks);
        if (early_end_ran(standing, ticks)) {
            expect(standing.states[199].slots[0].active, "WAB-62: a damaged engine that stands keeps the mode");
        }
        for (const std::size_t workers : {2U, 4U, 8U}) {
            expect(run_early_end(commands(100), table, 1, workers, ticks).hashes == lost.hashes,
                "WAB-62: the engine loss hashes alike on " + std::to_string(workers) + " workers");
        }
    }
}


void test_autofire_rules() {
    const tactical::UnitAbilityProfile mixed{9, {turbo(), defend()}, true};
    const auto enabled = tactical::initial_abilities(mixed, true);
    expect(!enabled.slots[0].autofire && enabled.slots[1].autofire,
        "AB-45: only supported abilities start armed, including a secondary ability");
    expect(!enabled.slots[0].active && !enabled.slots[1].active,
        "AB-40: arming never activates an ability");
    const auto disabled = tactical::initial_abilities(mixed, false);
    expect(!disabled.slots[1].autofire, "AB-45: the disabled creation preference is retained");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const auto idle = run({}, {1}, workers, 31);
        const auto ready = idle.session->ability_state(2);
        expect(ready && ready->slots[0].autofire && !ready->slots[0].active,
            "AB-41: an armed idle frigate needs damage, not merely an enemy");
        for (const auto damage : {20, 21}) {
            const auto result = run({command(10, 2, 0, 2, tactical::DamagePayload{units(damage)})}, {1}, workers, 31);
            const auto state = result.session->ability_state(2);
            expect(state && state->slots[0].active == (damage > 20),
                "AB-41: the damage threshold is strictly greater than twenty");
        }
        const auto depleted = run({command(10, 2, 0, 2, tactical::DamagePayload{units(700)})}, {1}, workers, 31);
        const auto state = depleted.session->ability_state(2);
        expect(state && state->slots[0].autofire && !state->slots[0].active,
            "AB-14: autofire cannot bypass the shield depletion gate");
        const auto cooldown = run({command(10, 2, 0, 2, tactical::DamagePayload{units(21)}),
            command(500, 2, 1, 2, tactical::DamagePayload{units(21)})}, {1}, workers, 541);
        const auto cooling = cooldown.session->ability_state(2);
        expect(cooling && !cooling->slots[0].active && cooling->slots[0].ready_tick == 2280,
            "AB-13: damage while recharging does not retrigger DEFEND");
    }
}


void test_rejections() {
    const auto activate = [](const tactical::AbilityKind kind) {
        return tactical::AbilityPayload{kind, tactical::AbilityAction::activate};
    };
    const std::vector<tactical::PlayerCommand> commands{
        command(5, 1, 0, 1, activate(tactical::AbilityKind::defend)),  // the corvette has no DEFEND
        command(6, 1, 1, 1, activate(tactical::AbilityKind::turbo)),   // accepted
        command(7, 1, 2, 1, activate(tactical::AbilityKind::turbo)),   // already on
        command(8, 1, 3, 1, tactical::AbilityPayload{tactical::AbilityKind::turbo, tactical::AbilityAction::deactivate}),
        command(9, 1, 4, 1, activate(tactical::AbilityKind::turbo)),   // recharging (2 frames x 1500 / 600 = 5)
        command(9, 2, 0, 1, activate(tactical::AbilityKind::turbo)),   // not the owner
        command(9, 1, 5, 2, tactical::AbilityPayload{tactical::AbilityKind::defend, tactical::AbilityAction::autofire_on}),
        command(9, 1, 6, 1, tactical::AbilityPayload{tactical::AbilityKind::turbo, tactical::AbilityAction::autofire_on}),
    };
    const auto result = run(commands, {1}, 1, 20);
    std::vector<std::pair<tactical::EventKind, tactical::RejectReason>> seen;
    for (const auto& event : result.events) {
        if (event.order == tactical::OrderKind::ability) seen.emplace_back(event.kind, event.reason);
    }
    using K = tactical::EventKind;
    using R = tactical::RejectReason;
    const std::vector<std::pair<K, R>> expected{{K::order_rejected, R::ability_unavailable}, {K::order_accepted, R::none},
        {K::order_rejected, R::ability_unavailable}, {K::order_accepted, R::none}, {K::order_rejected, R::ability_unavailable},
        {K::order_accepted, R::none}, {K::order_rejected, R::ability_unavailable}, {K::order_rejected, R::unit_not_owned}};
    // In canonical order: tick, then player, then sequence.
    expect(seen == expected, "ability commands are accepted and rejected as AB-10 to AB-15 say");
    const auto state = result.session->ability_state(1);
    expect(state && !state->slots[0].active && state->slots[0].ready_tick == 8 + 5, "TURBO ended after 2 frames");
    const auto frigate = result.session->ability_state(2);
    expect(frigate && frigate->slots[0].autofire, "DEFEND is on autofire");
}


void test_launched_squadron_sfoils() {
    tactical::TacticalSetup setup;
    setup.seed = 614;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    // A tick-zero squadron (container 10, craft 11 and 12) beside the station; its hangar
    // launches one more (craft 13 and 14, container 15).
    setup.units = {{1, station_type, 1, at(0, 0), math::identity_quat(), {}},
        {10, xwing_squadron, 1, at(-500, 0), math::identity_quat(), {}},
        {11, xwing_type, 1, at(-500, 0), math::identity_quat(), {}}, {12, xwing_type, 1, at(-500, 0), math::identity_quat(), {}}};
    setup.squadrons = {{10, {11, 12}}};
    tactical::AbilityTable table;
    table.profiles = {unit_of(xwing_type, spoiler_lock())};
    const auto lock = [](const tactical::AbilityAction action) {
        return tactical::AbilityPayload{tactical::AbilityKind::spoiler_lock, action};
    };
    const auto foils = [](const tactical::TacticalSession& session, const eawr::sim::EntityId craft) {
        const auto state = session.ability_state(craft);
        return state && state->slots.size() == 1 && state->slots[0].active;
    };
    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto created = tactical::TacticalSession::create(
            setup, {}, hangar_durability(), hangar_motion(), std::nullopt, {}, {}, table);
        expect(static_cast<bool>(created), "#614: the hangar session is created");
        if (!created) return;
        auto session = std::move(created).value();
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        const auto step_to = [&](const std::uint64_t tick) {
            while (session.completed_tick() < tick) {
                auto stepped = session.step(executor);
                expect(static_cast<bool>(stepped), "#614: a step succeeds");
                if (!stepped) return;
                hashes.push_back(stepped.value().state_sha256);
            }
        };
        const auto order = [&](const std::uint64_t tick, const std::uint64_t sequence, const eawr::sim::EntityId unit,
                               const tactical::AbilityAction action) {
            expect(static_cast<bool>(session.submit(command(tick, 1, sequence, unit, lock(action)))), "#614: the order is accepted");
        };
        step_to(60);
        expect(session.ability_state(13) && session.ability_state(14) && session.ability_state(15) == std::nullopt,
            "#614: the launched craft hold the ability, their container does not");
        expect(!foils(session, 11) && !foils(session, 13), "#614: the S-foils start off (AB-10)");
        // The starting and the launched squadron lock together, each by its container.
        order(61, 0, 10, tactical::AbilityAction::activate);
        order(61, 1, 15, tactical::AbilityAction::activate);
        step_to(70);
        expect(foils(session, 11) && foils(session, 12), "#614: the starting squadron's craft lock");
        expect(foils(session, 13) && foils(session, 14), "#614: the launched squadron's craft lock");
        // A snapshot shows the launched craft's ability as active, which is what the viewer draws.
        std::size_t shown = 0;
        for (const auto& instance : session.snapshot()->instances()) {
            if (instance.entity_id != 13 && instance.entity_id != 14) continue;
            for (const auto& ability : instance.abilities) {
                if (ability.kind == tactical::AbilityKind::spoiler_lock && ability.active) ++shown;
            }
        }
        expect(shown == 2, "#614: the snapshot shows both launched craft with SPOILER_LOCK on");
        // The order also reaches a launched craft that is ordered on its own.
        order(71, 0, 13, tactical::AbilityAction::deactivate);
        step_to(80);
        expect(!foils(session, 13) && foils(session, 14), "#614: a single launched craft unlocks alone");
        order(81, 0, 15, tactical::AbilityAction::deactivate);
        order(81, 1, 10, tactical::AbilityAction::deactivate);
        step_to(90);
        expect(!foils(session, 11) && !foils(session, 12) && !foils(session, 13) && !foils(session, 14),
            "#614: both squadrons unlock");
        if (baseline.empty()) {
            baseline = hashes;
        } else {
            expect(hashes == baseline, "#614: the hangar session hashes with " + std::to_string(workers) + " workers");
        }
    }
}


void test_created_squadron_autofire() {
    // AB-45: a supported team ability is created for the hangar's container and craft.
    // This synthetic squadron uses the hangar fixture's IDs and motion, without weapons.
    tactical::TacticalSetup battle;
    battle.seed = 1054;
    battle.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    battle.units = {{1, station_type, 1, at(0, 0), math::identity_quat(), {}},
        {10, xwing_squadron, 1, at(-500, 0), math::identity_quat(), {}},
        {11, xwing_type, 1, at(-500, 0), math::identity_quat(), {}},
        {12, xwing_type, 1, at(-500, 0), math::identity_quat(), {}}};
    battle.squadrons = {{10, {11, 12}}};
    tactical::AbilityProfile ion;
    ion.kind = tactical::AbilityKind::ion_cannon_shot;
    ion.supports_autofire = true;
    auto team = ion;
    team.team = true;
    tactical::AbilityTable table;
    table.profiles = {unit_of(xwing_type, ion), unit_of(xwing_squadron, team)};
    table.humans = {1};
    table.autofire_defaults = {1};
    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto created = tactical::TacticalSession::create(battle, {}, hangar_durability(), hangar_motion(),
            std::nullopt, {}, {}, table);
        expect(static_cast<bool>(created), "AB-45: the supported hangar session is created");
        if (!created) return;
        auto session = std::move(created).value();
        expect(static_cast<bool>(session.submit(command(0, 1, 0, 10,
            tactical::AbilityPayload{tactical::AbilityKind::ion_cannon_shot, tactical::AbilityAction::autofire_off}))),
            "the starting container's autofire can be switched off");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (std::size_t tick = 0; tick < 60; ++tick) {
            auto stepped = session.step(executor);
            expect(static_cast<bool>(stepped), "the supported hangar session steps");
            if (!stepped) break;
            hashes.push_back(stepped.value().state_sha256);
        }
        const auto original = session.ability_state(10);
        expect(original && !original->slots[0].autofire, "an existing toggle is not reapplied every tick");
        for (const auto id : {13U, 14U, 15U}) {
            const auto spawned = session.ability_state(id);
            expect(spawned && spawned->slots[0].autofire && !spawned->slots[0].active,
                "AB-45: newly launched craft and their container inherit the creation preference");
        }
        if (baseline.empty()) baseline = hashes;
        else expect(hashes == baseline, "AB-45: launched defaults are deterministic for 1/2/4/8 workers");
    }
}


void test_player_autofire_preference() {
    // AB-45: two human players with different settings. The content arms both; player 2's setup flag turns it off for
    // its own units only, and the recorded setup carries the flag into the replay.
    auto battle = setup();
    battle.players[1].flags |= tactical::player_flag_manual_abilities;
    battle.units.push_back({4, frigate_type, 2, at(0, -2000), math::identity_quat(), {}});
    const auto table = abilities({1, 2});
    auto created = tactical::TacticalSession::create(battle, {}, durability(), motion(), std::nullopt, {}, {}, table);
    expect(static_cast<bool>(created), "AB-45: a setup with the manual-abilities flag is accepted");
    if (!created) return;
    auto session = std::move(created).value();
    const eawr::platform::ThreadWorkerAdapter executor(1);
    std::vector<std::string> hashes;
    for (std::size_t tick = 0; tick < 30; ++tick) hashes.push_back(session.step(executor).value().state_sha256);
    const auto armed = session.ability_state(2);
    const auto manual = session.ability_state(4);
    expect(armed && armed->slots[0].autofire, "AB-45: the player who keeps the default starts armed");
    expect(manual && !manual->slots[0].autofire, "AB-45: the player who turned it off starts on manual");
    // The right-click toggle works from both starting states, and a saved state keeps what it set.
    const auto toggle = [&](const tactical::PlayerId player, const eawr::sim::EntityId unit, const tactical::AbilityAction action) {
        expect(static_cast<bool>(session.submit(command(session.completed_tick(), player, 0, unit,
            tactical::AbilityPayload{tactical::AbilityKind::defend, action}))), "AB-40: the toggle is accepted");
    };
    toggle(1, 2, tactical::AbilityAction::autofire_off);
    toggle(2, 4, tactical::AbilityAction::autofire_on);
    hashes.push_back(session.step(executor).value().state_sha256);
    const auto flipped = [](const tactical::TacticalSession& value) {
        const auto first = value.ability_state(2), second = value.ability_state(4);
        return first && !first->slots[0].autofire && second && second->slots[0].autofire;
    };
    expect(flipped(session), "AB-40: the toggle switches an armed unit off and a manual unit on");
    // A save loads into a fresh session built from the sealed record, never into the running one.
    const auto saved = session.save_checkpoint_state();
    auto loaded = tactical::TacticalSession::from_replay(session.record(), {}, durability(), motion(), std::nullopt, {}, {}, table);
    expect(saved && loaded && loaded.value().load_checkpoint_state(saved.value()) && flipped(loaded.value()),
        "AB-45: save and load keep each unit's autofire");
    toggle(1, 2, tactical::AbilityAction::autofire_on);
    toggle(2, 4, tactical::AbilityAction::autofire_off);
    for (std::size_t tick = 0; tick < 5; ++tick) hashes.push_back(session.step(executor).value().state_sha256);
    const auto replay = session.record();
    const auto bytes = tactical::write_replay(replay);
    const auto parsed = bytes ? tactical::parse_replay(bytes.value())
        : eawr::core::Result<tactical::TacticalReplay>::failure(bytes.error());
    expect(parsed && parsed.value().setup.players == battle.players, "AB-45: the replay keeps each player's preference");
    if (!parsed) return;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto again = tactical::TacticalSession::from_replay(parsed.value(), {}, durability(), motion(), std::nullopt, {}, {}, table);
        expect(static_cast<bool>(again), "AB-45: the replay session is created");
        if (!again) return;
        const eawr::platform::ThreadWorkerAdapter playback(workers);
        std::vector<std::string> repeated;
        while (again.value().completed_tick() < replay.final_tick_count)
            repeated.push_back(again.value().step(playback).value().state_sha256);
        const auto state = again.value().ability_state(4);
        expect(repeated == hashes && state && !state->slots[0].autofire,
            "AB-45: the replay repeats the preference with " + std::to_string(workers) + " workers");
    }
}


void test_hunt_destinations() {
    const std::optional<std::array<Fixed, 4>> area = std::array{units(-2000), units(-2000), units(2000), units(2000)};
    const std::vector<tactical::HuntEnemy> enemies = {{at(600, 700, 20), true, false}, {at(-700, -800, 30), false, true}};
    tactical::CombatRandom sensitive(1036, 0, 1, 0xfffe0006U);
    auto preferred = tactical::hunt_destination(at(0, 0, 50), area, units(100), true, enemies,
        [](math::Vec3) { return false; }, sensitive);
    expect(preferred && preferred.value() == enemies[1].position, "WAB-54: force-sensitive preference without offsets");
    tactical::CombatRandom fallback(1036, 0, 1, 0xfffe0006U);
    const std::optional<std::array<Fixed, 4>> inset = std::array{units(-1000), units(-1000), units(1000), units(1000)};
    const auto clamped = tactical::hunt_destination(at(-4000, -4000), inset, units(500), true, {},
        [](math::Vec3) { return false; }, fallback);
    expect(clamped && clamped.value() == at(-750, -750),
        "WAB-54: adjusted fallback clamps by half the craft's authored reveal range");
    std::size_t point_checks = 0;
    bool saw_fog_branch = false;
    for (std::uint64_t seed = 0; seed < 32 && !saw_fog_branch; ++seed) {
        tactical::CombatRandom random(seed, 0, 1, 0xfffe0006U);
        point_checks = 0;
        const auto chosen = tactical::hunt_destination(at(0, 0, 50), area, units(100), false, enemies,
            [&](math::Vec3) { ++point_checks; return true; }, random);
        expect(chosen && chosen.value().z == units(50), "WAB-54: ordinary hunters preserve their height");
        if (point_checks != 0) {
            expect(point_checks == 99, "WAB-54: exactly 99 diagonal fog samples");
            saw_fog_branch = true;
        } else {
            expect(chosen && chosen.value().x > enemies[0].position.x && chosen.value().x < units(1000)
                && chosen.value().y > enemies[0].position.y && chosen.value().y < units(1100),
                "WAB-54: fogged enemy preferred before positive XY offsets");
        }
    }
    expect(saw_fog_branch, "HUNT contract exercises the fog sampling branch");
    tactical::CombatRandom no_bounds(1036, 0, 1, 0xfffe0006U);
    const auto retained = tactical::hunt_destination(at(10, 20, 30), std::nullopt, units(100), true, enemies,
        [](math::Vec3) { return false; }, no_bounds);
    expect(retained && retained.value() == at(10, 20, 30), "WAB-54: no bounds keeps the base position");
}


void test_hunt_ship_order() {
    tactical::AbilityProfile hunt;
    hunt.kind = tactical::AbilityKind::hunt;
    tactical::AbilityTable table;
    table.profiles = {unit_of(corvette_type, hunt)};
    const auto created_setup = setup();
    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto created = tactical::TacticalSession::create(created_setup, {}, {}, motion(), std::nullopt, {}, {}, table);
        expect(static_cast<bool>(created), "WAB-52: lone hunter session creates");
        if (!created) continue;
        auto session = std::move(created).value();
        expect(static_cast<bool>(session.submit(command(0, 1, 0, 1, tactical::MovePayload{at(2000, -1500)}))), "ship move submits");
        expect(static_cast<bool>(session.submit(command(1, 1, 1, 1, tactical::AbilityPayload{tactical::AbilityKind::hunt, tactical::AbilityAction::activate}))), "ship Hunt submits");
        expect(static_cast<bool>(session.submit(command(32, 1, 2, 1, tactical::AttackPayload{3}))), "replacement attack submits");
        expect(static_cast<bool>(session.submit(command(33, 1, 3, 1, tactical::AbilityPayload{tactical::AbilityKind::hunt, tactical::AbilityAction::autofire_on}))), "autofire command is recordable");
        expect(static_cast<bool>(session.submit(command(34, 1, 4, 1, tactical::AbilityPayload{tactical::AbilityKind::hunt, tactical::AbilityAction::activate}))), "ship Hunt restarts");
        expect(static_cast<bool>(session.submit(command(35, 1, 5, 1, tactical::StopPayload{}))), "ship Stop submits");
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (std::uint64_t tick = 0; tick < 70; ++tick) {
            const auto stepped = session.step(executor);
            expect(static_cast<bool>(stepped), "lone hunter advances");
            if (!stepped) break;
            hashes.push_back(stepped.value().state_sha256);
            if (tick == 1 || tick == 31) {
                const auto movement = session.motion_state(1);
                expect(movement && movement->kind == tactical::MotionKind::path && movement->target == at(2000, -1500),
                    "WAB-04/53/56: activation and later service preserve a move already under way");
            }
            if (tick == 32) {
                const auto state = session.ability_state(1);
                expect(state && !state->slots[0].active && state->slots[0].ready_tick == 0,
                    "WAB-51: attack cancels a lone hunter without recharge");
                expect(state && state->slots[0].ended.cause == tactical::AbilityEndCause::new_order && state->slots[0].ended.tick == 32,
                    "AB-51: the attack order is the reason");
            }
            if (tick == 33) {
                const auto events = stepped.value().snapshot->events();
                expect(std::any_of(events.begin(), events.end(), [](const auto& event) {
                    return event.kind == tactical::EventKind::order_rejected && event.reason == tactical::RejectReason::ability_unavailable;
                }), "WAB-50: Hunt has no autofire");
            }
            if (tick >= 35) {
                const auto state = session.ability_state(1);
                const auto movement = session.motion_state(1);
                expect(state && !state->slots[0].active && state->slots[0].ready_tick == 0,
                    "WAB-51: Stop ends a lone hunter without recharge or later patrol restart");
                expect(movement && movement->kind == tactical::MotionKind::none,
                    "WAB-05/51: Stop ends the lone hunter's movement");
            }
        }
        if (baseline.empty()) baseline = hashes;
        else expect(hashes == baseline, "lone hunters remain deterministic");
    }
}


void test_hunt_session() {
    tactical::TacticalSetup initial;
    initial.seed = 1036;
    initial.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    initial.units = {{10, xwing_squadron, 1, at(-500, 0), math::identity_quat(), {}},
        {11, xwing_type, 1, at(-500, 0), math::identity_quat(), {}},
        {12, xwing_type, 1, at(-500, 0), math::identity_quat(), {}}};
    initial.squadrons = {{10, {11, 12}}};
    tactical::AbilityProfile hunt;
    hunt.kind = tactical::AbilityKind::hunt;
    tactical::AbilityTable table;
    table.profiles = {unit_of(xwing_type, hunt)};
    const std::vector<tactical::PlayerCommand> orders = {
        command(0, 1, 0, 10, tactical::AbilityPayload{tactical::AbilityKind::hunt, tactical::AbilityAction::activate}),
        command(20, 1, 1, 11, tactical::MovePayload{at(0, 0)}),
        command(30, 1, 2, 10, tactical::AbilityPayload{tactical::AbilityKind::hunt, tactical::AbilityAction::activate}),
        command(40, 1, 3, 10, tactical::AbilityPayload{tactical::AbilityKind::hunt, tactical::AbilityAction::deactivate}),
        command(45, 1, 4, 10, tactical::AbilityPayload{tactical::AbilityKind::hunt, tactical::AbilityAction::activate}),
        command(50, 1, 5, 10, tactical::GuardPayload{at(0, 0)}),
        command(55, 1, 6, 10, tactical::AbilityPayload{tactical::AbilityKind::hunt, tactical::AbilityAction::activate}),
        command(58, 2, 0, 10, tactical::StopPayload{}),
        command(60, 1, 7, 10, tactical::StopPayload{}),
        command(65, 1, 8, 10, tactical::AbilityPayload{tactical::AbilityKind::hunt, tactical::AbilityAction::activate}),
        command(70, 1, 9, 11, tactical::StopPayload{}),
    };
    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto created = tactical::TacticalSession::create(initial, {}, {}, hangar_motion(), std::nullopt, {}, {}, table);
        expect(static_cast<bool>(created), "WAB-50: hunt squadron session is valid");
        if (!created) continue;
        auto session = std::move(created).value();
        for (const auto& order : orders) expect(static_cast<bool>(session.submit(order)), "hunt command is recordable");
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (std::uint64_t tick = 0; tick < 110; ++tick) {
            auto stepped = session.step(executor);
            expect(static_cast<bool>(stepped), "hunt session step succeeds");
            if (!stepped) break;
            hashes.push_back(stepped.value().state_sha256);
            const auto a = session.ability_state(11), b = session.ability_state(12);
            const bool active = tick < 20 || (tick >= 30 && tick < 40) || (tick >= 45 && tick < 50)
                || (tick >= 55 && tick < 60) || (tick >= 65 && tick < 70);
            expect(a && b && a->slots[0].active == active && b->slots[0].active == active,
                "WAB-50/51: accepted orders and switch-off control the whole squadron; foreign Stop does not");
            if (tick == 40 || tick == 60 || tick >= 70) {
                const auto mind = session.squadron_state(10);
                expect(mind && mind->mode == tactical::SquadronMode::idle,
                    "WAB-05/51: switch-off and team/member Stop end patrol across later service ticks");
            }
            if (tick == 58) {
                const auto events = stepped.value().snapshot->events();
                expect(std::any_of(events.begin(), events.end(), [](const auto& event) {
                    return event.kind == tactical::EventKind::order_rejected
                        && event.reason == tactical::RejectReason::unit_not_owned;
                }), "WAB-51: a rejected foreign Stop leaves Hunt running");
            }
            if (tick == 0) {
                const auto units = session.units();
                const auto container = std::find_if(units.begin(), units.end(), [](const auto& unit) { return unit.entity_id == 10; });
                expect(container != units.end() && container->order.kind == tactical::OrderKind::attack_move,
                    "WAB-55: hunt sends the container on an attack-move");
                expect(a && a->slots[0].expires_tick == 0 && a->slots[0].ready_tick == 0 && !a->slots[0].autofire,
                    "WAB-50: no duration, recharge or autofire");
            }
        }
        if (baseline.empty()) baseline = hashes;
        else expect(hashes == baseline, "hunt hashes are equal for 1/2/4/8 workers");
        const auto encoded = tactical::write_replay(session.record());
        expect(static_cast<bool>(encoded), "HUNT uses the existing ability command encoding");
        if (!encoded) continue;
        const auto parsed = tactical::parse_replay(encoded.value());
        expect(parsed && parsed.value() == session.record(), "HUNT command bytes round trip");
        if (!parsed) continue;
        auto playback = tactical::TacticalSession::from_replay(parsed.value(), {}, {}, hangar_motion(), std::nullopt, {}, {}, table);
        expect(static_cast<bool>(playback), "HUNT opcode 8 round trip creates a session");
        if (playback) {
            for (std::size_t tick = 0; tick < hashes.size(); ++tick) {
                auto step = playback.value().step(executor);
                expect(step && step.value().state_sha256 == hashes[tick], "HUNT replay matches every live frame");
            }
        }
    }
}


void test_squadron_stealth() {
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto created = squadron_stealth_fixture();
        expect(static_cast<bool>(created), "WST-03: squadron cloak fixture creates");
        if (!created) { std::cerr << created.error().message << '\n'; continue; }
        auto world = std::move(created).value();
        const auto submit = [&](const tactical::PlayerCommand& item) {
            expect(static_cast<bool>(world.submit(item)), "WST-03: squadron command submits");
        };
        submit(command(0, 1, 0, 10, tactical::AttackPayload{2}));
        submit(command(0, 2, 0, 2, tactical::AttackPayload{10}));
        submit(command(40, 1, 1, 10, tactical::AbilityPayload{tactical::AbilityKind::stealth, tactical::AbilityAction::activate}));
        tactical::ObjectTurnUse reactivate;
        reactivate.unit = 10; reactivate.sequence = 0; reactivate.ability = tactical::AbilityKind::stealth;
        reactivate.action = tactical::AbilityAction::activate;
        submit(command(2700, 1, 2, 10, tactical::AttackPayload{2}));
        expect(static_cast<bool>(world.submit_object_turn({2740, reactivate})),
            "WST-03: named object-turn activation submits on the squadron container");
        // Explicit attacks remain usable while cloaked and their first shot ends the cloak (WST-05/10).
        submit(command(2750, 1, 3, 10, tactical::AttackPayload{2}));
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        bool fired_before = false, own_fired_before = false, explicit_shot = false;
        for (std::uint64_t frame = 0; frame <= 2760; ++frame) {
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "WST-03: squadron cloak step succeeds");
            if (!step) { std::cerr << step.error().message << '\n'; break; }
            hashes.push_back(step.value().state_sha256);
            if (frame == 39) {
                const auto mind = world.squadron_state(10);
                expect(mind && mind->target == 2,
                    "WST-03: fixture holds an explicit squadron attack before cloaking");
            }
            const bool hidden = (frame >= 40 && frame < 2440) || (frame >= 2740 && frame < 2750);
            for (const auto id : {11U, 12U}) {
                const auto state = world.ability_state(id);
                expect(state.has_value(), "WST-03: every live member retains its ability state");
                if (!state) continue;
                if (hidden) expect(state->stealth_on && state->slots[0].active,
                    "WST-03/10: all squadron members stay cloaked until expiry or a new explicit attack");
                if (hidden) {
                    const auto target = world.combat_state(id);
                    expect(target && target->attack_target == eawr::sim::invalid_entity_id,
                        "WST-03/10: a retained team attack cannot reinstall a cloaked member's target");
                }
                if (frame == 2440) expect(!state->stealth_on && !state->slots[0].active && state->slots[0].ready_tick == 2740,
                    "WST-04: 80-second cloak expires and recharges independently on every member");
            }
            if (hidden) {
                const auto mind = world.squadron_state(10);
                expect(mind && mind->target == eawr::sim::invalid_entity_id,
                    "WST-03: cloak activation releases the team's shared target");
                const auto visible = step.value().snapshot->visible_entities(2);
                expect(std::find(visible.begin(), visible.end(), 11) == visible.end()
                    && std::find(visible.begin(), visible.end(), 12) == visible.end()
                    && std::find(visible.begin(), visible.end(), 10) == visible.end(),
                    "WST-11/13: enemies without detection cannot see cloaked members or their container");
                if (frame != 40 && frame != 2740) {
                    const auto target = world.combat_state(2);
                    expect(target && target->attack_target == eawr::sim::invalid_entity_id,
                        "WST-11: the enemy releases the hidden squadron container as a held target");
                }
            }
            for (const auto& event : step.value().snapshot->combat_events()) {
                if (event.kind != tactical::CombatEventKind::weapon_fired) continue;
                fired_before = fired_before || frame < 40;
                own_fired_before = own_fired_before || (frame < 40 && (event.shooter == 11 || event.shooter == 12));
                // Commands and object turns follow the combat service of their activation tick.
                if (hidden && frame != 40 && frame != 2740 && (event.shooter == 2 || event.shooter == 11 || event.shooter == 12)) expect(false,
                    "WST-10/11: neither the cloaked squadron nor its undetecting enemy fires");
                if (frame >= 2750 && (event.shooter == 11 || event.shooter == 12)) {
                    if (!explicit_shot) {
                        const auto state = world.ability_state(event.shooter);
                        expect(state && !state->stealth_on,
                            "WST-05: the first shot after a fresh explicit attack ends that member's cloak");
                    }
                    explicit_shot = true;
                }
            }
        }
        expect(fired_before && own_fired_before && explicit_shot,
            "WST-05/10: fixture fires before cloak and after a fresh explicit attack");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "WST-03: squadron cloak hashes equal on 1/2/4/8 workers");
        const auto encoded = tactical::write_replay(world.record());
        const auto parsed = encoded ? tactical::parse_replay(encoded.value())
                                    : eawr::core::Result<tactical::TacticalReplay>::failure(encoded.error());
        expect(parsed && parsed.value() == world.record(), "WST-03: squadron cloak replay round-trips");
    }
}


void test_squadron_stealth_orders() {
    // Move, friendly Guard, each attack-endpoint path, mixed visibility, and each member-only seam.
    for (unsigned scenario = 0; scenario < 7; ++scenario) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const bool endpoint = scenario == 2 || scenario == 3;
            auto created = squadron_stealth_fixture(endpoint);
            expect(static_cast<bool>(created), "WST-03: cloak order fixture creates");
            if (!created) { std::cerr << created.error().message << '\n'; continue; }
            auto world = std::move(created).value();
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            const auto submit = [&](const tactical::PlayerCommand& item) {
                expect(static_cast<bool>(world.submit(item)), "WST-03: cloak order control submits");
            };
            const auto step = [&] {
                const auto result = world.step(executor);
                expect(static_cast<bool>(result), "WST-03: cloak order control steps");
                if (!result) { std::cerr << result.error().message << '\n'; return false; }
                hashes.push_back(result.value().state_sha256);
                return true;
            };
            const bool guard = scenario == 1 || scenario >= 5;
            if (guard) {
                tactical::GuardPayload order; order.target = 20;
                submit(command(0, 1, 0, 10, order));
            } else if (scenario == 0) submit(command(0, 1, 0, 10, tactical::MovePayload{at(500, 500)}));
            else submit(command(0, 1, 0, 10, tactical::AttackPayload{2}));
            if (scenario == 4) submit(command(0, 2, 0, 2, tactical::AttackPayload{10}));

            std::uint64_t activation = 40;
            math::Vec3 expected_endpoint{};
            bool path_found = false;
            while (world.completed_tick() < (endpoint ? 180U : 40U)) {
                if (!step()) break;
                if (!endpoint) continue;
                const auto team = world.squadron_state(10);
                if (team && team->attack_path && !team->attack_path->stack.empty()
                    && team->attack_path->stack.back().nodes.size() >= 2) {
                    expected_endpoint = team->attack_path->stack.back().nodes.back();
                    path_found = true;
                    activation = world.completed_tick();
                    break;
                }
            }
            if (endpoint) {
                expect(path_found, "WST-03: distant attack has an accepted path before cloaking");
                if (!path_found) continue;
            }
            const eawr::sim::EntityId requested = scenario >= 5 ? 11 : 10;
            if (scenario == 3 || scenario == 6) {
                tactical::ObjectTurnUse use;
                use.unit = requested; use.sequence = 0; use.ability = tactical::AbilityKind::stealth;
                use.action = tactical::AbilityAction::activate;
                expect(static_cast<bool>(world.submit_object_turn({activation, use})), "WST-03: object-turn cloak submits");
            } else submit(command(activation, 1, 1, requested,
                tactical::AbilityPayload{tactical::AbilityKind::stealth, tactical::AbilityAction::activate}));
            if (!step()) continue;
            auto team = world.squadron_state(10);
            expect(team.has_value(), "WST-03: cloaked team remains live");
            if (!team) continue;
            const auto rows = world.units();
            const auto container = std::find_if(rows.begin(), rows.end(), [](const auto& row) { return row.entity_id == 10; });
            expect(container != rows.end(), "WST-03: team order remains published");
            if (guard) {
                expect(team->mode == tactical::SquadronMode::escort && team->escorted == 20
                    && team->formation && team->formation->base_target == 20,
                    "WST-03: a friendly Guard keeps its escort and formation base through cloak activation");
                expect(container != rows.end() && container->order.kind == tactical::OrderKind::guard && container->order.target == 20,
                    "WST-03: friendly Guard retains its player order");
            } else if (scenario == 0) {
                expect(team->mode == tactical::SquadronMode::move && team->anchor == at(500, 500),
                    "WST-03: an ordinary move retains its destination through cloak activation");
                const auto before = container != rows.end() ? container->position : math::Vec3{};
                for (unsigned count = 0; count < 5; ++count) if (!step()) break;
                const auto moved = world.units();
                const auto after = std::find_if(moved.begin(), moved.end(), [](const auto& row) { return row.entity_id == 10; });
                expect(after != moved.end() && after->position != before, "WST-03: the cloaked squadron keeps moving");
            } else if (endpoint) {
                expect(team->target == eawr::sim::invalid_entity_id && team->mode == tactical::SquadronMode::move
                    && team->anchor == expected_endpoint, "WST-03: cloak replaces the attack with its accepted path endpoint");
            }
            if (scenario >= 5) {
                const auto first = world.ability_state(11), second = world.ability_state(12);
                expect(first && first->stealth_on && second && !second->stealth_on,
                    "WST-03: a member-addressed request switches only that member and keeps the team order");
            }
            if (scenario == 4) {
                submit(command(55, 1, 2, 10, tactical::MovePayload{at(1000, 0)}));
                submit(command(60, 1, 3, 11,
                    tactical::AbilityPayload{tactical::AbilityKind::stealth, tactical::AbilityAction::deactivate}));
                submit(command(61, 2, 1, 2, tactical::AttackPayload{10}));
                while (world.completed_tick() <= 62) {
                    const auto tick = world.completed_tick();
                    if (!step()) break;
                    if (tick == 60) {
                        const auto first = world.ability_state(11), second = world.ability_state(12);
                        expect(first && !first->stealth_on && second && second->stealth_on,
                            "WST-11: mixed visibility fixture has exactly one cloaked member");
                        const auto snapshot = world.snapshot();
                        const auto instances = snapshot->instances();
                        const auto published = std::find_if(instances.begin(), instances.end(), [](const auto& row) { return row.entity_id == 10; });
                        expect(published != instances.end() && !published->stealth_on && !published->stealth_invisible,
                            "WST-11/13: a mixed live roster keeps the container visible");
                        const auto visible = snapshot->visible_entities(2);
                        expect(std::find(visible.begin(), visible.end(), 10) != visible.end()
                            && std::find(visible.begin(), visible.end(), 11) != visible.end()
                            && std::find(visible.begin(), visible.end(), 12) == visible.end(),
                            "WST-13: a mixed team exposes the container and visible member only");
                    }
                    if (tick == 62) {
                        const auto enemy = world.combat_state(2);
                        expect(enemy && enemy->attack_target == 10, "WST-11: combat retains a visible mixed squadron as a target");
                    }
                }
            }
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "WST-03/11/13: cloak order controls equal on 1/2/4/8 workers");
        }
    }
}


void test_stealth_session() {
    tactical::UnitAbilityProfile mod_profile;
    mod_profile.stealth_detection_frames = 67;
    tactical::AbilityState mod_state;
    mod_state.stealth_on = true;
    mod_state.stealth_detected = 100;
    expect(!tactical::stealth_invisible(mod_state, 167, &mod_profile)
        && tactical::stealth_invisible(mod_state, 168, &mod_profile),
        "WST-09: non-default reveal hold includes its final frame");
    mod_profile.stealth_detection_frames = 0;
    expect(!tactical::stealth_invisible(mod_state, 100, &mod_profile)
        && tactical::stealth_invisible(mod_state, 101, &mod_profile),
        "WST-09: zero hold reveals only the detection frame");

    using Kind = tactical::AbilityKind;
    expect(tactical::ability_kind("Stealth") == Kind::stealth && tactical::to_string(Kind::stealth) == "STEALTH",
        "WST-01: STEALTH binds by name to kind 20");
    expect(static_cast<unsigned>(Kind::stealth) == 20U, "WST-01: coordinator-reserved kind number");
    expect(static_cast<bool>(tactical::validate_abilities(stealth_abilities(100))), "WST-02: a cloak with its handler is valid");
    auto orphan = stealth_abilities(100);
    orphan.profiles[0].special.clear();
    expect(!tactical::validate_abilities(orphan), "WST-02: a cloak without its nested handler is refused");
    expect(!tactical::validate_abilities(stealth_abilities(0)), "WST-05: a cloak without a time limit is refused");
    tactical::AbilityState probe;
    probe.stealth_on = true;
    expect(!tactical::stealth_invisible(probe, 30) && tactical::stealth_invisible(probe, 31),
        "WST-09: invisible once more than 30 frames passed since the last detection");

    for (const unsigned scenario : {0U, 1U}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto health = durability();
            for (auto& row : health.profiles) { row.max_hull = units(1000000); row.max_shields = {}; row.shield_refresh = {}; }
            tactical::WeaponProfile weapon;
            weapon.range = units(700); weapon.pulse_count = 1;
            weapon.cone_width = units(175); weapon.cone_height = units(160);
            weapon.opportunity_when_idle = true; weapon.opportunity_when_targeting = true;
            weapon.shot = tactical::ShotProfile{units(1), 0, units(25), units(700), true, true, {}};
            tactical::CombatProfile cloaked;
            cloaked.type_id = frigate_type; cloaked.max_attack_distance = units(700);
            cloaked.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
            cloaked.weapons = {weapon};
            tactical::CombatProfile gunner = cloaked;
            gunner.type_id = corvette_type;
            tactical::CombatProfile detector;
            detector.type_id = plain_type;
            detector.target_stealth = true;
            detector.stealth_detection_range = units(500);
            tactical::CombatTable combat; combat.profiles = {gunner, cloaked, detector};
            auto initial = setup();
            initial.units = {{1, frigate_type, 1, at(0, 0), math::identity_quat(), {}},
                // Turned 180 degrees about Z, so each gun faces the other (weapon cones point forward).
                {2, corvette_type, 2, at(300, 0), math::Quat{Fixed{}, Fixed{}, units(1), Fixed{}}, {}}};
            const std::vector<tactical::SensorProfile> sensors{
                {corvette_type, units(1000)}, {frigate_type, units(1000)}, {plain_type, units(1000)}};
            const auto abilities = stealth_abilities(scenario == 0 ? 400 : 100);
            auto created = tactical::TacticalSession::create(initial, sensors, health, {}, std::nullopt, combat, {}, abilities);
            expect(static_cast<bool>(created), "WST: stealth fixture creates");
            if (!created) { std::cerr << created.error().message << '\n'; continue; }
            auto world = std::move(created).value();
            const auto submit = [&](const tactical::PlayerCommand& item) {
                expect(static_cast<bool>(world.submit(item)), "WST: fixture command submits");
            };
            // The fixture's guns fire on orders: the enemy attacks the frigate before the cloak, and
            // again whenever the cloak should no longer hide it.
            submit(command(0, 2, 0, 2, tactical::AttackPayload{1}));
            submit(command(40, 1, 0, 1, tactical::AbilityPayload{Kind::stealth, tactical::AbilityAction::activate}));
            if (scenario == 1) submit(command(145, 2, 0, 2, tactical::AttackPayload{1}));
            if (scenario == 0) {
                submit(command(50, 2, 0, 2, tactical::AttackPayload{1}));
                submit(command(105, 2, 0, 2, tactical::AttackPayload{1}));
                submit(command(140, 2, 0, 2, tactical::StopPayload{}));
                submit(command(210, 2, 0, 2, tactical::AttackPayload{1}));
                submit(command(200, 1, 1, 1, tactical::AttackPayload{2}));
                submit(command(250, 1, 2, 1, tactical::AbilityPayload{Kind::stealth, tactical::AbilityAction::deactivate}));
            }
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            std::vector<std::uint64_t> enemy_shots, own_shots;
            bool hidden_rejected = false;
            for (std::uint64_t frame = 0; frame < 280; ++frame) {
                if (scenario == 0 && frame == 100) expect(static_cast<bool>(world.stage_spawn(
                    {3, plain_type, 2, at(0, 400), math::identity_quat(), {}})), "WST-08: the detector arrives");
                if (scenario == 0 && frame == 130) expect(static_cast<bool>(world.stage_remove(3)), "WST-08: the detector leaves");
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "WST: stealth step succeeds");
                if (!step) break;
                hashes.push_back(step.value().state_sha256);
                for (const auto& event : step.value().snapshot->combat_events()) {
                    if (event.kind != tactical::CombatEventKind::weapon_fired) continue;
                    if (event.shooter == 2) enemy_shots.push_back(frame);
                    if (event.shooter == 1) own_shots.push_back(frame);
                }
                for (const auto& event : step.value().snapshot->events())
                    hidden_rejected = hidden_rejected || (event.kind == tactical::EventKind::order_rejected
                        && event.reason == tactical::RejectReason::target_hidden && event.unit == 2);
                const auto state = world.ability_state(1);
                const auto instances = step.value().snapshot->instances();
                const auto self = std::find_if(instances.begin(), instances.end(), [](const auto& item) { return item.entity_id == 1; });
                if (!state || self == instances.end()) { expect(false, "WST: the cloaked unit lives"); break; }
                const auto bytes = world.canonical_state_bytes();
                const std::vector<std::uint8_t> tag{'S', 'T', 'L', 'H'};
                const bool block = std::search(bytes.begin(), bytes.end(), tag.begin(), tag.end()) != bytes.end();
                expect(block == state->stealth_on, "WST-03: the STLH block is written exactly while the cloak is on");
                expect(self->stealth_on == state->stealth_on, "WST-12: the snapshot publishes the cloak");
                if (frame == 40) {
                    expect(state->stealth_on && state->slots[0].active && state->stealth_detected == 0,
                        "WST-03: switching on cloaks undetected");
                    const auto combat_state = world.combat_state(1);
                    expect(combat_state && combat_state->attack_target == 0,
                        "WST-03: switching on drops the attack target");
                }
                if (frame == 60 || (scenario == 0 && frame == 180)) {
                    expect(self->stealth_invisible, "WST-09: hidden while no detector is near");
                    const auto seen = step.value().snapshot->visible_entities(2);
                    const auto own = step.value().snapshot->visible_entities(1);
                    expect(!std::binary_search(seen.begin(), seen.end(), 1) && std::binary_search(own.begin(), own.end(), 1),
                        "WST-13: the enemy no longer sees the cloaked unit; its owner does");
                }
                if (scenario == 0 && frame == 110) expect(state->stealth_on && !self->stealth_invisible && state->stealth_detected == frame,
                    "WST-08: a detector in range reveals the cloaked unit every frame");
                // The detector's last frame is 129; the unit stays seen while 129 + 30 is not before the frame.
                if (scenario == 0 && frame == 158) expect(!self->stealth_invisible, "WST-09: revealed for 30 frames after the detector left");
                if (scenario == 0 && frame == 159) expect(self->stealth_invisible, "WST-09: hidden once the detection lapsed");
                if (scenario == 0 && frame == 230) expect(!state->stealth_on && state->slots[0].active,
                    "WST-05: firing ends the cloak while the STEALTH countdown runs on");
                if (scenario == 0 && frame == 250) expect(!state->slots[0].active && state->slots[0].ready_tick > 250,
                    "WAB-05: a switch-off ends the slot with a share of the recharge");
                if (scenario == 1 && frame == 140) expect(!state->stealth_on && !state->slots[0].active
                    && state->slots[0].ready_tick == 140 + 90, "WST-05: the cloak ends with its time limit and recharges");
            }
            const auto shots_between = [](const std::vector<std::uint64_t>& shots, std::uint64_t from, std::uint64_t to) {
                return std::count_if(shots.begin(), shots.end(), [&](const auto frame) { return frame >= from && frame < to; });
            };
            expect(shots_between(enemy_shots, 0, 40) > 0, "WST: the enemy fires at the frigate before the cloak");
            expect(shots_between(enemy_shots, 41, 100) == 0, "WST-11: nothing fires at an uncountered cloak");
            expect(shots_between(own_shots, 41, 100) == 0, "WST-10: the cloaked unit finds no targets of its own");
            if (scenario == 0) {
                expect(hidden_rejected, "WST-11: an attack order on a hidden enemy is refused");
                expect(shots_between(enemy_shots, 100, 135) > 0, "WST-08/09: the detector's reveal lets the others fire");
                expect(shots_between(enemy_shots, 165, 200) == 0, "WST-09: hidden again once the detection lapsed");
                expect(shots_between(own_shots, 200, 230) > 0 && shots_between(enemy_shots, 205, 250) > 0,
                    "WST-05: its own shot breaks the cloak and the enemy fires again");
            } else {
                expect(shots_between(enemy_shots, 41, 140) == 0 && shots_between(enemy_shots, 141, 200) > 0,
                    "WST-05: the time limit ends the cloak");
            }
            if (reference.empty()) reference = hashes;
            else expect(reference == hashes, "WST: stealth hashes agree at 1/2/4/8 workers");
            const auto encoded = tactical::write_replay(world.record());
            const auto parsed = encoded ? tactical::parse_replay(encoded.value()) : eawr::core::Result<tactical::TacticalReplay>::failure({});
            expect(parsed && parsed.value() == world.record(), "WST: STEALTH commands round trip through the ability opcode");
        }
    }
}


// WST-03/04 (#1906): a Stealth_Duration_Multiplier upgrade lengthens the cloak's own count,
// trunc(Expiration_Seconds x m x 30) with m sampled at the switch-on, while the STEALTH slot keeps
// its plain countdown. Scenario 0 holds no upgrade; in scenario 1 the owner holds three: +0.25 and
// +0.5 in category 3 (the larger counts) and +0.1 in category 1 (added), so m = 1.6. In scenario 2
// an ally (player 3) holds an owner-only +0.5 and the enemy an all-allies +0.5: neither reaches the
// owner. In scenario 3 the ally holds the all-allies +0.5, so m = 1.5. WBR-02 scenarios 4..8 put the +0.5 on a
// live source instead (the station type's own player-ledger row): the owner's (m = 1.5), the owner's plus the
// held +0.1 of category 1 (m = 1.6, one shared per-category ledger), an enemy's all-allies row and an ally's
// owner-only row (neither reaches the owner, m = 1), and an ally's all-allies row (m = 1.5). Scenario 9 removes the owner's source before the switch-on (m = 1).
void test_stealth_duration_modifiers() {
    using Kind = tactical::AbilityKind;
    const auto seconds = [](const std::int64_t whole) { return Fixed::from_raw(whole * Fixed::scale); };
    expect(tactical::stealth_frames(seconds(60), decimal("1.25")) == 2250 && tactical::stealth_frames(seconds(60), decimal("1.5")) == 2700
        && tactical::stealth_frames(seconds(80), decimal("1.25")) == 3000 && tactical::stealth_frames(seconds(180), decimal("1.5")) == 8100,
        "WST-03: the stock cloaks' lengthened counts (Vengeance, TIE Phantom, Peacebringer)");
    expect(tactical::stealth_frames(seconds(3), decimal("1.25")) == 112, "WST-03: the count truncates (112.5 frames)");
    // 0.7 is just below 0.7 in Q24, so the exact product sits just below 210 and truncates to 209.
    expect(decimal("0.7").raw() * 300 < 210 * Fixed::scale && tactical::stealth_frames(seconds(10), decimal("0.7")) == 209,
        "WST-03: the exact Q24 product truncates on the edge, no host float");
    expect(tactical::stealth_frames(seconds(3), Fixed{}) == 90 && tactical::stealth_frames(seconds(3), decimal("-0.5")) == 90,
        "WST-03: a factor of 0 or less counts as 1");
    for (const unsigned scenario : {0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto abilities = stealth_abilities(90);
            // Scenario 0's seconds are one Q24 step short: the slot's 90 frames still time the plain cloak (TC-05).
            abilities.profiles[0].abilities[0].expiration_seconds = scenario == 0 ? Fixed::from_raw(3 * Fixed::scale - 1) : seconds(3);
            constexpr tactical::TypeId station = 98;
            auto initial = setup();
            initial.units = {{1, frigate_type, 1, at(0, 0), math::identity_quat(), {}},
                {2, station, 1, at(-2000, 0), math::identity_quat(), {}},
                {3, station, 2, at(2000, 0), math::identity_quat(), {}},
                {4, station, 3, at(-2000, 1000), math::identity_quat(), {}}};
            initial.players.push_back({3, 1, 3, tactical::player_flag_commandable});
            tactical::EconomyRules economy;
            economy.players = {{1, units(100), 25, false, {}, 1, 3}, {2, units(100), 25, false, {}, 1, 3},
                {3, units(100), 25, false, {}, 1, 3}};
            std::vector<tactical::BuildOption> options;
            for (const tactical::TypeId type : {90U, 91U, 92U, 93U}) {
                tactical::BuildOption option;
                option.type = type; option.kind = tactical::BuildKind::upgrade; option.queue = tactical::BuildQueue::upgrades;
                option.price = units(10); option.build_frames = 2; option.ai_build_frames = 2; option.available = true;
                options.push_back(option);
            }
            economy.menus = {{station, 1, options}, {station, 2, options}, {station, 3, options}};
            const auto upgrade = [](const tactical::TypeId type, const std::uint32_t category, const char* percentage, const bool allies) {
                tactical::UpgradeProfile profile;
                profile.type = type;
                profile.stealth_duration = {{category, decimal(percentage), allies}};
                return profile;
            };
            economy.upgrades = {upgrade(90, 3, "0.25", true), upgrade(91, 3, "0.5", true), upgrade(92, 1, "0.1", true),
                upgrade(93, 3, "0.5", false)};
            if (scenario >= 4) {
                tactical::CommandBonusProfile source;
                source.type = station; source.bonus.stacking_category = 3; source.bonus.applicable = {station};
                source.battlefield = true; source.apply_to_self = true;
                source.stealth_delta = decimal("0.5");
                source.all_allies = scenario == 6 || scenario == 8;
                source.enabled_players = {scenario == 6 ? 2U : scenario == 7 || scenario == 8 ? 3U : 1U};
                economy.command_bonuses = {source};
            }
            auto created = tactical::TacticalSession::create(initial, {}, durability(), {}, std::nullopt, {}, {}, abilities, economy);
            expect(static_cast<bool>(created), "WST-03: duration fixture creates");
            if (!created) { std::cerr << created.error().message << '\n'; continue; }
            auto world = std::move(created).value();
            const auto submit = [&](const tactical::PlayerCommand& item) {
                expect(static_cast<bool>(world.submit(item)), "WST-03: duration fixture command submits");
            };
            if (scenario == 1) {
                submit(command(0, 1, 0, 2, tactical::BuyPayload{90}));
                submit(command(0, 1, 1, 2, tactical::BuyPayload{91}));
                submit(command(0, 1, 2, 2, tactical::BuyPayload{92}));
            }
            if (scenario == 2) {
                submit(command(0, 3, 0, 4, tactical::BuyPayload{93}));
                submit(command(0, 2, 0, 3, tactical::BuyPayload{91}));
            }
            if (scenario == 3) submit(command(0, 3, 0, 4, tactical::BuyPayload{91}));
            if (scenario == 5) submit(command(0, 1, 0, 2, tactical::BuyPayload{92}));
            // WBR-02: removing the live source before the switch-on leaves the plain duration (scenario 4 without it).
            if (scenario == 9) expect(static_cast<bool>(world.stage_remove(2)), "WST-03: the source stages for removal");
            submit(command(20, 1, 3, 1, tactical::AbilityPayload{Kind::stealth, tactical::AbilityAction::activate}));
            // m = 1.6: trunc(3 x 1.6 x 30) = 144 frames from the switch-on, m = 1.5: 135; the slot's 90 run out first.
            const bool lengthened = scenario == 1 || scenario == 3 || scenario == 4 || scenario == 5 || scenario == 8;
            const std::uint64_t end = scenario == 1 || scenario == 5 ? 20 + 144 : (lengthened ? 20 + 135 : 20 + 90);
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            for (std::uint64_t frame = 0; frame < 200; ++frame) {
                const auto step = world.step(executor);
                expect(static_cast<bool>(step), "WST-03: duration step succeeds");
                if (!step) { std::cerr << step.error().message << '\n'; break; }
                hashes.push_back(step.value().state_sha256);
                const auto state = world.ability_state(1);
                if (!state) { expect(false, "WST-03: the cloaked unit lives"); break; }
                const auto bytes = world.canonical_state_bytes();
                const std::vector<std::uint8_t> tag{'S', 'T', 'L', 'X'};
                const bool block = std::search(bytes.begin(), bytes.end(), tag.begin(), tag.end()) != bytes.end();
                expect(block == (lengthened && state->stealth_on), "WST-03: the STLX block is written exactly while a lengthened cloak is on");
                if (frame == 20) expect(state->stealth_on && state->stealth_end == (lengthened ? end : 0),
                    "WST-03: the switch-on samples the owner's modifiers");
                if (frame == 20 + 90) expect(!state->slots[0].active && state->slots[0].ready_tick == 20 + 90 + 90,
                    "WST-04: the slot expires on its plain countdown and recharges");
                if (frame + 1 == end) expect(state->stealth_on, "WST-04: the cloak is on until its own count ends");
                if (frame == end) expect(!state->stealth_on && state->stealth_end == 0, "WST-04: the cloak ends with its own count");
                if (lengthened && frame == 130) expect(state->stealth_on && !state->slots[0].active,
                    "WST-04: the slot's expiry leaves a lengthened cloak on");
            }
            if (reference.empty()) reference = hashes;
            else expect(reference == hashes, "WST-03: duration hashes agree at 1/2/4/8 workers");
        }
    }
}

} // namespace ability_tests
