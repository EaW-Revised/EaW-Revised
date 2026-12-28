// PL-11/FH-13: only a type with the squadron-member mark (WGA-363) is a squadron member to the AI. A ship that flies
// with the fighter locomotor but carries no mark fills category teams and enters the freestore like any other ship.
// RGC-113a: a squadron with a Create_Team_Type container stands for that container; with the generic team, for itself.
#include <eawr/skirmish/ai.hpp>
#include <eawr/battle/start.hpp>

#include <cstdio>
#include <string>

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
    return failures == 0 ? 0 : 1;
}
