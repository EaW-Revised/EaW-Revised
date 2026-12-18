#pragma once
// The data rules (docs/game-data-rules.md): what the loaded FoC definitions are, whichever release of the game they came
// from. Each rule states a result, so on data that already has it nothing changes.
#include "eawr/data/xml.hpp"

#include <cstddef>
#include <string>
#include <unordered_set>
#include <vector>

namespace eawr::data {

// Applied after the registries are read and before names are indexed. Only definitions from `game_sources` change: the
// source ids of files in the expansion's own archives. A mod's definition stays as its author wrote it.
void apply_game_data_rules(std::vector<Definition>& definitions, const std::unordered_set<std::string>& game_sources);

// GDR-13: the order in which the game's own list of object files is read. `files` are the names in the list.
// Returns the places in `files`, in the order of reading.
[[nodiscard]] std::vector<std::size_t> game_object_file_order(const std::vector<std::string>& files);

} // namespace eawr::data
