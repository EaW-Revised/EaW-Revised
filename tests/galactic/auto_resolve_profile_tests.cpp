// #3148 step 2: the combat profiles of the modern auto-resolver, built from hand-made unit tables.
#include "galactic_support.hpp"
#include "eawr/campaign/auto_resolve_exchange.hpp"
#include "eawr/campaign/auto_resolve_profile_content.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/core/object_type_crc.hpp"

#include <algorithm>
#include <array>
#include <functional>
#include <map>

#include <string>
#include <vector>

namespace {
using namespace eawr::campaign;
using galactic_test::expect;
using eawr::sim::math::Fixed;
namespace units = eawr::units;

Fixed f(const std::int64_t value) { return Fixed::from_raw(value * Fixed::scale); }
bool near(const Fixed value, const std::int64_t hundredths) {
    const auto difference = value.raw() - hundredths * Fixed::scale / 100;
    return difference < Fixed::scale / 50 && difference > -Fixed::scale / 50;
}

units::Weapon bolts(const std::int64_t range, const std::uint32_t pulses) {
    units::Weapon weapon;
    weapon.cone_width_degrees = f(360);
    weapon.projectile = "Bolt";
    weapon.projectile_index = 0;
    weapon.min_recharge_seconds = f(1);
    weapon.max_recharge_seconds = f(1);
    weapon.pulse_count = pulses;
    weapon.pulse_delay_seconds = Fixed::from_raw(Fixed::scale / 5);
    if (range) weapon.range = f(range);
    return weapon;
}

units::UnitTables tables() {
    units::UnitTables out;
    out.categories = {{"Fighter", 1}, {"Corvette", 2}, {"Capital", 4}, {"Bomber", 8}};
    out.constants.damage_to_armor = {{"Laser", "Plate", f(2)}, {"Torpedo", "Plate", f(4)}};
    units::Projectile bolt;
    bolt.id = "Bolt";
    bolt.damage = f(10);
    bolt.damage_type = "Laser";
    bolt.max_speed = f(100);
    bolt.does_shield_damage = true;
    bolt.does_hitpoint_damage = true;
    out.projectiles.push_back(bolt);
    // A torpedo passes the shields.
    units::Projectile torpedo = bolt;
    torpedo.id = "Torpedo";
    torpedo.damage_type = "Torpedo";
    torpedo.does_shield_damage = false;
    out.projectiles.push_back(torpedo);

    units::UnitType carrier;
    carrier.id = "Carrier";
    carrier.kind = units::UnitKind::ship;
    carrier.category_mask = {"Capital"};
    carrier.category_bits = 4;
    carrier.hull = f(100);
    carrier.shielded = true;
    carrier.shield_points = f(50);
    carrier.shield_refresh_rate = f(5);
    carrier.armor_type = "Plate";
    units::Hardpoint gun;
    gun.id = "Gun";
    gun.type = units::HardpointType::weapon_laser;
    gun.destroyable = true;
    gun.health = f(40);
    gun.weapon = bolts(1000, 2);
    gun.weapon->inaccuracy = {{"Fighter", f(70)}};
    units::Hardpoint bay;
    bay.id = "Bay";
    bay.type = units::HardpointType::fighter_bay;
    carrier.hardpoints = {gun, bay};
    units::Spawner spawner;
    spawner.starting = {{"Wing", 1, 2}};
    spawner.reserves = {{"Wing", 1, -1}};
    spawner.delay_seconds = f(5);
    carrier.spawner = spawner;

    units::UnitType wing;
    wing.id = "Wing";
    wing.kind = units::UnitKind::squadron;
    wing.category_mask = {"Fighter"};
    wing.category_bits = 1;
    wing.members.assign(3, {"Dart", 2, {}});

    units::UnitType dart;
    dart.id = "Dart";
    dart.kind = units::UnitKind::craft;
    dart.category_mask = {"Fighter"};
    dart.category_bits = 1;
    dart.hull = f(10);
    dart.movement.max_speed = f(5);
    dart.movement.max_rate_of_turn = f(5);
    dart.targeting_max_attack_distance = f(500);
    dart.weapon = bolts(0, 1);

    // A bomber: a gun that may not fire at corvettes or capital ships, a torpedo that may not fire at fighters or bombers.
    units::UnitType raider = dart;
    raider.id = "Raider";
    raider.category_mask = {"Bomber"};
    raider.category_bits = 8;
    raider.weapon.reset();
    raider.shielded = false;
    units::Hardpoint nose;
    nose.id = "Nose";
    nose.type = units::HardpointType::weapon_laser;
    nose.weapon = bolts(500, 1);
    nose.weapon->category_restrictions = {"Corvette", "Capital"};
    units::Hardpoint tube = nose;
    tube.id = "Tube";
    tube.type = units::HardpointType::weapon_torpedo;
    tube.weapon->projectile = "Torpedo";
    tube.weapon->projectile_index = 1;
    tube.weapon->category_restrictions = {"Fighter", "Bomber"};
    raider.hardpoints = {nose, tube};

    units::UnitType gunboat = carrier;
    gunboat.id = "Gunboat";
    gunboat.category_mask = {"Corvette"};
    gunboat.category_bits = 2;
    gunboat.hardpoints = {gun};
    gunboat.spawner.reset();

    out.units = {carrier, wing, dart, raider, gunboat};
    out.rebuild_unit_name_index();
    return out;
}

units::GalacticTypeTable galactic() {
    units::GalacticTypeTable out;
    units::GalacticType carrier;
    carrier.name = "Carrier";
    carrier.ai_combat_power = f(100);
    carrier.category_mask = {"Capital"};
    units::GalacticType ghost = carrier;
    ghost.name = "Ghost";
    ghost.ai_combat_power = f(50);
    units::GalacticType walkers = carrier;
    walkers.name = "Walkers";
    walkers.land_behavior = {"DUMMY_GROUND_COMPANY"};
    units::GalacticType prop = carrier;
    prop.name = "Prop";
    prop.ai_combat_power.reset();
    units::GalacticType raider = carrier;
    raider.name = "Raider";
    raider.category_mask = {"Bomber"};
    units::GalacticType gunboat = carrier;
    gunboat.name = "Gunboat";
    gunboat.category_mask = {"Corvette"};
    out.types = {carrier, ghost, walkers, prop, raider, gunboat};
    out.rebuild_name_index();
    return out;
}

AutoResolveProfiles build(const std::size_t workers, std::vector<eawr::core::LoadNote>& notes) {
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    const auto source = prepare_auto_resolve_profiles(tables(), galactic(), {});
    // Half widths a quarter of these: fighters 20, the capital ship 200, the corvette 100.
    set_auto_resolve_select_box(*source, "Dart", f(80));
    set_auto_resolve_select_box(*source, "Carrier", f(800));
    set_auto_resolve_select_box(*source, "Gunboat", f(400));
    auto built = build_auto_resolve_profiles(*source, executor, &notes);
    expect(static_cast<bool>(built), "profiles build from hand-made tables");
    return built ? std::move(built).value() : AutoResolveProfiles{};
}

void profiles_read_the_fought_battles_values() {
    std::vector<eawr::core::LoadNote> notes;
    const auto profiles = build(1, notes);
    const auto* carrier = find_auto_resolve_profile(profiles, "carrier");
    const auto* wing = find_auto_resolve_profile(profiles, "Wing");
    const auto* ghost = find_auto_resolve_profile(profiles, "Ghost");
    expect(carrier && wing && ghost && profiles.types.size() == 7, "the types that can fight, then the carried squadron");
    expect(find_auto_resolve_profile(profiles, "Walkers") && find_auto_resolve_profile(profiles, "Prop"),
        "independent base and source lookups have entries");
    if (!carrier || !wing || !ghost) return;
    // Its own gun only: 2 x 10 damage over 30 + 6 frames. The craft are not counted in.
    expect(!carrier->fallback && carrier->weapons.size() == 1 && near(carrier->weapons[0].dps, 1667), "the carrier's own gun");
    // DG-24: twice 70 around a half width of 20 against fighters; nothing scatters against the other classes.
    expect(profiles.half_widths.size() == 4 && near(profiles.half_widths[0], 2000) && near(profiles.half_widths[2], 20000)
            && near(profiles.half_widths[1], 10000) && near(profiles.half_widths[3], 7200),
        "a class's half width is its types' mean, and a class without one takes the mean of all");
    expect(carrier->weapons.size() == 1 && carrier->weapons[0].hit_share.size() == 4 && near(carrier->weapons[0].hit_share[0], 2)
            && near(carrier->weapons[0].hit_share[2], 100),
        "the authored inaccuracy sets the hit share");
    // The tactical space health multiplier defaults to 3/2. Shields are not multiplied.
    expect(near(carrier->hull, 15000) && near(carrier->shields, 5000) && near(carrier->recharge, 500), "hull and shields");
    expect(carrier->category == 2 && carrier->role_mask == 4, "class and roles come from the data's enum");
    expect(carrier->craft.size() == 1 && profiles.types[carrier->craft[0].type].type == "Wing" && carrier->craft[0].starting == 2
            && carrier->craft[0].reserve == 0xffffffffU && near(carrier->craft[0].release_seconds, 500)
            && carrier->tier_craft[5].size() == 1,
        "the hangar as a battle holds it");
    // A craft of Max_Speed 5 covers 5 per frame in a battle (MV-01), so it crosses 300 in 60 frames: 2 s here.
    expect(near(wing->speed, 15000), "speed is per second, as long as the simulation needs for the way");
    // Three craft, each 10 damage over 30 frames plus the object weapon's mean jitter of 5.
    expect(wing->weapons.size() == 1 && near(wing->weapons[0].dps, 2571) && near(wing->hull, 4500), "a squadron sums its craft");
    expect(carrier->armour_type < profiles.armour_types.size() && !profiles.armour.empty()
            && near(profiles.armour[carrier->weapons[0].damage_type][carrier->armour_type], 200),
        "damage to armour from the loaded table");
    expect(ghost->fallback && ghost->fallback_reason == "no tactical data" && near(ghost->hull, 10000),
        "a type without data is scaled to its class");
    expect(notes.size() == 2 && notes[0].code == "EAWR-LOAD-1260" && notes[0].message.find("Ghost") != std::string::npos,
        "one note names the types that stand in");
}

ExchangeBattle gathered(const AutoResolveProfiles& profiles, const units::GalacticTypeTable& types, bool ally = false, bool base = false) {
    ConflictRecord record;
    record.id = 99;
    record.planet = 1;
    record.layer = BattleLayer::space;
    record.invader = 2;
    record.defender = 3;
    AutoResolveRoster roster;
    roster.planet.id = 1;
    roster.planet.owner = 3;
    if (base) roster.planet.base_type = "Prop";
    roster.tech = {{2, 0}, {3, 0}};
    const auto add = [&](unsigned owner, const char* name) {
        auto& unit = roster.objects.emplace_back();
        unit.id = roster.objects.size() + 10;
        unit.owner = owner;
        unit.original_type = name;
        unit.space_capable = true;
        (owner == 3 ? roster.defender_entries : roster.invader_entries).push_back(unit.id);
    };
    add(3, "Carrier");
    if (ally) add(3, "Gunboat");
    add(2, "Gunboat");
    const auto sides = gather_auto_resolve_sides(record, roster, types);
    ExchangeBattle battle;
    expect(static_cast<bool>(sides), "synthetic space roster gathers");
    if (!sides) return battle;
    for (const auto& side : sides.value().sides) {
        auto& dest = battle.sides[side.owner == 3 ? 1 : 0];
        dest.owner = side.owner;
        for (const auto& unit : side.combatants) {
            const auto* p = find_auto_resolve_profile(profiles, unit.type);
            expect(p && find_auto_resolve_profile(profiles, unit.bonus_type), "both gathered identities exist");
            if (!p) continue;
            auto& entry = dest.roster.emplace_back();
            entry.unit = unit;
            entry.profile = static_cast<std::uint32_t>(p - profiles.types.data());
        }
    }
    return battle;
}

AutoResolveProfiles loaded_profiles(const units::UnitTables& data, const units::GalacticTypeTable& types) {
    const eawr::platform::ThreadWorkerAdapter pool(2);
    return build_auto_resolve_profiles(*prepare_auto_resolve_profiles(data, types, {}), pool, nullptr).value();
}

void replacement_and_base() {
    auto types = galactic();
    types.types[0].unique_space_unit = "Raider";
    types.types[0].ai_combat_power.reset();
    types.types[0].can_participate_in_space = true;
    auto data = tables();
    data.units[0].production.campaign_defence.emplace_back().defence = Fixed::from_raw(Fixed::scale / 4);
    const auto profiles = loaded_profiles(data, types);
    const auto battle = gathered(profiles, types, false, true);
    const auto& roster = battle.sides[1].roster;
    expect(roster.size() == 2 && roster.front().unit.type == "Raider" && roster.front().unit.bonus_type == "Carrier"
        && roster.back().unit.type == "Prop", "direct source, unique replacement and independent planet base");
    const auto fight = auto_resolve_exchange(battle, profiles);
    expect(fight.error == ExchangeOutcome::Error::none && fight.used_fallback, "lightweight base survives profile lookup");
}

void degraded_rows() {
    auto data = tables();
    const auto types = galactic();
    data.units[0].spawner.reset();
    auto& bad = data.units[0].hardpoints[0];
    bad.health.reset();
    bad.weapon->projectile_index = units::no_index;
    for (auto& gun : data.units[3].hardpoints) gun.requires_manual_target = true;
    const auto source = prepare_auto_resolve_profiles(data, types, {});
    std::vector<eawr::core::LoadNote> notes;
    const eawr::platform::ThreadWorkerAdapter pool(2);
    const auto profiles = build_auto_resolve_profiles(*source, pool, &notes).value();
    const auto& damaged = profiles.types[0];
    const auto& manual = profiles.types[4];
    const auto& healthy = profiles.types[5];
    expect(damaged.hull == f(150) && damaged.shields == f(50) && damaged.fallback && !damaged.weapons.empty()
        && damaged.fallback_reason == "missing weapon data", "only rejected gun estimated");
    expect(manual.weapons.empty() && !manual.fallback, "manual-only body remains unarmed");
    expect(healthy.hull == f(150) && healthy.shields == f(50) && !healthy.weapons.empty() && !healthy.fallback,
        "bad hardpoint does not erase healthy durability");
    expect(std::any_of(notes.begin(), notes.end(), [](const auto& note) { return note.object == "Carrier" && note.tag == "Health"; }),
        "repair identifies affected body");
    expect(auto_resolve_exchange(gathered(profiles, types), profiles).used_fallback, "degraded profile fights");
}

void mounts_and_repeats() {
    auto types = galactic();
    auto data = tables();
    data.units[0].spawner.reset();
    auto& guns = data.units[0].hardpoints;
    auto& gun = guns.front();
    gun.weapon->cone_width_degrees = f(0);
    expect(loaded_profiles(data, types).types[0].weapons.empty(), "zero width hardpoint");
    gun.manual_is_turret = true;
    gun.manual_yaw_extent = f(30);
    expect(loaded_profiles(data, types).types[0].weapons.empty(), "required turret without frame");
    using V = eawr::sim::math::Vec3;
    gun.attachment.position = gun.manual_turret.position = V{};
    gun.manual_turret.axes = std::array<V, 3>{V{f(1), {}, {}}, V{{}, f(1), {}}, V{{}, {}, f(1)}};
    gun.attachment.axes = std::array<V, 3>{V{{}, f(-1), {}}, V{f(1), {}, {}}, V{{}, {}, f(1)}};
    const auto rotated = loaded_profiles(data, types);
    expect(!rotated.types[0].weapons.empty() && near(rotated.types[0].weapons.front().dps, 278), "side turret spans thirty degrees");
    gun.attachment.axes = gun.manual_turret.axes;
    const auto forward = loaded_profiles(data, types);
    expect(!forward.types[0].weapons.empty() && near(forward.types[0].weapons.front().dps, 556), "turned frame faces forward");
    data.constants.scalars.push_back({"Diminishing_Firepower", {}, "0, 0.1, 1, 1, 3, 0.5"});
    types.types[5].category_mask.push_back("Bomber");
    const auto slow = loaded_profiles(data, types);
    auto rapid = gun;
    rapid.id = "Rapid";
    rapid.weapon->category_restrictions = {"Bomber"};
    rapid.weapon->pulse_count = 100;
    rapid.weapon->pulse_delay_seconds = f(0);
    guns.push_back(rapid);
    const auto mixed = loaded_profiles(data, types);
    const auto battle = gathered(mixed, types);
    expect(mixed.types[0].weapons.size() == 2 && auto_resolve_exchange(battle, mixed) == auto_resolve_exchange(battle, slow),
        "a secondary exclusion cannot reduce another mount's rate");
    data.units[0].attack_category_restrictions = 8;
    const auto restricted = loaded_profiles(data, types);
    guns.front().weapon->opportunity_fire_when_targeting = true;
    const auto opportunity = loaded_profiles(data, types);
    expect(auto_resolve_attack(restricted, restricted.types[0], restricted.types[5]).hull == f(0)
        && auto_resolve_exchange(battle, opportunity) == auto_resolve_exchange(battle, slow),
        "only independent opportunity fire bypasses a ship restriction");
    expect(auto_resolve_attack(mixed, mixed.types[0], mixed.types[5]).first_hit_credit.raw() < 0,
        "signed first-hit correction uses the far endpoint");
}

void campaign_bonuses() {
    auto data = tables();
    auto types = galactic();
    data.units[0].spawner.reset();
    auto& defence = data.units[0].production.campaign_defence.emplace_back();
    defence.name = "Guard";
    defence.enabled = true;
    defence.defence = Fixed::from_raw(Fixed::scale / 4);
    const auto active = loaded_profiles(data, types);
    const auto battle = gathered(active, types, true);
    const auto protected_side = auto_resolve_exchange(battle, active);
    defence.enabled = false;
    const auto disabled = auto_resolve_exchange(battle, loaded_profiles(data, types));
    expect(protected_side.error == ExchangeOutcome::Error::none && protected_side != disabled, "incoming player defence");
    data.campaign_ability_locks.push_back({3, "Carrier", "Guard", true});
    expect(auto_resolve_exchange(battle, loaded_profiles(data, types)) == protected_side, "player override");
    auto& rows = data.units[0].production.combat_bonuses;
    for (unsigned i : {1U, 2U}) {
        auto& bonus = rows.emplace_back();
        bonus.filter.applicable_types = {eawr::core::object_type_crc("Gunboat")};
        bonus.stacking_category = i;
        bonus.percentages[1] = f(9);
        const auto high = loaded_profiles(data, types);
        bonus.percentages[1] = f(8);
        const auto normal = loaded_profiles(data, types);
        expect(high == normal, "authored command bonus is normalized");
        auto external = normal;
        for (auto& b : external.types.front().bonuses) if (!b.player_wide) b.percentages[1] = f(300000000000LL);
        expect(auto_resolve_exchange(battle, external) == auto_resolve_exchange(battle, normal), "bounded external stacks");
    }
}

void unusual_inputs() {
    auto data = tables();
    auto types = galactic();
    types.types[0].company_units = {"Walkers"};
    auto& bonus = data.units[0].production.combat_bonuses.emplace_back();
    bonus.filter.applicable_types = {eawr::core::object_type_crc("Gunboat")};
    bonus.percentages[3] = f(1);
    types.types[5].ai_combat_power.reset();
    types.types[5].land_behavior = {"LAND"};
    types.types[5].can_participate_in_space = true;
    auto& burst = *data.units[0].hardpoints[0].weapon;
    burst.pulse_count = 2000001;
    burst.pulse_delay_seconds = f(10000);
    auto& free_gun = *data.units[4].hardpoints[0].weapon;
    free_gun.pulse_count = 10;
    free_gun.pulse_delay_seconds = free_gun.min_recharge_seconds = free_gun.max_recharge_seconds = f(0);
    data.units[3].hardpoints.clear();
    types.types[4].ai_combat_power = f(100000);
    const auto source = prepare_auto_resolve_profiles(data, types, {});
    const eawr::platform::ThreadWorkerAdapter pool(2);
    std::vector<eawr::core::LoadNote> notes;
    const auto built = build_auto_resolve_profiles(*source, pool, &notes);
    expect(static_cast<bool>(built), "extreme timing builds");
    if (!built) return;
    const auto& result = built.value();
    const auto exchange = auto_resolve_exchange(gathered(result, types), result);
    expect(exchange.error == ExchangeOutcome::Error::none && exchange.committed[0].raw() > 0, "extreme bursts reach exchange");
    const auto* carrier = find_auto_resolve_profile(result, "Carrier");
    const auto* scripted = find_auto_resolve_profile(result, "Gunboat");
    const auto* unarmed = find_auto_resolve_profile(result, "Raider");
    expect(carrier && carrier->bonuses.size() == 1 && carrier->bonuses.front().recipients.size() == 1
        && &result.types[carrier->bonuses.front().recipients.front()] == scripted, "named recipient stays exact");
    expect(carrier && carrier->weapons.size() == 1 && carrier->weapons.front().dps.raw() > 0
        && carrier->weapons.front().dps < Fixed::from_raw(Fixed::scale / 500), "wide burst gap remains slow");
    expect(scripted && scripted->weapons.size() == 1 && scripted->weapons.front().dps == f(300), "free scripted ship fires once per frame");
    expect(unarmed && unarmed->hull == f(15) && unarmed->weapons.empty() && !unarmed->fallback,
        "an unarmed body keeps its hull and gains no gun");
    expect(find_auto_resolve_profile(result, "Walkers") && notes.size() == 2, "distinct company source and per-type notes");
}

void profiles_do_not_depend_on_the_workers() {
    std::vector<eawr::core::LoadNote> notes;
    const auto one = build(1, notes);
    for (const std::size_t workers : {2U, 4U, 8U}) {
        std::vector<eawr::core::LoadNote> other;
        expect(build(workers, other) == one && other == notes, "equal on 1, 2, 4 and 8 workers");
    }
}

// #14030: names without a body, a repeated unit name, bodies reached twice and roles that differ outside the mask.
void a_wide_source_gives_the_same_profiles_for_any_executor() {
    auto data = tables();
    auto types = galactic();
    data.constants.scalars.push_back({"Diminishing_Firepower", {}, "0, 0.1, 1, 1, 3, 0.5"});
    auto shadow = data.units[4];
    shadow.id = "GUNBOAT"; // the first row of a name answers for it
    shadow.shield_points = f(7);
    data.units.push_back(shadow);
    auto& bonus = data.units[0].production.combat_bonuses.emplace_back();
    bonus.filter.applicable_categories = 1 | 2;
    bonus.filter.excluded_types = {eawr::core::object_type_crc("Wing")};
    bonus.percentages[1] = f(1);
    for (int i = 0; i < 200; ++i) {
        units::GalacticType bare = types.types[1];
        bare.name = "Bare" + std::to_string(i);
        bare.category_mask = {i % 2 ? "Capital" : "Corvette", i % 3 ? "Fighter" : "Bomber"};
        types.types.push_back(bare);
    }
    data.rebuild_unit_name_index();
    types.rebuild_name_index();
    struct Broken final : eawr::sim::PartitionExecutor {
        std::size_t worker_count() const noexcept override { return 1; }
        eawr::core::Result<void> execute(std::size_t, const std::function<void(std::size_t)>&) const override {
            return eawr::core::Result<void>::failure({});
        }
    };
    const eawr::sim::InlineExecutor serial;
    std::vector<eawr::core::LoadNote> notes;
    const auto reference = build_auto_resolve_profiles(*prepare_auto_resolve_profiles(data, types, {}), serial, &notes).value();
    const auto compare = [&](const eawr::sim::PartitionExecutor& copy, const eawr::sim::PartitionExecutor& pool) {
        std::vector<eawr::core::LoadNote> other;
        const auto source = prepare_auto_resolve_profiles(data, types, {}, {}, &copy);
        return build_auto_resolve_profiles(*source, pool, &other).value() == reference && other == notes;
    };
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        expect(compare(pool, pool), "every raw field and note is equal however the rows are copied");
    }
    expect(compare(Broken{}, serial), "an executor that fails leaves the copy to the calling thread");
    const auto* gunboat = find_auto_resolve_profile(reference, "Gunboat");
    const auto* carrier = find_auto_resolve_profile(reference, "Carrier");
    const auto* bare = find_auto_resolve_profile(reference, "Bare199");
    expect(gunboat && near(gunboat->shields, 5000), "the first unit of a repeated name is used");
    expect(bare && bare->fallback && bare->fallback_reason == "no tactical data", "a name without a body stays resolvable");
    expect(carrier && carrier->bonuses.size() == 1 && carrier->bonuses[0].recipients.size() == 2
        && reference.types[carrier->bonuses[0].recipients[0]].type == "Gunboat"
        && reference.types[carrier->bonuses[0].recipients[1]].type == "Wing",
        "a squadron whose container is excluded is reached once through its craft");
    // Fighters and corvettes that differ in roles the carrier's guns ignore share one repeat factor per class.
    expect(carrier && carrier->mixed_repeat.empty() && !carrier->weapons.empty() && carrier->weapons[0].repeat_factor.size() == 4,
        "roles outside the guns' exclusions add no mixed repeat");
}

