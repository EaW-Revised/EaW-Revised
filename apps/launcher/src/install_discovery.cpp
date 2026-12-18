#include "install_discovery.hpp"

#include "text_formats.hpp"

#include "eawr/mods/steam/library_folders.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <system_error>

namespace eawr::launcher {

namespace {

using mods::steam::read_text_file;

bool directory_exists(const fs::path& path) {
    std::error_code error;
    return fs::is_directory(path, error);
}

bool all_digits(const std::string& text) {
    return !text.empty() && std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

std::string trim_quotes(std::string text) {
    while (!text.empty() && (text.front() == '"' || text.front() == ' ')) text.erase(text.begin());
    while (!text.empty() && (text.back() == '"' || text.back() == ' ')) text.pop_back();
    return text;
}

// "C:\\GOG Games\\EaW\\unins000.exe" /SILENT -> C:\GOG Games\EaW
std::optional<fs::path> directory_of_command(const std::string& command) {
    std::string program;
    const std::string trimmed = trim_quotes(command);
    if (!command.empty() && command.front() == '"') {
        const std::size_t close = command.find('"', 1);
        program = command.substr(1, close == std::string::npos ? std::string::npos : close - 1);
    } else {
        const std::size_t exe = lower_ascii(trimmed).find(".exe");
        program = exe == std::string::npos ? trimmed : trimmed.substr(0, exe + 4);
    }
    const std::size_t comma = program.rfind(',');   // DisplayIcon "path\\app.exe,0"
    if (comma != std::string::npos && all_digits(program.substr(comma + 1))) program.resize(comma);
    fs::path path = path_from_utf8(program);
    if (path.empty() || !path.has_parent_path()) return std::nullopt;
    return path.parent_path();
}

void add_candidate(std::vector<Candidate>& list, fs::path path, const std::string& source, bool nested_ok) {
    if (path.empty()) return;
    for (const Candidate& existing : list) {
#ifdef _WIN32
        if (lower_ascii(path_to_utf8(existing.path.lexically_normal())) == lower_ascii(path_to_utf8(path.lexically_normal()))) return;
#else
        if (existing.path.lexically_normal() == path.lexically_normal()) return;
        std::error_code error;
        if (fs::equivalent(existing.path, path, error) && !error) return;
#endif
    }
    list.push_back({std::move(path), source, nested_ok});
}

bool is_single_component(const fs::path& name) {
    return !name.empty() && name.has_filename() && !name.has_parent_path() && !name.has_root_name() && name != "." && name != "..";
}

// What is missing, for the player. `root` is the folder as it was given.
std::string describe(const mods::LayoutResult& result, const fs::path& root) {
    const std::string shown = path_to_utf8(root);
    const bool below = same_location(result.at.parent_path(), root);
    const fs::path at = below ? root / result.at.filename() : result.at;
    switch (result.problem) {
    case mods::LayoutProblem::not_a_folder: return shown + " is not a folder.";
    case mods::LayoutProblem::no_expansion:
        return "Forces of Corruption is not in " + shown + ": there is no folder \"corruption\" (\"EAWX\" in the GOG edition). "
                       "Choose the folder where Forces of Corruption is installed; the base game alone is not enough.";
    case mods::LayoutProblem::no_base:
        return "The base game's \"GameData\" folder was not found for " + shown
               + ". Pick the folder that contains both games, or install Star Wars: Empire at War as well.";
    case mods::LayoutProblem::no_data:
        return "The Forces of Corruption installation is missing " + path_to_utf8(at / "Data")
               + ". Verify or repair the game in your game library.";
    case mods::LayoutProblem::no_executable:
        return "There is no StarWarsG.exe in " + path_to_utf8(at) + ". EAWR supports Forces of Corruption only.";
    case mods::LayoutProblem::none: break;
    }
    return {};
}

// The original installer's keys. ExePath names the game program; InstallPath is the disc's game folder or GOG's root.
constexpr const char* kExpansionKey = "SOFTWARE\\LucasArts\\Star Wars Empire at War Forces of Corruption\\1.0";
constexpr const char* kBaseKey = "SOFTWARE\\LucasArts\\Star Wars Empire at War\\1.0";

std::vector<fs::path> installer_folders(const RegistryReader& registry, const char* key) {
    std::vector<fs::path> folders;
    for (const RegistryView view : {RegistryView::view32, RegistryView::view64}) {
        if (const auto program = registry.read_string(RegistryHive::local_machine, view, key, "ExePath")) {
            if (auto folder = directory_of_command(*program)) folders.push_back(std::move(*folder));
        }
        if (const auto folder = registry.read_string(RegistryHive::local_machine, view, key, "InstallPath")) {
            if (const std::string text = trim_quotes(*folder); !text.empty()) folders.push_back(path_from_utf8(text));
        }
    }
    return folders;
}

} // namespace

std::vector<fs::path> steam_library_roots(const RegistryReader& registry) {
    std::vector<fs::path> steam;
    if (const auto path = registry.read_string(RegistryHive::current_user, RegistryView::view64, "Software\\Valve\\Steam", "SteamPath")) {
        mods::steam::add_library(steam, path_from_utf8(*path));
    }
    for (const RegistryView view : {RegistryView::view64, RegistryView::view32}) {
        if (const auto path = registry.read_string(RegistryHive::local_machine, view, "SOFTWARE\\Valve\\Steam", "InstallPath")) {
            mods::steam::add_library(steam, path_from_utf8(*path));
        }
    }
    for (const fs::path& home : registry.steam_homes()) mods::steam::add_library(steam, home);
    std::vector<fs::path> libraries;
    for (const fs::path& root : steam) mods::steam::add_steam_libraries(root, libraries);
    return libraries;
}

#ifndef _WIN32
std::unique_ptr<RegistryReader> make_home_registry() {
    class HomeRegistry final : public RegistryReader {
    public:
        std::optional<std::string> read_string(RegistryHive, RegistryView, const std::string&, const std::string&) const override {
            return std::nullopt;
        }
        std::vector<std::string> subkeys(RegistryHive, RegistryView, const std::string&) const override { return {}; }
        std::vector<fs::path> steam_homes() const override {
            const char* home = std::getenv("HOME");
            return home != nullptr && *home != '\0' ? mods::steam::home_steam_roots(path_from_utf8(home)) : std::vector<fs::path>{};
        }
    };
    return std::make_unique<HomeRegistry>();
}
#endif

std::vector<Candidate> find_candidates(const RegistryReader& registry) {
    std::vector<Candidate> candidates;

    for (const fs::path& library : steam_library_roots(registry)) {
        const fs::path steamapps = library / "steamapps";
        for (const unsigned id : kSteamAppIds) {
            const std::optional<std::string> text = read_text_file(steamapps / ("appmanifest_" + std::to_string(id) + ".acf"));
            if (!text) continue;
            const std::optional<VdfNode> manifest = parse_vdf(*text);
            const VdfNode* state = manifest ? manifest->child("AppState") : nullptr;
            const VdfNode* installdir = state != nullptr ? state->child("installdir") : nullptr;
            if (installdir == nullptr || installdir->is_object) continue;
            const fs::path name = path_from_utf8(installdir->value);
            if (is_single_component(name)) add_candidate(candidates, steamapps / "common" / name, "Steam", false);
        }
    }
    // Any game folder in every library is a candidate too (covers a missing or unreadable manifest); validation decides.
    for (const fs::path& library : steam_library_roots(registry)) {
        std::error_code error;
        const fs::path common = library / "steamapps" / "common";
        for (fs::directory_iterator iterator(common, fs::directory_options::skip_permission_denied, error), end;
             !error && iterator != end; iterator.increment(error)) {
            std::error_code type_error;
            if (iterator->is_directory(type_error)) add_candidate(candidates, iterator->path(), "Steam", false);
        }
    }

    // GOG: the game records, then uninstall records (Galaxy and the classic installer), both views.
    for (const RegistryView view : {RegistryView::view64, RegistryView::view32}) {
        const std::string games = "SOFTWARE\\GOG.com\\Games";
        for (const std::string& id : registry.subkeys(RegistryHive::local_machine, view, games)) {
            if (const auto path = registry.read_string(RegistryHive::local_machine, view, games + "\\" + id, "path")) {
                add_candidate(candidates, path_from_utf8(*path), "GOG", true);
            }
        }
    }
    const std::string uninstall = "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
    for (const RegistryHive hive : {RegistryHive::local_machine, RegistryHive::current_user}) {
        for (const RegistryView view : {RegistryView::view64, RegistryView::view32}) {
            for (const std::string& id : registry.subkeys(hive, view, uninstall)) {
                const std::string key = uninstall + "\\" + id;
                const auto name = registry.read_string(hive, view, key, "DisplayName");
                if (!name || lower_ascii(*name).find("empire at war") == std::string::npos) continue;
                std::optional<fs::path> location;
                for (const char* value : {"InstallLocation", "Inno Setup: App Path", "InstallPath"}) {
                    if (const auto text = registry.read_string(hive, view, key, value); text && !trim_quotes(*text).empty()) {
                        location = path_from_utf8(trim_quotes(*text));
                        break;
                    }
                }
                if (!location) {
                    for (const char* value : {"DisplayIcon", "UninstallString"}) {
                        if (const auto text = registry.read_string(hive, view, key, value)) {
                            location = directory_of_command(*text);
                            if (location) break;
                        }
                    }
                }
                if (!location) continue;
                const auto publisher = registry.read_string(hive, view, key, "Publisher");
                const bool gog = id.size() > 3 && lower_ascii(id).ends_with("_is1");
                const bool gog_publisher = publisher && lower_ascii(*publisher).find("gog") != std::string::npos;
                const bool steam = lower_ascii(id).rfind("steam app ", 0) == 0;
                add_candidate(candidates, *location, steam ? "Steam" : (gog || gog_publisher) ? "GOG" : "Windows uninstall entry", !steam);
            }
        }
    }
    // The 2007 installers' own record. Steam writes it too, so it usually names a folder that is listed already.
    for (fs::path& folder : installer_folders(registry, kExpansionKey)) {
        add_candidate(candidates, std::move(folder), "the game's registry entry", false);
    }
    return candidates;
}

std::vector<fs::path> find_base_candidates(const RegistryReader& registry) { return installer_folders(registry, kBaseKey); }

bool has_steam_patch(const fs::path& root) {
    const mods::GameFolders folders = mods::game_folders(root);
    for (const fs::path& game : {folders.expansion, folders.base}) {
        const auto data = find_child_ci(game, "Data");
        if (!data || !find_child_ci(*data, "Patch2.meg") || !find_child_ci(*data, "64Patch.meg")) return false;
    }
    return true;
}

std::optional<fs::path> find_steam_patch(const std::optional<fs::path>& remembered, const RegistryReader& registry) {
    const auto usable = [](const fs::path& folder) -> std::optional<fs::path> {
        const Validation validation = validate_install(folder);
        if (!validation.ok || validation.edition != mods::GameEdition::steam || !has_steam_patch(validation.root)) return std::nullopt;
        return validation.root;
    };
    if (remembered)
        if (auto root = usable(*remembered)) return root;
    for (const Install& install : discover_installs(registry))
        if (auto root = usable(install.root)) return root;
    return std::nullopt;
}

Validation validate_install(const fs::path& selected, bool nested_ok, const std::vector<fs::path>& base_candidates,
                            const std::optional<fs::path>& chosen_base) {
    Validation validation;
    std::string text = trim_quotes(path_to_utf8(selected));
    if (text.empty()) {
        validation.error = "No folder was given.";
        return validation;
    }
    fs::path base = path_from_utf8(text);
    if (base.empty()) {
        validation.error = "The folder name is not valid text.";
        return validation;
    }
    while (base.has_relative_path() && !base.has_filename()) base = base.parent_path();
    const std::string leaf = lower_ascii(path_to_utf8(base.filename()));

    std::vector<fs::path> roots;
    if ((leaf == "corruption" || leaf == "gamedata" || leaf == "eawx") && base.has_parent_path()) roots.push_back(base.parent_path());
    roots.push_back(base);
    if (nested_ok && directory_exists(base)) {
        std::error_code error;
        for (fs::directory_iterator iterator(base, fs::directory_options::skip_permission_denied, error), end;
             !error && iterator != end; iterator.increment(error)) {
            std::error_code type_error;
            if (iterator->is_directory(type_error)) roots.push_back(iterator->path());
        }
    }
    for (std::size_t index = 0; index < roots.size(); ++index) {
        mods::LayoutRequest request;
        request.selected = roots[index];
        request.base = chosen_base;
        request.base_candidates = base_candidates;
        const mods::LayoutResult result = mods::resolve_game_layout(request);
        if (result.layout) {
            validation = {};
            validation.ok = true;
            validation.root = result.layout->root;
            validation.edition = result.layout->edition;
            if (result.layout->split) validation.base = result.layout->base;
            return validation;
        }
        // The first folder's message, unless a later one is a 2007 game that only lacks its base game.
        const bool base_missing = result.problem == mods::LayoutProblem::no_base
            && !find_child_ci(roots[index], "corruption") && lower_ascii(path_to_utf8(roots[index].filename())) != "corruption";
        if (index == 0 || (base_missing && !validation.base_missing)) {
            validation.error = describe(result, roots[index]);
            validation.base_missing = base_missing;
        }
    }
    return validation;
}

void add_unique(std::vector<Install>& installs, Install install) {
    for (const Install& existing : installs) {
        if (same_location(existing.root, install.root)) return;
    }
    installs.push_back(std::move(install));
}

std::vector<Install> discover_installs(const RegistryReader& registry) {
    std::vector<Install> installs;
    const std::vector<fs::path> bases = find_base_candidates(registry);
    for (const Candidate& candidate : find_candidates(registry)) {
        const Validation validation = validate_install(candidate.path, candidate.nested_ok, bases);
        if (!validation.ok) continue;
        // The player knows the 2007 versions by their edition, not by where the record of them was found.
        const std::string source = validation.edition == mods::GameEdition::steam
            ? candidate.source : std::string(mods::edition_name(validation.edition));
        add_unique(installs, {validation.root, source, validation.base});
    }
    return installs;
}

} // namespace eawr::launcher
