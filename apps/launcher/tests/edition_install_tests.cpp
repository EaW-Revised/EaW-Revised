// The launcher with the GOG and disc (2007) editions of Forces of Corruption: what it finds, what it accepts, what it
// remembers and what it starts. Runs on Windows and Linux. Empty folders and made-up program headers only.
#include "install_discovery.hpp"
#include "launch_plan.hpp"
#include "launcher_flow.hpp"
#include "launcher_state.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace eawr::launcher;
using eawr::mods::GameEdition;

int g_failures = 0;

#define CHECK(condition)                                                                       \
    do {                                                                                       \
        if (!(condition)) {                                                                    \
            ++g_failures;                                                                      \
            std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK failed: " #condition "\n";    \
        }                                                                                      \
    } while (false)

class Scratch {
public:
    Scratch() {
        static int counter = 0;
        root_ = fs::temp_directory_path()
            / ("eawr editions " + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(counter++));
        fs::create_directories(root_);
    }
    ~Scratch() {
        std::error_code error;
        fs::remove_all(root_, error);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    [[nodiscard]] const fs::path& path() const { return root_; }
private:
    fs::path root_;
};

void write(const fs::path& file, const std::string& text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

// A 32-bit Windows program, as far as the launcher looks.
void program(const fs::path& file) {
    std::string bytes(70, '\0');
    bytes[0] = 'M';
    bytes[1] = 'Z';
    bytes[60] = 64;
    bytes[64] = 'P';
    bytes[65] = 'E';
    bytes[68] = 0x4C;
    bytes[69] = 0x01;
    write(file, bytes);
}

fs::path steam(const fs::path& root) {
    fs::create_directories(root / "GameData" / "Data");
    fs::create_directories(root / "corruption" / "Data");
    write(root / "corruption" / "StarWarsG.exe", "MZ");
    return root;
}
fs::path gog(const fs::path& root) {
    fs::create_directories(root / "GameData" / "Data");
    fs::create_directories(root / "EAWX" / "Data");
    program(root / "EAWX" / "swfoc.exe");
    write(root / "goggame-1.info", "{}");
    return root;
}
fs::path disc_base(const fs::path& folder) {
    fs::create_directories(folder / "GameData" / "Data");
    return folder;
}
fs::path disc_expansion(const fs::path& folder) {
    fs::create_directories(folder / "Data");
    program(folder / "swfoc.exe");
    return folder;
}

constexpr const char* kExpansionKey = "SOFTWARE\\LucasArts\\Star Wars Empire at War Forces of Corruption\\1.0";
constexpr const char* kBaseKey = "SOFTWARE\\LucasArts\\Star Wars Empire at War\\1.0";

// Strings of HKLM's 32-bit view, where the 32-bit installers write.
class Registry final : public RegistryReader {
public:
    void set(const std::string& key, const std::string& name, const std::string& value) { values_[key + "|" + name] = value; }
    std::optional<std::string> read_string(const RegistryHive hive, const RegistryView view, const std::string& key,
                                           const std::string& value) const override {
        const auto found = values_.find(key + "|" + value);
        if (hive != RegistryHive::local_machine || view != RegistryView::view32 || found == values_.end()) return std::nullopt;
        return found->second;
    }
    std::vector<std::string> subkeys(RegistryHive, const RegistryView view, const std::string& key) const override {
        if (view != RegistryView::view32 || key != "SOFTWARE\\GOG.com\\Games" || !values_.contains(key + "\\1|path")) return {};
        return {"1"};
    }
private:
    std::map<std::string, std::string> values_;
};

void picked_folders() {
    Scratch scratch;
    const fs::path gold = gog(scratch.path() / "GOG Games" / "Empire at War Gold");
    for (const fs::path& picked : {gold, gold / "EAWX", gold / "GameData", gold.parent_path()}) {
        const Validation found = validate_install(picked);
        CHECK(found.ok && same_location(found.root, gold) && found.edition == GameEdition::gog && !found.base);
    }
    const fs::path base = disc_base(scratch.path() / "LucasArts" / "Star Wars Empire at War");
    const fs::path expansion = disc_expansion(scratch.path() / "LucasArts" / "Star Wars Empire at War Forces of Corruption");
    for (const fs::path& picked : {expansion, base, base / "GameData"}) {
        const Validation found = validate_install(picked);
        CHECK(found.ok && same_location(found.root, expansion) && found.edition == GameEdition::disc);
        CHECK(found.base && same_location(*found.base, base / "GameData"));
    }
    const Validation steam_game = validate_install(steam(scratch.path() / "steam"), true, {base});
    CHECK(steam_game.ok && steam_game.edition == GameEdition::steam && !steam_game.base);

    // Two folders of the player's choice.
    const fs::path far_base = disc_base(scratch.path() / "a" / "eaw");
    const fs::path far_expansion = disc_expansion(scratch.path() / "b" / "foc");
    const Validation alone = validate_install(far_expansion);
    CHECK(!alone.ok && alone.base_missing && alone.error.find("GameData") != std::string::npos);
    const Validation recorded = validate_install(far_expansion, true, {scratch.path() / "gone", far_base});
    CHECK(recorded.ok && recorded.base && same_location(*recorded.base, far_base / "GameData"));
    const Validation chosen = validate_install(far_expansion, true, {base}, far_base);
    CHECK(chosen.ok && chosen.base && same_location(*chosen.base, far_base / "GameData"));
    CHECK(!validate_install(far_expansion, true, {far_base}, scratch.path() / "gone").ok);

    // An incomplete Steam folder is repaired in Steam, not joined with another base game.
    const fs::path broken = steam(scratch.path() / "broken");
    fs::remove_all(broken / "GameData");
    const Validation incomplete = validate_install(broken, true, {far_base});
    CHECK(!incomplete.ok && !incomplete.base_missing);
    CHECK(!validate_install(far_base).ok);
}

void found_installs() {
    Scratch scratch;
    const fs::path gold = gog(scratch.path() / "gog");
    const fs::path base = disc_base(scratch.path() / "a" / "eaw");
    const fs::path expansion = disc_expansion(scratch.path() / "b" / "foc");
    Registry registry;
    CHECK(discover_installs(registry).empty());
    registry.set("SOFTWARE\\GOG.com\\Games\\1", "path", path_to_utf8(gold));
    registry.set(kExpansionKey, "ExePath", "\"" + path_to_utf8(expansion / "swfoc.exe") + "\"");
    CHECK(discover_installs(registry).size() == 1); // the disc's base game is not recorded yet
    registry.set(kBaseKey, "ExePath", path_to_utf8(base / "GameData" / "sweaw.exe"));
    auto installs = discover_installs(registry);
    CHECK(installs.size() == 2);
    if (installs.size() != 2) return;
    CHECK(same_location(installs[0].root, gold) && installs[0].source == "GOG" && !installs[0].base);
    CHECK(same_location(installs[1].root, expansion) && installs[1].source == "disc (2007)");
    CHECK(installs[1].base && same_location(*installs[1].base, base / "GameData"));

    // Steam writes the same keys; they lead to the folder that is known already, or to a game that is gone.
    Registry steam_keys;
    const fs::path steam_game = steam(scratch.path() / "steam");
    steam_keys.set("SOFTWARE\\GOG.com\\Games\\1", "path", path_to_utf8(steam_game));
    steam_keys.set(kExpansionKey, "ExePath", path_to_utf8(steam_game / "corruption" / "swfoc.exe"));
    steam_keys.set(kExpansionKey, "InstallPath", path_to_utf8(scratch.path() / "gone"));
    installs = discover_installs(steam_keys);
    CHECK(installs.size() == 1 && same_location(installs[0].root, steam_game) && !installs[0].base);

    Registry install_path; // only InstallPath, as the GOG installer writes it for the base game
    install_path.set(kExpansionKey, "InstallPath", path_to_utf8(gold / "EAWX"));
    installs = discover_installs(install_path);
    CHECK(installs.size() == 1 && same_location(installs[0].root, gold) && installs[0].source == "GOG");
}

void remembered_and_started() {
    Scratch scratch;
    LauncherState state;
    state.game_root = scratch.path() / "foc";
    std::string error;
    CHECK(save_state(scratch.path(), state, error) && !load_state(scratch.path()).base_root);
    state.base_root = scratch.path() / "eaw" / "GameData";
    CHECK(save_state(scratch.path(), state, error) && load_state(scratch.path()).base_root == state.base_root);

    LaunchInputs inputs;
    inputs.project = scratch.path() / "project";
    inputs.game_root = *state.game_root;
    inputs.report = scratch.path() / "report.json";
    const auto whole = godot_arguments(inputs);
    CHECK(std::find(whole.begin(), whole.end(), L"--eawr-base-root") == whole.end());
    inputs.base_root = state.base_root;
    const auto split = godot_arguments(inputs);
    const auto at = std::find(split.begin(), split.end(), L"--eawr-base-root");
    CHECK(split.end() - at > 1 && *(at + 1) == path_argument(*state.base_root));
    CHECK(split.size() == whole.size() + 2);
    CHECK(player_start_requested({L"--eawr-base-root", path_argument(*state.base_root)}));
}

class Player final : public Ui {
public:
    std::vector<std::optional<fs::path>> folders; // the answers to the folder dialogs, in order
    std::vector<std::string> prompts, errors;
    void show_error(const std::string&, const std::string& message) override { errors.push_back(message); }
    Pick pick_install(const std::vector<Install>&, const std::string&) override {
        return {prompts.size() < folders.size() ? Pick::Kind::browse : Pick::Kind::cancel, 0};
    }
    std::optional<fs::path> browse_for_folder(const std::string& prompt) override {
        prompts.push_back(prompt);
        return prompts.size() <= folders.size() ? folders[prompts.size() - 1] : std::nullopt;
    }
};

class Engine final : public ProcessRunner {
public:
    std::vector<std::vector<std::wstring>> started;
    ChildResult run(const fs::path&, const std::vector<std::wstring>& args, const fs::path&) override {
        started.push_back(args);
        return {true, {}, 0, 60};
    }
    ChildResult run_monitored(const fs::path& exe, const std::vector<std::wstring>& args, const fs::path& folder,
                              const std::function<void()>&, const std::function<bool(unsigned)>& announced) override {
        if (!announced(1)) return {};
        return run(exe, args, folder);
    }
};

std::optional<fs::path> argument(const std::vector<std::wstring>& args, const std::wstring& name) {
    const auto at = std::find(args.begin(), args.end(), name);
    if (args.end() - at < 2) return std::nullopt;
    return path_from_argument(*(at + 1));
}

// The player has a disc install in two folders that nothing records: the launcher asks for both, starts the game with
// both, and asks for neither the next time.
void whole_run() {
    Scratch scratch;
    const fs::path base = disc_base(scratch.path() / "a" / "eaw");
    const fs::path expansion = disc_expansion(scratch.path() / "b" / "foc");
    Options options;
    options.launcher_dir = scratch.path() / "kit";
    options.user_data = scratch.path() / "user data";
    write(options.launcher_dir / "godot" / kGodotExecutableName, "engine");
    write(options.launcher_dir / "project" / "project.godot", "config_version=5\n");
    Log log(options.user_data / "launcher" / "launcher.log");
    const Registry registry;
    Player player;
    player.folders = {expansion, std::nullopt, expansion, base}; // the second question is first cancelled, then answered
    Engine engine;
    CHECK(run_launcher(options, registry, player, engine, log) == kExitOk);
    CHECK(player.prompts.size() == 4 && player.errors.empty());
    CHECK(engine.started.size() == 1);
    if (engine.started.size() != 1) return;
    const auto root = argument(engine.started[0], L"--eawr-game-root");
    const auto second = argument(engine.started[0], L"--eawr-base-root");
    CHECK(root && same_location(*root, expansion));
    CHECK(second && same_location(*second, base / "GameData"));

    Player nobody;
    CHECK(run_launcher(options, registry, nobody, engine, log) == kExitOk);
    CHECK(nobody.prompts.empty() && engine.started.size() == 2 && engine.started[1] == engine.started[0]);

    // GOG next to it, given on the command line: one root, no second folder.
    options.game_root = gog(scratch.path() / "gog");
    CHECK(run_launcher(options, registry, nobody, engine, log) == kExitOk);
    CHECK(engine.started.size() == 3 && !argument(engine.started.back(), L"--eawr-base-root"));
    CHECK(!argument(engine.started.back(), L"--eawr-steam-patches"));

    // The game files of one start (GE-10, GE-11): the command line's choice without a profile, else the profile's.
    const auto start = [&](const std::string& choice, const std::optional<fs::path>& folder = std::nullopt) {
        options.game_data = choice;
        options.steam_patches = folder;
        Player player_now;
        const bool started = run_launcher(options, registry, player_now, engine, log) == kExitOk;
        CHECK(started == player_now.errors.empty());
        return started;
    };
    const auto has = [&](const wchar_t* flag) {
        const auto& args = engine.started.back();
        return std::find(args.begin(), args.end(), flag) != args.end();
    };
    CHECK(start("shared") && has(L"--eawr-shared-files") && !has(L"--eawr-steam-patches"));
    CHECK(start("installed") && !has(L"--eawr-shared-files") && !has(L"--eawr-steam-patches"));
    const std::size_t before = engine.started.size();
    CHECK(!start("steam-patch"));                              // nothing records a Steam install here
    CHECK(!start("steam-patch", *options.game_root));          // GOG has no such files
    const fs::path whole = steam(scratch.path() / "steam");
    CHECK(!start("steam-patch", whole));                       // a Steam folder without them
    CHECK(engine.started.size() == before);
    for (const char* game : {"corruption", "GameData"})
        for (const char* archive : {"Patch2.meg", "64Patch.meg"}) write(whole / game / "Data" / archive, "x");
    CHECK(start("steam-patch", whole / "corruption"));
    const auto given = argument(engine.started.back(), L"--eawr-steam-patches");
    CHECK(given && same_location(*given, whole) && !has(L"--eawr-shared-files"));
    CHECK(start("steam-patch") && argument(engine.started.back(), L"--eawr-steam-patches") == given);   // remembered
    CHECK(start("") && !has(L"--eawr-steam-patches"));         // the folder is remembered, not the choice

    const auto profile = [&](const std::string& launch) {
        write(options.user_data / "mods/profiles/p.json", "{\"format\":\"eawr-mod-profile\",\"version\":1,\"id\":\"p\",\"name\":\"P\","
            "\"layers\":[],\"launch\":{\"render_thread\":\"separate\"" + launch + "}}");
        options.profile = "p";
    };
    profile(",\"game_data\":\"shared\"");
    CHECK(start("") && has(L"--eawr-shared-files"));
    profile(",\"game_data\":\"steam-patch\"");
    CHECK(start("") && argument(engine.started.back(), L"--eawr-steam-patches") == given);
    profile("");
    CHECK(start("shared") && has(L"--eawr-shared-files"));     // a profile without a choice follows the command line
    profile(",\"game_data\":\"other\"");
    CHECK(!start(""));
    profile(",\"game_data\":\"steam-patch\"");
    fs::remove(whole / "corruption" / "Data" / "Patch2.meg");
    CHECK(!start(""));                                         // never silently with other files
    options.game_root = whole;
    options.profile.reset();

    CHECK(parse_command_line({L"--game-data", L"shared"}).game_data == "shared");
    CHECK(!parse_command_line({L"--game-data", L"newest"}).error.empty());
    CHECK(!parse_command_line({L"--game-data"}).error.empty());
}

} // namespace

int main() {
    picked_folders();
    found_installs();
    remembered_and_started();
    whole_run();
    if (g_failures == 0) std::cout << "launcher editions contracts: ok\n";
    return g_failures == 0 ? 0 : 1;
}