// A bomber against each class: torpedoes alone against ships, the gun alone against small craft.
void a_bomber_is_at_its_best_against_large_ships() {
    std::vector<eawr::core::LoadNote> notes;
    const auto profiles = build(1, notes);
    const auto* raider = find_auto_resolve_profile(profiles, "Raider");
    const auto* carrier = find_auto_resolve_profile(profiles, "Carrier");
    const auto* gunboat = find_auto_resolve_profile(profiles, "Gunboat");
    const auto* wing = find_auto_resolve_profile(profiles, "Wing");
    expect(raider && carrier && gunboat && wing, "the matchup profiles exist");
    if (!raider || !carrier || !gunboat || !wing) return;
    // Each weapon: 10 damage over 30 frames. Against armour "Plate": bolts x2, torpedoes x4.
    const auto capital = auto_resolve_attack(profiles, *raider, *carrier);
    const auto corvette = auto_resolve_attack(profiles, *raider, *gunboat);
    const auto fighter = auto_resolve_attack(profiles, *raider, *wing);
    expect(near(capital.bypass, 4000) && near(capital.hull, 0) && near(capital.shields, 0), "torpedoes against a capital ship");
    expect(near(corvette.bypass, 4000) && near(corvette.hull, 0), "torpedoes against a corvette");
    expect(near(fighter.hull, 1000) && near(fighter.bypass, 0), "the gun against fighters");
}

