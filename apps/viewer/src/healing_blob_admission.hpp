#pragma once

// WSH-10/11: whether a space battle draws the repair-range art of an automatic healing handler. Engine free.

#include "eawr/sim/tactical/abilities.hpp"
#include "eawr/units/unit_tables.hpp"

namespace eawr::viewer {

// The simulation serves a Skirmish_Automatic handler only in a battle that was not launched from galactic
// (TacticalSession's skirmish_automatic_admitted()). Tables loaded for a campaign battle say so with campaign_scene, in
// single-player and multiplayer campaigns alike; campaign_multiplayer is only the rules flavour and is not consulted (#8893).
[[nodiscard]] inline bool healing_blob_admitted(const units::UnitTables& tables, const sim::tactical::SpecialActivationStyle style) {
    return sim::tactical::automatic_ability_style(style, sim::tactical::BattleDomain::space, !tables.campaign_scene);
}

} // namespace eawr::viewer
