// PL-11/FH-13: only a type with the squadron-member mark (WGA-363) is a squadron member to the AI. A ship that flies
// with the fighter locomotor but carries no mark fills category teams and enters the freestore like any other ship.
// RGC-113a: a squadron with a Create_Team_Type container stands for that container; with the generic team, for itself.
#include <eawr/skirmish/ai.hpp>
#include <eawr/battle/start.hpp>

#include <cstdio>
#include <map>
#include <string>
#include <string_view>
#include <utility>

namespace {

eawr::units::UnitType unit(std::string id, eawr::units::UnitKind kind, std::uint64_t order) {
    eawr::units::UnitType row;
    row.id = std::move(id);
    row.kind = kind;
    row.table_order = order;
    row.movement.max_speed = eawr::sim::math::Fixed::from_integer(1).value();
    row.locomotion = true;
    return row;
}

} // namespace

int main() {
    using eawr::units::UnitKind;
    eawr::units::UnitTables tables;
    tables.units.push_back(unit("Test_Squadron", UnitKind::squadron, 3));
    tables.units.push_back(unit("Test_Frigate_Fighter_Locomotor", UnitKind::craft, 2));
    tables.units.push_back(unit("Test_Fighter", UnitKind::craft, 1));
    tables.units.back().squadron_member = true;
    tables.units.push_back(unit("Test_Company_Listed", UnitKind::ship, 4));
    tables.units.back().ground_company_member = true;
    tables.units.front().team_type = "Test_Squadron_Container";
    tables.units.push_back(unit("Test_Plain_Squadron", UnitKind::squadron, 5));
    tables.units.back().team_type = "Team";

    auto setup = eawr::skirmish::ai_setup({}, {}, tables);
    int failures = 0;
    const auto expect = [&](const char* name, bool craft, bool locomotor, bool moves) {
        for (const auto& type : setup.content.types) {
            if (type.name != name) continue;
            if (type.craft != craft || type.locomotor != locomotor || type.moves != moves) {
                std::printf("FAIL %s: craft %d locomotor %d moves %d\n", name, type.craft, type.locomotor, type.moves);
                ++failures;
            }
            return;
        }
        std::printf("FAIL %s: not in the type table\n", name);
        ++failures;
    };
    expect("TEST_FIGHTER", true, false, true);
    expect("TEST_FRIGATE_FIGHTER_LOCOMOTOR", false, true, true);
    expect("TEST_SQUADRON", false, true, true);
    expect("TEST_COMPANY_LISTED", false, false, true);
    const auto represented = [&](const char* name, eawr::sim::tactical::TypeId want) {
        for (const auto& type : setup.content.types)
            if (type.name == name) {
                if (type.represented_type != want) { std::printf("FAIL %s: represented type %llu\n", name, static_cast<unsigned long long>(type.represented_type)); ++failures; }
                return;
            }
        std::printf("FAIL %s: not in the type table\n", name);
        ++failures;
    };
    represented("TEST_SQUADRON", eawr::battle::type_id("Test_Squadron_Container"));
    represented("TEST_PLAIN_SQUADRON", 0);
    represented("TEST_FIGHTER", 0);

    // On land the member stays the AI's: the host has no company object that could hold it.
    eawr::skirmish::SkirmishStart land;
    land.setup.domain = eawr::sim::tactical::BattleDomain::land;
    setup = eawr::skirmish::ai_setup(land, {}, tables);
    expect("TEST_COMPANY_LISTED", false, true, true);

    // FH-25 (#11917): a land type with two projectile types hands both with their data to Should_Switch_Weapons; a type with
    // one hands none. The multipliers read as the damage rules read them: negative is 1, and the later of two rows counts.
    const auto number = [](const std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    for (const char* name : {"Test_Bolt", "Test_Rocket"}) {
        eawr::units::Projectile projectile;
        projectile.id = name;
        const bool rocket = std::string_view(name) == "Test_Rocket";
        projectile.damage = number(rocket ? 6 : 10);
        projectile.damage_type = rocket ? "Damage_Rocket" : "";
        projectile.blast.damage = number(rocket ? 8 : 0);
        projectile.does_shield_damage = !rocket;
        projectile.does_hitpoint_damage = true;
        tables.projectiles.push_back(projectile);
    }
    for (const char* name : {"Test_Two_Weapons", "Test_One_Weapon"}) {
        auto body = unit(name, UnitKind::craft, 6);
        body.armor_type = "Armor_Test"; body.shield_armor_type = "Shield_Test";
        body.weapon.emplace();
        body.weapon->projectile_index = 0;
        body.projectile_type_count = 1;
        if (std::string_view(name) == "Test_Two_Weapons") { body.projectile_type_count = 2; body.alternate_projectile_index = 1; }
        tables.units.push_back(body);
    }
    tables.constants.damage_to_armor = {{"Damage_Rocket", "Armor_Test", number(2)}, {"Damage_Rocket", "Armor_Test", number(3)},
        {"Damage_Rocket", "Shield_Test", number(-1)}};
    setup = eawr::skirmish::ai_setup(land, {}, tables);
    int compared = 0;
    for (const auto& type : setup.content.types) {
        if (type.name != "TEST_TWO_WEAPONS" && type.name != "TEST_ONE_WEAPON") continue;
        ++compared;
        const auto& shots = type.switch_projectiles;
        const bool right = type.armor_type == "ARMOR_TEST" && type.shield_armor_type == "SHIELD_TEST"
            && (type.name == "TEST_ONE_WEAPON" ? shots.empty()
                : shots.size() == 2 && shots[0].damage == number(10) && shots[0].damage_type == "DAMAGE_DEFAULT" && shots[0].shield_damage
                    && shots[0].hitpoint_damage && shots[1].damage == number(6) && shots[1].blast_damage == number(8)
                    && shots[1].damage_type == "DAMAGE_ROCKET" && !shots[1].shield_damage && shots[1].hitpoint_damage);
        if (!right) { std::printf("FAIL %s: projectile types for the weapon switch\n", type.name.c_str()); ++failures; }
    }
    if (compared != 2 || setup.content.armor_multipliers != std::map<std::pair<std::string, std::string>, eawr::sim::math::Fixed>{
            {{"DAMAGE_ROCKET", "ARMOR_TEST"}, number(3)}, {{"DAMAGE_ROCKET", "SHIELD_TEST"}, number(1)}}) {
        std::printf("FAIL the armour multipliers for the weapon switch\n");
        ++failures;
    }
    return failures == 0 ? 0 : 1;
}