// DG-24: a heavy gun that scatters against fighters does far less to them than to a capital ship.
void a_heavy_gun_seldom_hits_a_fighter() {
    std::vector<eawr::core::LoadNote> notes;
    const auto profiles = build(1, notes);
    const auto* carrier = find_auto_resolve_profile(profiles, "Carrier");
    const auto* wing = find_auto_resolve_profile(profiles, "Wing");
    if (!carrier || !wing) return;
    const auto fighter = auto_resolve_attack(profiles, *carrier, *wing);
    const auto capital = auto_resolve_attack(profiles, *carrier, *carrier);
    expect(near(fighter.hull, 34) && near(capital.hull, 3333), "2 percent of the shots meet a fighter");
}

// The land rules live beside the space ones and must not move them: the exact Q24 values, not a tolerance.
void space_values_stay_exact() {
    namespace math = eawr::sim::math;
    std::vector<eawr::core::LoadNote> notes;
    const auto profiles = build(1, notes);
    const auto* carrier = find_auto_resolve_profile(profiles, "Carrier");
    if (!carrier || carrier->weapons.size() != 1 || carrier->weapons[0].hit_share.size() != 4) {
        expect(false, "the carrier's one scattering gun");
        return;
    }
    // 2 pulses, 6 frames apart, over a recharge of 30: one per 18 frames.
    const auto rate = math::divide(f(30), f(18)).value();
    expect(carrier->weapons[0].shots == rate && carrier->weapons[0].dps == math::multiply(f(10), rate).value(), "exact rate and damage");
    const auto side = math::divide(f(20), f(140)).value(); // a half width of 20 in twice the authored 70
    expect(carrier->weapons[0].hit_share[0] == math::multiply(side, side).value(), "a space shot still scatters twice as far");
    expect(!profiles.land && std::all_of(profiles.types.begin(), profiles.types.end(), [](const auto& type) { return type.members == 1; }),
        "no space type has land members");
}

