#include "undrawn_live_scope.hpp"

#include <iostream>

namespace {

using eawr::presentation::godot_backend::UndrawnElsewhere;

int failures = 0;

void expect(const bool ok, const char* what) {
    if (ok) return;
    std::cerr << "FAILED: " << what << '\n';
    ++failures;
}

eawr::battle::StartUnit unit(const eawr::sim::EntityId entity, const eawr::battle::UnitRole role, const bool map_record = true) {
    eawr::battle::StartUnit result;
    result.state.entity_id = entity;
    result.role = role;
    result.map_record = map_record;
    return result;
}

eawr::units::LandCompany company(const char* id, const bool direct_object) {
    eawr::units::LandCompany result;
    result.id = id;
    result.direct_object = direct_object;
    return result;
}

} // namespace

int main() {
    using eawr::battle::UnitRole;
    using eawr::core::object_type_crc;
    eawr::battle::BattleStart start;
    start.units = {unit(302, UnitRole::map_object), unit(303, UnitRole::map_object, false), unit(304, UnitRole::station),
        unit(305, UnitRole::free_unit), unit(306, UnitRole::placed)};
    eawr::units::UnitTables tables;
    tables.land_companies = {company("Test_Infantry_Company", false), company("Test_Tank_Company", true)};
    const UndrawnElsewhere scope(start, tables);
    const auto prop = object_type_crc("Test_Crate");
    const auto unit_type = object_type_crc("Test_Modelless_Unit");

    // A prop the map placed and the session left to the map stands in the picture: no line.
    expect(scope.drawn(302, prop), "a map object on its own map record is drawn by the map");
    // A unit with no model slot and no map copy is a real gap: the line stays.
    expect(!scope.drawn(305, unit_type), "a slotless free unit is undrawn");
    expect(!scope.drawn(303, prop), "a map object without a map placement behind its record is undrawn");
    expect(!scope.drawn(304, unit_type), "a station on a marker record is not the map's own object");
    expect(!scope.drawn(306, unit_type), "a placed force is not the map's own object");
    expect(!scope.drawn(999, prop), "an entity the start did not place is undrawn");
    // A company container draws through its members; a company that is its own object does not.
    expect(scope.drawn(400, object_type_crc("Test_Infantry_Company")), "a company container is drawn by its members");
    expect(scope.drawn(400, object_type_crc("test_infantry_company")), "the company type matches case-blind like every type id");
    expect(!scope.drawn(401, object_type_crc("Test_Tank_Company")), "a direct-object company is its own drawn unit");
    // Space (no land prepare) keeps every line.
    const UndrawnElsewhere none;
    expect(!none.drawn(302, prop) && !none.drawn(400, object_type_crc("Test_Infantry_Company")), "an empty scope draws nothing");

    if (failures == 0) std::cout << "undrawn_live_scope_contracts: ok\n";
    return failures == 0 ? 0 : 1;
}
