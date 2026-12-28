#pragma once

#include "eawr/battle/start.hpp"
#include "eawr/data/xml_fwd.hpp"

#include <map>
#include <span>
#include <string>

namespace eawr::battle {

// Every faction the loaded data defines, by the ID a replay stores for it (faction_id). A mod's own factions
// are included, so a replay's players keep a name without a list of the stock factions.
using FactionNames = std::map<sim::tactical::FactionId, std::string>;

[[nodiscard]] FactionNames faction_names(std::span<const data::Definition> definitions);

// Empty when the loaded data has no such faction.
[[nodiscard]] std::string faction_name(const FactionNames& names, sim::tactical::FactionId id);

} // namespace eawr::battle
