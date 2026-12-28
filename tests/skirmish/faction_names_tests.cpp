// #4006: a replay stores faction IDs only; the names come from the loaded faction definitions, a mod's included.
// Synthetic definitions only.

#include "eawr/battle/faction_names.hpp"
#include "eawr/data/xml.hpp"

#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
int failures = 0;

void expect(const bool condition, const std::string_view message) {
    if (condition) return;
    ++failures;
    std::cerr << "FAILED: " << message << '\n';
}

eawr::data::Definition definition(std::string id, const eawr::data::Category category, const bool winner = true) {
    eawr::data::Definition result;
    result.id = std::move(id);
    result.category = category;
    result.namespace_winner = winner;
    return result;
}
} // namespace

int main() {
    using eawr::data::Category;
    namespace battle = eawr::battle;
    const std::vector<eawr::data::Definition> definitions{
        definition("Empire", Category::faction), definition("Rebel", Category::faction),
        definition("Underworld", Category::faction), definition("Test_Fourth_Faction", Category::faction),
        definition("Replaced_Faction", Category::faction, false), definition("Some_Unit", Category::game_object)};
    const auto names = battle::faction_names(definitions);
    for (const std::string_view name : {"Empire", "Rebel", "Underworld", "Test_Fourth_Faction"})
        expect(battle::faction_name(names, battle::faction_id(name)) == name, name);
    expect(battle::faction_name(names, battle::faction_id("EMPIRE")) == "Empire", "the ID ignores case, the name keeps the data's");
    expect(battle::faction_name(names, battle::faction_id("Replaced_Faction")).empty(), "a definition that did not win has no name");
    expect(battle::faction_name(names, battle::faction_id("Some_Unit")).empty(), "a game object is no faction");
    expect(battle::faction_name(names, {}).empty(), "a player without a faction has no name");
    if (failures != 0) return 1;
    std::cout << "faction names passed\n";
    return 0;
}