// Land (#14111). Rifles scatter, rockets break steel, the shell harms through its blast alone.
units::UnitTables land_tables() {
    units::UnitTables out;
    out.domain = eawr::sim::tactical::BattleDomain::land;
    out.categories = {{"Infantry", 1}, {"Vehicle", 2}, {"Air", 4}, {"Structure", 8}};
    out.constants.damage_to_armor = {{"Rocket", "Steel", f(20)}, {"Laser", "Flesh", Fixed::from_raw(Fixed::scale / 2)}};
    units::Projectile bolt;
    bolt.id = "Bolt";
    bolt.damage = f(10);
    bolt.damage_type = "Laser";
    bolt.max_speed = f(100);
    bolt.does_shield_damage = bolt.does_hitpoint_damage = true;
    units::Projectile rocket = bolt;
    rocket.id = "Rocket";
    rocket.damage_type = "Rocket";
    units::Projectile shell = bolt;
    shell.id = "Shell";
    shell.damage = f(0);
    shell.blast.damage = f(40);
    shell.blast.radius = f(10);
    out.projectiles = {bolt, rocket, shell};

    const auto body = [](const char* id, const char* category, const std::uint64_t bit, const std::int64_t hull,
                          const char* armour, const std::int64_t speed) {
        units::UnitType unit;
        unit.id = id;
        unit.category_mask = {category};
        unit.category_bits = bit;
        unit.hull = f(hull);
        unit.armor_type = armour;
        if (speed) unit.movement.max_speed = f(speed);
        unit.targeting_max_attack_distance = f(100);
        return unit;
    };
    auto soldier = body("Soldier", "Infantry", 1, 10, "Flesh", 2);
    soldier.weapon = bolts(0, 1);
    soldier.weapon->inaccuracy = {{"Infantry", f(20)}};
    soldier.footprint.custom_soft_radius = f(5);
    auto rocketman = soldier;
    rocketman.id = "Rocketman";
    rocketman.weapon = bolts(0, 1);
    rocketman.weapon->projectile = "Rocket";
    rocketman.weapon->projectile_index = 1;
    auto tank = body("Tank", "Vehicle", 2, 60, "Steel", 4);
    tank.weapon = bolts(0, 4);
    tank.footprint.custom_hard_x = f(12);
    tank.footprint.custom_hard_y = f(8);
    auto howitzer = tank;
    howitzer.id = "Howitzer";
    howitzer.weapon = bolts(0, 1);
    howitzer.weapon->projectile = "Shell";
    howitzer.weapon->projectile_index = 2;
    howitzer.weapon->inaccuracy = {{"Infantry", f(20)}};
    auto flyer = body("Flyer", "Air", 4, 30, "Steel", 20);
    flyer.weapon = bolts(0, 1);
    // A building turns to nothing: its turret swings 90 degrees to either side, half of the circle.
    auto barracks = body("Barracks", "Structure", 8, 500, "Steel", 0);
    units::Hardpoint turret;
    turret.id = "Turret";
    turret.type = units::HardpointType::weapon_laser;
    turret.weapon = bolts(200, 1);
    turret.manual_is_turret = true;
    turret.manual_yaw_extent = f(90);
    barracks.hardpoints = {turret};
    auto prop = body("Rock", "", 0, 50, "Steel", 0);
    prop.category_mask.clear();
    out.units = {soldier, rocketman, tank, howitzer, flyer, barracks, prop};
    out.rebuild_unit_name_index();

    const auto company = [](const char* id, std::vector<const char*> members) {
        units::LandCompany row;
        row.id = id;
        for (const auto* name : members) row.members.emplace_back().type = name;
        return row;
    };
    auto general = company("General_Team", {"General"});
    general.members[0].named_hero = true;
    general.members[0].unique_ground_unit = "Tank"; // a hero without a body of its own fights as the vehicle
    auto mixed = company("Mixed", {"Tank", "Soldier", "Soldier"});
    mixed.members[2].stay_in_transport = true;
    out.land_companies = {company("Riflemen", {"Soldier", "Soldier", "Soldier"}), company("Rocketeers", {"Rocketman", "Rocketman"}),
        company("Tankers", {"Tank"}), general, mixed, company("Mod_Battery", {"Howitzer"})};
    return out;
}

