#pragma once
// Where one Forces of Corruption installation keeps its parts, whichever edition it is:
//   Steam  <root>/GameData/Data + <root>/corruption/{StarWarsG.exe, Data}
//   GOG    <root>/GameData/Data + <root>/EAWX/{swfoc.exe, Data}
//   disc   <A>/GameData/Data + <B>/{swfoc.exe, Data}: the Gold Pack (2007) installs the two games into two folders
// Standard library only, read only, names matched ignoring ASCII case. No registry: a caller that can read one passes
// what it found as LayoutRequest::base_candidates.
#include "eawr/mods/steam/paths.hpp" // include-guard: keep (std::filesystem::path)

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::mods {

enum class GameEdition { steam, gog, disc };
// "Steam", "GOG" or "disc (2007)", for messages and logs.
[[nodiscard]] std::string_view edition_name(GameEdition edition);

struct GameLayout {
    GameEdition edition{GameEdition::steam};
    std::filesystem::path root;        // the folder holding both games; for a split install the Forces of Corruption folder
    std::filesystem::path expansion;   // holds the Forces of Corruption executable and Data
    std::filesystem::path base;        // holds the base game's Data (GameData)
    std::filesystem::path expansion_data;
    std::filesystem::path base_data;
    std::filesystem::path executable;
    std::filesystem::path mods;        // <expansion>/Mods, which need not exist
    bool split{false};                 // the two games are not in one root, so `base` must travel with `root`
};

enum class LayoutProblem {
    none,
    not_a_folder,
    no_expansion,        // no Forces of Corruption here
    no_base,             // Forces of Corruption without the base game
    no_data,             // a game folder without its Data folder
    no_executable,       // no Forces of Corruption executable
};

struct LayoutRequest {
    std::filesystem::path selected;                  // the root, or either game's own folder
    std::optional<std::filesystem::path> base;       // the player's own choice; nothing else is tried when it is set
    std::vector<std::filesystem::path> base_candidates;   // tried in order when no base game lies beside the expansion
};

struct LayoutResult {
    std::optional<GameLayout> layout;
    LayoutProblem problem{LayoutProblem::none};
    std::filesystem::path at;                        // the folder the problem is about
};

// Rules GE-01..06: docs/game-editions.md.
[[nodiscard]] LayoutResult resolve_game_layout(const LayoutRequest& request);

} // namespace eawr::mods
