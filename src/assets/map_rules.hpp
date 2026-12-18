#pragma once
// The map rules (docs/game-data-rules.md, GDR-20 to GDR-22): facts about a few of FoC's own maps that hold whichever release of
// the game the file came from. A map that already has them stays as it is.
#include "eawr/assets/map.hpp"

namespace eawr::assets {

// Only a map from the expansion's own archives changes; a map of a mod or a player's own map never does.
void apply_map_rules(Map& map);

} // namespace eawr::assets