units::GalacticTypeTable land_galactic() {
    units::GalacticTypeTable out;
    const auto add = [&](const char* name, const char* object_class, const char* category, const std::int64_t power) {
        auto& type = out.types.emplace_back();
        type.name = name;
        type.object_class = object_class;
        type.category_mask = {category};
        if (power) type.ai_combat_power = f(power);
    };
    add("Riflemen", "GroundCompany", "Infantry", 100);
    add("Rocketeers", "GroundCompany", "Infantry", 100);
    add("Tankers", "GroundCompany", "Vehicle", 100);
    add("General_Team", "HeroCompany", "Vehicle", 100);
    add("Mixed", "GroundCompany", "Vehicle", 100);
    add("Mod_Battery", "GroundCompany", "Vehicle", 0);
    add("Mod_Ghosts", "GroundCompany", "Infantry", 50); // no usable data in the land tables
    add("Flyer", "GroundVehicle", "Air", 100);
    add("Barracks", "SpecialStructure", "Structure", 100);
    out.types.back().land_behavior = {"SPAWN_SQUADRON"};
    out.types.back().starting_spawned_units[0] = {{"Riflemen", 2}, {"Nobody", 1}};
    out.types.back().starting_spawned_units[3] = {{"Tankers", 1}};
    add("Rock", "Prop", "None", 0);
    add("Cruiser", "SpaceUnit", "Vehicle", 100); // never requested
    out.rebuild_name_index();
    return out;
}

