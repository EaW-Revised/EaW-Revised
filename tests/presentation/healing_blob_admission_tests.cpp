// WSH-10/11 healing range art per battle mode (apps/viewer/src/healing_blob_admission.hpp): engine-free contracts.
#include "healing_blob_admission.hpp"

#include <iostream>

int main() {
    using Style = eawr::sim::tactical::SpecialActivationStyle;
    // A live battle and its replay load the same tables, so the multiplayer campaign row stands for both.
    struct Row { const char* mode; bool campaign_scene, campaign_multiplayer, skirmish_automatic; };
    constexpr Row rows[] = {
        {"skirmish", false, false, true},
        {"single-player campaign battle", true, false, false},
        {"multiplayer campaign battle, live or replayed", true, true, false},
    };
    int failures = 0;
    for (const auto& row : rows) {
        eawr::units::UnitTables tables;
        tables.campaign_scene = row.campaign_scene;
        tables.campaign_multiplayer = row.campaign_multiplayer;
        const auto check = [&](const Style style, const bool expected, const char* name) {
            if (eawr::viewer::healing_blob_admitted(tables, style) == expected) return;
            ++failures;
            std::cerr << "FAIL: " << name << " in " << row.mode << '\n';
        };
        check(Style::skirmish_automatic, row.skirmish_automatic, "Skirmish_Automatic");
        check(Style::space_automatic, true, "Space_Automatic");
        check(Style::ground_automatic, false, "Ground_Automatic");
    }
    return failures == 0 ? 0 : 1;
}
