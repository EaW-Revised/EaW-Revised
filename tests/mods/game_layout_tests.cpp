// Where each edition keeps its parts (include/eawr/mods/game_layout.hpp): Steam, GOG, the disc's two folders, every
// folder a player may pick, and what is said when a part is missing. Empty folders and made-up program headers only.

#include "../support/check.hpp"
#include "../support/temp_dir.hpp"
#include "eawr/mods/game_layout.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

namespace {
namespace fs = std::filesystem;
using namespace eawr::mods;
eawr::testing::Checker checker;

void expect(const bool condition, const std::string_view message) { checker.check(condition, message, std::cerr); }

void program(const fs::path& path) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << "MZ";
}
fs::path steam(const fs::path& root) {
    fs::create_directories(root / "GameData" / "Data");
    fs::create_directories(root / "corruption" / "Data");
    program(root / "GameData" / "StarWarsG.exe");
    program(root / "corruption" / "StarWarsG.exe");
    program(root / "corruption" / "swfoc.exe");
    return root;
}
fs::path gog(const fs::path& root, const std::string& expansion = "EAWX") {
    fs::create_directories(root / "GameData" / "Data");
    fs::create_directories(root / expansion / "Data");
    program(root / "GameData" / "sweaw.exe");
    program(root / expansion / "swfoc.exe");
    std::ofstream(root / "goggame-1.info") << "{}";
    return root;
}
fs::path disc_base(const fs::path& folder) {
    fs::create_directories(folder / "GameData" / "Data");
    program(folder / "GameData" / "sweaw.exe");
    return folder;
}
fs::path disc_expansion(const fs::path& folder) {
    fs::create_directories(folder / "Data");
    program(folder / "swfoc.exe");
    return folder;
}
LayoutResult at(const fs::path& selected) { return resolve_game_layout({selected, std::nullopt, {}}); }
bool is(const LayoutResult& result, const GameEdition edition, const fs::path& root, const fs::path& expansion,
        const fs::path& base, const bool split) {
    if (!result.layout) return false;
    const GameLayout& layout = *result.layout;
    return layout.edition == edition && layout.split == split && steam::same_location(layout.root, root)
        && steam::same_location(layout.expansion, expansion) && steam::same_location(layout.base, base)
        && steam::same_location(layout.expansion_data, expansion / "Data") && steam::same_location(layout.base_data, base / "Data")
        && steam::same_location(layout.mods, expansion / "Mods") && fs::is_regular_file(layout.executable);
}
bool fails(const LayoutResult& result, const LayoutProblem problem, const fs::path& where) {
    return !result.layout && result.problem == problem && steam::same_location(result.at, where);
}

void steam_layout(const fs::path& scratch) {
    const fs::path root = steam(scratch / fs::path(u8"Star Wars Empire at War café"));
    for (const fs::path& picked : {root, root / "corruption", root / "GameData", root / ""})
        expect(is(at(picked), GameEdition::steam, root, root / "corruption", root / "GameData", false), "Steam: the root or either game folder");
    expect(at(root).layout && at(root).layout->executable.filename() == "StarWarsG.exe", "Steam: the game, not the swfoc.exe beside it");

    // The installation records never replace the folder beside it.
    const fs::path other = disc_base(scratch / "other");
    expect(is(resolve_game_layout({root, std::nullopt, {other}}), GameEdition::steam, root, root / "corruption", root / "GameData", false),
        "Steam: a base game found elsewhere is not used");

    const fs::path no_game = scratch / "steam-no-program";
    steam(no_game);
    fs::remove(no_game / "corruption" / "StarWarsG.exe");
    expect(fails(at(no_game), LayoutProblem::no_executable, no_game / "corruption"), "Steam: its swfoc.exe is not the game");
    const fs::path no_base = scratch / "steam-no-base";
    steam(no_base);
    fs::remove_all(no_base / "GameData");
    expect(fails(resolve_game_layout({no_base, std::nullopt, {other}}), LayoutProblem::no_base, no_base), "Steam: no GameData is an incomplete install");
    const fs::path no_data = scratch / "steam-no-data";
    steam(no_data);
    fs::remove_all(no_data / "corruption" / "Data");
    expect(fails(at(no_data), LayoutProblem::no_data, no_data / "corruption"), "Steam: corruption without Data");
}

void gog_layout(const fs::path& scratch) {
    const fs::path root = gog(scratch / "GOG Games" / "Empire at War Gold");
    for (const fs::path& picked : {root, root / "EAWX", root / "GameData"})
        expect(is(at(picked), GameEdition::gog, root, root / "EAWX", root / "GameData", false), "GOG: the root or either game folder");
    const fs::path renamed = gog(scratch / "gog-renamed", "Forces");
    expect(is(at(renamed), GameEdition::gog, renamed, renamed / "Forces", renamed / "GameData", false), "GOG: the expansion folder under another name");
    const fs::path both = steam(scratch / "both");
    gog(both);
    expect(is(at(both), GameEdition::steam, both, both / "corruption", both / "GameData", false), "a complete corruption folder comes first");
    expect(is(at(both / "EAWX"), GameEdition::gog, both, both / "EAWX", both / "GameData", false), "a picked expansion is the one used");

    const fs::path lower = scratch / "case";
    fs::create_directories(lower / "gamedata" / "data");
    fs::create_directories(lower / "eawx" / "DATA");
    program(lower / "eawx" / "SWFOC.EXE");
    const auto found = at(lower);
    expect(found.layout && found.layout->edition == GameEdition::disc && fs::is_directory(found.layout->base_data)
        && fs::is_directory(found.layout->expansion_data), "other letter case; without a GOG record it is the 2007 disc edition");
}