AutoResolveProfiles build_land(const units::UnitTables& data, const std::size_t workers, std::vector<eawr::core::LoadNote>& notes) {
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    const auto source = prepare_auto_resolve_land_profiles(data, land_galactic(), {"Riflemen", "Rocketeers", "Tankers", "General_Team",
        "Mixed", "Mod_Battery", "Mod_Ghosts", "Flyer", "Barracks", "Rock"}, {});
    std::array<std::vector<units::GalacticSpawn>, 6> reserves;
    reserves[0] = {{"Riflemen", -1}};
    set_auto_resolve_garrison(*source, "Barracks", f(30), reserves);
    auto built = build_auto_resolve_profiles(*source, executor, &notes);
    expect(static_cast<bool>(built), "land profiles build from hand-made tables");
    return built ? std::move(built).value() : AutoResolveProfiles{};
}

void a_company_is_worth_its_members() {
    std::vector<eawr::core::LoadNote> notes;
    const auto profiles = build_land(land_tables(), 1, notes);
    const auto* rifles = find_auto_resolve_profile(profiles, "Riflemen");
    const auto* general = find_auto_resolve_profile(profiles, "General_Team");
    const auto* mixed = find_auto_resolve_profile(profiles, "Mixed");
    const auto* flyer = find_auto_resolve_profile(profiles, "Flyer");
    expect(rifles && general && mixed && flyer && profiles.land, "the land types have profiles");
    if (!rifles || !general || !mixed || !flyer) return;
    // 10 damage over 30 frames plus the object weapon's mean jitter of 5, three times. Land health is not multiplied.
    expect(rifles->members == 3 && rifles->hull == f(30) && rifles->weapons.size() == 1 && near(rifles->weapons[0].dps, 2571)
            && rifles->speed == f(60) && rifles->range == f(100) && rifles->category == 0 && !rifles->fallback,
        "a company is the sum of its three soldiers");
    // WLEN-19: the authored 20 once, around a soft radius of 5.
    expect(rifles->weapons[0].hit_share.size() == 4 && rifles->weapons[0].hit_share[0] == Fixed::from_raw(Fixed::scale / 16)
            && rifles->weapons[0].hit_share[1] == f(1),
        "a land shot scatters as far as its inaccuracy says");
    expect(general->hero && general->members == 1 && general->hull == f(60), "a hero fights as its vehicle");
    expect(mixed->members == 2 && mixed->hull == f(70) && mixed->speed == f(60), "a member that stays in the transport counts for nothing");
    expect(flyer->category == 2 && flyer->hull == f(30) && !flyer->weapons.empty() && flyer->members == 1, "an air unit without a company");
    expect(!find_auto_resolve_profile(profiles, "Cruiser") && !find_auto_resolve_profile(profiles, "Rock"),
        "a type that was not requested and classless scenery have none");
}

void a_class_factor_turns_a_matchup_around() {
    // Whether the rockets need less time for the tank than it needs for them.
    const auto rockets_win = [](const units::UnitTables& data) {
        std::vector<eawr::core::LoadNote> notes;
        const auto profiles = build_land(data, 1, notes);
        const auto* rockets = find_auto_resolve_profile(profiles, "Rocketeers");
        const auto* tank = find_auto_resolve_profile(profiles, "Tankers");
        expect(rockets && tank, "the matchup profiles exist");
        if (!rockets || !tank) return false;
        const auto theirs = eawr::sim::math::divide(tank->hull, auto_resolve_attack(profiles, *rockets, *tank).hull).value();
        const auto its = eawr::sim::math::divide(rockets->hull, auto_resolve_attack(profiles, *tank, *rockets).hull).value();
        return theirs < its;
    };
    auto data = land_tables();
    expect(rockets_win(data), "rockets beat the tank through the damage and armour table");
    data.constants.damage_to_armor.clear();
    expect(!rockets_win(data), "without the table the tank wins");
}

void a_building_with_a_garrison() {
    std::vector<eawr::core::LoadNote> notes;
    const auto profiles = build_land(land_tables(), 1, notes);
    const auto* barracks = find_auto_resolve_profile(profiles, "Barracks");
    expect(barracks != nullptr, "the building has a profile");
    if (!barracks) return;
    expect(barracks->hull == f(500) && barracks->speed == f(0) && barracks->weapons.size() == 1 && near(barracks->weapons[0].dps, 500),
        "a building's turret covers half of the circle");
    const auto& first = barracks->tier_craft[0];
    expect(first.size() == 1 && profiles.types[first[0].type].type == "Riflemen" && first[0].starting == 2
            && first[0].reserve == 0xffffffffU && first[0].release_seconds == f(30) && barracks->craft == first,
        "the garrison: its count, unlimited replacements, and a name without a type left out");
    const auto& later = barracks->tier_craft[5];
    expect(barracks->tier_craft[2] == first && later.size() == 1 && profiles.types[later[0].type].type == "Tankers"
            && later[0].starting == 1 && later[0].reserve == 0,
        "WAR-77: a tech level without rows takes the nearest lower one");
}

void a_unit_only_a_mod_has() {
    std::vector<eawr::core::LoadNote> notes;
    const auto profiles = build_land(land_tables(), 1, notes);
    const auto* battery = find_auto_resolve_profile(profiles, "Mod_Battery");
    const auto* ghosts = find_auto_resolve_profile(profiles, "Mod_Ghosts");
    expect(battery && ghosts, "mod companies have profiles");
    if (!battery || !ghosts) return;
    // Its blast of 10 counts by half beside a target of 5: 10 in a scatter of 20.
    expect(!battery->fallback && battery->hull == f(60) && battery->weapons.size() == 1 && battery->weapons[0].hit_share.size() == 4
            && battery->weapons[0].hit_share[0] == Fixed::from_raw(Fixed::scale / 4),
        "a mod's artillery is measured from its data");
    expect(ghosts->fallback && ghosts->hull.raw() > 0 && !ghosts->weapons.empty(), "a company without data is estimated");
    expect(notes.size() == 1 && notes[0].object == "Mod_Ghosts" && notes[0].message.find("Mod_Ghosts") != std::string::npos,
        "one note names it");
    auto broken = land_tables();
    broken.land_companies[2].members.emplace_back().type = "Nobody";
    notes.clear();
    const auto partial = build_land(broken, 1, notes);
    const auto* tankers = find_auto_resolve_profile(partial, "Tankers");
    expect(tankers && !tankers->fallback && tankers->hull == f(60) && tankers->members == 1, "a missing member counts for nothing at all");
    const auto named = std::find_if(notes.begin(), notes.end(), [](const auto& note) { return note.object == "Tankers"; });
    expect(notes.size() == 2 && named != notes.end() && named->message.find("Nobody") != std::string::npos
            && named->message.find("estimated") == std::string::npos,
        "one note names the member and does not speak of an estimate");
    // Its body loads, but nothing says how much it withstands.
    broken = land_tables();
    broken.units[0].hull.reset();
    notes.clear();
    const auto hollow = build_land(broken, 1, notes);
    const auto* mixed = find_auto_resolve_profile(hollow, "Mixed");
    const auto* rifles = find_auto_resolve_profile(hollow, "Riflemen");
    expect(mixed && !mixed->fallback && mixed->members == 1 && mixed->hull == f(60), "a member without a hull is no member");
    expect(rifles && rifles->fallback && rifles->hull.raw() > 0
            && std::count_if(notes.begin(), notes.end(), [](const auto& note) { return note.object == "Riflemen"; }) == 1,
        "a company with no member left is estimated, with one note");
}

