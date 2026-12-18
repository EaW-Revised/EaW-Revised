#pragma once
// Finding and validating the player's Forces of Corruption installation (Steam, GOG, the 2007 disc, saved
// choice, Browse). Which folders make an installation: docs/game-editions.md. The registry is reached through
// RegistryReader so the logic runs against fixtures.
#include "paths.hpp"

#include "eawr/mods/game_layout.hpp"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace eawr::launcher {

enum class RegistryHive { current_user, local_machine };
// The 32-bit (WOW6432Node) and the 64-bit registry view.
enum class RegistryView { view32, view64 };

class RegistryReader {
public:
    virtual ~RegistryReader() = default;
    // Keys use backslashes and no hive prefix, e.g. "SOFTWARE\\GOG.com\\Games". UTF-8 results.
    [[nodiscard]] virtual std::optional<std::string> read_string(RegistryHive hive, RegistryView view, const std::string& key,
                                                                 const std::string& value) const = 0;
    [[nodiscard]] virtual std::vector<std::string> subkeys(RegistryHive hive, RegistryView view, const std::string& key) const = 0;
    // Steam's own folders found outside the registry (a Linux client under the home folder); none on Windows.
    [[nodiscard]] virtual std::vector<fs::path> steam_homes() const { return {}; }
};
#ifndef _WIN32
// The reader of a system without a registry (Linux): no keys, and the Steam folders under $HOME
// (mods::steam::home_steam_roots).
[[nodiscard]] std::unique_ptr<RegistryReader> make_home_registry();
#endif

// Steam app ids whose appmanifest names the installation. 32470 is "STAR WARS Empire at War: Gold Pack"
// (installdir "Star Wars Empire at War", with Forces of Corruption in its corruption subfolder), verified on a real
// install. Other ids are not assumed; the steamapps\common scan finds the rest and validation decides.
inline constexpr unsigned kSteamAppIds[] = {32470};

struct Candidate {
    fs::path path;
    std::string source;   // "Steam", "GOG", "Windows uninstall entry", "the game's registry entry"
    bool nested_ok = false; // a GOG-style folder may hold the game one level down
};

struct Install {
    fs::path root;        // the folder holding both games; the Forces of Corruption folder of a split install
    std::string source;
    std::optional<fs::path> base;   // a split install's GameData folder
};

struct Validation {
    bool ok = false;
    fs::path root;
    std::string error;    // readable, UTF-8; empty when ok
    std::optional<fs::path> base;   // a split install's GameData folder (the disc installs the two games apart)
    mods::GameEdition edition = mods::GameEdition::steam;
    bool base_missing = false;      // a 2007 Forces of Corruption without its base game: ask for that folder
};

// Whether both games in an installed root have Steam's two patch archives.
[[nodiscard]] bool has_steam_patch(const fs::path& root);
// The Steam installation whose patch another edition can use: the remembered one while it is good, else the first found.
[[nodiscard]] std::optional<fs::path> find_steam_patch(const std::optional<fs::path>& remembered, const RegistryReader& registry);

// Steam's own folder plus every library folder (libraryfolders.vdf, modern and legacy formats).
[[nodiscard]] std::vector<fs::path> steam_library_roots(const RegistryReader& registry);
// Unvalidated places to look, best evidence first, without duplicates.
[[nodiscard]] std::vector<Candidate> find_candidates(const RegistryReader& registry);

// Where the registry says the base game is, for a split install whose two folders are not neighbours.
[[nodiscard]] std::vector<fs::path> find_base_candidates(const RegistryReader& registry);

// `selected` may be the install root, either game's own folder, or (nested_ok) a folder holding the
// install one level down. `base_candidates` are tried, in order, for a split install without a base game
// beside it; `base`, the player's own choice, is used instead of any of them.
[[nodiscard]] Validation validate_install(const fs::path& selected, bool nested_ok = true,
                                          const std::vector<fs::path>& base_candidates = {},
                                          const std::optional<fs::path>& base = std::nullopt);

// All valid installs from Steam, GOG and the disc, deduplicated by location.
[[nodiscard]] std::vector<Install> discover_installs(const RegistryReader& registry);

// Appends `install` unless the same place is already listed.
void add_unique(std::vector<Install>& installs, Install install);

} // namespace eawr::launcher
