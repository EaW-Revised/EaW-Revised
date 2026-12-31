// WLAI-41: the land AI type registry holds the land companies the factories sell and the production plans name. A company
// takes the union of its members' categories and property flags and the sum of their AI combat power, scaled by
// min(1, Max_Squad_Size / member count) when its first member creates a team; its tech level is the catalog's, its cost the
// authored multiplayer price, its hero identity its first member's; it sits in the type table order (PL-20). Synthetic tables.
#include "eawr/skirmish/ai.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "../support/check.hpp"

#include <algorithm>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace eawr;
using sim::tactical::TypeId;

testing::Checker checks;
void expect(const bool ok, const std::string& message) { checks.check(ok, message.c_str(), std::cerr); }

sim::math::Fixed whole(const std::int64_t value) { return sim::math::Fixed::from_integer(value).value(); }

units::UnitType unit(const std::string& id, const std::uint64_t order, const std::uint64_t categories, const std::int64_t power) {
    units::UnitType row;
    row.id = id;
    row.table_order = order;
    row.category_bits = categories;
    row.property_bits = categories << 8;
    if (power != 0) row.ai_combat_power = whole(power);
    return row;
}

units::LandCompany company(const std::string& id, const std::uint64_t order, const std::vector<std::string>& members,
    const bool team, const std::optional<std::uint32_t> squad) {
    units::LandCompany row;
    row.id = id;
    row.table_order = order;
    row.max_squad_size = squad;
    for (const auto& member : members) {
        units::LandCompanyMember entry;
        entry.type = member;
        entry.create_team = team;
        row.members.push_back(entry);
    }
    row.production.build_cost_multiplayer = whole(300);
    return row;
}

const script::foc::AiType* find(const script::foc::AiSetup& setup, const std::string& id) {
    const auto wanted = skirmish::type_id(id);
    for (const auto& type : setup.content.types) if (type.type_id == wanted) return &type;
    return nullptr;
}

std::vector<TypeId> ids(const std::vector<const char*>& names) {
    std::vector<TypeId> out;
    for (const auto* name : names) out.push_back(skirmish::type_id(name));
    return out;
}

std::vector<TypeId> order(const script::foc::AiSetup& setup) {
    std::vector<TypeId> out;
    for (const auto& type : setup.content.types) out.push_back(type.type_id);
    return out;
}

constexpr std::uint64_t infantry = 1, vehicle = 2, hero = 4;

units::UnitTables forces() {
    units::UnitTables tables;
    tables.domain = sim::tactical::BattleDomain::land;
    tables.units = {unit("Trooper", 10, infantry, 10), unit("Tank", 30, vehicle, 30), unit("Hero_Body", 50, hero, 100)};
    tables.units[2].lua_script = "HeroScript";
    tables.units[2].script_on_type = true;
    auto squad = company("Trooper_Company", 20, {"Trooper", "Trooper", "Trooper", "Trooper"}, true, 2U);
    auto mixed = company("Mixed_Company", std::numeric_limits<std::uint64_t>::max(), {"Trooper", "Tank"}, false, std::nullopt);
    auto team = company("Hero_Team", 40, {"Hero_Body"}, false, std::nullopt);
    team.members.front().named_hero = true;
    // A squad size that holds every member leaves the power unscaled.
    auto large = company("Large_Squad", 35, {"Tank", "Tank"}, true, 4U);
    tables.land_companies = {squad, mixed, team, large};
    tables.rebuild_unit_name_index();
    return tables;
}

void rows() {
    skirmish::LandStartInputs inputs;
    auto levels = std::make_shared<std::vector<std::pair<TypeId, std::int32_t>>>();
    levels->emplace_back(skirmish::type_id("Trooper_Company"), 2);
    levels->emplace_back(skirmish::type_id("Hero_Team"), 3);
    std::sort(levels->begin(), levels->end());
    inputs.common.catalog_tech_levels = levels;
    const auto tables = forces();
    const auto setup = skirmish::land_ai_setup(skirmish::LandStart{}, inputs, tables);

    const auto* squad = find(setup, "Trooper_Company");
    expect(squad != nullptr, "WLAI-41: a land company is a type of the land AI registry");
    if (squad == nullptr) return;
    expect(squad->category_bits == infantry && squad->property_bits == (infantry << 8),
        "a company takes its members' categories and property flags");
    expect(squad->combat_power == script::numeric::LuaNumber(20),
        "a team-creating company's power is its members' sum times Max_Squad_Size / member count");
    expect(squad->tech_level == 2U, "a company's tech level is the catalog's");
    expect(squad->tactical_cost && *squad->tactical_cost == whole(300), "a company's cost is its multiplayer price");
    expect(!squad->locomotor && !squad->hero && !squad->hero_candidate, "a company row is no freestore unit and no hero");

    const auto* mixed = find(setup, "Mixed_Company");
    expect(mixed != nullptr && mixed->category_bits == (infantry | vehicle) && mixed->combat_power == script::numeric::LuaNumber(40)
            && mixed->tech_level == 0U,
        "a mixed company has every member category and the unscaled sum without teams");
    const auto* large = find(setup, "Large_Squad");
    expect(large != nullptr && large->combat_power == script::numeric::LuaNumber(60),
        "a squad size that holds every member leaves the sum unscaled");
    const auto* team = find(setup, "Hero_Team");
    expect(team != nullptr && team->hero && team->hero_object_script && team->hero_candidate && team->tech_level == 3U,
        "a hero company takes its first member's hero identity and script");

    expect(order(setup) == ids({"Trooper", "Trooper_Company", "Tank", "Large_Squad", "Hero_Team", "Hero_Body", "Mixed_Company"}),
        "PL-20: companies sit in the type table order; one without a catalog position follows every authored row");
    const auto again = skirmish::land_ai_setup(skirmish::LandStart{}, inputs, tables);
    expect(order(again) == order(setup), "the registry is built in the same order every time");
}

void sources() {
    // A company the map's pads or capture points sell (the pad tables) is a registry type too, and a company id already in
    // the registry is not added twice.
    auto tables = forces();
    skirmish::LandStartInputs inputs;
    inputs.pad_tables.domain = sim::tactical::BattleDomain::land;
    inputs.pad_tables.land_companies = {company("Pad_Company", 45, {"Tank"}, false, std::nullopt),
        company("Trooper_Company", 20, {"Tank"}, false, std::nullopt)};
    const auto setup = skirmish::land_ai_setup(skirmish::LandStart{}, inputs, tables);
    const auto* pad = find(setup, "Pad_Company");
    expect(pad != nullptr && pad->category_bits == vehicle, "a pad-table company is a registry type with its member's category");
    const auto listed = order(setup);
    const auto copies = std::count(listed.begin(), listed.end(), skirmish::type_id("Trooper_Company"));
    const auto* squad = find(setup, "Trooper_Company");
    expect(copies == 1 && squad != nullptr && squad->category_bits == infantry, "each company id appears once, the forces' row first");

    units::UnitTables plain;
    plain.domain = sim::tactical::BattleDomain::land;
    plain.units = {unit("Trooper", 10, infantry, 10)};
    const auto bare = skirmish::land_ai_setup(skirmish::LandStart{}, skirmish::LandStartInputs{}, plain);
    expect(order(bare) == ids({"Trooper"}), "tables without companies leave the registry as the unit rows make it");
}

} // namespace

int main() {
    try {
        rows();
        sources();
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return checks.finish();
}