// #3148: a type's speed is what it covers in a second of battle. A battle moves a unit by Max_Speed (times the domain's
// Object_Max_Speed_Multiplier) every logical frame, so a known distance takes a known number of seconds.
void speeds_are_per_second() {
    const auto crosses = [](const AutoResolveProfile* type, const std::int64_t distance, const std::int64_t seconds) {
        if (!type) return false;
        const auto time = eawr::sim::math::divide(f(distance), type->speed);
        return time && near(time.value(), seconds * 100);
    };
    std::vector<eawr::core::LoadNote> notes;

    // Space: a craft of Max_Speed 5 covers 150 a second.
    auto space = tables();
    const auto plain = loaded_profiles(space, galactic());
    expect(crosses(find_auto_resolve_profile(plain, "Wing"), 300, 2), "space: 300 at Max_Speed 5 takes 2 s");
    space.constants.scalars.push_back({"Object_Max_Speed_Multiplier_Space", f(2), "2"});
    space.constants.scalars.push_back({"Object_Max_Speed_Multiplier_Land", f(3), "3"});
    const auto fast = loaded_profiles(space, galactic());
    expect(crosses(find_auto_resolve_profile(fast, "Wing"), 600, 2), "space takes the space multiplier alone");

    // Land: a member of Max_Speed 2, and a team whose container moves at 7.
    const auto pace = [&](const bool team, const bool multiplied) {
        auto land = land_tables();
        if (multiplied) {
            land.constants.scalars.push_back({"Object_Max_Speed_Multiplier_Space", f(2), "2"});
            land.constants.scalars.push_back({"Object_Max_Speed_Multiplier_Land", f(3), "3"});
        }
        auto& company = land.land_companies.front();
        company.members.front().create_team = true;
        company.team_max_speed = f(7);
        company.team_locomotor = team ? "Formation_Locomotor" : "TEAM_LOCOMOTOR";
        return build_land(land, 1, notes);
    };
    for (const std::int64_t factor : {std::int64_t{1}, std::int64_t{3}}) {
        const auto member = pace(false, factor != 1), team = pace(true, factor != 1);
        expect(crosses(find_auto_resolve_profile(member, "Riflemen"), 120 * factor, 2), "land: the slowest member's pace");
        expect(crosses(find_auto_resolve_profile(team, "Riflemen"), 420 * factor, 2), "land: the team container's pace");
    }
}

void land_shields_speed_and_side_mounts() {
    std::vector<eawr::core::LoadNote> notes;
    auto data = land_tables();
    auto& soldier = data.units[0];
    soldier.shielded = true;
    soldier.shield_points = f(20);
    soldier.shield_refresh_rate = f(3);
    auto shielded = build_land(data, 1, notes);
    const auto* rifles = find_auto_resolve_profile(shielded, "Riflemen");
    expect(rifles && rifles->shields == f(60) && rifles->recharge == f(9) && rifles->hull == f(30),
        "a company has the shields and the recharge of its three members");

    // LC-06: the container of a formation sets the pace, a generic team does not.
    auto& company = data.land_companies.front();
    company.members.front().create_team = true;
    company.team_max_speed = f(7);
    company.team_locomotor = "Formation_Locomotor";
    const auto formed = build_land(data, 1, notes);
    company.team_locomotor = "TEAM_LOCOMOTOR";
    const auto loose = build_land(data, 1, notes);
    rifles = find_auto_resolve_profile(formed, "Riflemen");
    const auto* single = find_auto_resolve_profile(loose, "Riflemen");
    expect(rifles && rifles->speed == f(210) && single && single->speed == f(60), "a company moves at its container's speed");

    // A vehicle turns towards its target, so a gun ahead always bears and one on the side only while it turns past.
    using V = eawr::sim::math::Vec3;
    auto& tank = data.units[2];
    units::Hardpoint gun;
    gun.id = "Sponson";
    gun.type = units::HardpointType::weapon_laser;
    gun.weapon = bolts(200, 1);
    gun.manual_is_turret = true;
    gun.manual_yaw_extent = f(30);
    gun.attachment.position = gun.manual_turret.position = V{};
    gun.manual_turret.axes = std::array<V, 3>{V{f(1), {}, {}}, V{{}, f(1), {}}, V{{}, {}, f(1)}};
    gun.attachment.axes = gun.manual_turret.axes;
    tank.weapon.reset();
    tank.hardpoints = {gun};
    const auto ahead = build_land(data, 1, notes);
    tank.hardpoints.front().attachment.axes = std::array<V, 3>{V{{}, f(-1), {}}, V{f(1), {}, {}}, V{{}, {}, f(1)}};
    const auto aside = build_land(data, 1, notes);
    const auto* front = find_auto_resolve_profile(ahead, "Tankers");
    const auto* side = find_auto_resolve_profile(aside, "Tankers");
    expect(front && side && front->weapons.size() == 1 && side->weapons.size() == 1 && side->weapons[0].dps.raw() > 0
            && front->weapons[0].dps.raw() > 2 * side->weapons[0].dps.raw(),
        "a side mount of a moving unit counts by the part of its turn in which it bears");
}

// #14131: a turret of a build pad that the galactic table does not know.
void a_turret_without_a_galactic_row() {
    const auto source = prepare_auto_resolve_land_profiles(land_tables(), units::GalacticTypeTable{}, {"Barracks", "Rock"}, {});
    std::vector<eawr::core::LoadNote> notes;
    const auto built = build_auto_resolve_profiles(*source, eawr::sim::InlineExecutor{}, &notes);
    const auto* turret = built ? find_auto_resolve_profile(built.value(), "Barracks") : nullptr;
    expect(turret && turret->hull == f(500) && !turret->weapons.empty() && !find_auto_resolve_profile(built.value(), "Rock"),
        "a requested body with a class and a hull has a profile, scenery has none");
}