void disc_layout(const fs::path& scratch) {
    const fs::path parent = scratch / "LucasArts";
    const fs::path base = disc_base(parent / "Star Wars Empire at War");
    const fs::path expansion = disc_expansion(parent / "Star Wars Empire at War Forces of Corruption");
    for (const fs::path& picked : {expansion, base, base / "GameData", parent})
        expect(is(at(picked), GameEdition::disc, expansion, expansion, base / "GameData", true), "disc: either game folder, or the one above both");

    // Folders of the player's own choosing: only the records or the player can join them.
    const fs::path far_base = disc_base(scratch / "games" / "eaw");
    const fs::path far_expansion = disc_expansion(scratch / "more" / "foc");
    expect(fails(at(far_expansion), LayoutProblem::no_base, far_expansion), "disc: the base game is asked for when it is not beside");
    expect(fails(at(far_base), LayoutProblem::no_expansion, far_base), "disc: the base game alone is not enough");
    expect(is(resolve_game_layout({far_expansion, std::nullopt, {scratch / "gone", far_base}}), GameEdition::disc, far_expansion, far_expansion,
        far_base / "GameData", true), "disc: the first record that still holds the base game");
    expect(is(resolve_game_layout({far_expansion, far_base / "GameData", {}}), GameEdition::disc, far_expansion, far_expansion,
        far_base / "GameData", true), "disc: the player's base folder");
    expect(fails(resolve_game_layout({expansion, scratch / "gone", {far_base}}), LayoutProblem::no_base, scratch / "gone"),
        "a base folder the player chose is never replaced by another");

    const fs::path joined = disc_expansion(scratch / "joined" / "foc");
    disc_base(scratch / "joined");
    expect(is(at(joined), GameEdition::disc, scratch / "joined", joined, scratch / "joined" / "GameData", false), "disc: both games under one root is not split");
}

bool folders(const fs::path& root, const fs::path& expansion, const fs::path& base) {
    const GameFolders found = game_folders(root);
    return found.expansion == expansion && found.base == base;
}

// GE-07: what the programs mount for a root that was chosen before.
void folders_of_a_root(const fs::path& scratch) {
    const fs::path steam_root = steam(scratch / "folders-steam");
    gog(steam_root);
    expect(folders(steam_root, steam_root / "corruption", steam_root / "GameData"), "a Steam root keeps its folders as they are");
    const fs::path gold = gog(scratch / "folders-gog");
    const auto real = [](const fs::path& path) { return fs::weakly_canonical(path); };
    expect(folders(gold, real(gold / "EAWX"), real(gold / "GameData")), "a GOG root");
    const fs::path base = disc_base(scratch / "folders-a" / "eaw");
    const fs::path expansion = disc_expansion(scratch / "folders-b" / "foc");
    expect(folders(expansion, expansion, expansion / "GameData"), "a disc game whose base game is not known");
    set_split_base(base / "GameData");
    expect(folders(expansion, real(expansion), real(base / "GameData")), "a disc game with the base folder it was given");
    expect(folders(steam_root, steam_root / "corruption", steam_root / "GameData"), "a Steam root ignores that folder");
    set_split_base({});
    for (const fs::path& root : {fs::path(), scratch / "missing", base})
        expect(folders(root, root / "corruption", root / "GameData"), "nothing fits: the Steam names");
}

void nothing_there(const fs::path& scratch) {
    expect(at({}).problem == LayoutProblem::not_a_folder, "no folder");
    expect(at(scratch / "missing").problem == LayoutProblem::not_a_folder, "a folder that does not exist");
    const fs::path empty = scratch / "empty";
    fs::create_directories(empty);
    expect(fails(at(empty), LayoutProblem::no_expansion, empty), "an empty folder");
    const fs::path copied = scratch / "copied";
    fs::create_directories(copied / "Data");
    program(copied / "swfoc.exe");
    program(copied / "StarWarsG.exe");
    expect(fails(at(copied), LayoutProblem::no_expansion, copied), "Steam's swfoc.exe is not the 2007 game under another folder name either");
}
} // namespace

int main() {
    const fs::path scratch = fs::temp_directory_path()
        / ("eawr-game-layout-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(scratch);
    steam_layout(scratch);
    gog_layout(scratch);
    disc_layout(scratch);
    folders_of_a_root(scratch);
    nothing_there(scratch);
    eawr::testing::remove_temp_directory(scratch);
    return checker.finish();
}