// One type whose values no durability table takes must not cost the others theirs.
void a_broken_type_is_left_out() {
    auto data = land_tables();
    units::Hardpoint part;
    part.id = "Part";
    part.destroyable = true; // and says nothing about its health
    data.units[4].hardpoints = {part};
    std::vector<eawr::core::LoadNote> notes;
    const auto profiles = build_land(data, 1, notes);
    const auto* rifles = find_auto_resolve_profile(profiles, "Riflemen");
    expect(rifles && !rifles->fallback && rifles->hull == f(30), "the other types keep their measured values");
    expect(std::any_of(notes.begin(), notes.end(), [](const auto& note) { return note.object == "Flyer"; }), "a note names the broken one");
}

void land_profiles_do_not_depend_on_the_workers() {
    std::vector<eawr::core::LoadNote> notes;
    const auto one = build_land(land_tables(), 1, notes);
    for (const std::size_t workers : {2U, 4U, 8U}) {
        std::vector<eawr::core::LoadNote> other;
        expect(build_land(land_tables(), workers, other) == one && other == notes, "land equal on 1, 2, 4 and 8 workers");
    }
}

// WGT-128: the computer's side is scaled, a human's is not, whichever side each is on.
void difficulty_is_per_side() {
    std::map<std::string, std::string, std::less<>> xml;
    xml["data/xml/difficultyadjustments.xml"] = "<Difficulty_Adjustments><Difficulty_Adjustment Name=\"Tough\">"
        "<Health_Multiplier>2</Health_Multiplier><Shield_Multiplier>3</Shield_Multiplier><Damage_Multiplier>4</Damage_Multiplier>"
        "</Difficulty_Adjustment><Difficulty_Adjustment Name=\"Soft\"><Health_Multiplier>0.5</Health_Multiplier>"
        "<Shield_Multiplier>0.5</Shield_Multiplier><Damage_Multiplier>0.5</Damage_Multiplier></Difficulty_Adjustment></Difficulty_Adjustments>";
    xml["data/xml/ai/players/probe.xml"] = "<AIPlayerType><Name>ProbeAI</Name><Difficulty_Adjustments><Easy>Soft</Easy><Hard>Tough</Hard>"
        "</Difficulty_Adjustments></AIPlayerType>";
    const auto table = eawr::script::foc::AiDifficultyTable::load(xml);
    expect(static_cast<bool>(table), "the difficulty fixture loads");
    if (!table) return;
    using eawr::sim::tactical::AiLevel;
    for (const bool multiplayer : {false, true}) {
        const auto computer = auto_resolve_side_difficulty(table.value(), "ProbeAI", AiLevel::hard, false, multiplayer);
        const auto human = auto_resolve_side_difficulty(table.value(), "ProbeAI", AiLevel::hard, true, multiplayer);
        expect(computer.health == f(2) && computer.shield == f(3) && computer.damage == f(4), "the computer side is scaled");
        expect(human.health == f(1) && human.shield == f(1) && human.damage == f(1), "the human side is not");
    }
    auto data = tables();
    data.units[0].spawner.reset();
    data.constants.scalars.push_back({"ShieldRechargeIntervalInSecs", f(2), "2"});
    const auto types = galactic();
    const auto profiles = loaded_profiles(data, types);
    auto battle = gathered(profiles, types);
    for (auto& side : battle.sides) side.computer = true;
    AutoResolveDifficulty levels;
    levels.sides[0] = auto_resolve_side_difficulty(table.value(), "ProbeAI", AiLevel::easy, false, false);
    levels.sides[1] = auto_resolve_side_difficulty(table.value(), "ProbeAI", AiLevel::hard, false, false);
    const auto half = Fixed::from_raw(Fixed::scale / 2);
    expect(levels.sides[0].health == half && levels.sides[0].shield == half && levels.sides[0].damage == half,
        "Easy modifiers loaded");
    auto scaled = profiles;
    scaled.types[0].hull = f(300);
    scaled.types[0].shields = f(150);
    scaled.types[0].attack = f(4);
    scaled.types[5].hull = f(75);
    scaled.types[5].shields = f(25);
    scaled.types[5].attack = half;
    const auto fight = auto_resolve_exchange(battle, profiles, levels);
    expect(fight == auto_resolve_exchange(battle, scaled), "loaded AI seat multipliers preserve refresh");
    AutoResolveTuning short_run;
    short_run.seconds = 5;
    auto no_refresh = profiles;
    no_refresh.recharge_seconds = f(60);
    expect(profiles.recharge_seconds == f(2) && auto_resolve_exchange(battle, profiles, {}, short_run)
        != auto_resolve_exchange(battle, no_refresh, {}, short_run), "loaded pulse interval affects damage");
    const auto other = auto_resolve_side_difficulty(table.value(), "", AiLevel::hard, false, false);
    expect(other.health == f(1) && other.damage == f(1), "a side without an AI player type is not");
}

// A fought battle scales an AI player's objects through campaign_difficulty_scale, and so does auto-resolve: every level
// changes health, shield and damage, each bounded the same way.
void difficulty_changes_what_a_battle_changes() {
    eawr::script::foc::AiDifficultyAdjustment adjustment;
    adjustment.health = 2;
    adjustment.shield = 3;
    adjustment.damage = -1;
    const auto scale = campaign_difficulty_scale(adjustment, 7);
    expect(scale.player == 7 && scale.health == f(2) && scale.shield == f(3) && scale.damage == f(0),
        "health, shield and damage, never below zero");
    const auto neutral = campaign_difficulty_scale({}, 7);
    expect(neutral.health == f(1) && neutral.shield == f(1) && neutral.damage == f(1), "an absent level changes nothing");
}
} // namespace

int case_galactic_auto_resolve_profile_tests() {
    profiles_read_the_fought_battles_values();
    replacement_and_base();
    degraded_rows();
    mounts_and_repeats();
    campaign_bonuses();
    unusual_inputs();
    profiles_do_not_depend_on_the_workers();
    a_wide_source_gives_the_same_profiles_for_any_executor();
    difficulty_changes_what_a_battle_changes();
    a_bomber_is_at_its_best_against_large_ships();
    a_heavy_gun_seldom_hits_a_fighter();
    difficulty_is_per_side();
    space_values_stay_exact();
    a_company_is_worth_its_members();
    a_class_factor_turns_a_matchup_around();
    a_building_with_a_garrison();
    a_unit_only_a_mod_has();
    speeds_are_per_second();
    land_shields_speed_and_side_mounts();
    a_turret_without_a_galactic_row();
    a_broken_type_is_left_out();
    land_profiles_do_not_depend_on_the_workers();
    return galactic_test::failures == 0 ? 0 : 1;
}
