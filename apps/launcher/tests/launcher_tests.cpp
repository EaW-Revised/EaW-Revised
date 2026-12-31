// Unit tests of the launcher core: text formats, discovery (VDF + registry fixtures), validation,
// the saved choice, the Godot command line and the whole flow against a
// fake UI and a fake process runner. No game, no Godot, no retail bytes: fixtures are empty folders
// and a few made-up bytes.
#include "engine_home.hpp"
#include "mods_start.hpp"
#include "helper_role.hpp"
#include "install_discovery.hpp"
#include "instance.hpp"
#include "launch_plan.hpp"
#include "launcher_flow.hpp"
#include "launcher_state.hpp"
#include "text_formats.hpp"
#include "watchdog_policy.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/platform/steam_launch.hpp"
#include "eawr/platform/steam_library_path.hpp"

#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <span>
#include <stdexcept>
#include <sstream>
#include <thread>

using namespace eawr::launcher;

int error_report_failures(const fs::path& scratch);   // error_report_cases.cpp

namespace {

int g_failures = 0;

#define CHECK(condition)                                                                       \
    do {                                                                                       \
        if (!(condition)) {                                                                    \
            ++g_failures;                                                                      \
            std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK failed: " #condition "\n";    \
        }                                                                                      \
    } while (false)

#define CHECK_CONTAINS(text, needle)                                                           \
    do {                                                                                       \
        if ((text).find(needle) == std::string::npos) {                                        \
            ++g_failures;                                                                      \
            std::cerr << __FILE__ << ":" << __LINE__ << ": expected \"" << (needle)            \
                      << "\" in: " << (text) << "\n";                                          \
        }                                                                                      \
    } while (false)

// A scratch folder whose name has spaces and non-ASCII letters (the Unicode-path cases).
class Scratch {
public:
    Scratch() {
        static std::atomic<int> counter{0};
        root_ = fs::temp_directory_path() / (L"eawr launcher caf\u00e9 \u65e5\u672c\u8a9e " + std::to_wstring(GetCurrentProcessId()) + L"-"
                                             + std::to_wstring(counter++));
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

void write_file(const fs::path& path, const std::string& bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << bytes;
}

std::string read_file(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
}

constexpr const char* kFakeExe = "not a real StarWarsG.exe: fixture bytes";

// GameData/Data, corruption/Data and corruption/StarWarsG.exe: the structure validation looks at.
fs::path make_install(const fs::path& root) {
    fs::create_directories(root / "GameData" / "Data");
    fs::create_directories(root / "corruption" / "Data");
    write_file(root / "corruption" / "StarWarsG.exe", kFakeExe);
    return root;
}

class FakeRegistry final : public RegistryReader {
public:
    void set(RegistryHive hive, RegistryView view, const std::string& key, const std::string& name, const std::string& value) {
        values_[id(hive, view, key) + "|" + name] = value;
        add_key(hive, view, key);
    }
    void add_key(RegistryHive hive, RegistryView view, const std::string& key) {
        const std::size_t slash = key.rfind('\\');
        if (slash == std::string::npos) return;
        auto& list = subkeys_[id(hive, view, key.substr(0, slash))];
        const std::string leaf = key.substr(slash + 1);
        for (const std::string& existing : list) {
            if (existing == leaf) return;
        }
        list.push_back(leaf);
    }
    std::optional<std::string> read_string(RegistryHive hive, RegistryView view, const std::string& key,
                                           const std::string& value) const override {
        const auto found = values_.find(id(hive, view, key) + "|" + value);
        if (found == values_.end()) return std::nullopt;
        return found->second;
    }
    std::vector<std::string> subkeys(RegistryHive hive, RegistryView view, const std::string& key) const override {
        const auto found = subkeys_.find(id(hive, view, key));
        return found == subkeys_.end() ? std::vector<std::string>() : found->second;
    }
private:
    static std::string id(RegistryHive hive, RegistryView view, const std::string& key) {
        return std::to_string(static_cast<int>(hive)) + "|" + std::to_string(static_cast<int>(view)) + "|" + key;
    }
    std::map<std::string, std::string> values_;
    std::map<std::string, std::vector<std::string>> subkeys_;
};

constexpr const char* kSteamKey = "Software\\Valve\\Steam";
constexpr const char* kGogGames = "SOFTWARE\\GOG.com\\Games";
constexpr const char* kUninstall = "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall";

std::string with_forward_slashes(const fs::path& path) {
    std::string text = path_to_utf8(path);
    for (char& c : text) {
        if (c == '\\') c = '/';
    }
    return text;
}

std::string vdf_escaped(const fs::path& path) {
    std::string out;
    for (const char c : path_to_utf8(path)) {
        out += c;
        if (c == '\\') out += '\\';
    }
    return out;
}

// The JSON, KeyValues and path cases moved with their code to tests/mods (src/mods/steam).

// --- validation ---------------------------------------------------------------------------------

void test_steam_launch_decisions() {
    namespace steam = eawr::platform::steam_launch;
    const std::wstring_view library = L"C:\\Games\\EaW\\corruption\\steam_api64.dll";
    CHECK(steam::library_requested(L"32470", library));
    CHECK(!steam::library_requested(L"", library));
    CHECK(!steam::library_requested(L"480", library));
    CHECK(!steam::library_requested(L"32470", L""));
    CHECK(!steam::is_mod_argument(L""));
    CHECK(!steam::is_mod_argument(L"notsteammod=1"));
    CHECK(!steam::is_mod_argument(L"STEAMMOD"));
    CHECK(steam::is_mod_argument(L"STEAMMOD=1"));
    CHECK(steam::is_mod_argument(L"ModPath=Mods\\x y"));
    CHECK(steam::choose_route(true, true) == steam::Route::eawr);
    CHECK(steam::choose_route(true, false) == steam::Route::eawr);
    CHECK(steam::choose_route(false, true) == steam::Route::original);
    CHECK(steam::choose_route(false, false) == steam::Route::nothing);
}

void test_steam_library_is_only_the_game_folders_own() {
    namespace steam = eawr::platform::steam_launch;
    const auto trusted = [](const fs::path& library, const fs::path& game_root) {
        return steam::trusted_library(library.wstring(), game_root.wstring());
    };
    Scratch scratch;
    const fs::path game = make_install(scratch.path() / L"game caf\u00e9");
    const fs::path library = game / "corruption" / "steam_api64.dll";
    write_file(library, "made up");
    const fs::path elsewhere = scratch.path() / "elsewhere" / "steam_api64.dll";
    write_file(elsewhere, "made up");

    CHECK(!trusted(library, game).empty());
    CHECK(!trusted(game / "corruption" / "Steam_API64.DLL", game).empty());
    CHECK(trusted(elsewhere, game).empty());
    CHECK(trusted(game / "corruption" / ".." / ".." / "elsewhere" / "steam_api64.dll", game).empty());
    CHECK(trusted(library, elsewhere.parent_path()).empty());
    CHECK(trusted(library, {}).empty());
    CHECK(trusted(L"corruption\\steam_api64.dll", game).empty());
    CHECK(trusted(game / "corruption" / "missing.dll", game).empty());

    const auto junction = [](const fs::path& link, const fs::path& target) {
        const std::wstring command = L"cmd /c mklink /J \"" + link.wstring() + L"\" \"" + target.wstring() + L"\" >nul 2>nul";
        const bool made = _wsystem(command.c_str()) == 0;
        if (!made) std::cout << "note: junction could not be created, junction case not exercised" << std::endl;
        return made;
    };
    std::error_code error;
    // A corruption folder that is a junction leading out of the game folder: refused.
    const fs::path escaped = scratch.path() / "escaped";
    fs::create_directories(escaped);
    if (junction(escaped / "corruption", elsewhere.parent_path())) {
        CHECK(trusted(escaped / "corruption" / "steam_api64.dll", escaped).empty());
        fs::remove(escaped / "corruption", error);
    }
    // The whole game folder reached through a junction: the game folder's own file, or nothing (a host may refuse to
    // traverse a junction at all). Never another file.
    const fs::path linked = scratch.path() / "linked game";
    if (junction(linked, game)) {
        const std::wstring through = trusted(linked / "corruption" / "steam_api64.dll", linked);
        CHECK(through.empty() || fs::equivalent(fs::path(through), library, error));
        fs::remove(linked, error);
    }
}

void test_validation() {
    Scratch scratch;
    const fs::path game = make_install(scratch.path() / L"Star Wars Empire at War caf\u00e9");
    auto ok = validate_install(game);
    CHECK(ok.ok && same_location(ok.root, game));
    // Normalisation: the expansion folder, GameData, a trailing separator and surrounding quotes.
    CHECK(validate_install(game / "corruption").ok && same_location(validate_install(game / "corruption").root, game));
    CHECK(validate_install(game / "GameData").ok && same_location(validate_install(game / "GameData").root, game));
    CHECK(validate_install(path_from_utf8("\"" + path_to_utf8(game) + "\\\"")).ok);
    CHECK(validate_install(path_from_utf8(path_to_utf8(game / "CORRUPTION"))).ok);   // case

    // One level down (a GOG-style wrapper folder), only where allowed.
    const fs::path wrapper = scratch.path() / "GOG Games";
    make_install(wrapper / "Star Wars - Empire at War - Gold Pack");
    CHECK(validate_install(wrapper, true).ok);
    CHECK(!validate_install(wrapper, false).ok);

    // Failures say what is missing.
    const fs::path base_only = scratch.path() / "base";
    fs::create_directories(base_only / "GameData" / "Data");
    auto failure = validate_install(base_only);
    CHECK(!failure.ok);
    CHECK_CONTAINS(failure.error, "Forces of Corruption");
    CHECK_CONTAINS(failure.error, "corruption");

    const fs::path no_game_data = scratch.path() / "nogd";
    fs::create_directories(no_game_data / "corruption" / "Data");
    write_file(no_game_data / "corruption" / "StarWarsG.exe", kFakeExe);
    failure = validate_install(no_game_data);
    CHECK(!failure.ok);
    CHECK_CONTAINS(failure.error, "GameData");

    const fs::path no_data = scratch.path() / "nodata";
    fs::create_directories(no_data / "GameData" / "Data");
    fs::create_directories(no_data / "corruption");
    write_file(no_data / "corruption" / "StarWarsG.exe", kFakeExe);
    failure = validate_install(no_data);
    CHECK(!failure.ok);
    CHECK_CONTAINS(failure.error, path_to_utf8(no_data / "corruption" / "Data"));

    const fs::path no_exe = scratch.path() / "noexe";
    fs::create_directories(no_exe / "GameData" / "Data");
    fs::create_directories(no_exe / "corruption" / "Data");
    failure = validate_install(no_exe);
    CHECK(!failure.ok);
    CHECK_CONTAINS(failure.error, "StarWarsG.exe");
    CHECK_CONTAINS(failure.error, "Forces of Corruption only");

    failure = validate_install(scratch.path() / "does not exist");
    CHECK(!failure.ok);
    CHECK_CONTAINS(failure.error, "not a folder");
    CHECK(!validate_install(fs::path()).ok);
    // The Data folder is not an install root, and neither is a file.
    CHECK(!validate_install(game / "corruption" / "Data", false).ok);
    CHECK(!validate_install(game / "corruption" / "StarWarsG.exe").ok);
}

// --- discovery ------------------------------------------------------------------------------

std::string app_manifest(const std::string& installdir) {
    return "\"AppState\"\n{\n\t\"appid\"\t\t\"32470\"\n\t\"installdir\"\t\t\"" + installdir + "\"\n}\n";
}

void test_steam_modern_and_legacy() {
    Scratch scratch;
    const fs::path steam = scratch.path() / L"Steam caf\u00e9";
    const fs::path library2 = scratch.path() / L"Bibliothek \u65e5\u672c";
    const fs::path game = make_install(library2 / "steamapps" / "common" / "Star Wars Empire at War");
    write_file(library2 / "steamapps" / "appmanifest_32470.acf", app_manifest("Star Wars Empire at War"));
    fs::create_directories(steam / "steamapps" / "common");
    write_file(steam / "steamapps" / "libraryfolders.vdf",
               "\"libraryfolders\"\n{\n\t\"0\"\n\t{\n\t\t\"path\"\t\t\"" + vdf_escaped(steam) + "\"\n\t}\n\t\"1\"\n\t{\n\t\t\"path\"\t\t\""
                   + vdf_escaped(library2) + "\"\n\t\t\"apps\"\n\t\t{\n\t\t\t\"32470\"\t\t\"1\"\n\t\t}\n\t}\n}\n");
    FakeRegistry registry;
    registry.set(RegistryHive::current_user, RegistryView::view64, kSteamKey, "SteamPath", with_forward_slashes(steam));

    const auto roots = steam_library_roots(registry);
    CHECK(roots.size() == 2);
    const auto installs = discover_installs(registry);
    CHECK(installs.size() == 1);
    if (installs.size() == 1) {
        CHECK(same_location(installs[0].root, game));
        CHECK(installs[0].source == "Steam");
    }

    // The pre-2021 format: "1" "D:\\Library".
    Scratch legacy_scratch;
    const fs::path legacy_steam = legacy_scratch.path() / "Steam";
    const fs::path legacy_library = legacy_scratch.path() / "Old Library";
    const fs::path legacy_game = make_install(legacy_library / "steamapps" / "common" / "Star Wars Empire at War");
    write_file(legacy_library / "steamapps" / "appmanifest_32470.acf", app_manifest("Star Wars Empire at War"));
    write_file(legacy_steam / "steamapps" / "libraryfolders.vdf",
               "\"LibraryFolders\"\n{\n\t\"TimeNextStatsReport\"\t\t\"1700000000\"\n\t\"ContentStatsID\"\t\t\"-1\"\n\t\"1\"\t\t\""
                   + vdf_escaped(legacy_library) + "\"\n}\n");
    FakeRegistry legacy;
    legacy.set(RegistryHive::local_machine, RegistryView::view32, "SOFTWARE\\Valve\\Steam", "InstallPath", path_to_utf8(legacy_steam));
    const auto found = discover_installs(legacy);
    CHECK(found.size() == 1 && same_location(found[0].root, legacy_game));
}

void test_steam_manifest_name_must_be_one_folder() {
    Scratch scratch;
    const fs::path steam = scratch.path() / "Steam";
    make_install(scratch.path() / "evil");   // a valid install outside steamapps\common
    fs::create_directories(steam / "steamapps" / "common");
    write_file(steam / "steamapps" / "appmanifest_32470.acf", app_manifest("..\\..\\..\\evil"));
    FakeRegistry registry;
    registry.set(RegistryHive::current_user, RegistryView::view64, kSteamKey, "SteamPath", path_to_utf8(steam));
    CHECK(discover_installs(registry).empty());
    for (const Candidate& candidate : find_candidates(registry)) CHECK(!same_location(candidate.path, scratch.path() / "evil"));
}

void test_steam_without_manifest_scans_common() {
    Scratch scratch;
    const fs::path steam = scratch.path() / "Steam";
    const fs::path game = make_install(steam / "steamapps" / "common" / "SomeFolderName");
    fs::create_directories(steam / "steamapps" / "common" / "Other Game" / "Data");
    FakeRegistry registry;
    registry.set(RegistryHive::current_user, RegistryView::view64, kSteamKey, "SteamPath", path_to_utf8(steam));
    const auto installs = discover_installs(registry);
    CHECK(installs.size() == 1 && same_location(installs[0].root, game));
}

void test_gog_records() {
    Scratch scratch;
    const fs::path game_record = make_install(scratch.path() / "GOG Games" / "Star Wars - Empire at War - Gold Pack");
    const fs::path uninstall_game = make_install(scratch.path() / "Galaxy" / "Games" / L"Empire at War caf\u00e9");
    const fs::path derived_game = make_install(scratch.path() / "Derived" / "EaW");
    const fs::path nested_wrapper = scratch.path() / "Wrapper";
    const fs::path nested_game = make_install(nested_wrapper / "inner");
    FakeRegistry registry;
    // The game record only exists in the 32-bit view (GOG installers are 32-bit).
    registry.set(RegistryHive::local_machine, RegistryView::view32, std::string(kGogGames) + "\\1421404581", "path", path_to_utf8(game_record));
    registry.set(RegistryHive::local_machine, RegistryView::view32, std::string(kGogGames) + "\\1421404581", "gameName",
                 "STAR WARS Empire at War - Gold Pack");
    registry.set(RegistryHive::local_machine, RegistryView::view32, std::string(kGogGames) + "\\999", "path",
                 path_to_utf8(scratch.path() / "unrelated"));
    // Uninstall records: InstallLocation, then DisplayIcon / UninstallString fallbacks; both hives and views.
    const std::string galaxy = std::string(kUninstall) + "\\1421404581_is1";
    registry.set(RegistryHive::local_machine, RegistryView::view64, galaxy, "DisplayName", "STAR WARS Empire at War - Gold Pack");
    registry.set(RegistryHive::local_machine, RegistryView::view64, galaxy, "InstallLocation", path_to_utf8(game_record));   // duplicate
    const std::string classic = std::string(kUninstall) + "\\{AAAA-BBBB}_is1";
    registry.set(RegistryHive::current_user, RegistryView::view32, classic, "DisplayName", "Star Wars Empire At War: Forces of Corruption");
    registry.set(RegistryHive::current_user, RegistryView::view32, classic, "Inno Setup: App Path", "\"" + path_to_utf8(uninstall_game) + "\"");
    const std::string icon = std::string(kUninstall) + "\\SomethingElse";
    registry.set(RegistryHive::local_machine, RegistryView::view32, icon, "DisplayName", "Empire at War Gold");
    registry.set(RegistryHive::local_machine, RegistryView::view32, icon, "UninstallString",
                 "\"" + path_to_utf8(derived_game / "unins000.exe") + "\" /SILENT");
    const std::string wrapped = std::string(kUninstall) + "\\Wrapped";
    registry.set(RegistryHive::local_machine, RegistryView::view32, wrapped, "DisplayName", "Empire at War");
    registry.set(RegistryHive::local_machine, RegistryView::view32, wrapped, "DisplayIcon", path_to_utf8(nested_wrapper / "eaw.exe") + ",0");
    const std::string other = std::string(kUninstall) + "\\Other";
    registry.set(RegistryHive::local_machine, RegistryView::view64, other, "DisplayName", "Some Other Game");
    registry.set(RegistryHive::local_machine, RegistryView::view64, other, "InstallLocation", path_to_utf8(make_install(scratch.path() / "Other")));

    const auto installs = discover_installs(registry);
    CHECK(installs.size() == 4);   // game record and Galaxy record are one place; the other game is ignored
    bool seen_record = false;
    bool seen_uninstall = false;
    bool seen_derived = false;
    bool seen_nested = false;
    for (const Install& install : installs) {
        seen_record = seen_record || same_location(install.root, game_record);
        seen_uninstall = seen_uninstall || same_location(install.root, uninstall_game);
        seen_derived = seen_derived || same_location(install.root, derived_game);
        seen_nested = seen_nested || same_location(install.root, nested_game);
    }
    CHECK(seen_record && seen_uninstall && seen_derived && seen_nested);
    CHECK(installs.front().source == "GOG");
}

void test_nothing_found() {
    FakeRegistry registry;
    CHECK(discover_installs(registry).empty());
    CHECK(find_candidates(registry).empty());
}

void test_two_stores_two_installs() {
    Scratch scratch;
    const fs::path steam = scratch.path() / "Steam";
    const fs::path steam_game = make_install(steam / "steamapps" / "common" / "Star Wars Empire at War");
    write_file(steam / "steamapps" / "appmanifest_32470.acf", app_manifest("Star Wars Empire at War"));
    const fs::path gog_game = make_install(scratch.path() / "GOG" / "EaW");
    FakeRegistry registry;
    registry.set(RegistryHive::current_user, RegistryView::view64, kSteamKey, "SteamPath", with_forward_slashes(steam));
    registry.set(RegistryHive::local_machine, RegistryView::view32, std::string(kGogGames) + "\\1", "path", path_to_utf8(gog_game));
    const auto installs = discover_installs(registry);
    CHECK(installs.size() == 2);
    if (installs.size() == 2) {
        CHECK(same_location(installs[0].root, steam_game) && installs[0].source == "Steam");
        CHECK(same_location(installs[1].root, gog_game) && installs[1].source == "GOG");
    }
}

// --- saved choice -----------------------------------------------------------------------------

// A short stall must not raise the Force close prompt; a hang that lasts must, and it must clear the moment the
// window answers. The decision is a pure function of the samples, so the timeline is simulated here.
void test_hung_prompt_waits_for_a_sustained_hang() {
    HangTracker tracker;
    std::uint64_t now = 100000;
    // Responding window: never hung, never a prompt.
    for (int second = 0; second < 5; ++second, now += 1000) {
        const auto verdict = observe_hang(tracker, false, now);
        CHECK(!verdict.hung && !verdict.prompt && verdict.hung_ms == 0);
    }
    // A stall of about ten seconds: Windows reports it hung, yet no prompt.
    for (int second = 0; second < 10; ++second, now += 1000) {
        const auto verdict = observe_hang(tracker, true, now);
        CHECK(verdict.hung);
        CHECK(!verdict.prompt);
        CHECK(verdict.hung_ms == static_cast<std::uint64_t>(second) * 1000);
    }
    // It answers again: the stall is forgotten, so a second stall starts from zero.
    CHECK(!observe_hang(tracker, false, now).hung);
    now += 1000;
    for (int second = 0; second < 14; ++second, now += 1000) CHECK(!observe_hang(tracker, true, now).prompt);
    // A continuous hang reaches the threshold exactly at kHungPromptAfterMs, then stays prompted.
    HangTracker lasting;
    now = 500000;
    const std::uint64_t first_seen = now;
    bool prompted = false;
    for (; now <= first_seen + 2 * kHungPromptAfterMs; now += 1000) {
        const auto verdict = observe_hang(lasting, true, now);
        CHECK(verdict.prompt == (now - first_seen >= kHungPromptAfterMs));
        prompted = prompted || verdict.prompt;
    }
    CHECK(prompted);
    // The prompt goes away as soon as the window responds.
    CHECK(!observe_hang(lasting, false, now).prompt);
    // The threshold can be shortened (the smoke tests do) and measures the same way.
    HangTracker shortened;
    CHECK(!observe_hang(shortened, true, 1000, 2000).prompt);
    CHECK(!observe_hang(shortened, true, 2000, 2000).prompt);
    CHECK(observe_hang(shortened, true, 3000, 2000).prompt);
}

// The watchdog loop itself can stop (system sleep, a suspended launcher): a long gap between samples restarts
// the measurement instead of counting the gap as hang time.
void test_hung_prompt_ignores_a_gap_in_the_samples() {
    HangTracker tracker;
    CHECK(!observe_hang(tracker, true, 10000).prompt);
    CHECK(!observe_hang(tracker, true, 11000).prompt);
    const auto resumed = observe_hang(tracker, true, 11000 + 60000);
    CHECK(resumed.hung && !resumed.prompt && resumed.hung_ms == 0);
    // From the resumed sample on, one sample per second: the prompt comes kHungPromptAfterMs after it.
    for (std::uint64_t offset = 1000; offset <= kHungPromptAfterMs; offset += 1000)
        CHECK(observe_hang(tracker, true, 11000 + 60000 + offset).prompt == (offset >= kHungPromptAfterMs));
    // A clock that does not advance never reports a negative or huge duration.
    HangTracker stuck;
    CHECK(observe_hang(stuck, true, 5000).hung_ms == 0);
    CHECK(observe_hang(stuck, true, 4000).hung_ms == 0);
}

// A launcher still hung kHungAutoEndAfterPromptMs after the prompt is ended automatically: never earlier, never
// while it answers, and the wait counts from the start of the continuous hang (the sample gap rule still applies).
void test_hung_launcher_is_ended_automatically_after_the_prompt() {
    HangTracker tracker;
    std::uint64_t now = 1000000;
    const std::uint64_t first_seen = now;
    bool early_end = false, ended = false;
    for (; now <= first_seen + kHungPromptAfterMs + kHungAutoEndAfterPromptMs + 5000; now += 1000) {
        const auto verdict = observe_hang(tracker, true, now);
        const std::uint64_t hung = now - first_seen;
        if (hung < kHungPromptAfterMs + kHungAutoEndAfterPromptMs && verdict.auto_end) early_end = true;
        if (hung >= kHungPromptAfterMs + kHungAutoEndAfterPromptMs) {
            CHECK(verdict.auto_end && verdict.prompt);
            ended = true;
        }
        CHECK(!verdict.auto_end || verdict.prompt); // No automatic end without the prompt having come first.
    }
    CHECK(ended && !early_end);
    // It answers again: no automatic end, and the next stall starts from zero.
    CHECK(!observe_hang(tracker, false, now).auto_end);
    now += 1000;
    CHECK(!observe_hang(tracker, true, now).auto_end);
    // A launcher that answers every few seconds is never ended: each answer restarts the hang.
    HangTracker flickering;
    now = 2000000;
    for (int cycle = 0; cycle < 40; ++cycle) {
        for (int second = 0; second < 10; ++second, now += 1000) CHECK(!observe_hang(flickering, true, now).auto_end);
        CHECK(!observe_hang(flickering, false, now).auto_end);
        now += 1000;
    }
    // The waits can be shortened (the smoke tests do) and measure the same way.
    HangTracker shortened;
    CHECK(!observe_hang(shortened, true, 1000, 2000, 3000).auto_end);
    CHECK(!observe_hang(shortened, true, 5000, 2000, 3000).auto_end); // 4 s hung: prompt (2 s) but not yet 2 s + 3 s
    CHECK(!observe_hang(shortened, true, 5900, 2000, 3000).auto_end);
    CHECK(observe_hang(shortened, true, 6000, 2000, 3000).auto_end);
}

// With a game running the prompt only shows and flashes; with none it is activated.
void test_prompt_leaves_focus_to_running_game() {
    CHECK(choose_prompt_show(true) == PromptShow::flash_only);
    CHECK(choose_prompt_show(false) == PromptShow::activate);
}

// The probe timing a report reads: how long the last probe took and how long since a probe last got an answer.
void test_probe_timing_separates_a_stall_from_a_false_flag() {
    ProbeTiming timing;
    CHECK(!timing.probed && since_answer_ms(timing, 5000) == 0);
    note_probe(timing, true, 3, 1000);
    CHECK(timing.probed && timing.last_probe_ms == 3 && since_answer_ms(timing, 1000) == 0);
    CHECK(since_answer_ms(timing, 1900) == 900);
    note_probe(timing, false, kProbeTimeoutMs, 3000); // A timeout: latency recorded, answer time kept.
    CHECK(timing.last_probe_ms == kProbeTimeoutMs && since_answer_ms(timing, 3000) == 2000);
    note_probe(timing, true, 7, 4000);
    CHECK(timing.last_probe_ms == 7 && since_answer_ms(timing, 4500) == 500);
    CHECK(since_answer_ms(timing, 3000) == 0); // A clock earlier than the last answer never underflows.
}

// The wrapper sleeps on handles and wakes on a timer only for the next sample (#8659): the waits are pure so an idle
// launcher cannot drift back to a fast poll unnoticed.
void test_wrapper_waits_are_event_driven() {
    // Due time: counts down to the next sample, never negative, never zero-length spin after a clock step back.
    CHECK(ms_until_due(5000, 5000, kSampleIntervalMs) == kSampleIntervalMs);
    CHECK(ms_until_due(5300, 5000, kSampleIntervalMs) == 700);
    CHECK(ms_until_due(6000, 5000, kSampleIntervalMs) == 0);
    CHECK(ms_until_due(9000, 5000, kSampleIntervalMs) == 0);
    CHECK(ms_until_due(4000, 5000, kSampleIntervalMs) == kSampleIntervalMs); // The clock went backwards.
    // With the folder watch the watchdog sleeps until the next sample, a whole second when freshly sampled: no
    // 50 ms / 100 ms ticks. Without the watch it falls back to the request-file poll, but never sleeps past the sample.
    CHECK(watchdog_wait_ms(5000, 5000, true) == kSampleIntervalMs);
    CHECK(watchdog_wait_ms(5400, 5000, true) == 600);
    CHECK(watchdog_wait_ms(6000, 5000, true) == 0);
    CHECK(watchdog_wait_ms(5000, 5000, false) == kRequestPollFallbackMs);
    CHECK(watchdog_wait_ms(5950, 5000, false) == 50);
    CHECK(watchdog_wait_ms(6000, 5000, false) == 0);
    for (std::uint64_t now = 5000; now <= 6000; now += 7) CHECK(watchdog_wait_ms(now, 5000, true) <= kSampleIntervalMs);
    // The launch loop: a game has no poll and sleeps long (its handle and the session-close event wake it); a manager
    // sleeps up to the safety interval when a folder change wakes it, and only without that watch polls at the old 100 ms.
    CHECK(child_wait_ms(false, false) == kChildSafetyWaitMs && child_wait_ms(false, true) == kChildSafetyWaitMs);
    CHECK(child_wait_ms(true, true) == kManagerSafetyPollMs);
    CHECK(child_wait_ms(true, false) == 100);
    // The reaction to a session-close or launch request is the event, so no sleep may exceed what the old fixed
    // polls allowed unless an event covers it: the only timer-only paths are the two without a watch.
    CHECK(kRequestPollFallbackMs <= 100);
    CHECK(kSampleIntervalMs == 1000); // a suspect window is probed once a second.
    // An answering window is probed every two seconds; a suspect one every second; the sleep follows the interval.
    CHECK(sample_interval_ms(false) == kIdleSampleIntervalMs && sample_interval_ms(true) == kSampleIntervalMs);
    CHECK(watchdog_wait_ms(5000, 5000, true, kIdleSampleIntervalMs) == kIdleSampleIntervalMs);
    CHECK(watchdog_wait_ms(6500, 5000, true, kIdleSampleIntervalMs) == 500);
    CHECK(watchdog_wait_ms(7000, 5000, true, kIdleSampleIntervalMs) == 0);
    // A failed re-arm of a folder notification drops the watch and brings the old timer poll back (no spin on a signalled handle).
    CHECK(watch_after_rearm(true) == WatchOutcome::keep_watching);
    CHECK(watch_after_rearm(false) == WatchOutcome::fall_back_to_poll);
    CHECK(child_wait_ms(true, false) == 100 && watchdog_wait_ms(5000, 5000, false) == kRequestPollFallbackMs);
    CHECK(kManagerSafetyPollMs >= 1000 && kManagerSafetyPollMs <= 5000); // a safety net only, a launch request arrives as an event
}

// An idle, answering manager must not make the watchdog rewrite watchdog.json every second (#8659): it writes at the
// first sample, on a change of what a reader acts on, every sample while hung, and on a slow heartbeat.
void test_watchdog_status_is_rewritten_only_when_it_matters() {
    const StatusSignature calm;
    CHECK(should_write_status(calm, calm, 5000, 0)); // never written: write
    CHECK(!should_write_status(calm, calm, 6000, 5000));
    CHECK(!should_write_status(calm, calm, 5000 + kStatusHeartbeatMs - 1, 5000));
    CHECK(should_write_status(calm, calm, 5000 + kStatusHeartbeatMs, 5000)); // heartbeat
    CHECK(!should_write_status(calm, calm, 100, 5000)); // a clock earlier than the last write never fires the heartbeat
    StatusSignature hung = calm;
    hung.hung = true;
    CHECK(should_write_status(hung, calm, 6000, 5000)); // it just became hung
    CHECK(should_write_status(hung, hung, 7000, 6000)); // still hung: timings move every sample
    CHECK(should_write_status(calm, hung, 8000, 7000)); // it recovered: the file must say so now
    StatusSignature ended = calm;
    ended.ended = 'f';
    CHECK(should_write_status(ended, calm, 6000, 5000));
    StatusSignature other_pid = calm;
    other_pid.pid = 42;
    CHECK(should_write_status(other_pid, calm, 6000, 5000));
    StatusSignature prompt = calm;
    prompt.prompt = true;
    CHECK(should_write_status(prompt, calm, 6000, 5000));
}

// A probe over zero windows, or over windows that are gone, is not an answer; only a real answer stamps the time.
void test_probe_summary_counts_only_real_answers() {
    const std::vector<int> none;
    CHECK(!first_unanswered(none, [](int) { return ProbeResult::answered; }).answered);
    const std::vector<int> windows{1, 2};
    CHECK(!first_unanswered(windows, [](int) { return ProbeResult::window_gone; }).answered);
    CHECK(first_unanswered(windows, [](int w) { return w == 1 ? ProbeResult::window_gone : ProbeResult::answered; }).answered);
    const auto timed_out = first_unanswered(windows, [](int w) { return w == 2 ? ProbeResult::timeout : ProbeResult::answered; });
    CHECK(timed_out.hung && !timed_out.answered);
    ProbeTiming timing;
    note_probe(timing, first_unanswered(none, [](int) { return ProbeResult::answered; }).answered, 1, 5000);
    CHECK(since_answer_ms(timing, 9000) == 0); // No answer yet: nothing to measure from.
}

// The hang verdict comes from a real probe of the window, with a fake probe standing in for the OS here. A window
// that answers is never hung however long it idles; only a timeout is, and a vanished window says nothing.
void test_hung_prompt_follows_the_probe_not_the_os_flag() {
    const std::vector<int> none;
    CHECK(!first_unanswered(none, [](int) { return ProbeResult::timeout; }).hung);
    const std::vector<int> windows{10, 11, 12};
    // An idle window that answers every probe: no hang, no prompt, for far longer than the prompt delay.
    {
        HangTracker tracker;
        std::uint64_t now = 100000;
        for (int second = 0; second < 120; ++second, now += 1000) {
            const auto summary = first_unanswered(windows, [](int) { return ProbeResult::answered; });
            const auto verdict = observe_hang(tracker, summary.hung, now);
            CHECK(!summary.hung && !verdict.hung && !verdict.prompt);
        }
    }
    // A window that is gone, or cannot be probed, is not a hang.
    CHECK(!first_unanswered(windows, [](int) { return ProbeResult::window_gone; }).hung);
    // The first window that times out is reported, and probing stops there.
    int probed = 0;
    const auto summary = first_unanswered(windows, [&](int handle) {
        ++probed;
        return handle == 11 ? ProbeResult::timeout : ProbeResult::answered;
    });
    CHECK(summary.hung && summary.hung_index == 1 && probed == 2);
    // Consecutive timeouts reach the prompt at the product delay; one answered probe resets the count.
    HangTracker tracker;
    std::uint64_t now = 200000;
    const std::uint64_t first_seen = now;
    bool prompted = false;
    for (; now < first_seen + kHungPromptAfterMs; now += 1000) {
        const auto verdict = observe_hang(tracker, first_unanswered(windows, [](int) { return ProbeResult::timeout; }).hung, now);
        prompted = prompted || verdict.prompt;
    }
    CHECK(!prompted);
    CHECK(observe_hang(tracker, true, now).prompt);
    now += 1000;
    CHECK(!observe_hang(tracker, first_unanswered(windows, [](int) { return ProbeResult::answered; }).hung, now).prompt);
    now += 1000;
    CHECK(!observe_hang(tracker, true, now).prompt);
}

void test_state() {
    Scratch scratch;
    const fs::path data = scratch.path() / "user data";
    CHECK(!load_state(data).game_root);
    LauncherState state;
    state.game_root = path_from_utf8("D:\\Spiele\\caf\xC3\xA9 \"quoted\" \xE6\x97\xA5\xE6\x9C\xAC");
    std::string error;
    CHECK(save_state(data, state, error));
    CHECK(load_state(data).game_root == state.game_root);
    state.game_root = path_from_utf8("E:\\Other");
    CHECK(save_state(data, state, error));   // replaces the earlier file
    CHECK(load_state(data).game_root == state.game_root);
    fs::path leftover = state_file(data);
    leftover += ".tmp";
    CHECK(!fs::exists(leftover));
    write_file(state_file(data), "{ not json");
    CHECK(!load_state(data).game_root);
    write_file(state_file(data), "{\"game_root\": 5}");
    CHECK(!load_state(data).game_root);
    CHECK(kViewerProjectName == std::string("EAWR Viewer"));
    const fs::path user_dir = default_user_data_dir();
    CHECK(!user_dir.empty() && user_dir.filename() == "EAWR Viewer" && user_dir.parent_path().filename() == "app_userdata");
    CHECK(fs::is_directory(home_folder()) && !user_name().empty());
    CHECK(fs::equivalent(short_form(home_folder()), home_folder()) && short_form("no such folder").empty());
}

// --- Godot command line -----------------------------------------------------------------------

std::vector<std::wstring> parse_back(const std::wstring& line) {
    int count = 0;
    LPWSTR* argv = CommandLineToArgvW(line.c_str(), &count);
    std::vector<std::wstring> out;
    for (int index = 0; argv != nullptr && index < count; ++index) out.emplace_back(argv[index]);
    LocalFree(argv);
    return out;
}

void test_helper_call() {
    using Kind = HelperCall::Kind;
    const auto call = [](const std::vector<const wchar_t*>& arguments, const bool marked) {
        return helper_call(static_cast<int>(arguments.size()), arguments.data(), marked, L"EAWR.exe");
    };
    const std::vector<const wchar_t*> right = {L"EAWR.exe", L"--eawr-helper", L"2", L"shader", L"10", L"20", L"30", L"C:\\a b\\shader-runtime"};
    const auto good = call(right, true);
    CHECK(good.kind == Kind::shader && good.values[0] == right[4] && good.values[3] == right[7]);
    auto crash = right;
    crash[3] = L"crash";
    CHECK(call(crash, true).kind == Kind::refused);
    crash[7] = L"crash";
    CHECK(call(crash, false).kind == Kind::refused);
#if EAWR_CRASH_WRITER_DEFAULT_PROCESS
    CHECK(call(crash, true).kind == Kind::crash);
#else
    CHECK(call(crash, true).kind == Kind::refused);
#endif
    auto film = right;
    film[3] = L"film";
    const auto played = call(film, true);
    CHECK(played.kind == Kind::film && played.values[0] == film[4] && played.values[3] == film[7]);
    CHECK(call(film, false).kind == Kind::refused);
    CHECK(call(right, false).kind == Kind::refused);   // the switch without the variable
    // The variable without the switch, or with anything but the exact form.
    CHECK(call({L"EAWR.exe"}, true).kind == Kind::refused);
    CHECK(call({L"EAWR.exe", L"--mods"}, true).kind == Kind::refused);
    for (std::size_t index = 1; index < right.size(); ++index) {
        auto wrong = right;
        wrong[index] = index == 7 ? L"" : L"x";
        CHECK(call(wrong, true).kind == Kind::refused);
        wrong.erase(wrong.begin() + static_cast<std::ptrdiff_t>(index));
        CHECK(call(wrong, true).kind == Kind::refused);
    }
    auto longer = right;
    longer.push_back(L"--mods");
    CHECK(call(longer, true).kind == Kind::refused);
    // In another place it is no launcher option either.
    for (const bool marked : {false, true}) CHECK(call({L"EAWR.exe", L"--mods", L"--eawr-helper"}, marked).kind == Kind::refused);
    // Arguments that could not be read.
    CHECK(helper_call(0, nullptr, false, L"EAWR.exe --eawr-helper 1").kind == Kind::refused);
    CHECK(helper_call(0, nullptr, true, L"EAWR.exe").kind == Kind::refused);
    CHECK(helper_call(0, nullptr, false, L"EAWR.exe --mods").kind == Kind::launcher);
    // The player's own starts, also with the game option of a similar name.
    CHECK(call({L"EAWR.exe"}, false).kind == Kind::launcher);
    CHECK(call({L"EAWR.exe", L"--mods", L"--", L"--eawr-helper-program", L"x"}, false).kind == Kind::launcher);
}

void test_launch_plan() {
    const auto normal = mods_arguments(L"kit", L"godot", L"project", L"game", L"next");
    const auto checked = mods_arguments(L"kit", L"godot", L"project", L"game", L"next", true);
    CHECK(checked.size() == normal.size() + 6);
    CHECK(checked.front() == L"--headless");
    CHECK(checked[1] == L"--script");
    CHECK(checked[2] == L"res://src/updater/self_check.gd");
    CHECK(checked[3] == L"--log-file");
    CHECK(checked[4] == L"NUL");
    CHECK(checked.back() == L"--eawr-self-check");
    CHECK(std::equal(normal.begin(), normal.end(), checked.begin() + 5));
    LaunchInputs inputs;
    inputs.project = L"C:\\Spiele\\EAWR caf\u00e9\\project";
    inputs.game_root = L"D:\\Games\\Star Wars \u65e5\u672c\\";
    inputs.report = L"C:\\x\\report.json";
    auto args = godot_arguments(inputs);
    const std::vector<std::wstring> expected = {L"--path", inputs.project.wstring(), L"--", L"--eawr-game-root", inputs.game_root.wstring(),
                                                L"--eawr-front-end", L"--eawr-launcher-start", L"--eawr-report", inputs.report.wstring()};
    CHECK(args == expected);
    inputs.helper_program = L"C:\\Spiele\\EAWR caf\u00e9\\EAWR.exe";   // exactly as the system names the running file
    args = godot_arguments(inputs);
    const auto helper = std::find(args.begin(), args.end(), L"--eawr-helper-program");
    CHECK(helper != args.end() && helper + 1 != args.end() && *(helper + 1) == inputs.helper_program->wstring());
    CHECK(std::find(args.begin(), args.end(), L"--eawr-launcher-start") != args.end());
    inputs.helper_program.reset();
    for (const auto* evidence : {L"--eawr-capture", L"--eawr-report", L"--eawr-benchmark",
                                 L"--eawr-headless-probe", L"--eawr-renderer-runtime-test",
                                 L"--eawr-camera-input-selftest", L"--eawr-window-resize-test", L"--eawr-perf-trace"}) {
        inputs.extra = {evidence, L"--eawr-mod-profile", L"profile.json"};
        args = godot_arguments(inputs);
        CHECK(std::find(args.begin(), args.end(), L"--eawr-launcher-start") == args.end());
    }
    // The viewer's other probe and exercise switches make an evidence run too (retail look, no saved settings).
    for (const auto* probe : {L"--eawr-camera-mode", L"--eawr-atlas", L"--eawr-map", L"--eawr-skirmish-map",
                              L"--eawr-live-session", L"--eawr-effect", L"--eawr-camera-interactive",
                              L"--eawr-settings-file", L"--eawr-msaa", L"--eawr-smaa", L"--eawr-unknown-future-probe"}) {
        inputs.extra = {probe, L"land"};
        args = godot_arguments(inputs);
        CHECK(std::find(args.begin(), args.end(), L"--eawr-launcher-start") == args.end());
        CHECK(!player_start_requested(inputs.extra));
    }
    // A player's extra arguments keep the marker.
    inputs.extra = {L"--eawr-render-profile", L"retail", L"--eawr-audio", L"off", L"--quit-after"};
    CHECK(player_start_requested(inputs.extra));
    args = godot_arguments(inputs);
    CHECK(std::find(args.begin(), args.end(), L"--eawr-launcher-start") != args.end());
    inputs.extra = {L"--eawr-aa", L"ss=2"};
    CHECK(player_start_requested(inputs.extra));
    // Frame diagnostics keep the player start (saved settings apply); calibrate stalls the render thread and stays evidence.
    inputs.extra = {L"--eawr-frame-diag"};
    CHECK(player_start_requested(inputs.extra));
    args = godot_arguments(inputs);
    CHECK(std::find(args.begin(), args.end(), L"--eawr-launcher-start") != args.end());
    inputs.extra = {L"--eawr-frame-diag", L"--eawr-frame-diag-csv", L"C:\\x\\frames.csv"};
    CHECK(player_start_requested(inputs.extra));
    args = godot_arguments(inputs);
    CHECK(std::find(args.begin(), args.end(), L"--eawr-launcher-start") != args.end());
    inputs.extra = {L"--eawr-shaders-again"};
    CHECK(player_start_requested(inputs.extra));   // preparing a mod's shaders anew (SAC-43) keeps the player's settings
    inputs.extra = {L"--eawr-skip-patch", L"tray"};
    CHECK(player_start_requested(inputs.extra));   // leaving a submod feature out is still a player's start
    inputs.extra = {L"--eawr-frame-diag-calibrate"};
    CHECK(!player_start_requested(inputs.extra));
    inputs.extra = {L"--eawr-aa", L"ss=2"};
    inputs.no_fog = true;
    args = godot_arguments(inputs);
    CHECK(std::find(args.begin(), args.end(), L"--eawr-launcher-start") != args.end());
    CHECK(std::find(args.begin(), args.end(), L"--eawr-no-fog") != args.end());
    inputs.no_fog = false;
    inputs.extra.push_back(L"--eawr-capture");
    CHECK(!player_start_requested(inputs.extra));
    inputs.extra.clear();
    CHECK(player_start_requested(inputs.extra));
    inputs.allow_unknown_build = true;
    inputs.quit_after = 30;
    inputs.extra = {L"--eawr-audio", L"off"};
    args = godot_arguments(inputs);
    CHECK(args[2] == L"--quit-after" && args[3] == L"30" && args[4] == L"--");
    CHECK(std::find(args.begin(), args.end(), std::wstring(L"--eawr-allow-unknown-build")) != args.end());
    CHECK(std::find(args.begin(), args.end(), std::wstring(L"--eawr-font-cache")) == args.end());   // the viewer extracts fonts itself
    CHECK(std::find(args.begin(), args.end(), std::wstring(L"--eawr-no-fog")) == args.end());      // off unless asked for
    inputs.no_fog = true;
    const auto fog_args = godot_arguments(inputs);
    CHECK(std::find(fog_args.begin(), fog_args.end(), std::wstring(L"--eawr-no-fog")) != fog_args.end());
    inputs.no_fog = false;
    CHECK(args[args.size() - 2] == L"--eawr-audio" && args.back() == L"off");

    // The command line parses back to exactly the same arguments.
    const std::wstring program = L"C:\\Program Files\\EAWR caf\u00e9\\godot\\Godot_v4.7.2-stable_win64.exe";
    const std::vector<std::wstring> tricky = {L"plain", L"with space", L"", L"quote\"inside", L"trailing\\", L"trailing space \\",
                                              L"two\\\\", L"C:\\dir with space\\", L"back\\\\\"quote", L"\u65e5\u672c \u8a9e", L"tab\there"};
    const auto parsed = parse_back(quote_command_line(program, tricky));
    CHECK(parsed.size() == tricky.size() + 1);
    if (parsed.size() == tricky.size() + 1) {
        CHECK(parsed[0] == program);
        for (std::size_t index = 0; index < tricky.size(); ++index) CHECK(parsed[index + 1] == tricky[index]);
    }
    const auto full = parse_back(quote_command_line(program, godot_arguments(inputs)));
    CHECK(full.size() == godot_arguments(inputs).size() + 1);
}

// --- the flow -----------------------------------------------------------------------------------

class FakeUi final : public Ui {
public:
    std::vector<std::string> errors;
    std::vector<std::pair<std::size_t, std::string>> picks;   // installs offered, heading
    std::vector<Pick> pick_answers;
    std::vector<std::optional<fs::path>> browse_answers;
    int browse_calls = 0;
    std::vector<std::string> questions;
    std::vector<std::optional<bool>> answers;   // none left: the question cannot be asked

    std::optional<bool> ask(const std::string&, const std::string& message, const std::string& yes, const std::string& no) override {
        questions.push_back(message + "|" + yes + "|" + no);
        if (answers.empty()) return std::nullopt;
        const auto answer = answers.front();
        answers.erase(answers.begin());
        return answer;
    }
    void show_error(const std::string&, const std::string& message) override { errors.push_back(message); }
    Pick pick_install(const std::vector<Install>& installs, const std::string& heading) override {
        picks.emplace_back(installs.size(), heading);
        if (pick_answers.empty()) return {};
        const Pick answer = pick_answers.front();
        pick_answers.erase(pick_answers.begin());
        return answer;
    }
    std::optional<fs::path> browse_for_folder(const std::string&) override {
        ++browse_calls;
        if (browse_answers.empty()) return std::nullopt;
        auto answer = browse_answers.front();
        browse_answers.erase(browse_answers.begin());
        return answer;
    }
};

class FakeRunner final : public ProcessRunner {
public:
    ChildResult result;
    int calls = 0;
    fs::path exe;
    std::vector<std::wstring> args;
    fs::path cwd;
    std::function<void()> on_run;
    std::function<void(const std::function<void()>&, const std::function<bool(unsigned)>&)> on_monitored;
    std::optional<fs::path> current_appdata;                    // what set_appdata last asked for
    std::vector<std::optional<fs::path>> appdata_at_start;      // the APPDATA redirect in force at each child start
    bool detached = false;
    fs::path detached_exe;
    std::vector<std::wstring> detached_args;

    bool start_detached(const fs::path& program, const std::vector<std::wstring>& arguments, const fs::path&) override {
        detached = true;
        detached_exe = program;
        detached_args = arguments;
        return true;
    }

    void set_appdata(const std::optional<fs::path>& folder) override { current_appdata = folder; }

    ChildResult run_monitored(const fs::path& program, const std::vector<std::wstring>& arguments,
                              const fs::path& working_directory, const std::function<void()>& poll,
                              const std::function<bool(unsigned)>& started) override {
        if (!on_monitored) return run(program, arguments, working_directory);
        ++calls;
        appdata_at_start.push_back(current_appdata);
        exe = program;
        args = arguments;
        cwd = working_directory;
        on_monitored(poll, started);
        ChildResult copy = result;
        copy.started = copy.error.empty();
        return copy;
    }

    ChildResult run(const fs::path& program, const std::vector<std::wstring>& arguments, const fs::path& working_directory) override {
        ++calls;
        appdata_at_start.push_back(current_appdata);
        exe = program;
        args = arguments;
        cwd = working_directory;
        if (on_run) on_run();
        ChildResult copy = result;
        copy.started = copy.error.empty();
        return copy;
    }
};

std::string sha_of(const std::string& bytes) {
    return eawr::core::sha256_hex(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
}

void write_runtime_json(const fs::path& package, const std::string& godot_sha256) {
    write_file(package / "runtime.json", "{\"schema\":\"eawr-player-runtime/1\",\"godot_sha256\":\"" + godot_sha256 + "\"}\n");
}

bool has_flag(const std::vector<std::wstring>& args, const wchar_t* flag) {
    return std::find(args.begin(), args.end(), std::wstring(flag)) != args.end();
}

// A package folder (Godot stand-in + project), user data and a fixture game.
struct FlowFixture {
    Scratch scratch;
    fs::path package = scratch.path() / L"EAWR caf\u00e9";
    fs::path user_data = scratch.path() / "user data";
    fs::path viewer_data = scratch.path() / "Godot user data";
    fs::path game = make_install(scratch.path() / "Games" / L"Star Wars \u65e5\u672c");
    FakeRegistry registry;
    FakeUi ui;
    FakeRunner runner;
    Log log{user_data / "launcher" / "launcher.log"};

    FlowFixture() {
        write_file(package / "godot" / kGodotExecutableName, "godot stand-in");
        write_file(package / "project" / "project.godot", "config_version=5\n");
        write_runtime_json(package, sha_of("godot stand-in"));
    }
    Options options() const {
        Options options;
        options.launcher_dir = package;
        options.user_data = user_data;
        options.viewer_user_data = viewer_data;
        return options;
    }
    int run(const Options& options) { return run_launcher(options, registry, ui, runner, log); }
    std::string log_text() const { return read_file(log.file()); }
};

void test_flow_explicit_game_root() {
    FlowFixture f;
    Options options = f.options();
    options.game_root = f.game / "corruption";   // normalised to the install root
    CHECK(f.run(options) == kExitOk);
    CHECK(f.runner.calls == 1);
    CHECK(f.ui.errors.empty());
    CHECK(f.runner.exe == f.package / "godot" / kGodotExecutableName);
    CHECK(f.runner.cwd == f.package);
    const auto& args = f.runner.args;
    CHECK(args.size() == 9 && args[0] == L"--path" && args[1] == (f.package / "project").wstring() && args[2] == L"--");
    CHECK(args[3] == L"--eawr-game-root" && same_location(fs::path(args[4]), f.game));
    CHECK(args[5] == L"--eawr-front-end" && args[6] == L"--eawr-launcher-start" && args[7] == L"--eawr-report");
    CHECK(fs::path(args[8]).parent_path() == f.user_data / "launcher");
    for (const std::wstring& argument : args) CHECK(argument.find(L"console") == std::wstring::npos && argument.find(L"font") == std::wstring::npos);
    CHECK(!load_state(f.user_data).game_root);   // an explicit folder is a one-off: not remembered
    CHECK(f.ui.picks.empty());
}

// The Safe render thread is gone (#5255): no saved key, old flag or old profile field reaches the engine.
void test_render_thread_is_never_passed() {
    for (const std::vector<std::wstring>& flags : std::vector<std::vector<std::wstring>>{
             {}, {L"--safe-render-thread"}, {L"--render-thread", L"safe"}, {L"--render-thread", L"separate"},
             {L"--render-thread", L"invalid"}, {L"--render-thread"}}) {
        std::vector<std::wstring> command = flags;
        command.push_back(L"--no-fog"); // the option after it is still read
        const Options parsed = parse_command_line(command);
        CHECK(parsed.error.empty());
        CHECK(parsed.no_fog && parsed.extra.empty());
        CHECK(parsed.render_thread_ignored == !flags.empty());
        FlowFixture f;
        Options options = f.options();
        options.game_root = f.game;
        options.render_thread_ignored = parsed.render_thread_ignored;
        write_file(f.viewer_data / "eawr-settings.cfg", "eawr-settings 1\nvideo.render_thread=1\n");
        CHECK(f.run(options) == kExitOk);
        CHECK(std::count(f.runner.args.begin(), f.runner.args.end(), L"--render-thread") == 0);
        CHECK((f.log_text().find("the render thread option is gone and is ignored") != std::string::npos) == !flags.empty());
    }
}

void test_depth_prepass_precedence() {
    FlowFixture f;
    Options options = f.options(); options.game_root = f.game;
    const auto flags = [&]() {
        CHECK(f.run(options) == kExitOk);
        std::vector<std::wstring> values;
        for (std::size_t i = 0; i < f.runner.args.size(); ++i) {
            if (f.runner.args[i] == L"--eawr-depth-prepass" && i + 1 < f.runner.args.size())
                values.push_back(f.runner.args[i + 1]);
            else if (f.runner.args[i].starts_with(L"--eawr-depth-prepass=")) values.push_back(f.runner.args[i]);
        }
        return values;
    };
    CHECK(flags().empty()); // Missing file: the project decides.
    write_file(f.viewer_data / "eawr-settings.cfg", "eawr-settings 1\nvideo.depth_prepass=1\n");
    CHECK(flags().empty()); // On remains the project default, even after saving.
    write_file(f.viewer_data / "eawr-settings.cfg", "eawr-settings 1\nvideo.depth_prepass=0\n");
    CHECK(flags() == std::vector<std::wstring>{L"off"});
    // The settings file the game will read: a forwarded override, relative to the launcher folder like the child process.
    write_file(f.user_data / "eawr-settings.cfg", "eawr-settings 1\nvideo.depth_prepass=1\n"); // launcher side: never read
    CHECK(flags() == std::vector<std::wstring>{L"off"});
    CHECK(fs::current_path() != f.package);
    write_file(f.package / L"relative settings.cfg", "eawr-settings 1\nvideo.depth_prepass=1\n");
    options.extra = {L"--eawr-settings-file", L"relative settings.cfg"};
    CHECK(flags().empty());
    options.extra.insert(options.extra.end(), {L"--eawr-settings-file", L""});
    CHECK(flags() == std::vector<std::wstring>{L"off"}); // an empty final override restores the default user:// path
    for (const wchar_t* flag : {L"--eawr-capture", L"--eawr-report", L"--eawr-benchmark", L"--eawr-perf-trace"}) {
        options.extra = {flag, L"fixture"};
        CHECK(flags().empty()); // Evidence runs do not inherit the player preference.
    }
    options.extra = {L"--eawr-depth-prepass", L"on"};
    CHECK(flags() == std::vector<std::wstring>{L"on"});
    options.extra = {L"--eawr-depth-prepass=bad"};
    CHECK(flags() == std::vector<std::wstring>{L"--eawr-depth-prepass=bad"});
    const auto alternate = f.scratch.path() / L"depth settings.cfg";
    write_file(alternate, "eawr-settings 1\nvideo.depth_prepass=0\n");
    options.extra = {L"--eawr-settings-file", alternate.wstring()};
    CHECK(flags() == std::vector<std::wstring>{L"off"});
    write_file(alternate, "eawr-settings 999\nvideo.depth_prepass=0\n");
    CHECK(flags().empty());
}

void test_flow_mods() {
    FlowFixture f;
    Options options = f.options();
    options.game_root = f.game;
    options.mods = true;
    CHECK(parse_command_line({L"--mods"}).mods);
    CHECK(!parse_command_line({L"--", L"--mods"}).mods);
    CHECK(f.run(options) == kExitError);
    CHECK(f.runner.calls == 0);
    write_file(f.package / "launcher" / "project.godot", "config_version=5\n");
    write_file(f.package / "eawr_mods_service.exe", "service stand-in");
    CHECK(f.run(options) == kExitOk);
    const std::vector<std::wstring> expected = {L"--path", (f.package / "launcher").wstring(), L"--",
        L"--eawr-mods-service", (f.package / "eawr_mods_service.exe").wstring(), L"--eawr-godot",
        (f.package / "godot" / kGodotExecutableName).wstring(), L"--eawr-game-project",
        (f.package / "project").wstring(), L"--eawr-game-root", fs::weakly_canonical(f.game).wstring(),
        L"--eawr-launch-loop", (f.user_data / "launcher" / "next-action.json").wstring(),
        L"--eawr-launch-loop-stay-open", (f.user_data / "launcher" / "game-running.json").wstring()};
    CHECK(f.runner.args == expected);
    CHECK(f.runner.cwd == f.package);
    CHECK_CONTAINS(f.log_text(), "the mod manager exited with code");
    f.runner.result.error = "denied";
    CHECK(f.run(options) == kExitError);
    CHECK_CONTAINS(f.ui.errors.back(), "could not start the mod manager");
}

// Every transition runs through the same process seam as the real hidden Windows child.
void test_flow_launch_loop() {
    FlowFixture f;
    auto options = f.options();
    options.game_root = f.game;
    options.mods = true;
    write_file(f.package / "launcher/project.godot", "manager");
    write_file(f.package / "eawr_mods_service.exe", "service");
    const auto request = f.user_data / "launcher/next-action.json";
    const auto names_file = f.user_data / "launcher/mod-names.json";
    write_file(names_file, "{}");
    const auto profile = f.user_data / "mods" / "profiles" / "sample.json";
    const auto profile_json = [](const std::string& render) {
        return "{\"format\":\"eawr-mod-profile\",\"version\":1,\"id\":\"sample\","
               "\"launch\":{\"render_thread\":\"" + render + "\"}}";
    };
    write_file(profile, profile_json("safe") + std::string(65536, ' '));
    LauncherState state;
    state.game_root = f.game;
    std::string error;
    CHECK(save_state(f.user_data, state, error));
    write_file(request, R"({"action":"launch-profile","profile":"stale"})");
    f.runner.on_run = [&] {
        CHECK(!fs::exists(request)); // stale and consumed requests never reach a child
        const auto& args = f.runner.args;
        if (f.runner.calls == 1) {
            CHECK(std::find(args.begin(), args.end(), L"--eawr-launch-loop") != args.end());
            write_file(request, "{\"action\":\"launch-profile\",\"profile\":\"sample\",\"arguments\":[\"--once\"],\"mod_names_file\":" + json_quote(path_to_utf8(names_file)) + "}");
        } else if (f.runner.calls >= 2 && f.runner.calls <= 4) {
            CHECK(has_flag(args, L"--once") == (f.runner.calls == 2));
            const auto names = std::find(args.begin(), args.end(), L"--eawr-mod-names-file");
            if (f.runner.calls == 2) CHECK(names != args.end() && names + 1 != args.end() && *(names + 1) == names_file.wstring());
            else CHECK(names == args.end());
            auto flag = std::find(args.begin(), args.end(), L"--eawr-mod-profile");
            CHECK(flag != args.end() && flag + 1 != args.end() && *(flag + 1) == profile.wstring());
            CHECK(std::count(args.begin(), args.end(), L"--render-thread") == 0); // the profile's old field is not read
            CHECK(load_state(f.user_data).last_profile == std::optional<std::string>("sample"));
            CHECK(load_state(f.user_data).game_root && same_location(*load_state(f.user_data).game_root, f.game));
            const auto depth = std::find(args.begin(), args.end(), L"--eawr-depth-prepass");
            if (f.runner.calls == 3) {
                CHECK(depth != args.end() && depth + 1 != args.end() && *(depth + 1) == L"off");
                write_file(f.viewer_data / "eawr-settings.cfg", "eawr-settings 1\nvideo.depth_prepass=1\n");
                write_file(request, R"({"action":"launch-profile","profile":"sample"})");
            } else {
                CHECK(depth == args.end());
                if (f.runner.calls == 2) {
                    write_file(f.viewer_data / "eawr-settings.cfg", "eawr-settings 1\nvideo.depth_prepass=0\n");
                    write_file(profile, profile_json("separate"));
                    write_file(request, R"({"action":"launch-profile","profile":"sample"})");
                }
            }
        } else {
            CHECK(false);
        }
    };
    CHECK(f.run(options) == kExitOk);
    CHECK(f.runner.calls == 4);
    CHECK(!fs::exists(request));
    // Remembering a profile never changes a plain EAWR start.
    options.mods = false;
    f.runner.on_run = [&] {
        CHECK(std::find(f.runner.args.begin(), f.runner.args.end(), L"--eawr-mod-profile") == f.runner.args.end());
    };
    CHECK(f.run(options) == kExitOk);
    CHECK(f.runner.calls == 5);
}

void test_stale_running_state_at_start() {
    FlowFixture f;
    auto options = f.options();
    options.game_root = f.game;
    const auto running = f.user_data / "launcher/game-running.json";
    const auto run = [&] { CHECK(f.run(options) == kExitOk); };

    write_file(running, R"({"profile":"old","pid":4294967295})");
    run();
    CHECK(!fs::exists(running));

    const auto live = std::to_string(GetCurrentProcessId());
    write_file(running, "{\"profile\":\"live\",\"pid\":" + live + "}");
    run();
    CHECK(fs::exists(running));

    write_file(running, "{\"profile\":\"old\",\"pid\":" + live + ",\"process_start_time\":\"0\"}");
    run();
    CHECK(!fs::exists(running));

    write_file(running, "{malformed");
    run();
    CHECK(read_file(running) == "{malformed");

    write_file(running, R"({"profile":"old","pid":4294967295})");
    HANDLE locked = CreateFileW(running.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(locked != INVALID_HANDLE_VALUE);
    run();
    if (locked != INVALID_HANDLE_VALUE) CloseHandle(locked);
    CHECK(fs::exists(running));
}

void test_flow_stay_open() {
    FlowFixture f;
    auto options = f.options();
    options.game_root = f.game;
    options.mods = true;
    write_file(f.package / "launcher/project.godot", "manager");
    write_file(f.package / "eawr_mods_service.exe", "service");
    const auto request = f.user_data / "launcher/next-action.json";
    const auto running = f.user_data / "launcher/game-running.json";
    const auto profile = f.user_data / "mods/profiles/sample.json";
    write_file(profile, R"({"format":"eawr-mod-profile","version":1,"id":"sample","launch":{"render_thread":"safe"}})");
    write_file(running, R"({"profile":"stale","pid":1})");
    f.runner.on_monitored = [&](const auto& poll, const auto& started) {
        if (poll) {
            write_file(request, R"({"action":"launch-profile","profile":"sample","stay_open":true})");
            poll();
            CHECK(!fs::exists(running));
            CHECK(!fs::exists(request));
        } else {
            // Picked up, not yet spawned: the pending file names EAWR.exe itself and the requested profile.
            const std::string pending_text = read_file(f.user_data / "launcher/launch-pending.json");
            CHECK_CONTAINS(pending_text, R"("profile":"sample")");
            CHECK_CONTAINS(pending_text, "\"pid\":" + std::to_string(GetCurrentProcessId()));
            CHECK(started && started(1234));
            CHECK(!fs::exists(f.user_data / "launcher/launch-pending.json"));
            std::ifstream stream(running);
            const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
            CHECK_CONTAINS(text, R"("profile":"sample")");
            CHECK_CONTAINS(text, R"("pid":1234)");
            CHECK(std::find(f.runner.args.begin(), f.runner.args.end(), L"--eawr-mod-profile") != f.runner.args.end());
        }
    };
    write_file(f.user_data / "launcher/launch-pending.json", R"({"profile":"stale","pid":1})");
    CHECK(f.run(options) == kExitOk);
    CHECK(f.runner.calls == 2);
    CHECK(!fs::exists(running));
    CHECK(!fs::exists(f.user_data / "launcher/launch-pending.json"));   // removed once game-running.json was written
    std::ifstream result(f.user_data / "launcher/launch-result.json");
    const std::string text((std::istreambuf_iterator<char>(result)), std::istreambuf_iterator<char>());
    CHECK_CONTAINS(text, R"("status":"finished")");
}

// The pending file names the profile and the pid it is given (written_utc is an ISO time).
void test_launch_pending_json() {
    const std::string text = launch_pending_json("sample", 1234);
    CHECK_CONTAINS(text, R"("profile":"sample")");
    CHECK_CONTAINS(text, R"("pid":1234)");
    CHECK_CONTAINS(text, R"("written_utc":")");
    const auto parsed = parse_json(text);
    CHECK(parsed.has_value());
    const auto* written = parsed ? parsed->string_member("written_utc") : nullptr;
    CHECK(written && written->size() == 20 && written->back() == 'Z');
}

const char* const kPendingProfile = R"({"format":"eawr-mod-profile","version":1,"id":"sample","launch":{"render_thread":"safe"}})";

void test_flow_profile_arguments() {
    for (bool player : {true, false}) {
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        options.mods = true;
        options.extra = {player ? L"--eawr-frame-diag" : L"--eawr-camera-test"};
        write_file(f.package / "launcher/project.godot", "manager");
        write_file(f.package / "eawr_mods_service.exe", "service");
        write_file(f.user_data / "mods/profiles/sample.json", kPendingProfile);
        const auto request = f.user_data / "launcher/next-action.json";
        const std::string prefix = R"({"action":"launch-profile","profile":"sample","stay_open":true)";
        f.runner.on_monitored = [&](const auto& poll, const auto& started) {
            if (!poll) {
                CHECK(started && started(1234));
                return;
            }
            const auto launch = [&](const std::string& field) {
                write_file(request, prefix + field + "}");
                poll();
                return f.runner.args;
            };
            const auto plain = launch("");
            CHECK(has_flag(plain, L"--eawr-launcher-start") == player);
            CHECK(has_flag(plain, L"--"));
            auto expected = plain;
            if (player) expected.insert(expected.end(), {L"--custom", L"caf\u00e9 with spaces", L""});
            CHECK(launch(R"(,"arguments":["--custom","caf\u00e9 with spaces",""])") == expected);
            CHECK(launch("") == plain);
            CHECK(launch(R"(,"arguments":[])") == plain);
            CHECK(f.runner.calls == 5);
            CHECK(f.ui.errors.empty());
            if (!player) return;

            std::string many = R"(["x")";
            for (int i = 0; i < 64; ++i) many += R"(,"x")";
            const std::string large = json_quote(std::string(2048, 'a'));
            const std::vector<std::string> invalid = {
                "null", R"("text")", R"(["ok",42])", R"(["a\nb"])", R"(["\u0000"])", R"(["\u007f"])",
                R"(["\u0085"])", R"(["--eawr-capture"])", many + "]", "[" + json_quote(std::string(2049, 'a')) + "]",
                "[" + large + "," + large + "," + large + "," + large + R"(,"x"])"
            };
            for (const auto& value : invalid) {
                const auto before = f.ui.errors.size();
                launch(",\"arguments\":" + value);
                CHECK(f.runner.calls == 5);
                CHECK(f.ui.errors.size() == before + 1);
                if (!f.ui.errors.empty()) CHECK_CONTAINS(f.ui.errors.back(), "Invalid launch arguments");
                CHECK_CONTAINS(read_file(f.user_data / "launcher/launch-result.json"), R"("status":"failed")");
            }
        };
        CHECK(f.run(options) == kExitOk);
        CHECK(f.runner.calls == 5);
    }
}

// Every pickup path writes launch-pending.json before the game is spawned and removes it afterwards: the default instance's
// --profile launch, and a (non-stay-open) manager launch that ends the manager and starts the game itself.
void test_launch_pending_default_instance_paths() {
    {   // --profile on the default instance
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        options.profile = "sample";
        write_file(f.user_data / "mods/profiles/sample.json", kPendingProfile);
        const auto pending = f.user_data / "launcher/launch-pending.json";
        int seen = 0;
        f.runner.on_run = [&] {
            const std::string text = read_file(pending);
            CHECK_CONTAINS(text, R"("profile":"sample")");
            CHECK_CONTAINS(text, "\"pid\":" + std::to_string(GetCurrentProcessId()));
            ++seen;
        };
        CHECK(f.run(options) == kExitOk);
        CHECK(seen == 1);
        CHECK(!fs::exists(pending));
    }
    {   // a manager launch that is not stay-open: the manager exits with the request, the game is the second child
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        options.mods = true;
        write_file(f.package / "launcher/project.godot", "manager");
        write_file(f.package / "eawr_mods_service.exe", "service");
        write_file(f.user_data / "mods/profiles/sample.json", kPendingProfile);
        const auto request = f.user_data / "launcher/next-action.json";
        const auto pending = f.user_data / "launcher/launch-pending.json";
        int seen = 0;
        f.runner.on_run = [&] {
            if (f.runner.calls == 1) {
                CHECK(!fs::exists(pending));   // the manager is not a game launch
                write_file(request, R"({"action":"launch-profile","profile":"sample"})");
            } else {
                CHECK_CONTAINS(read_file(pending), R"("profile":"sample")");
                ++seen;
            }
        };
        CHECK(f.run(options) == kExitOk);
        CHECK(f.runner.calls == 2);
        CHECK(seen == 1);
        CHECK(!fs::exists(pending));
    }
}

// An exception out of the spawn leaves no launch-pending.json behind, on the --profile path and on the stay-open path.
void test_launch_pending_removed_on_exception() {
    {
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        options.profile = "sample";
        write_file(f.user_data / "mods/profiles/sample.json", kPendingProfile);
        f.runner.on_run = [&] { throw std::runtime_error("spawn exploded"); };
        bool thrown = false;
        try { (void)f.run(options); } catch (const std::runtime_error&) { thrown = true; }
        CHECK(thrown);
        CHECK(!fs::exists(f.user_data / "launcher/launch-pending.json"));
    }
    {
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        options.mods = true;
        write_file(f.package / "launcher/project.godot", "manager");
        write_file(f.package / "eawr_mods_service.exe", "service");
        write_file(f.user_data / "mods/profiles/sample.json", kPendingProfile);
        const auto request = f.user_data / "launcher/next-action.json";
        f.runner.on_monitored = [&](const auto& poll, const auto&) {
            if (poll) {
                write_file(request, R"({"action":"launch-profile","profile":"sample","stay_open":true})");
                poll();
            } else {
                CHECK(fs::exists(f.user_data / "launcher/launch-pending.json"));
                throw std::runtime_error("spawn exploded");
            }
        };
        bool thrown = false;
        try { (void)f.run(options); } catch (const std::runtime_error&) { thrown = true; }
        CHECK(thrown);
        CHECK(!fs::exists(f.user_data / "launcher/launch-pending.json"));
    }
}

// The default instance's launches (--profile, and a non-stay-open manager launch) hand over like every other path: the marker
// is there at the spawn, and the moment game-running.json is written it is gone, so a reader shows "running", not "starting".
void test_launch_pending_default_path_transition() {
    const auto check_game = [](FlowFixture& f, const fs::path& pending, const fs::path& running, int& seen) {
        const std::string text = read_file(pending);
        CHECK_CONTAINS(text, R"("profile":"sample")");
        CHECK_CONTAINS(text, "\"pid\":" + std::to_string(GetCurrentProcessId()));
        CHECK_CONTAINS(text, R"("launch_id":")");
        CHECK(!fs::exists(running));
        CHECK(f.runner.on_monitored != nullptr);
        ++seen;
    };
    {   // --profile
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        options.profile = "sample";
        write_file(f.user_data / "mods/profiles/sample.json", kPendingProfile);
        const auto pending = f.user_data / "launcher/launch-pending.json";
        const auto running = f.user_data / "launcher/game-running.json";
        int seen = 0;
        f.runner.on_monitored = [&](const auto& poll, const auto& started) {
            CHECK(!poll);
            check_game(f, pending, running, seen);
            CHECK(started && started(1234));
            CHECK(!fs::exists(pending));   // gone the moment game-running.json is written
            const std::string state = read_file(running);
            CHECK_CONTAINS(state, R"("profile":"sample")");
            CHECK_CONTAINS(state, R"("pid":1234)");
        };
        CHECK(f.run(options) == kExitOk);
        CHECK(seen == 1);
        CHECK(!fs::exists(pending));
        CHECK(!fs::exists(running));   // the game ended: its running state is cleared again
    }
    {   // a non-stay-open manager launch: the game is the second child
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        options.mods = true;
        write_file(f.package / "launcher/project.godot", "manager");
        write_file(f.package / "eawr_mods_service.exe", "service");
        write_file(f.user_data / "mods/profiles/sample.json", kPendingProfile);
        const auto request = f.user_data / "launcher/next-action.json";
        const auto pending = f.user_data / "launcher/launch-pending.json";
        const auto running = f.user_data / "launcher/game-running.json";
        int seen = 0;
        f.runner.on_monitored = [&](const auto& poll, const auto& started) {
            if (poll) {
                CHECK(!fs::exists(pending));   // the manager is not a game launch
                write_file(request, R"({"action":"launch-profile","profile":"sample"})");
                return;
            }
            check_game(f, pending, running, seen);
            CHECK(started && started(4321));
            CHECK(!fs::exists(pending));
            CHECK_CONTAINS(read_file(running), R"("pid":4321)");
        };
        CHECK(f.run(options) == kExitOk);
        CHECK(f.runner.calls == 2);
        CHECK(seen == 1);
        CHECK(!fs::exists(pending));
        CHECK(!fs::exists(running));
    }
}

// The marker file is shared by every instance-1 supervisor. A supervisor removes only a marker that carries its own pid AND
// its own launch id: a later marker of another supervisor (other pid) or of this process's next launch (same pid, other launch
// id) survives its release, whether the release is the hand-over to game-running.json or the end of the launch, and an
// explicit release followed by the destructor never removes twice.
void test_launch_pending_ownership() {
    const auto pending_name = [](FlowFixture& f) { return f.user_data / "launcher/launch-pending.json"; };
    const std::string own_pid = std::to_string(GetCurrentProcessId());
    const std::string other_supervisor = R"({"profile":"other","pid":4242,"launch_id":"4242-1-0","written_utc":"2026-12-02T10:00:00Z"})";
    const std::string same_pid_next = "{\"profile\":\"later\",\"pid\":" + own_pid + ",\"launch_id\":\"" + own_pid + "-9-9\"}";
    for (const std::string& foreign : {other_supervisor, same_pid_next}) {
        {   // default path, overwritten while the game runs: neither the hand-over nor the end of the launch removes it
            FlowFixture f;
            auto options = f.options();
            options.game_root = f.game;
            options.profile = "sample";
            write_file(f.user_data / "mods/profiles/sample.json", kPendingProfile);
            f.runner.on_monitored = [&](const auto&, const auto& started) {
                write_file(pending_name(f), foreign);   // the other supervisor's marker replaces ours
                CHECK(started && started(1234));        // our hand-over to game-running.json
                CHECK(read_file(pending_name(f)) == foreign);
            };
            CHECK(f.run(options) == kExitOk);
            CHECK(read_file(pending_name(f)) == foreign);
        }
        {   // marker written AFTER our hand-over (the second removal is the destructor / end-of-launch one)
            FlowFixture f;
            auto options = f.options();
            options.game_root = f.game;
            options.profile = "sample";
            write_file(f.user_data / "mods/profiles/sample.json", kPendingProfile);
            f.runner.on_monitored = [&](const auto&, const auto& started) {
                CHECK(started && started(1234));
                CHECK(!fs::exists(pending_name(f)));
                write_file(pending_name(f), foreign);
            };
            CHECK(f.run(options) == kExitOk);
            CHECK(read_file(pending_name(f)) == foreign);
        }
        {   // stay-open path: replaced before the hand-over, and a failed spawn
            for (int scenario = 0; scenario < 2; ++scenario) {
                FlowFixture f;
                auto options = f.options();
                options.game_root = f.game;
                options.mods = true;
                write_file(f.package / "launcher/project.godot", "manager");
                write_file(f.package / "eawr_mods_service.exe", "service");
                write_file(f.user_data / "mods/profiles/sample.json", kPendingProfile);
                const auto request = f.user_data / "launcher/next-action.json";
                f.runner.on_monitored = [&](const auto& poll, const auto& started) {
                    if (poll) {
                        write_file(request, R"({"action":"launch-profile","profile":"sample","stay_open":true})");
                        poll();
                        f.runner.result = {};
                        return;
                    }
                    write_file(pending_name(f), foreign);
                    if (scenario == 0) CHECK(started && started(1234));
                    else f.runner.result.error = "spawn failed";
                };
                (void)f.run(options);
                CHECK(read_file(pending_name(f)) == foreign);
            }
        }
    }
    {   // two overlapping instance-1 supervisors: B starts while A's game is pending, and each ends with its own marker only
        FlowFixture a;
        auto options = a.options();
        options.game_root = a.game;
        options.profile = "sample";
        write_file(a.user_data / "mods/profiles/sample.json", kPendingProfile);
        std::string a_marker;
        a.runner.on_monitored = [&](const auto&, const auto& started) {
            a_marker = read_file(pending_name(a));
            CHECK_CONTAINS(a_marker, R"("launch_id":")");
            // B: a second supervisor on the same user data, started while A's marker is live (A's pid is alive and is
            // EAWR.exe, so B's start-up leaves it) and finishing first.
            FakeRegistry registry;
            FakeUi ui;
            FakeRunner runner_b;
            Log log_b{a.user_data / "launcher" / "launcher-b.log"};
            std::string b_marker;
            runner_b.on_monitored = [&](const auto&, const auto& started_b) {
                b_marker = read_file(pending_name(a));
                CHECK(b_marker != a_marker);   // B replaced A's marker with its own
                CHECK(started_b && started_b(777));
            };
            CHECK(run_launcher(options, registry, ui, runner_b, log_b) == kExitOk);
            CHECK(!b_marker.empty());
            // A now carries on: its hand-over finds either nothing or B's marker, never removes B's.
            write_file(pending_name(a), b_marker);
            CHECK(started && started(1234));
            CHECK(read_file(pending_name(a)) == b_marker);
        };
        CHECK(a.run(options) == kExitOk);
        CHECK(read_file(pending_name(a)).find("\"launch_id\"") != std::string::npos);
    }
}

// Every writer has its own temp name: with the old shared "launch-pending.json.tmp" occupied (here by a directory, which makes
// any write through that name fail), two supervisors' markers are still written, each beside its own temp file.
void test_launch_pending_writers_use_own_temp_names() {
    FlowFixture f;
    auto options = f.options();
    options.game_root = f.game;
    options.profile = "sample";
    write_file(f.user_data / "mods/profiles/sample.json", kPendingProfile);
    const auto pending = f.user_data / "launcher/launch-pending.json";
    std::error_code error;
    fs::create_directories(f.user_data / "launcher/launch-pending.json.tmp", error);
    std::string a_marker;
    f.runner.on_monitored = [&](const auto&, const auto& started) {
        a_marker = read_file(pending);
        CHECK_CONTAINS(a_marker, R"("launch_id":")");
        FakeRegistry registry;
        FakeUi ui;
        FakeRunner runner_b;
        Log log_b{f.user_data / "launcher" / "launcher-b.log"};
        std::string b_marker;
        runner_b.on_monitored = [&](const auto&, const auto&) { b_marker = read_file(pending); };
        CHECK(run_launcher(options, registry, ui, runner_b, log_b) == kExitOk);
        CHECK_CONTAINS(b_marker, R"("launch_id":")");
        CHECK(b_marker != a_marker);
        CHECK(started && started(1234));
    };
    CHECK(f.run(options) == kExitOk);
    CHECK(fs::is_directory(f.user_data / "launcher/launch-pending.json.tmp", error));   // untouched
}

// A live process that is not EAWR.exe, so its pid can stand in for a reused one.
struct SpawnedProcess {
    PROCESS_INFORMATION info{};
    bool ok = false;
    SpawnedProcess() {
        std::wstring command = L"ping.exe -n 60 127.0.0.1";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        ok = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info) != 0;
    }
    SpawnedProcess(const SpawnedProcess&) = delete;
    SpawnedProcess& operator=(const SpawnedProcess&) = delete;
    ~SpawnedProcess() {
        if (!ok) return;
        TerminateProcess(info.hProcess, 0);
        CloseHandle(info.hProcess);
        CloseHandle(info.hThread);
    }
};

// A launch-pending.json left by a crash is cleared at the next start when its pid is gone or belongs to another program;
// one that names a live EAWR.exe (here: this very test process, the same image) stays.
void test_stale_launch_pending_at_start() {
    FlowFixture f;
    auto options = f.options();
    options.game_root = f.game;
    const auto pending = f.user_data / "launcher/launch-pending.json";
    // The game launch of each run rewrites and removes the file itself, so the verdict is the start-up log line.
    const auto cleared = [&](const std::string& content) {
        const auto count = [&] {
            std::size_t n = 0;
            const std::string text = f.log_text();
            for (auto at = text.find("removed stale launch-pending state"); at != std::string::npos;
                 at = text.find("removed stale launch-pending state", at + 1)) ++n;
            return n;
        };
        const auto before = count();
        write_file(pending, content);
        CHECK(f.run(options) == kExitOk);
        CHECK(!fs::exists(pending));
        return count() > before;
    };

    CHECK(cleared(R"({"profile":"old","pid":4294967295,"written_utc":"2026-12-02T10:00:00Z"})"));
    // A live EAWR.exe (here this test process, the same image) is not stale.
    CHECK(!cleared("{\"profile\":\"live\",\"pid\":" + std::to_string(GetCurrentProcessId()) + "}"));
    // The same number and program, but another start: a later EAWR.exe, for example one in its helper role.
    const std::string own = process_start_time(GetCurrentProcessId()).value_or(std::string());
    CHECK(!own.empty());
    CHECK(!cleared(launch_pending_json("live", GetCurrentProcessId(), "1-1-1", own)));
    CHECK(cleared(launch_pending_json("reused", GetCurrentProcessId(), "1-1-1", own + "1")));

    {   // a live pid that runs another program (ping.exe stands in for whatever reused the pid): never skipped
        SpawnedProcess other;
        CHECK(other.ok);
        const auto other_image = other.ok ? process_image_name(other.info.dwProcessId) : std::nullopt;
        const auto own_image = process_image_name(GetCurrentProcessId());
        CHECK(other_image && own_image && *other_image != *own_image);
        if (other.ok) CHECK(cleared("{\"profile\":\"reused\",\"pid\":" + std::to_string(other.info.dwProcessId) + "}"));
    }

    // An unreadable pid is not a live launch either.
    write_file(pending, R"({"profile":"old","pid":"x"})");
    CHECK(f.run(options) == kExitOk);
    CHECK_CONTAINS(f.log_text(), "removed unreadable launch-pending state");

    // Content that does not parse at all is a leftover too (the file is always written whole).
    write_file(pending, "{malformed");
    CHECK(f.run(options) == kExitOk);
    const std::string log_after = f.log_text();
    const auto first = log_after.find("removed unreadable launch-pending state");
    CHECK(first != std::string::npos && log_after.find("removed unreadable launch-pending state", first + 1) != std::string::npos);
}

void test_flow_stay_open_failures() {
    for (int scenario = 0; scenario < 4; ++scenario) {
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        options.mods = true;
        write_file(f.package / "launcher/project.godot", "manager");
        write_file(f.package / "eawr_mods_service.exe", "service");
        const auto request = f.user_data / "launcher/next-action.json";
        const auto running = f.user_data / "launcher/game-running.json";
        const auto result = f.user_data / "launcher/launch-result.json";
        const auto pending = f.user_data / "launcher/launch-pending.json";
        write_file(f.user_data / "mods/profiles/sample.json",
                   R"({"format":"eawr-mod-profile","version":1,"id":"sample","launch":{"render_thread":"safe"}})");
        f.runner.on_monitored = [&](const auto& poll, const auto& started) {
            if (poll) {
                write_file(request, R"({"action":"launch-profile","profile":"sample","stay_open":true})");
                HANDLE locked = INVALID_HANDLE_VALUE;
                if (scenario == 0) {
                    locked = CreateFileW(request.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                    CHECK(locked != INVALID_HANDLE_VALUE);
                }
                if (scenario == 1) write_file(running / "block", "x");
                poll();
                if (scenario == 0) {
                    const auto count = f.ui.errors.size();
                    poll();
                    CHECK(f.ui.errors.size() == count);
                    if (locked != INVALID_HANDLE_VALUE) CloseHandle(locked);
                }
                f.runner.result = {};
            } else if (scenario == 1) {
                CHECK(fs::exists(pending));
                CHECK(!started(1234));
                f.runner.result.error = "publish failed";
            } else if (scenario == 3) {
                f.runner.result.error = "spawn failed";   // the game never started: no pid, nothing to publish
            } else {
                CHECK(started(1234));
                f.runner.result.exit_code = 9;
            }
        };
        CHECK(f.run(options) == (scenario == 0 ? kExitError : kExitOk));
        CHECK(!fs::exists(pending));                      // gone on every way out of the launch, never left behind
        std::ifstream stream(result);
        const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
        CHECK_CONTAINS(text, R"("status":"failed")");
        CHECK(!f.ui.errors.empty());
    }
}

// SMP-11: the game names submod features that do not fit; the player starts without them or cancels.
void test_flow_start_without_unfit_features() {
    const auto skipped = [](const std::vector<std::wstring>& args) {
        std::vector<std::wstring> names;
        for (std::size_t at = 0; at + 1 < args.size(); ++at) if (args[at] == L"--eawr-skip-patch") names.push_back(args[at + 1]);
        return names;
    };
    const char* sample = R"({"format":"eawr-mod-profile","version":1,"id":"sample","launch":{"render_thread":"safe"}})";
    const char* launch = R"({"action":"launch-profile","profile":"sample","stay_open":true})";
    const char* tray = R"({"status":"failed","failure":"tray does not fit","unfit_patches":["mods:Low:tray"]})";
    const char* more = "{\"status\":\"failed\",\"failure\":\"two do not fit\",\"unfit_patches\":[\"mods:Low:tray\",\"mods:High:tray\",\"caf\xc3\xa9\"]}";
    using Names = std::vector<std::wstring>;
    for (int way = 0; way < 3; ++way) {   // the game alone, an extra instance, a launch from the open manager
        for (int scenario = 0; scenario < 4; ++scenario) {   // start without; again without; cancel; cannot be asked
            FlowFixture f;
            Options options = f.options();
            options.game_root = f.game;
            const fs::path state = way == 1 ? instance_launcher_dir(f.user_data, 2) : f.user_data / "launcher";
            write_file(f.user_data / "mods/profiles/sample.json", sample);
            if (way == 1) options.instance = 2;
            if (way == 2) {
                options.mods = true;
                write_file(f.package / "launcher/project.godot", "manager");
                write_file(f.package / kModsServiceName, "service");
            } else {
                options.profile = "sample";
            }
            if (scenario == 0) f.ui.answers = {true};
            if (scenario == 1) f.ui.answers = {true, true};
            if (scenario == 2) f.ui.answers = {false};
            std::vector<Names> starts;
            f.runner.on_monitored = [&](const auto& poll, const auto& started) {
                if (poll) {
                    write_file(state / "next-action.json", launch);
                    poll();
                    f.runner.result = {};
                    return;
                }
                starts.push_back(skipped(f.runner.args));
                CHECK(!fs::exists(state / "front-end-report.json"));   // never the report of the start before
                CHECK(started(1234));
                f.runner.result = {};
                f.runner.result.exit_code = 2;
                f.runner.result.seconds = 0.5;
                if (starts.size() == 1) write_file(state / "front-end-report.json", tray);
                else if (starts.size() == 2 && scenario == 1) write_file(state / "front-end-report.json", more);
                else f.runner.result.exit_code = 0;
            };
            const int code = f.run(options);
            const bool played = scenario < 2;
            CHECK(code == (played || way == 2 ? kExitOk : 2));
            CHECK(starts.size() == (scenario == 0 ? 2U : scenario == 1 ? 3U : 1U));
            CHECK(!starts.empty() && starts.front().empty());
            if (scenario == 0) CHECK(starts.back() == Names{L"mods:Low:tray"});   // never the tray of another submod
            if (scenario == 1) CHECK(starts.back() == (Names{L"mods:Low:tray", L"mods:High:tray", L"caf\u00e9"}));
            CHECK(f.ui.questions.size() == (scenario == 1 ? 2U : 1U));
            CHECK_CONTAINS(f.ui.questions.at(0), "tray does not fit");
            CHECK_CONTAINS(f.ui.questions.at(0), "You can start without \"tray\" of mods:Low. Everything else");
            if (scenario == 1) CHECK_CONTAINS(f.ui.questions.at(1), "You can start without \"tray\" of mods:High, \"caf\xc3\xa9\". Everything else");
            CHECK_CONTAINS(f.ui.questions.at(0), "Saved games");
            CHECK_CONTAINS(f.ui.questions.at(0), "|Start without this feature|Cancel");
            CHECK(f.ui.errors.size() == (scenario == 3 ? 1U : 0U));   // a cancel is not followed by an error box
            CHECK(!fs::exists(state / "launch-pending.json"));
            CHECK(!fs::exists(state / "game-running.json"));
        }
    }
    FlowFixture f;   // nothing is remembered: the next launch from the open manager starts with every feature
    Options options = f.options();
    options.game_root = f.game;
    options.mods = true;
    write_file(f.package / "launcher/project.godot", "manager");
    write_file(f.package / kModsServiceName, "service");
    write_file(f.user_data / "mods/profiles/sample.json", sample);
    f.ui.answers = {true};
    std::vector<Names> starts;
    f.runner.on_monitored = [&](const auto& poll, const auto& started) {
        if (poll) {
            for (int again = 0; again < 2; ++again) {
                write_file(f.user_data / "launcher/next-action.json", launch);
                poll();
            }
            f.runner.result = {};
            return;
        }
        starts.push_back(skipped(f.runner.args));
        CHECK(started(1234));
        f.runner.result = {};
        if (starts.size() == 1) {
            f.runner.result.exit_code = 2;
            write_file(f.user_data / "launcher/front-end-report.json", tray);
        }
    };
    CHECK(f.run(options) == kExitOk);
    CHECK(starts == (std::vector<Names>{{}, {L"mods:Low:tray"}, {}}));
}

// Ending a frozen mod manager is not an error: EAWR starts it again, bounded, and never asks the player.
void test_flow_restarts_a_manager_ended_by_the_watchdog() {
    for (const int code : {kExitLauncherForceClosed, kExitLauncherAutoEnded}) {
        FlowFixture f;
        Options options = f.options();
        options.game_root = f.game;
        options.mods = true;
        write_file(f.package / "launcher" / "project.godot", "config_version=5\n");
        write_file(f.package / "eawr_mods_service.exe", "service stand-in");
        f.runner.result.exit_code = static_cast<unsigned>(code);
        f.runner.result.seconds = 120;
        f.runner.on_run = [&] { if (f.runner.calls >= 2) f.runner.result.exit_code = 0; };
        CHECK(f.run(options) == kExitOk);
        CHECK(f.runner.calls == 2);                 // started again after the watchdog ended the first one
        CHECK(f.ui.errors.empty());                 // and nothing was shown to the player
        CHECK_CONTAINS(f.log_text(), "ended by the watchdog");
        CHECK_CONTAINS(f.log_text(), std::string("exit code ") + std::to_string(code));
    }
    // A manager that keeps being ended right after it starts is a restart loop and stops (bounded).
    FlowFixture loop;
    Options options = loop.options();
    options.game_root = loop.game;
    options.mods = true;
    write_file(loop.package / "launcher" / "project.godot", "config_version=5\n");
    write_file(loop.package / "eawr_mods_service.exe", "service stand-in");
    loop.runner.result.exit_code = static_cast<unsigned>(kExitLauncherAutoEnded);
    loop.runner.result.seconds = 1;
    CHECK(loop.run(options) == kExitError);
    CHECK(loop.runner.calls == 17);
    CHECK_CONTAINS(loop.ui.errors.back(), "stopped restarting");
}

void test_gpu_reset_and_update_handoff() {
    {
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        f.runner.result.exit_code = kExitGpuReset;
        f.runner.result.seconds = 1000; // A GPU reset is explained even after a long game.
        CHECK(f.run(options) == kExitGpuReset);
        CHECK(f.ui.errors.size() == 1);
        CHECK_CONTAINS(f.ui.errors.front(), "GPU reset");
    }
    {
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        options.mods = true;
        write_file(f.package / "launcher/project.godot", "manager");
        write_file(f.package / "eawr_mods_service.exe", "service");
        f.runner.on_monitored = [&](const auto&, const auto&) {
            write_file(f.user_data / "launcher/next-action.json",
                       R"({"action":"apply-update","executable":"synthetic runtime","arguments":["--headless","--script","helper path"]})");
        };
        CHECK(f.run(options) == kExitOk);
        CHECK(f.runner.detached);
        CHECK(f.runner.detached_exe == fs::path("synthetic runtime"));
        CHECK(f.runner.detached_args == std::vector<std::wstring>({L"--headless", L"--script", L"helper path"}));
    }
}

void test_flow_launch_loop_invalid() {
    const std::string oversized_request = std::string(R"({"action":"launch-profile","profile":"sample","pad":")")
        + std::string(65536, ' ') + R"("})";
    CHECK(oversized_request.size() > 64 * 1024);
    CHECK(parse_json(oversized_request).has_value());
    const std::vector<std::string> requests = {
        "", "{", "[]", "null", "{}", R"({"action":7})", R"({"action":"unknown"})",
        R"({"action":"open-manager"})",   // retired: the game never asks for the manager
        R"({"action":"launch-profile"})", R"({"action":"launch-profile","profile":2})",
        R"({"action":"launch-profile","profile":"../escape"})",
        R"({"action":"launch-profile","profile":"CON"})",
        R"({"action":"launch-profile","profile":"missing"})", oversized_request
    };
    for (const auto& text : requests) {
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        options.mods = true;
        write_file(f.package / "launcher/project.godot", "manager");
        write_file(f.package / "eawr_mods_service.exe", "service");
        const auto request = f.user_data / "launcher/next-action.json";
        f.runner.on_run = [&] { if (!text.empty()) write_file(request, text); };
        CHECK(f.run(options) == kExitOk);
        CHECK(f.runner.calls == 1);
        CHECK(!fs::exists(request));
    }
    for (const std::string text : {"{", "{}",
            R"({"format":"eawr-mod-profile","version":1,"id":"other","launch":{"render_thread":"safe"}})",
            R"({"format":"eawr-mod-profile","version":2,"id":"sample","launch":{"render_thread":"safe"}})",
            R"({"format":"eawr-mod-profile","version":1,"id":"sample","launch":"front-end"})"}) {
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        const auto request = f.user_data / "launcher/next-action.json";
        write_file(f.user_data / "mods/profiles/sample.json", text);
        f.runner.on_run = [&] { write_file(request, R"({"action":"launch-profile","profile":"sample"})"); };
        CHECK(f.run(options) == kExitOk);
        CHECK(f.runner.calls == 1);
        CHECK(!fs::exists(request));
        CHECK(!load_state(f.user_data).last_profile);
    }
}

void test_flow_launch_loop_profile_traversal() {
    for (bool absolute : {false, true}) {
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        options.mods = true;
        write_file(f.package / "launcher/project.godot", "manager");
        write_file(f.package / "eawr_mods_service.exe", "service");
        const auto request = f.user_data / "launcher" / "next-action.json";
        const std::string id = absolute ? path_to_utf8(f.scratch.path() / "absolute") : "../escape";
        const auto target = absolute ? f.scratch.path() / "absolute.json" : f.user_data / "mods" / "escape.json";
        // Everything the loop reads is valid except the requested id: removing the
        // portable-id guard would read this file and start the game a second time.
        write_file(target, "{\"format\":\"eawr-mod-profile\",\"version\":1,\"id\":" + json_quote(id)
            + R"(,"name":"Synthetic","order_source":"player","layers":[],"launch":{"mode":"front-end","render_thread":"safe"}})");
        fs::create_directories(f.user_data / "mods" / "profiles");
        const auto unguarded_path = f.user_data / "mods" / "profiles" / path_from_utf8(id + ".json");
        CHECK(fs::is_regular_file(target));
        CHECK(read_file(unguarded_path) == read_file(target));
        CHECK(parse_json(read_file(unguarded_path)).has_value());
        f.runner.on_run = [&] {
            if (f.runner.calls == 1) {
                write_file(request, "{\"action\":\"launch-profile\",\"profile\":" + json_quote(id) + "}");
            }
        };
        CHECK(f.run(options) == kExitOk);
        CHECK(f.runner.calls == 1);
        CHECK(!fs::exists(request));
        CHECK(!load_state(f.user_data).last_profile);
    }
}

// A profile starts with any launch.render_thread an older manager wrote, or with none (#5255).
void test_flow_launch_loop_profile_render_thread_is_ignored() {
    for (const std::string launch : {R"({"render_thread":"safe"})", R"({"render_thread":"separate"})", R"({"render_thread":"other"})", "{}"}) {
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        options.mods = true;
        write_file(f.package / "launcher/project.godot", "manager");
        write_file(f.package / "eawr_mods_service.exe", "service");
        write_file(f.user_data / "mods/profiles/sample.json",
                   R"({"format":"eawr-mod-profile","version":1,"id":"sample","launch":)" + launch + "}");
        f.runner.on_run = [&] {
            if (f.runner.calls == 1)
                write_file(f.user_data / "launcher/next-action.json", R"({"action":"launch-profile","profile":"sample"})");
            else
                CHECK(std::count(f.runner.args.begin(), f.runner.args.end(), L"--render-thread") == 0);
        };
        CHECK(f.run(options) == kExitOk);
        CHECK(f.runner.calls == 2);
    }
}

void test_flow_launch_loop_guard_and_failure() {
    FlowFixture f;
    auto options = f.options();
    options.game_root = f.game;
    options.mods = true;
    write_file(f.package / "launcher/project.godot", "manager");
    write_file(f.package / "eawr_mods_service.exe", "service");
    const auto request = f.user_data / "launcher/next-action.json";
    write_file(f.user_data / "mods/profiles/sample.json",
        R"({"format":"eawr-mod-profile","version":1,"id":"sample","launch":{"render_thread":"safe"}})");
    f.runner.on_run = [&] {
        CHECK(!fs::exists(request));
        write_file(request, R"({"action":"launch-profile","profile":"sample"})");
    };
    CHECK(f.run(options) == kExitError);
    CHECK(f.runner.calls == 17);
    CHECK(!fs::exists(request));
    CHECK_CONTAINS(f.ui.errors.back(), "repeated launch requests");
    f.runner.result.exit_code = 9;
    CHECK(f.run(options) == 9); // a failed manager cannot request a restart
    CHECK(f.runner.calls == 18);
    CHECK(!fs::exists(request));
    options.mods = false;
    CHECK(f.run(options) == 9); // neither can a failed game
    CHECK(f.runner.calls == 19);
    CHECK(!fs::exists(request));
}

void test_flow_launch_loop_long_sessions_and_unclearable_request() {
    FlowFixture f;
    auto options = f.options();
    options.game_root = f.game;
    write_file(f.package / "launcher/project.godot", "manager");
    write_file(f.package / "eawr_mods_service.exe", "service");
    const auto request = f.user_data / "launcher/next-action.json";
    write_file(f.user_data / "mods/profiles/sample.json",
        R"({"format":"eawr-mod-profile","version":1,"id":"sample","launch":{"render_thread":"safe"}})");
    f.runner.result.seconds = kEarlyExitSeconds;
    f.runner.on_run = [&] {
        CHECK(!fs::exists(request));
        if (f.runner.calls < 36) {
            write_file(request, R"({"action":"launch-profile","profile":"sample"})");
        }
    };
    CHECK(f.run(options) == kExitOk); // real game sessions do not exhaust the restart guard
    CHECK(f.runner.calls == 36);
    write_file(request / "occupied", "cannot remove a nonempty directory");
    CHECK(f.run(options) == kExitError);
    CHECK(f.runner.calls == 36); // never start with an uncleared request
}

void test_flow_explicit_game_root_invalid() {
    FlowFixture f;
    Options options = f.options();
    options.game_root = f.scratch.path() / "nothing here";
    CHECK(f.run(options) == kExitError);
    CHECK(f.runner.calls == 0);
    CHECK(f.ui.errors.size() == 1);
    if (!f.ui.errors.empty()) {
        CHECK_CONTAINS(f.ui.errors[0], "not a folder");
        CHECK_CONTAINS(f.ui.errors[0], path_to_utf8(f.log.file()));
    }
    CHECK(f.ui.picks.empty());   // an explicit choice is never silently replaced by a search
    CHECK(!load_state(f.user_data).game_root);
}

void test_flow_saved_choice_revalidated() {
    FlowFixture f;
    LauncherState state;
    state.game_root = f.game;
    std::string error;
    CHECK(save_state(f.user_data, state, error));
    CHECK(f.run(f.options()) == kExitOk);
    CHECK(f.ui.picks.empty() && f.runner.calls == 1);

    // The saved folder disappears: the flow falls back to discovery and finds nothing -> picker.
    fs::remove_all(f.game);
    f.runner.calls = 0;
    f.ui.pick_answers = {Ui::Pick{}};   // cancel
    CHECK(f.run(f.options()) == kExitCancelled);
    CHECK(f.ui.picks.size() == 1 && f.ui.picks[0].first == 0 && f.runner.calls == 0);
    CHECK_CONTAINS(f.log_text(), "no longer valid");
}

void test_flow_one_discovered_install_is_used_silently() {
    FlowFixture f;
    const fs::path steam = f.scratch.path() / "Steam";
    const fs::path game = make_install(steam / "steamapps" / "common" / "Star Wars Empire at War");
    write_file(steam / "steamapps" / "appmanifest_32470.acf", app_manifest("Star Wars Empire at War"));
    f.registry.set(RegistryHive::current_user, RegistryView::view64, kSteamKey, "SteamPath", with_forward_slashes(steam));
    CHECK(f.run(f.options()) == kExitOk);
    CHECK(f.ui.picks.empty());
    CHECK(f.runner.calls == 1);
    CHECK(same_location(*load_state(f.user_data).game_root, game));
}

void test_flow_several_installs_ask() {
    FlowFixture f;
    const fs::path steam = f.scratch.path() / "Steam";
    make_install(steam / "steamapps" / "common" / "Star Wars Empire at War");
    write_file(steam / "steamapps" / "appmanifest_32470.acf", app_manifest("Star Wars Empire at War"));
    f.registry.set(RegistryHive::current_user, RegistryView::view64, kSteamKey, "SteamPath", with_forward_slashes(steam));
    f.registry.set(RegistryHive::local_machine, RegistryView::view32, std::string(kGogGames) + "\\1", "path", path_to_utf8(f.game));
    Ui::Pick second;
    second.kind = Ui::Pick::Kind::install;
    second.index = 1;
    f.ui.pick_answers = {second};
    CHECK(f.run(f.options()) == kExitOk);
    CHECK(f.ui.picks.size() == 1 && f.ui.picks[0].first == 2);
    CHECK(f.runner.calls == 1);
    CHECK(same_location(*load_state(f.user_data).game_root, f.game));   // the GOG one the player picked

    // --choose-game asks again even though a choice is saved, listing the saved one too.
    f.runner.calls = 0;
    f.ui.picks.clear();
    f.ui.pick_answers = {second};
    Options options = f.options();
    options.choose_game = true;
    CHECK(f.run(options) == kExitOk);
    CHECK(f.ui.picks.size() == 1 && f.ui.picks[0].first == 2);   // saved == GOG install: deduplicated
}

void test_flow_browse_after_nothing_found() {
    FlowFixture f;
    Ui::Pick browse;
    browse.kind = Ui::Pick::Kind::browse;
    f.ui.pick_answers = {browse, browse};
    f.ui.browse_answers = {std::optional<fs::path>(f.scratch.path() / "wrong"), std::optional<fs::path>(f.game / "corruption")};
    CHECK(f.run(f.options()) == kExitOk);
    CHECK(f.ui.browse_calls == 2);
    CHECK(f.ui.errors.size() == 1);   // the rejected folder was explained
    if (!f.ui.errors.empty()) CHECK_CONTAINS(f.ui.errors[0], "not a folder");
    CHECK(f.runner.calls == 1);
    CHECK_CONTAINS(f.ui.picks[0].second, "could not find");

    FlowFixture cancelled;
    cancelled.ui.pick_answers = {browse};
    CHECK(cancelled.run(cancelled.options()) == kExitCancelled);   // browse dialog cancelled, nothing else to offer
    CHECK(cancelled.runner.calls == 0);
}

void test_flow_missing_runtime_or_project() {
    {
        FlowFixture f;
        fs::remove(f.package / "godot" / kGodotExecutableName);
        Options options = f.options();
        options.game_root = f.game;
        CHECK(f.run(options) == kExitError);
        CHECK(f.runner.calls == 0 && f.ui.errors.size() == 1);
        CHECK_CONTAINS(f.ui.errors[0], "Godot runtime");
    }
    {
        FlowFixture f;
        fs::remove(f.package / "project" / "project.godot");
        Options options = f.options();
        options.game_root = f.game;
        CHECK(f.run(options) == kExitError);
        CHECK(f.runner.calls == 0 && f.ui.errors.size() == 1);
        CHECK_CONTAINS(f.ui.errors[0], "project folder");
    }
    {
        FlowFixture f;
        Options options = f.options();
        options.game_root = f.game;
        options.godot = f.scratch.path() / "no such godot.exe";
        CHECK(f.run(options) == kExitError);
        CHECK_CONTAINS(f.ui.errors.at(0), "no such godot.exe");
    }
}

void test_flow_godot_failures() {
    {
        FlowFixture f;
        Options options = f.options();
        options.game_root = f.game;
        f.runner.result.exit_code = 7;
        f.runner.result.seconds = 1.5;
        f.runner.on_run = [&f] {
            // The viewer's own explanation, as it writes it to --eawr-report.
            write_file(f.user_data / "launcher" / "front-end-report.json",
                       "{\"status\":\"failed\",\"failure\":\"Cannot read Config.meg. Repair the FoC installation.\"}");
        };
        CHECK(f.run(options) == 7);
        CHECK(f.ui.errors.size() == 1);
        CHECK_CONTAINS(f.ui.errors.at(0), "Cannot read Config.meg");
        CHECK_CONTAINS(f.ui.errors.at(0), path_to_utf8(f.user_data / "logs" / "godot.log"));
    }
    {
        FlowFixture f;
        Options options = f.options();
        options.game_root = f.game;
        write_file(f.user_data / "launcher" / "front-end-report.json", "{\"status\":\"failed\",\"failure\":\"stale\"}");
        f.runner.result.exit_code = 3;
        f.runner.result.seconds = 0.2;
        CHECK(f.run(options) == 3);
        CHECK(f.ui.errors.size() == 1);
        CHECK_CONTAINS(f.ui.errors.at(0), "exit code 3");
        CHECK(f.ui.errors.at(0).find("stale") == std::string::npos);   // a previous run's report is removed
    }
    {
        FlowFixture f;   // a crash is explained in words, with what to send
        Options options = f.options();
        options.game_root = f.game;
        f.runner.result.exit_code = 3221225477u;
        f.runner.result.seconds = 0.2;
        CHECK(f.run(options) == static_cast<int>(3221225477u));
        CHECK(f.ui.errors.size() == 1);
        CHECK_CONTAINS(f.ui.errors.at(0), "exit code 3221225477");
        CHECK_CONTAINS(f.ui.errors.at(0), "0xC0000005 (access violation): the game crashed.");
        CHECK_CONTAINS(f.ui.errors.at(0), "What to send us");
        CHECK_CONTAINS(f.ui.errors.at(0), path_to_utf8(f.log.file()));
    }
    {
        FlowFixture f;   // the viewer's report names a failure however late the game exits (slow first-run provisioning)
        Options options = f.options();
        options.game_root = f.game;
        f.runner.result.exit_code = 4;
        f.runner.result.seconds = 3600;
        f.runner.on_run = [&f] {
            write_file(f.user_data / "launcher" / "front-end-report.json", "{\"status\":\"failed\",\"failure\":\"Font provisioning failed.\"}");
        };
        CHECK(f.run(options) == 4);
        CHECK(f.ui.errors.size() == 1);
        CHECK_CONTAINS(f.ui.errors.at(0), "Font provisioning failed");
        CHECK_CONTAINS(f.ui.errors.at(0), path_to_utf8(f.user_data / "logs" / "godot.log"));
    }
    {
        FlowFixture f;   // a late non-zero exit without a report (the player's session) is not an error dialog
        Options options = f.options();
        options.game_root = f.game;
        f.runner.result.exit_code = 1;
        f.runner.result.seconds = 3600;
        CHECK(f.run(options) == 1);
        CHECK(f.ui.errors.empty());
    }
    {
        FlowFixture f;
        Options options = f.options();
        options.game_root = f.game;
        f.runner.result.error = "Access is denied. (error 5)";
        CHECK(f.run(options) == kExitError);
        CHECK(f.ui.errors.size() == 1);
        CHECK_CONTAINS(f.ui.errors.at(0), "Access is denied");
    }
}

void test_flow_unknown_build_flag_and_the_viewers_explanation() {
    FlowFixture f;
    Options options = f.options();
    options.game_root = f.game;
    options.allow_unknown_build = true;
    CHECK(f.run(options) == kExitOk);
    CHECK(std::find(f.runner.args.begin(), f.runner.args.end(), std::wstring(L"--eawr-allow-unknown-build")) != f.runner.args.end());
    // Without the flag the viewer refuses an unverified build and says so in its report; the dialog shows that text.
    FlowFixture g;
    options = g.options();
    options.game_root = g.game;
    g.runner.result.exit_code = 3;
    g.runner.result.seconds = 0.8;
    g.runner.on_run = [&g] {
        write_file(g.user_data / "launcher" / "front-end-report.json",
                   "{\"status\":\"failed\",\"failure\":\"This StarWarsG.exe is not a build EAWR has verified.\"}");
    };
    CHECK(g.run(options) == 3);
    CHECK(std::find(g.runner.args.begin(), g.runner.args.end(), std::wstring(L"--eawr-allow-unknown-build")) == g.runner.args.end());
    CHECK_CONTAINS(g.ui.errors.at(0), "not a build EAWR has verified");
}

// "Fog of war: off" (an owner convenience, not retail): one game flag, from the command line or from the
// launch options saved in a mod profile, and absent otherwise.
void test_flow_no_fog_option() {
    const auto has_flag = [](const FlowFixture& f) {
        return std::find(f.runner.args.begin(), f.runner.args.end(), std::wstring(L"--eawr-no-fog")) != f.runner.args.end();
    };
    const auto count_flag = [](const FlowFixture& f) {
        return std::count(f.runner.args.begin(), f.runner.args.end(), std::wstring(L"--eawr-no-fog"));
    };
    CHECK(parse_command_line({L"--no-fog"}).no_fog && !parse_command_line({L"--game-root", L"G"}).no_fog);
    {
        FlowFixture f;
        Options options = f.options();
        options.game_root = f.game;
        CHECK(f.run(options) == kExitOk);
        CHECK(!has_flag(f));   // off by default
    }
    {
        FlowFixture f;
        Options options = f.options();
        options.game_root = f.game;
        options.no_fog = true;
        CHECK(f.run(options) == kExitOk);
        CHECK(count_flag(f) == 1);
        // It rides in the viewer's own argument list, before the report, never in the engine's.
        const auto& args = f.runner.args;
        CHECK(std::find(args.begin(), args.end(), L"--eawr-no-fog") > std::find(args.begin(), args.end(), L"--"));
    }
    // The profile's launch option is remembered per profile: sample (on) passes it, plain (off) does not.
    const auto profile_json = [](const std::string& id, const std::string& fog) {
        return "{\"format\":\"eawr-mod-profile\",\"version\":1,\"id\":\"" + id + "\",\"launch\":{\"render_thread\":\"separate\"" + fog + "}}";
    };
    for (const bool on : {true, false}) {
        FlowFixture f;
        Options options = f.options();
        options.game_root = f.game;
        options.profile = "sample";
        write_file(f.user_data / "mods/profiles/sample.json", profile_json("sample", on ? ",\"no_fog\":true" : ""));
        CHECK(f.run(options) == kExitOk);
        CHECK((count_flag(f) == 1) == on && (count_flag(f) == 0) == !on);
    }
    {
        // An explicit false, a wrong type and a null never turn it on.
        for (const char* text : {",\"no_fog\":false", ",\"no_fog\":\"true\"", ",\"no_fog\":null"}) {
            FlowFixture g;
            Options options = g.options();
            options.game_root = g.game;
            options.profile = "sample";
            write_file(g.user_data / "mods/profiles/sample.json", profile_json("sample", text));
            CHECK(g.run(options) == kExitOk);
            CHECK(!has_flag(g));
        }
    }
    {
        FlowFixture f;   // the command line's --no-fog stays on for a profile that does not set it
        Options options = f.options();
        options.game_root = f.game;
        options.profile = "sample";
        options.no_fog = true;
        write_file(f.user_data / "mods/profiles/sample.json", profile_json("sample", ""));
        CHECK(f.run(options) == kExitOk);
        CHECK(count_flag(f) == 1);
    }
}

void test_flow_skip_intros() {
    for (const char* field : {"", ",\"skip_intros\":false", ",\"skip_intros\":true"}) {
        FlowFixture f;
        Options options = f.options();
        options.game_root = f.game;
        options.profile = "sample";
        write_file(f.user_data / "mods/profiles/sample.json", std::string("{\"format\":\"eawr-mod-profile\",\"version\":1,\"id\":\"sample\",\"launch\":{\"render_thread\":\"separate\"") + field + "}}");
        CHECK(f.run(options) == kExitOk);
        const auto flag = std::find(f.runner.args.begin(), f.runner.args.end(), L"--eawr-skip-intros");
        CHECK((flag != f.runner.args.end()) == (std::string(field).find("true") != std::string::npos));
        if (flag != f.runner.args.end()) CHECK(flag > std::find(f.runner.args.begin(), f.runner.args.end(), L"--"));
    }
}

void test_flow_render_driver() {
    // The profile's launch.render_driver "d3d12" becomes Godot's --rendering-driver d3d12 before "--" (Windows only).
    for (const char* field : {"", ",\"render_driver\":\"\"", ",\"render_driver\":\"vulkan\"", ",\"render_driver\":true", ",\"render_driver\":\"d3d12\""}) {
        FlowFixture f;
        Options options = f.options();
        options.game_root = f.game;
        options.profile = "sample";
        write_file(f.user_data / "mods/profiles/sample.json", std::string("{\"format\":\"eawr-mod-profile\",\"version\":1,\"id\":\"sample\",\"launch\":{\"render_thread\":\"separate\"") + field + "}}");
        CHECK(f.run(options) == kExitOk);
        const auto& args = f.runner.args;
        const auto flag = std::find(args.begin(), args.end(), L"--rendering-driver");
        const bool asked = std::string(field).find("d3d12") != std::string::npos;
#ifdef _WIN32
        CHECK((flag != args.end()) == asked);
        if (flag != args.end()) {
            CHECK(*(flag + 1) == L"d3d12");
            CHECK(flag < std::find(args.begin(), args.end(), L"--"));
        }
#else
        CHECK(flag == args.end());   // no Direct3D 12 off Windows, whatever the profile says
#endif
        CHECK(std::find(args.begin(), args.end(), L"d3d12") == args.end() || asked);
    }
    // A user argument named --rendering-driver still lands after "--", where the engine never reads it.
    LaunchInputs inputs;
    inputs.project = fs::path(L"project");
    inputs.game_root = fs::path(L"game");
    inputs.report = fs::path(L"report.json");
    inputs.extra = {L"--rendering-driver", L"d3d12"};
    auto args = godot_arguments(inputs);
    CHECK(std::find(args.begin(), args.end(), L"--rendering-driver") > std::find(args.begin(), args.end(), L"--"));
    inputs.extra.clear();
    inputs.direct3d12 = true;
    args = godot_arguments(inputs);
#ifdef _WIN32
    CHECK(args.size() > 4 && args[2] == L"--rendering-driver" && args[3] == L"d3d12" && args[4] == L"--");
#else
    CHECK(std::find(args.begin(), args.end(), L"--rendering-driver") == args.end());
#endif
}

void test_flow_unwritable_user_data_and_bad_command_line() {
    FlowFixture f;
    Options options = f.options();
    options.game_root = f.game;
    write_file(f.scratch.path() / "blocker", "a file where a folder is needed");
    options.user_data = f.scratch.path() / "blocker";
    CHECK(f.run(options) == kExitError);
    CHECK_CONTAINS(f.ui.errors.at(0), "user data folder");

    FlowFixture g;
    const Options bad = parse_command_line({L"--game-root"});
    CHECK(!bad.error.empty());
    Options with_error = g.options();
    with_error.error = bad.error;
    CHECK(g.run(with_error) == kExitError);
    CHECK_CONTAINS(g.ui.errors.at(0), "needs a value");
}

// The Steam start passes Steam's own arguments on: they reach the viewer, which skips them, and one line names them.
void test_flow_unknown_arguments_are_ignored_with_one_line() {
    FlowFixture f;
    const Options parsed = parse_command_line({L"--game-root", f.game.wstring(), L"-windowed", L"-x=a b",
                                               L"--eawr-audio", L"off"});
    CHECK(parsed.error.empty());
    Options options = f.options();
    options.game_root = parsed.game_root;
    options.extra = parsed.extra;
    CHECK(f.run(options) == kExitOk);
    CHECK(f.runner.calls == 1 && f.ui.errors.empty());
    CHECK(has_flag(f.runner.args, L"-windowed") && has_flag(f.runner.args, L"-x=a b"));
    const std::string log = f.log_text();
    constexpr std::string_view line = "arguments EAWR does not know, ignored: -windowed -x=a b";
    CHECK_CONTAINS(log, line);
    CHECK(log.find("does not know", log.find(line) + line.size()) == std::string::npos);
    CHECK(log.find("-x=a b off") == std::string::npos);
}

// Mods in Steam's launch options reach the manager, in order and once; they are not unknown arguments and never go to a game.
void test_flow_launch_option_mods_reach_the_manager_once() {
    const std::vector<std::wstring> sent = {L"--mods", L"-windowed", L"STEAMMOD=11", L"modpath=Mods\\my mod\"", L"SteamMod=22"};
    const Options parsed = parse_command_line(sent);
    CHECK((parsed.steam_mods == std::vector<std::wstring>{L"STEAMMOD=11", L"modpath=Mods\\my mod", L"SteamMod=22"}));
    CHECK((parsed.extra == std::vector<std::wstring>{L"-windowed"}));
    // "MODPATH=Mods\A\" STEAMMOD=2 : Windows takes the \" as a quote inside the argument, so the rest arrives with it.
    using Words = std::vector<std::wstring>;
    const Options joined = parse_command_line({L"--mods", L"MODPATH=Mods\\A\" STEAMMOD=2"});
    CHECK((joined.steam_mods == Words{L"MODPATH=Mods\\A", L"STEAMMOD=2"}));
    CHECK(joined.extra.empty());
    // "MODPATH=Mods\A\" "MODPATH=Mods\B\" STEAMMOD=3
    const Options twice = parse_command_line({L"--mods", L"MODPATH=Mods\\A\" MODPATH=Mods\\B\"", L"STEAMMOD=3"});
    CHECK((twice.steam_mods == Words{L"MODPATH=Mods\\A", L"MODPATH=Mods\\B", L"STEAMMOD=3"}));
    CHECK(twice.extra.empty());
    // What is left there is an unknown argument, and so is what stands in front of a mod.
    const Options left = parse_command_line({L"--mods", L"MODPATH=Mods\\A\" -windowed STEAMMOD=2 odd", L"-x=C:\\y\" STEAMMOD=4"});
    CHECK((left.steam_mods == Words{L"MODPATH=Mods\\A", L"STEAMMOD=2", L"STEAMMOD=4"}));
    CHECK((left.extra == Words{L"-windowed", L"odd", L"-x=C:\\y"}));
    // An argument without a mod keeps its quotes and spaces.
    CHECK((parse_command_line({L"--mods", L"-x=a\"b c"}).extra == Words{L"-x=a\"b c"}));
    // Without the manager nobody reads them: they stay unknown arguments.
    CHECK(parse_command_line({L"STEAMMOD=11"}).steam_mods.empty());

    FlowFixture f;
    Options options = f.options();
    options.game_root = f.game;
    options.mods = true;
    options.steam_mods = parsed.steam_mods;
    options.extra = left.extra;
    write_file(f.package / "launcher" / "project.godot", "config_version=5\n");
    write_file(f.package / "eawr_mods_service.exe", "service stand-in");
    f.runner.result.exit_code = static_cast<unsigned>(kExitLauncherForceClosed);
    f.runner.result.seconds = 120;
    std::vector<bool> given;
    f.runner.on_run = [&] {
        const auto& args = f.runner.args;
        const auto at = std::find(args.begin(), args.end(), L"--eawr-steam-mods");
        given.push_back(at != args.end());
        if (at != args.end()) CHECK(at + 1 != args.end() && *(at + 1) == L"STEAMMOD=11|modpath=Mods\\my mod|SteamMod=22");
        if (f.runner.calls >= 2) f.runner.result.exit_code = 0;
    };
    CHECK(f.run(options) == kExitOk);
    CHECK((given == std::vector<bool>{true, false}));
    CHECK_CONTAINS(f.log_text(), "mods from the launch options: STEAMMOD=11|modpath=Mods\\my mod|SteamMod=22");
    CHECK_CONTAINS(f.log_text(), "arguments EAWR does not know, ignored: -windowed odd -x=C:\\y\n");
}

void test_command_line_parsing() {
    const Options options = parse_command_line({L"--game-root", L"D:\\Games\\EaW", L"--godot-quit-after", L"30", L"--allow-unknown-build",
                                                L"--choose-game", L"--no-dialogs", L"--safe-render-thread", L"--user-data", L"U:\\data", L"--godot", L"G.exe",
                                                L"--project", L"P", L"--eawr-audio", L"off", L"--", L"--eawr-hud", L"off"});
    CHECK(options.error.empty());
    CHECK(options.game_root == fs::path(L"D:\\Games\\EaW"));
    CHECK(options.quit_after == 30);
    CHECK(options.allow_unknown_build && options.choose_game && options.no_dialogs);
    CHECK(options.render_thread_ignored && !parse_command_line({L"--game-root", L"G"}).render_thread_ignored);
    CHECK(options.user_data == fs::path(L"U:\\data") && options.godot == fs::path(L"G.exe") && options.project == fs::path(L"P"));
    CHECK((options.extra == std::vector<std::wstring>{L"--eawr-audio", L"off", L"--eawr-hud", L"off"}));
    CHECK(!parse_command_line({L"--godot-quit-after", L"soon"}).error.empty());
    CHECK(!parse_command_line({L"--godot-quit-after", L"-4"}).error.empty());
    CHECK(parse_command_line({L"--help"}).help);
}

void test_find_godot() {
    Scratch scratch;
    const fs::path dir = scratch.path() / "EAWR";
    CHECK(!find_godot(dir));
    write_file(dir / "Godot_v4.7.2-stable_win64_console.exe", "console runtime");
    CHECK(!find_godot(dir));   // never the console runtime
    write_file(dir / "Godot_v4.7.2-stable_mono_win64.exe", "other flavour");
    CHECK(!find_godot(dir));   // other file names are not searched any more
    write_file(scratch.path() / kGodotExecutableName, "parent folder");
    CHECK(!find_godot(dir));   // nor is the parent folder
    write_file(dir / kGodotExecutableName, "launcher folder");
    CHECK(find_godot(dir) == dir / kGodotExecutableName);
    write_file(dir / "godot" / kGodotExecutableName, "bundled");
    CHECK(find_godot(dir) == dir / "godot" / kGodotExecutableName);
    CHECK(godot_candidates(dir).size() == 2);
}

void test_file_sha256_streams() {
    Scratch scratch;
    std::string big((3u << 20) + 12345u, 'x');   // crosses the 1 MiB chunk edges
    for (std::size_t i = 0; i < big.size(); i += 4099) big[i] = static_cast<char>('a' + (i % 23));
    write_file(scratch.path() / "big.bin", big);
    CHECK(file_sha256(scratch.path() / "big.bin") == sha_of(big));
    write_file(scratch.path() / "empty.bin", "");
    CHECK(file_sha256(scratch.path() / "empty.bin") == sha_of(""));
    CHECK(!file_sha256(scratch.path() / "nothing.bin"));
}

std::string engine_file_text(const char* tag) { return std::string("engine ") + tag; }

void test_engine_hash_cache() {
    FlowFixture f;
    const auto engine = f.package / "godot" / kGodotExecutableName;
    const auto cache = f.user_data / "launcher" / "engine-hash.json";
    fs::create_directories(cache.parent_path());
    auto first = choose_engine(f.package, std::nullopt, cache);
    CHECK(first && first->verified && !first->cached);
    auto second = choose_engine(f.package, std::nullopt, cache);
    CHECK(second && second->verified && second->cached && second->actual == first->actual);

    const auto old_time = fs::last_write_time(engine);
    write_file(engine, "changed engine, different size");
    fs::last_write_time(engine, old_time);
    auto resized = choose_engine(f.package, std::nullopt, cache);
    CHECK(resized && !resized->cached && !resized->verified && resized->actual == sha_of("changed engine, different size"));
    write_file(engine, "godot stand-in");
    fs::last_write_time(engine, old_time + std::chrono::seconds(5));
    auto retimed = choose_engine(f.package, std::nullopt, cache);
    CHECK(retimed && !retimed->cached && retimed->verified);
    write_file(engine, "other stand-in"); // same size, changed mtime
    fs::last_write_time(engine, old_time + std::chrono::seconds(10));
    auto modified = choose_engine(f.package, std::nullopt, cache);
    CHECK(modified && !modified->cached && !modified->verified && modified->actual == sha_of("other stand-in"));
    const auto other = f.scratch.path() / "other.exe";
    write_file(other, "godot stand-in");
    fs::last_write_time(other, fs::last_write_time(engine));
    auto moved = choose_engine(f.package, other, cache);
    CHECK(moved && !moved->cached && moved->verified);
    write_runtime_json(f.package, sha_of("another engine"));
    auto changed_manifest = choose_engine(f.package, other, cache);
    CHECK(changed_manifest && changed_manifest->cached && !changed_manifest->verified);
    write_file(cache, "invalid cache");
    auto corrupt = choose_engine(f.package, other, cache);
    CHECK(corrupt && !corrupt->cached && !corrupt->verified);
}

// #9477: the cache folder may be spelled in another way than the on-disk one (an 8.3 short name, as a temp folder under
// a long user name has on a build host, or another letter case). The cache has to work there as well.
std::wstring short_spelling(const fs::path& dir) {
    std::wstring buffer(MAX_PATH, L'X');
    const DWORD length = GetShortPathNameW(dir.c_str(), buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) return dir.wstring();
    buffer.resize(length);
    return buffer;
}

fs::path flipped_case(const fs::path& dir) {
    std::wstring text = dir.wstring();
    for (std::size_t i = 3; i < text.size(); ++i) {   // after the drive root
        if (text[i] >= L'a' && text[i] <= L'z') text[i] = static_cast<wchar_t>(text[i] - L'a' + L'A');
        else if (text[i] >= L'A' && text[i] <= L'Z') text[i] = static_cast<wchar_t>(text[i] - L'A' + L'a');
    }
    return fs::path(text);
}

void check_cache_used_in(const fs::path& cache, const FlowFixture& f, const char* what) {
    const auto first = choose_engine(f.package, std::nullopt, cache);
    const auto second = choose_engine(f.package, std::nullopt, cache);
    if (!(first && first->verified && !first->cached && second && second->verified && second->cached
          && second->actual == first->actual))
        std::cerr << what << ": the second choose_engine call did not reuse the cache" << std::endl;
    CHECK(first && first->verified && !first->cached);
    CHECK(second && second->verified && second->cached && second->actual == first->actual);
}

void test_engine_hash_cache_folder_spellings() {
    {   // 8.3 short spelling of the cache folder
        FlowFixture f;
        const auto folder = f.user_data / "launcher";
        fs::create_directories(folder);
        const fs::path short_folder = short_spelling(folder);
        if (short_folder == folder) std::cout << "note: no 8.3 short name on this volume, short spelling not exercised" << std::endl;
        check_cache_used_in(short_folder / "engine-hash.json", f, "short spelling");
        // the cache still notices a changed engine through the same spelling
        const auto engine = f.package / "godot" / kGodotExecutableName;
        write_file(engine, "other stand-in");
        fs::last_write_time(engine, fs::last_write_time(engine) + std::chrono::seconds(7));
        const auto changed = choose_engine(f.package, std::nullopt, short_folder / "engine-hash.json");
        CHECK(changed && !changed->cached && !changed->verified && changed->actual == sha_of("other stand-in"));
    }
    {   // another letter case of the cache folder
        FlowFixture f;
        const auto folder = f.user_data / "launcher";
        fs::create_directories(folder);
        check_cache_used_in(flipped_case(folder) / "engine-hash.json", f, "letter case");
    }
    {   // a folder reached through a junction is still refused: the cache cannot be pointed elsewhere
        FlowFixture f;
        const auto real = f.user_data / "launcher";
        const auto link = f.scratch.path() / "linked";
        fs::create_directories(real);
        const std::wstring command = L"cmd /c mklink /J \"" + link.wstring() + L"\" \"" + real.wstring() + L"\" >nul 2>nul";
        // error_code overloads only: a build host may refuse to traverse a junction ("untrusted mount point"), which
        // throws from the plain overloads; the cache still has to refuse the folder then.
        std::error_code ec;
        if (_wsystem(command.c_str()) != 0) {
            std::cout << "note: junction could not be created, junction case not exercised" << std::endl;
        } else {
            const auto cache = link / "engine-hash.json";
            const auto first = choose_engine(f.package, std::nullopt, cache);
            const auto second = choose_engine(f.package, std::nullopt, cache);
            CHECK(first && first->verified && !first->cached);
            CHECK(second && second->verified && !second->cached);
            CHECK(!fs::exists(real / "engine-hash.json", ec));
            fs::remove(link, ec);
        }
    }
}

void test_engine_match_has_no_flag() {
    FlowFixture f;
    Options options = f.options(); options.game_root = f.game;
    CHECK(f.run(options) == kExitOk);
    CHECK(f.runner.calls == 1 && f.ui.errors.empty());
    CHECK(!has_flag(f.runner.args, L"--eawr-engine-unverified"));
    CHECK(f.log_text().find(kEngineUnpatchedCode) == std::string::npos);
}

// #14094: the game is started from one engine copy per Windows user, so one firewall answer lasts across updates.
struct EngineHomeFixture : FlowFixture {
    fs::path home = scratch.path() / "Local" / "EaW Revised" / "engine";
    fs::path copy = home / kStableEngineName;
    fs::path own = package / "godot" / kGodotExecutableName;
    Options start_options() const {
        Options options = this->options();
        options.game_root = game;
        options.engine_home = home;
        return options;
    }
    // A version that brings another engine.
    void update_engine(const std::string& bytes) {
        write_file(own, bytes);
        write_runtime_json(package, sha_of(bytes));
    }
    std::size_t files_in_home() const {
        std::size_t count = 0;
        std::error_code ec;
        for (fs::directory_iterator it(home, ec), end; !ec && it != end; it.increment(ec)) ++count;
        return count;
    }
    static std::size_t count_of(const std::string& text, const std::string& part) {
        std::size_t count = 0;
        for (auto at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size())) ++count;
        return count;
    }
};

void test_game_starts_from_one_engine_copy() {
    EngineHomeFixture f;
    CHECK(f.run(f.start_options()) == kExitOk);
    CHECK(f.runner.exe == f.copy);
    CHECK(f.runner.cwd == f.package);                        // the version's folder and arguments stay as they were
    CHECK(read_file(f.copy) == read_file(f.own));
    CHECK(!has_flag(f.runner.args, L"--eawr-engine-unverified"));
    CHECK(f.files_in_home() == 1);
    CHECK_CONTAINS(f.log_text(), "(copied)");
    // The updater reads the version's folder from this line.
    CHECK_CONTAINS(f.log_text(), "starting " + path_to_utf8(f.own));

    // The same engine again, also from another version's folder: nothing is written.
    const auto written = fs::last_write_time(f.copy);
    CHECK(f.run(f.start_options()) == kExitOk);
    FlowFixture other;
    Options options = other.options();
    options.game_root = other.game;
    options.engine_home = f.home;
    CHECK(other.run(options) == kExitOk);
    CHECK(f.runner.exe == f.copy && other.runner.exe == f.copy);
    CHECK(fs::last_write_time(f.copy) == written);
    CHECK(EngineHomeFixture::count_of(f.log_text(), "(copied)") == 1);
    CHECK(other.log_text().find("(copied)") == std::string::npos);

    // Another engine replaces the copy at the same path; a copy somebody changed is replaced too.
    f.update_engine("the next engine");
    CHECK(f.run(f.start_options()) == kExitOk);
    CHECK(f.runner.exe == f.copy && read_file(f.copy) == "the next engine");
    write_file(f.copy, "damaged");
    write_file(f.home / "engine-1-2.tmp", "a copy that was never finished");
    CHECK(f.run(f.start_options()) == kExitOk);
    CHECK(f.runner.exe == f.copy && read_file(f.copy) == "the next engine");
    CHECK(f.files_in_home() == 1);
}

void test_engine_copy_failure_starts_the_versions_own_engine() {
    const std::string fallback = "this version's own, not the shared copy";
    {   // the folder cannot be made: a file is in the way
        EngineHomeFixture f;
        write_file(f.home.parent_path(), "a file");
        CHECK(f.run(f.start_options()) == kExitOk);
        CHECK(f.runner.calls == 1 && f.ui.errors.empty());
        CHECK(f.runner.exe == f.own);
        CHECK(EngineHomeFixture::count_of(f.log_text(), fallback) == 1);
    }
    {   // the old copy is in use by a running game
        EngineHomeFixture f;
        CHECK(f.run(f.start_options()) == kExitOk);
        f.update_engine("the next engine");
        const HANDLE held = CreateFileW(f.copy.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(held != INVALID_HANDLE_VALUE);
        CHECK(f.run(f.start_options()) == kExitOk);
        CHECK(f.runner.exe == f.own && f.ui.errors.empty());
        CHECK(EngineHomeFixture::count_of(f.log_text(), fallback) == 1);
        CHECK(read_file(f.copy) == "godot stand-in" && f.files_in_home() == 1);   // untouched, nothing left behind
        if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
        CHECK(f.run(f.start_options()) == kExitOk);                               // the next start catches up
        CHECK(f.runner.exe == f.copy && read_file(f.copy) == "the next engine");
    }
    {   // an engine that is not the packaged one is never copied, and one named on the command line is started as it is
        EngineHomeFixture f;
        write_file(f.own, "an official build");
        CHECK(f.run(f.start_options()) == kExitOk);
        CHECK(f.runner.exe == f.own && has_flag(f.runner.args, L"--eawr-engine-unverified") && !fs::exists(f.home));
        EngineHomeFixture named;
        Options options = named.start_options();
        options.godot = named.own;
        CHECK(named.run(options) == kExitOk);
        CHECK(named.runner.exe == named.own && !fs::exists(named.home));
    }
}

// Security software may refuse programs under the player's local folder: the copy is fine, but Windows does not start it.
void test_refused_engine_copy_starts_the_versions_own_engine() {
    const std::string fallback = "this version's own, not the shared copy";
    const auto refuse_copy = [](EngineHomeFixture& f, std::vector<fs::path>& tried) {
        f.runner.on_monitored = [&f, &tried](const auto&, const auto& started) {
            tried.push_back(f.runner.exe);
            f.runner.result.error = f.runner.exe == f.copy ? "Access is denied." : "";
            if (f.runner.result.error.empty()) CHECK(started && started(1234));   // a refused start has no process to publish
        };
    };
    {   // a game started from the launch loop
        EngineHomeFixture f;
        std::vector<fs::path> tried;
        refuse_copy(f, tried);
        CHECK(f.run(f.start_options()) == kExitOk);
        CHECK((tried == std::vector<fs::path>{f.copy, f.own}));
        CHECK(f.ui.errors.empty());
        CHECK(EngineHomeFixture::count_of(f.log_text(), fallback) == 1);
        CHECK_CONTAINS(f.log_text(), "Access is denied.");
    }
    {   // an extra instance: the second start keeps the instance's own folders
        EngineHomeFixture f;
        std::vector<fs::path> tried;
        refuse_copy(f, tried);
        Options options = f.start_options();
        options.instance = 2;
        options.profile = "sample";
        write_file(f.user_data / "mods/profiles/sample.json", R"({"format":"eawr-mod-profile","version":1,"id":"sample","launch":{}})");
        CHECK(f.run(options) == kExitOk);
        CHECK((tried == std::vector<fs::path>{f.copy, f.own}));
        CHECK(f.ui.errors.empty());
        const fs::path appdata = f.user_data / "instances" / "2" / "appdata";
        CHECK((f.runner.appdata_at_start == std::vector<std::optional<fs::path>>{appdata, appdata}));
        CHECK(EngineHomeFixture::count_of(f.log_text(), fallback)
              + EngineHomeFixture::count_of(read_file(f.user_data / "instances/2/launcher/launcher.log"), fallback) == 1);
    }
    {   // two games from an open Revised Launcher: the refused copy is tried and logged once
        EngineHomeFixture f;
        Options options = f.start_options();
        options.mods = true;
        write_file(f.package / "launcher/project.godot", "manager");
        write_file(f.package / "eawr_mods_service.exe", "service");
        write_file(f.user_data / "mods/profiles/sample.json", R"({"format":"eawr-mod-profile","version":1,"id":"sample","launch":{}})");
        std::vector<fs::path> tried;
        f.runner.on_monitored = [&](const auto& poll, const auto& started) {
            if (poll) {
                for (int game = 0; game < 2; ++game) {
                    write_file(f.user_data / "launcher/next-action.json", R"({"action":"launch-profile","profile":"sample","stay_open":true})");
                    poll();
                    CHECK_CONTAINS(read_file(f.user_data / "launcher/launch-result.json"), "\"finished\"");
                }
                f.runner.result.error.clear();
                return;
            }
            tried.push_back(f.runner.exe);
            f.runner.result.error = f.runner.exe == f.copy ? "Access is denied." : "";
            if (f.runner.result.error.empty()) CHECK(started && started(1234));
        };
        CHECK(f.run(options) == kExitOk);
        CHECK((tried == std::vector<fs::path>{f.copy, f.own, f.own}));
        CHECK(f.ui.errors.empty());
        CHECK(EngineHomeFixture::count_of(f.log_text(), fallback) == 1);
    }
    {   // the version's own engine is refused as well: one error, about that engine
        EngineHomeFixture f;
        f.runner.result.error = "Access is denied.";
        CHECK(f.run(f.start_options()) == kExitError);
        CHECK(f.runner.calls == 2 && f.runner.exe == f.own);
        CHECK(f.ui.errors.size() == 1);
    }
    {   // the copy did start and was ended again (its running state could not be published): not a refused start
        EngineHomeFixture f;
        f.runner.on_monitored = [&](const auto&, const auto& started) {
            CHECK(started && started(1234));
            f.runner.result.error = "could not publish the running game state";
        };
        CHECK(f.run(f.start_options()) == kExitError);
        CHECK(f.runner.calls == 1 && f.runner.exe == f.copy);
        CHECK(EngineHomeFixture::count_of(f.log_text(), fallback) == 0);
    }
}

// The viewer finds Revised and shader-runtime from the engine's path when the project folder is not the version's own.
void test_project_option_starts_the_installed_engine() {
    EngineHomeFixture f;
    Options options = f.start_options();
    options.project = f.scratch.path() / "my project";
    write_file(*options.project / "project.godot", "config_version=5\n");
    CHECK(f.run(options) == kExitOk);
    CHECK(f.runner.calls == 1 && f.runner.exe == f.own);
    CHECK(f.runner.args.size() > 1 && f.runner.args[1] == options.project->wstring());
    CHECK(!fs::exists(f.home));
}

void test_the_launcher_window_keeps_its_own_engine() {
    EngineHomeFixture f;
    Options options = f.start_options();
    options.mods = true;
    write_file(f.package / "launcher/project.godot", "manager");
    write_file(f.package / "eawr_mods_service.exe", "service");
    write_file(f.user_data / "mods/profiles/sample.json", R"({"format":"eawr-mod-profile","version":1,"id":"sample","launch":{}})");
    std::vector<fs::path> started_from;
    f.runner.on_monitored = [&](const auto& poll, const auto& started) {
        started_from.push_back(f.runner.exe);
        if (poll) {
            CHECK(!fs::exists(f.home));   // opening the launcher alone copies nothing
            write_file(f.user_data / "launcher/next-action.json", R"({"action":"launch-profile","profile":"sample","stay_open":true})");
            poll();
        } else CHECK(started && started(1234));
    };
    CHECK(f.run(options) == kExitOk);
    CHECK((started_from == std::vector<fs::path>{f.own, f.copy}));
}

void test_engine_mismatch_flags_and_still_launches() {
    FlowFixture f;
    write_file(f.package / "godot" / kGodotExecutableName, "an official build");
    Options options = f.options(); options.game_root = f.game;
    CHECK(f.run(options) == kExitOk);
    CHECK(f.runner.calls == 1 && f.ui.errors.empty());   // never blocked, never a dialog
    CHECK(f.runner.exe == f.package / "godot" / kGodotExecutableName);
    CHECK(has_flag(f.runner.args, L"--eawr-engine-unverified"));
    const std::string log = f.log_text();
    CHECK_CONTAINS(log, kEngineUnpatchedCode);
    CHECK_CONTAINS(log, sha_of("an official build"));
    CHECK_CONTAINS(log, sha_of("godot stand-in"));
    CHECK_CONTAINS(log, path_to_utf8(f.package / "godot" / kGodotExecutableName));
}

void test_engine_missing_hash_flags() {
    {
        FlowFixture f;
        fs::remove(f.package / "runtime.json");
        Options options = f.options(); options.game_root = f.game;
        CHECK(f.run(options) == kExitOk && f.runner.calls == 1 && f.ui.errors.empty());
        CHECK(has_flag(f.runner.args, L"--eawr-engine-unverified"));
        CHECK_CONTAINS(f.log_text(), kEngineUnpatchedCode);
        CHECK_CONTAINS(f.log_text(), "none");
    }
    for (const std::string& text : {std::string("not json"), std::string("{\"schema\":1}\n"),
                                   std::string("{\"godot_sha256\":\"abc\"}\n"), std::string("{\"godot_sha256\":7}\n"),
                                   std::string("[]")}) {
        FlowFixture f;
        write_file(f.package / "runtime.json", text);
        Options options = f.options(); options.game_root = f.game;
        CHECK(f.run(options) == kExitOk && f.runner.calls == 1);
        CHECK(has_flag(f.runner.args, L"--eawr-engine-unverified"));
    }
    {   // an upper-case hash from another tool still matches
        FlowFixture f;
        std::string upper = sha_of("godot stand-in");
        for (char& c : upper) if (c >= 'a' && c <= 'f') c = static_cast<char>(c - 'a' + 'A');
        write_runtime_json(f.package, upper);
        Options options = f.options(); options.game_root = f.game;
        CHECK(f.run(options) == kExitOk);
        CHECK(!has_flag(f.runner.args, L"--eawr-engine-unverified"));
    }
}

void test_engine_override_is_hashed_not_blocked() {
    {   // a matching override: no flag
        FlowFixture f;
        const fs::path other = f.scratch.path() / "tools" / "my godot.exe";
        write_file(other, "godot stand-in");
        Options options = f.options(); options.game_root = f.game; options.godot = other;
        CHECK(f.run(options) == kExitOk && f.runner.exe == other);
        CHECK(!has_flag(f.runner.args, L"--eawr-engine-unverified"));
    }
    {   // a different override: still used, flagged
        FlowFixture f;
        const fs::path other = f.scratch.path() / "tools" / "official.exe";
        write_file(other, engine_file_text("official"));
        Options options = f.options(); options.game_root = f.game; options.godot = other;
        CHECK(f.run(options) == kExitOk && f.runner.calls == 1 && f.runner.exe == other);
        CHECK(has_flag(f.runner.args, L"--eawr-engine-unverified"));
        CHECK_CONTAINS(f.log_text(), kEngineUnpatchedCode);
        CHECK_CONTAINS(f.log_text(), sha_of(engine_file_text("official")));
    }
    {   // an override beats a verified bundled engine, and a missing one is still the old error
        FlowFixture f;
        Options options = f.options(); options.game_root = f.game; options.godot = f.scratch.path() / "gone.exe";
        CHECK(f.run(options) == kExitError && f.runner.calls == 0);
    }
}

void test_engine_fallback_order() {
    {   // godot\ is wrong, the launcher folder holds the packaged one: the verified one wins
        FlowFixture f;
        write_file(f.package / "godot" / kGodotExecutableName, "official");
        write_file(f.package / kGodotExecutableName, "godot stand-in");
        Options options = f.options(); options.game_root = f.game;
        CHECK(f.run(options) == kExitOk);
        CHECK(f.runner.exe == f.package / kGodotExecutableName);
        CHECK(!has_flag(f.runner.args, L"--eawr-engine-unverified"));
    }
    {   // none matches: the first existing candidate (godot\) starts, flagged
        FlowFixture f;
        write_file(f.package / "godot" / kGodotExecutableName, "official one");
        write_file(f.package / kGodotExecutableName, "official two");
        Options options = f.options(); options.game_root = f.game;
        CHECK(f.run(options) == kExitOk && f.runner.calls == 1);
        CHECK(f.runner.exe == f.package / "godot" / kGodotExecutableName);
        CHECK(has_flag(f.runner.args, L"--eawr-engine-unverified"));
    }
    {   // the parent folder and other Godot names are not candidates any more
        FlowFixture f;
        fs::remove(f.package / "godot" / kGodotExecutableName);
        write_file(f.scratch.path() / kGodotExecutableName, "godot stand-in");
        write_file(f.package / "Godot_v4.7.2-stable_mono_win64.exe", "godot stand-in");
        Options options = f.options(); options.game_root = f.game;
        CHECK(f.run(options) == kExitError && f.runner.calls == 0);
    }
}

void test_project_name_matches_godot_project(const fs::path& project_godot) {
    const std::string text = read_file(project_godot);
    CHECK(!text.empty());
    CHECK_CONTAINS(text, std::string("config/name=\"") + kViewerProjectName + "\"");
    CHECK(text.find("use_custom_user_dir") == std::string::npos);   // else user:// is not under app_userdata\<name>
    // The game window must not be flagged "not responding" while idle (engine accessibility bridge off).
    CHECK_CONTAINS(text, "[accessibility]");
    CHECK_CONTAINS(text, "general/accessibility_support=2");
}

// --- several instances (#5619, P1) --------------------------------------------------------------

std::vector<std::wstring> split_block(const std::wstring& block) {
    std::vector<std::wstring> entries;
    for (std::size_t i = 0; i < block.size() && block[i] != L'\0';) {
        entries.emplace_back(block.c_str() + i);
        i += entries.back().size() + 1;
    }
    return entries;
}

void test_instance_ids_paths_ports() {
    CHECK(parse_instance_id(L"1") == 1);
    CHECK(parse_instance_id(L"2") == 2);
    CHECK(parse_instance_id(L"8") == 8);
    for (const wchar_t* bad : {L"0", L"-3", L"abc", L"99", L"9", L"", L"2x", L" 2", L"+2", L"002x", L"1000"})
        CHECK(!parse_instance_id(bad));
    CHECK(instance_host_port(1) == 47624 && instance_host_port(2) == 47626 && instance_host_port(3) == 47628
          && instance_host_port(8) == 47638);
    const fs::path root = L"U:\\user data";
    CHECK(instance_root(root, 1) == root);
    CHECK(instance_launcher_dir(root, 1) == root / "launcher");   // instance 1 keeps today's place
    CHECK(instance_root(root, 3) == root / "instances" / "3");
    CHECK(instance_launcher_dir(root, 3) == root / "instances" / "3" / "launcher");
    CHECK(instance_appdata_dir(root, 3) == root / "instances" / "3" / "appdata");
    CHECK(instance_viewer_dir(root, 3) == root / "instances" / "3" / "appdata" / "Godot" / "app_userdata" / "EAWR Viewer");

    const Options two = parse_command_line({L"--instance", L"2", L"--profile", L"my-profile"});
    CHECK(two.error.empty() && two.instance == 2 && !two.instance_auto && two.profile == std::optional<std::string>("my-profile"));
    CHECK(parse_command_line({L"--instance", L"auto"}).instance_auto);
    for (const wchar_t* bad : {L"0", L"-3", L"abc", L"99"})
        CHECK(!parse_command_line({L"--instance", bad}).error.empty());
    CHECK(!parse_command_line({L"--instance"}).error.empty());
    CHECK(!parse_command_line({L"--profile"}).error.empty());
}

void test_environment_block() {
    const std::vector<std::wstring> env = {L"=C:=C:\\work", L"Path=C:\\Windows", L"appdata=C:\\old", L"NAME=\u65e5\u672c", L"APPDATAX=keep"};
    const std::wstring block = build_environment_block(env, L"APPDATA", L"D:\\inst 2\\appdata \u00e9");
    CHECK(block.size() >= 2 && block[block.size() - 1] == L'\0' && block[block.size() - 2] == L'\0');
    const auto entries = split_block(block);
    CHECK((entries == std::vector<std::wstring>{L"=C:=C:\\work", L"Path=C:\\Windows", L"APPDATA=D:\\inst 2\\appdata \u00e9",
                                                L"NAME=\u65e5\u672c", L"APPDATAX=keep"}));
    // Not present: appended. Present twice: one entry remains.
    const auto appended = split_block(build_environment_block({L"A=1"}, L"APPDATA", L"x"));
    CHECK((appended == std::vector<std::wstring>{L"A=1", L"APPDATA=x"}));
    const auto deduped = split_block(build_environment_block({L"AppData=1", L"APPDATA=2", L"B=3"}, L"APPDATA", L"x"));
    CHECK((deduped == std::vector<std::wstring>{L"APPDATA=x", L"B=3"}));
    CHECK(split_block(build_environment_block({}, L"APPDATA", L"x")).size() == 1);
}

void test_seeding() {
    // Pure text steps.
    CHECK(seed_settings_text("eawr-settings 1\nvideo.windowed=0\naudio.master=40\n", true) == "eawr-settings 1\nvideo.windowed=1\naudio.master=40\n");
    CHECK(seed_settings_text("eawr-settings 1\r\naudio.master=40\r\n", true) == "eawr-settings 1\naudio.master=40\nvideo.windowed=1\n");
    CHECK(seed_settings_text("", false) == "eawr-settings 1\nvideo.windowed=1\n");
    CHECK(seed_settings_text("garbage\nvideo.windowed=0\n", true) == "eawr-settings 1\nvideo.windowed=1\n");
    CHECK(seed_profile_text("eawr-profile 1\nplayer.name=Ann\nplayer.network_name=Annie\nplayer.lobby_colour=3\n", true, 2)
          == "eawr-profile 1\nplayer.name=Ann\nplayer.network_name=Annie #2\nplayer.lobby_colour=3\n");
    CHECK(seed_profile_text("eawr-profile 1\nplayer.name=Ann\n", true, 3) == "eawr-profile 1\nplayer.name=Ann\nplayer.network_name=Ann #3\n");
    CHECK(seed_profile_text("", false, 4) == "eawr-profile 1\nplayer.network_name=Player #4\n");
    CHECK(seed_profile_text("eawr-profile 1\nplayer.network_name=\n", true, 2) == "eawr-profile 1\nplayer.network_name=Player #2\n");
    const std::string long_name(40, 'x');
    const std::string seeded = seed_profile_text("eawr-profile 1\nplayer.network_name=" + long_name + "\n", true, 2);
    CHECK_CONTAINS(seeded, "player.network_name=" + std::string(29, 'x') + " #2\n");   // 32 characters in all
    const std::string japanese = "\xE6\x97\xA5\xE6\x9C\xAC";   // two 3-byte characters: never cut inside one
    CHECK_CONTAINS(seed_profile_text("eawr-profile 1\nplayer.network_name=" + japanese + std::string(40, 'y') + "\n", true, 5),
                   "player.network_name=" + japanese + std::string(27, 'y') + " #5\n");

    // Files: only the two cfg files, never the other contents; existing instance files are never overwritten.
    Scratch scratch;
    const fs::path primary = scratch.path() / "primary user";
    const fs::path inst = scratch.path() / "inst";
    write_file(primary / "eawr-settings.cfg", "eawr-settings 1\nvideo.windowed=0\n");
    write_file(primary / "eawr-profile.cfg", "eawr-profile 1\nplayer.name=Bob\n");
    write_file(primary / "saves" / "slot.sav", "save");
    write_file(primary / "logs" / "godot.log", "log");
    std::string error;
    CHECK(seed_instance_files(primary, inst, 2, error) && error.empty());
    CHECK(read_file(inst / "eawr-settings.cfg") == "eawr-settings 1\nvideo.windowed=1\n");
    CHECK(read_file(inst / "eawr-profile.cfg") == "eawr-profile 1\nplayer.name=Bob\nplayer.network_name=Bob #2\n");
    CHECK(!fs::exists(inst / "saves") && !fs::exists(inst / "logs"));
    CHECK(!fs::exists(inst / "eawr-settings.cfg.tmp"));
    write_file(inst / "eawr-settings.cfg", "eawr-settings 1\nvideo.windowed=0\n");   // the player's own later choice
    CHECK(seed_instance_files(primary, inst, 2, error));
    CHECK(read_file(inst / "eawr-settings.cfg") == "eawr-settings 1\nvideo.windowed=0\n");
    // No primary files at all: minimal ones are made, so the instance is still windowed with its own name.
    CHECK(seed_instance_files(scratch.path() / "none", scratch.path() / "inst3", 3, error));
    CHECK(read_file(scratch.path() / "inst3" / "eawr-profile.cfg") == "eawr-profile 1\nplayer.network_name=Player #3\n");
}

bool all_live(unsigned, const std::optional<std::string>&) { return false; }
bool all_dead(unsigned, const std::optional<std::string>&) { return true; }
bool only_pid_100_is_dead(unsigned pid, const std::optional<std::string>&) { return pid == 100; }

void test_claims() {
    Scratch scratch;
    const fs::path data = scratch.path() / "user data";
    const ProcessIdentity a{1001, "11"}, b{1002, "22"}, c{1003, "33"};
    const fs::path claim2 = data / "instances" / "2" / ".claim";

    CHECK(claim_instance(data, 2, a, all_live).status == ClaimStatus::claimed);
    CHECK(read_file(claim2) == "{\"pid\":1001,\"process_start_time\":\"11\"}\n");
    CHECK(claim_instance(data, 2, a, all_live).status == ClaimStatus::mine);
    const ClaimResult held = claim_instance(data, 2, b, all_live);
    CHECK(held.status == ClaimStatus::held && held.owner_pid == 1001 && !held.ok());
    CHECK(read_file(claim2).find("1001") != std::string::npos);   // the loser did not touch it

    release_claim(data, 2, b);   // not the owner: no effect
    CHECK(fs::exists(claim2));
    release_claim(data, 2, a);
    CHECK(!fs::exists(claim2));
    CHECK(!fs::exists(fs::path(claim2) += ".1001.tmp"));

    // Stale: dead owner, unreadable, empty or incomplete files are reused, never a crash.
    write_file(claim2, "{\"pid\":100}\n");
    CHECK(claim_instance(data, 2, b, only_pid_100_is_dead).status == ClaimStatus::claimed_after_stale);
    CHECK(read_file(claim2).find("1002") != std::string::npos);
    for (const char* bad : {"", "not json", "{\"pid\":\"7\"}", "{\"pid\":0}", "{\"pid\":-4}", "[1]", "{\"pid\":7,\"process_start_time\":5}", "{\"pid\":1.5}"}) {
        write_file(claim2, bad);
        CHECK(claim_instance(data, 2, c, all_live).status == ClaimStatus::claimed_after_stale);
        CHECK(read_file(claim2).find("1003") != std::string::npos);
    }
    // A live owner is not displaced.
    CHECK(claim_instance(data, 2, a, all_live).status == ClaimStatus::held);

    // PID reuse: the real check compares the creation time (this process with a wrong start time is "another process").
    const ProcessIdentity self = current_process_identity();
    CHECK(self.pid != 0 && !self.start_time.empty());
    CHECK(!process_gone(self.pid, std::nullopt));
    CHECK(!process_gone(self.pid, self.start_time));
    CHECK(process_gone(self.pid, std::string("1")));
    write_file(claim2, "{\"pid\":" + std::to_string(self.pid) + ",\"process_start_time\":\"1\"}\n");
    CHECK(claim_instance(data, 2, ProcessIdentity{1004, "44"}).status == ClaimStatus::claimed_after_stale);
    CHECK(process_gone(0x3FFFFFF0u, std::nullopt));   // no such process

    // Lowest free id, gaps reused, a cap, nobody gets a held slot.
    Scratch gaps;
    const fs::path d = gaps.path();
    CHECK(claim_instance(d, 2, a, all_live).ok() && claim_instance(d, 4, a, all_live).ok());
    ClaimResult how;
    CHECK(claim_next_free(d, b, kMaxInstanceId, &how, all_live) == 3 && how.status == ClaimStatus::claimed);
    CHECK(claim_next_free(d, c, kMaxInstanceId, nullptr, all_live) == 5);
    CHECK(claim_next_free(d, ProcessIdentity{1005, "5"}, 4, nullptr, all_live) == std::nullopt);
    CHECK(claim_next_free(d, ProcessIdentity{1006, "6"}, kMaxInstanceId, nullptr, all_dead) == 2);   // everything stale
}

void test_claim_concurrency() {
    Scratch scratch;
    const fs::path data = scratch.path();
    constexpr int kThreads = 6;
    std::vector<std::optional<int>> got(kThreads);
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (int i = 0; i < kThreads; ++i) {
        threads.emplace_back([&, i] {
            while (!go) std::this_thread::yield();
            got[static_cast<std::size_t>(i)] = claim_next_free(data, ProcessIdentity{2000u + static_cast<unsigned>(i), "1"}, kMaxInstanceId, nullptr, all_live);
        });
    }
    go = true;
    for (std::thread& thread : threads) thread.join();
    std::set<int> ids;
    for (const auto& id : got) {
        CHECK(id.has_value());
        if (id) ids.insert(*id);
    }
    CHECK(ids.size() == kThreads);   // exclusive create: no two instances share an id
    for (const int id : ids) CHECK(id >= 2 && id < 2 + kThreads);   // no gaps either
}

void test_launch_plan_instance_flags() {
    LaunchInputs inputs;
    inputs.project = L"P";
    inputs.game_root = L"G";
    inputs.report = L"R";
    const auto plain = godot_arguments(inputs);
    CHECK(std::find(plain.begin(), plain.end(), L"--eawr-mod-names-file") == plain.end());
    inputs.mod_names_file = fs::temp_directory_path() / "eawr-missing-mod-names-test.json";
    const auto missing = godot_arguments(inputs);
    CHECK(std::find(missing.begin(), missing.end(), L"--eawr-mod-names-file") == missing.end());
    inputs.mod_names_file.reset();
    for (const wchar_t* flag : {L"--eawr-save-dir", L"--eawr-font-cache", L"--eawr-digest-cache", L"--eawr-shader-store", L"--eawr-lan-game-port"})
        CHECK(std::find(plain.begin(), plain.end(), std::wstring(flag)) == plain.end());   // instance 1 is unchanged
    inputs.mod_profile = fs::path(L"M\\p.json");
    inputs.save_dir = fs::path(L"S\\saves");
    inputs.shader_store = fs::path(L"S");
    inputs.font_cache = fs::path(L"S\\fonts");
    inputs.lan_game_port = 47626;
    inputs.extra = {L"--x"};
    const auto args = godot_arguments(inputs);
    const std::vector<std::wstring> tail = {L"--eawr-report", L"R", L"--eawr-mod-profile", L"M\\p.json", L"--eawr-save-dir", L"S\\saves", L"--eawr-shader-store", L"S",
                                            L"--eawr-font-cache", L"S\\fonts", L"--eawr-lan-game-port", L"47626", L"--x"};
    CHECK(args.size() > tail.size() && std::equal(tail.begin(), tail.end(), args.end() - static_cast<std::ptrdiff_t>(tail.size())));
}

const char* kSampleProfile = R"({"format":"eawr-mod-profile","version":1,"id":"sample","launch":{"render_thread":"separate"}})";

void test_flow_instance_two() {
    FlowFixture f;
    auto options = f.options();
    options.game_root = f.game;
    options.instance = 2;
    options.profile = "sample";
    const auto names_file = f.user_data / "launcher/mod-names.json";
    write_file(names_file, "{}");
    options.extra = {L"--eawr-mod-names-file", names_file.wstring()};
    write_file(f.user_data / "mods/profiles/sample.json", kSampleProfile);
    write_file(f.viewer_data / "eawr-settings.cfg", "eawr-settings 1\nvideo.windowed=0\n");
    write_file(f.viewer_data / "eawr-profile.cfg", "eawr-profile 1\nplayer.name=Cy\n");
    // Files of instance 1 that instance 2 must never touch or delete.
    const fs::path primary_launcher = f.user_data / "launcher";
    write_file(primary_launcher / "next-action.json", "{\"action\":\"launch-profile\",\"profile\":\"one\"}");
    write_file(primary_launcher / "front-end-report.json", "{\"status\":\"ok\"}");
    write_file(primary_launcher / "game-running.json", "{\"profile\":\"one\",\"pid\":4}");   // PID 4: alive
    write_file(primary_launcher / "launch-result.json", "{\"status\":\"finished\"}");
    const fs::path inst = f.user_data / "instances" / "2";
    const fs::path state = inst / "launcher";

    f.runner.on_monitored = [&](const auto& poll, const auto& started) {
        CHECK(!poll);
        CHECK(started && started(4321));
        const std::string running = read_file(state / "game-running.json");
        CHECK_CONTAINS(running, "\"profile\":\"sample\"");
        CHECK_CONTAINS(running, "\"pid\":4321");
        CHECK_CONTAINS(running, "\"instance\":2");
        CHECK_CONTAINS(running, "\"host_port\":47626");
        CHECK(fs::exists(inst / ".claim"));
        CHECK(f.runner.current_appdata == inst / "appdata");
    };
    CHECK(f.run(options) == kExitOk);
    CHECK(f.ui.errors.empty());
    CHECK(f.runner.calls == 1);
    CHECK(!f.runner.current_appdata);   // the redirect does not outlive the game start
    CHECK(f.runner.appdata_at_start == std::vector<std::optional<fs::path>>{inst / "appdata"});

    // The golden flag set for instance 2 (after the fixed front-end flags).
    const auto& args = f.runner.args;
    const auto flag_value = [&](const wchar_t* flag) -> std::wstring {
        const auto it = std::find(args.begin(), args.end(), std::wstring(flag));
        return it == args.end() || it + 1 == args.end() ? std::wstring(L"<missing>") : *(it + 1);
    };
    CHECK(flag_value(L"--eawr-save-dir") == (f.viewer_data / "saves").wstring());
    CHECK(flag_value(L"--eawr-font-cache") == (f.viewer_data / "fonts").wstring());
    CHECK(flag_value(L"--eawr-digest-cache") == (f.viewer_data / "mods" / "cache" / "content").wstring());
    CHECK(flag_value(L"--eawr-shader-store") == f.viewer_data.wstring());
    write_file(f.viewer_data / "shader-names" / "a.facts", "names");
    write_file(f.viewer_data / "translated-shaders" / "b.eawrshader", "stage");
    CHECK(!fs::exists(instance_viewer_dir(f.user_data, 2) / "shader-names"));
    CHECK(!fs::exists(instance_viewer_dir(f.user_data, 2) / "translated-shaders"));
    CHECK(flag_value(L"--eawr-lan-game-port") == L"47626");
    CHECK(fs::path(flag_value(L"--eawr-mod-profile")) == f.user_data / "mods/profiles/sample.json");
    CHECK(fs::path(flag_value(L"--eawr-mod-names-file")) == names_file);
    CHECK(flag_value(L"--eawr-report") == (state / "front-end-report.json").wstring());
    CHECK(std::count(args.begin(), args.end(), std::wstring(L"--eawr-save-dir")) == 1);

    // Own files: state published and cleared, result written, claim released, files seeded.
    CHECK(!fs::exists(state / "game-running.json") && !fs::exists(inst / ".claim"));
    const std::string result = read_file(state / "launch-result.json");
    CHECK_CONTAINS(result, "\"status\":\"finished\"");
    CHECK_CONTAINS(result, "\"instance\":2");
    const fs::path viewer2 = inst / "appdata/Godot/app_userdata/EAWR Viewer";
    CHECK(read_file(viewer2 / "eawr-settings.cfg") == "eawr-settings 1\nvideo.windowed=1\n");
    CHECK_CONTAINS(read_file(viewer2 / "eawr-profile.cfg"), "player.network_name=Cy #2\n");
    CHECK(read_file(f.viewer_data / "eawr-settings.cfg") == "eawr-settings 1\nvideo.windowed=0\n");   // the primary is untouched

    // Instance 1's files are exactly as before.
    CHECK(read_file(primary_launcher / "next-action.json") == "{\"action\":\"launch-profile\",\"profile\":\"one\"}");
    CHECK(read_file(primary_launcher / "front-end-report.json") == "{\"status\":\"ok\"}");
    CHECK(read_file(primary_launcher / "game-running.json") == "{\"profile\":\"one\",\"pid\":4}");
    CHECK(read_file(primary_launcher / "launch-result.json") == "{\"status\":\"finished\"}");
    CHECK(load_state(f.user_data).last_profile == std::optional<std::string>("sample"));
    // Removing the extra instance's folder leaves the shared one whole.
    fs::remove_all(inst);
    CHECK(read_file(f.viewer_data / "shader-names" / "a.facts") == "names");
    CHECK(read_file(f.viewer_data / "translated-shaders" / "b.eawrshader") == "stage");
}

void test_flow_instance_vanilla_and_crash() {
    FlowFixture f;
    auto options = f.options();
    options.game_root = f.game;
    options.instance = 3;
    const fs::path inst = f.user_data / "instances" / "3";
    f.runner.result.exit_code = 7;
    f.runner.result.seconds = 500;   // a crash after a long session: nothing to explain
    f.runner.on_monitored = [&](const auto&, const auto& started) {
        CHECK(started && started(77));
        CHECK_CONTAINS(read_file(inst / "launcher/game-running.json"), "\"profile\":\"\"");
    };
    CHECK(f.run(options) == 7);   // the game's exit code
    CHECK(!fs::exists(inst / "launcher/game-running.json"));
    CHECK(!fs::exists(inst / ".claim"));
    CHECK_CONTAINS(read_file(inst / "launcher/launch-result.json"), "\"status\":\"failed\"");
    CHECK_CONTAINS(read_file(inst / "launcher/launch-result.json"), "\"exit_code\":7");
    CHECK(std::find(f.runner.args.begin(), f.runner.args.end(), std::wstring(L"--eawr-mod-profile")) == f.runner.args.end());
    CHECK(f.runner.appdata_at_start.size() == 1 && f.runner.appdata_at_start[0] == inst / "appdata");
    CHECK(!fs::exists(f.user_data / "launcher/game-running.json"));   // nothing written into instance 1's folder
    CHECK(!fs::exists(f.user_data / "launcher/launch-result.json"));
}

void test_flow_instance_one_is_unchanged() {
    FlowFixture f;
    auto options = f.options();
    options.game_root = f.game;
    options.instance = 1;
    f.runner.on_run = [&] {
        CHECK(!f.runner.current_appdata);
        for (const wchar_t* flag : {L"--eawr-save-dir", L"--eawr-font-cache", L"--eawr-digest-cache", L"--eawr-shader-store", L"--eawr-lan-game-port"})
            CHECK(std::find(f.runner.args.begin(), f.runner.args.end(), std::wstring(flag)) == f.runner.args.end());
    };
    CHECK(f.run(options) == kExitOk);
    CHECK(f.runner.calls == 1);
    CHECK(!fs::exists(f.user_data / "instances"));
    CHECK(f.runner.appdata_at_start.empty() || !f.runner.appdata_at_start[0]);
}

void test_flow_instance_claim_conflicts() {
    {   // A live owner (PID 4) holds slot 2: refuse readably, touch nothing of the owner's.
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        options.instance = 2;
        write_file(f.user_data / "instances/2/.claim", "{\"pid\":4}\n");
        write_file(f.user_data / "instances/2/launcher/game-running.json", "{\"profile\":\"x\",\"pid\":4}");
        CHECK(f.run(options) == kExitError);
        CHECK(f.runner.calls == 0);
        CHECK(f.ui.errors.size() == 1);
        if (!f.ui.errors.empty()) CHECK_CONTAINS(f.ui.errors[0], "Instance 2 is already running");
        CHECK(read_file(f.user_data / "instances/2/.claim") == "{\"pid\":4}\n");
        CHECK(fs::exists(f.user_data / "instances/2/launcher/game-running.json"));
    }
    {   // A dead owner's claim and running state are reused; the log says so once.
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        options.instance = 2;
        const ProcessIdentity self = current_process_identity();
        write_file(f.user_data / "instances/2/.claim", "{\"pid\":" + std::to_string(self.pid) + ",\"process_start_time\":\"1\"}\n");
        write_file(f.user_data / "instances/2/launcher/game-running.json", "{\"profile\":\"x\",\"pid\":1}");
        f.runner.on_monitored = [&](const auto&, const auto& started) {
            CHECK(!fs::exists(f.user_data / "instances/2/launcher/game-running.json"));
            CHECK(started && started(5));
        };
        CHECK(f.run(options) == kExitOk);
        CHECK(f.runner.calls == 1);
        const std::string log = f.log_text();
        CHECK_CONTAINS(log, "reused a stale slot claim");
        CHECK_CONTAINS(log, "removed stale game-running state");
        CHECK(!fs::exists(f.user_data / "instances/2/.claim"));
    }
    {   // A missing or invalid --profile stops before any start; --profile and --mods do not mix.
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        options.instance = 2;
        options.profile = "nope";
        CHECK(f.run(options) == kExitError);
        CHECK(f.runner.calls == 0 && !f.ui.errors.empty());
        CHECK(!fs::exists(f.user_data / "instances/2/.claim"));
        options.profile = "../evil";
        CHECK(f.run(options) == kExitError);
        options.profile = "sample";
        options.mods = true;
        CHECK(f.run(options) == kExitError);
        CHECK(f.runner.calls == 0);
    }
}

fs::path g_race_claim;

// While process B judges the claim stale (this runs inside its liveness check), process A takes the slot first
// and publishes a live claim: the interleaving a check-then-remove takeover gets wrong.
bool gone_while_a_competitor_takes_the_slot(unsigned pid, const std::optional<std::string>&) {
    if (pid != 100) return false;
    std::error_code error;
    fs::remove(g_race_claim, error);
    write_file(g_race_claim, "{\"pid\":1001,\"process_start_time\":\"11\"}\n");
    return true;
}

void test_stale_takeover_never_removes_a_live_claim() {
    Scratch scratch;
    g_race_claim = scratch.path() / "instances" / "2" / ".claim";
    write_file(g_race_claim, "{\"pid\":100}\n");
    const ClaimResult result = claim_instance(scratch.path(), 2, ProcessIdentity{1002, "22"}, gone_while_a_competitor_takes_the_slot);
    CHECK(result.status == ClaimStatus::held && result.owner_pid == 1001);
    CHECK(read_file(g_race_claim) == "{\"pid\":1001,\"process_start_time\":\"11\"}\n");   // A still owns it
    CHECK(!fs::exists(fs::path(g_race_claim) += ".takeover") && !fs::exists(fs::path(g_race_claim) += ".1002.tmp"));
    // A plain stale takeover leaves nothing behind either.
    write_file(g_race_claim, "{\"pid\":100}\n");
    CHECK(claim_instance(scratch.path(), 2, ProcessIdentity{1003, "33"}, only_pid_100_is_dead).status == ClaimStatus::claimed_after_stale);
    CHECK(!fs::exists(fs::path(g_race_claim) += ".takeover"));
}

// The takeover lock is an OS handle: another launcher holding it (here the test, with the same share mode 0 open) makes
// a taker wait and finally give up, without touching or hiding the claim; a leftover lock FILE that nobody holds (a
// crashed launcher) blocks nothing, so there is no stale lock to clear by name.
struct HeldTakeoverLock {
    HANDLE handle;
    explicit HeldTakeoverLock(const fs::path& path)
        : handle(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr)) {}
    ~HeldTakeoverLock() { release(); }
    void release() {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
        handle = INVALID_HANDLE_VALUE;
    }
    HeldTakeoverLock(const HeldTakeoverLock&) = delete;
    HeldTakeoverLock& operator=(const HeldTakeoverLock&) = delete;
};

void test_takeover_lock() {
    Scratch scratch;
    const fs::path claim = scratch.path() / "instances" / "2" / ".claim";
    const fs::path lock = fs::path(claim) += ".takeover";
    write_file(claim, "{\"pid\":100}\n");
    {
        HeldTakeoverLock held(lock);
        CHECK(held.handle != INVALID_HANDLE_VALUE);
        const ClaimResult busy = claim_instance(scratch.path(), 2, ProcessIdentity{1004, "44"}, only_pid_100_is_dead);
        CHECK(busy.status == ClaimStatus::held && busy.owner_pid == 0);   // gave up waiting; not "process 0 owns it"
        CHECK(read_file(claim) == "{\"pid\":100}\n");                     // untouched, still in place
        CHECK(fs::exists(lock));                                          // and the holder's lock was not deleted by name
    }
    CHECK(!fs::exists(lock));   // delete-on-close: nothing is left when the holder is gone
    CHECK(claim_instance(scratch.path(), 2, ProcessIdentity{1005, "55"}, only_pid_100_is_dead).status == ClaimStatus::claimed_after_stale);
    CHECK(read_file(claim).find("1005") != std::string::npos);
    // A lock file nobody holds (left by a crash) blocks nothing.
    write_file(claim, "{\"pid\":100}\n");
    write_file(lock, "{\"pid\":100}\n");
    CHECK(claim_instance(scratch.path(), 2, ProcessIdentity{1006, "66"}, only_pid_100_is_dead).status == ClaimStatus::claimed_after_stale);
    write_file(claim, "{\"pid\":100}\n");
    write_file(lock, "");
    CHECK(claim_instance(scratch.path(), 2, ProcessIdentity{1007, "77"}, only_pid_100_is_dead).status == ClaimStatus::claimed_after_stale);
}

// Many launchers take over the same stale claim at once: exactly one gets the slot.
// One round of eight launchers taking over the same stale claim at once: exactly one gets the slot and the others
// name it. `under_load`: CPU spinners at normal priority plus claim threads at below-normal priority, to widen the
// interleavings. Returns whether every check of the round held; a failing round prints what it saw.
bool takeover_round(bool under_load) {
    const int failures_before = g_failures;
    Scratch scratch;
    const fs::path claim = scratch.path() / "instances" / "2" / ".claim";
    write_file(claim, "{\"pid\":100}\n");
    constexpr int kThreads = 8;
    std::atomic<bool> go{false};
    std::atomic<bool> stop_load{false};
    std::atomic<int> winners{0};
    std::vector<unsigned> owners(kThreads);
    std::vector<int> statuses(kThreads);
    std::vector<std::thread> spinners;
    if (under_load) {
        for (unsigned i = 0; i < std::max(2u, std::thread::hardware_concurrency()); ++i)
            spinners.emplace_back([&] { while (!stop_load) {} });
    }
    std::vector<std::thread> threads;
    for (int i = 0; i < kThreads; ++i) {
        threads.emplace_back([&, i] {
            if (under_load) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            while (!go) std::this_thread::yield();
            // A launcher that gives up waiting for the takeover lock (owner 0) simply starts again, as a user would;
            // the check below is about who owns the slot, not about how long one attempt may wait under load.
            ClaimResult result;
            for (int attempt = 0; attempt < 30; ++attempt) {
                result = claim_instance(scratch.path(), 2, ProcessIdentity{3000u + static_cast<unsigned>(i), "1"}, only_pid_100_is_dead);
                if (result.ok() || result.owner_pid != 0) break;
            }
            if (result.ok()) ++winners;
            owners[static_cast<std::size_t>(i)] = result.owner_pid;
            statuses[static_cast<std::size_t>(i)] = static_cast<int>(result.status);
        });
    }
    go = true;
    for (std::thread& thread : threads) thread.join();
    stop_load = true;
    for (std::thread& spinner : spinners) spinner.join();
    CHECK(winners == 1);
    const std::string text = read_file(claim);
    unsigned winner = 0;
    for (int i = 0; i < kThreads; ++i)
        if (text.find("\"pid\":" + std::to_string(3000 + i) + ",") != std::string::npos) winner = 3000u + static_cast<unsigned>(i);
    CHECK(winner != 0);
    for (int i = 0; i < kThreads; ++i)
        if (3000u + static_cast<unsigned>(i) != winner) CHECK(owners[static_cast<std::size_t>(i)] == winner);   // the losers all name the winner
    CHECK(!fs::exists(fs::path(claim) += ".takeover"));
    const bool held = g_failures == failures_before;
    if (!held) {
        std::cerr << "takeover round failed (under_load=" << under_load << "): winners=" << winners << " claim=" << text << "\n";
        for (int i = 0; i < kThreads; ++i)
            std::cerr << "  launcher " << 3000 + i << ": status " << statuses[static_cast<std::size_t>(i)] << " (0 claimed, 1 after stale, 2 mine, 3 held), owner "
                      << owners[static_cast<std::size_t>(i)] << "\n";
    }
    return held;
}

void test_concurrent_takeovers_have_one_winner() {
    for (int round = 0; round < 5; ++round) takeover_round(round % 2 == 1);
}

// `launcher_tests --soak <n>`: n rounds, every other one under CPU load; prints the pass count.
int takeover_soak(int rounds) {
    int passed = 0;
    for (int round = 0; round < rounds; ++round)
        if (takeover_round(round % 2 == 1)) ++passed;
    std::cout << "takeover soak: " << passed << "/" << rounds << " rounds passed (" << (rounds + 1) / 2 << " without load, "
              << rounds / 2 << " under CPU load with below-normal claim threads)\n";
    return passed == rounds ? 0 : 1;
}

void test_flow_claim_busy_message() {
    FlowFixture f;
    auto options = f.options();
    options.game_root = f.game;
    options.instance = 2;
    write_file(f.user_data / "instances/2/.claim", "{\"pid\":4000000000}\n");   // stale (no such process) ...
    HeldTakeoverLock held(f.user_data / "instances/2/.claim.takeover");        // ... but another launcher is taking it over
    CHECK(f.run(options) == kExitError);
    CHECK(f.runner.calls == 0 && f.ui.errors.size() == 1);
    if (!f.ui.errors.empty()) {
        CHECK_CONTAINS(f.ui.errors[0], "being started by another launcher");
        CHECK(f.ui.errors[0].find("process 0") == std::string::npos);
    }
}

void test_flow_early_failures_release_the_claim() {
    // `--instance auto` claims the slot in wWinMain before run_launcher; every way out must free it.
    const auto expect_released = [](const char* label, const auto& configure) {
        FlowFixture f;
        auto options = f.options();
        options.game_root = f.game;
        options.instance = 2;
        configure(options);
        CHECK(claim_instance(f.user_data, 2, current_process_identity()).ok());
        const fs::path claim = f.user_data / "instances/2/.claim";
        CHECK(fs::exists(claim));
        CHECK(f.run(options) == kExitError);
        if (fs::exists(claim)) std::cerr << "claim still held after: " << label << "\n";
        CHECK(!fs::exists(claim));
        CHECK(f.runner.calls == 0);
    };
    expect_released("missing profile", [](Options& o) { o.profile = "nope"; });
    expect_released("profile with --mods", [](Options& o) { o.profile = "x"; o.mods = true; });
    expect_released("missing Godot runtime", [](Options& o) { o.godot = fs::path(L"no such godot.exe"); });
}

void test_flow_instance_failure_dialog_names_its_own_log() {
    FlowFixture f;
    auto options = f.options();
    options.game_root = f.game;
    options.instance = 2;
    f.runner.result.exit_code = 5;
    f.runner.result.seconds = 3;   // right after starting: the dialog is shown
    f.runner.on_monitored = [&](const auto&, const auto& started) { CHECK(started && started(8)); };
    CHECK(f.run(options) == 5);
    CHECK(f.ui.errors.size() == 1);
    const std::string own = path_to_utf8(instance_viewer_dir(f.user_data, 2) / "logs" / "godot.log");
    if (!f.ui.errors.empty()) {
        CHECK_CONTAINS(f.ui.errors[0], own);
        CHECK(f.ui.errors[0].find(path_to_utf8(f.user_data / "logs" / "godot.log")) == std::string::npos);
    }
}

void test_flow_instance_with_manager() {
    // A second launcher window: its manager runs in the normal environment, only its games get the redirect.
    FlowFixture f;
    auto options = f.options();
    options.game_root = f.game;
    options.mods = true;
    options.instance = 2;
    write_file(f.package / "launcher/project.godot", "manager");
    write_file(f.package / "eawr_mods_service.exe", "service");
    write_file(f.user_data / "mods/profiles/sample.json", kSampleProfile);
    const fs::path inst = f.user_data / "instances" / "2";
    write_file(f.user_data / "launcher/next-action.json", "{\"action\":\"launch-profile\",\"profile\":\"one\"}");   // the first window's
    f.runner.on_monitored = [&](const auto& poll, const auto& started) {
        if (poll) {
            CHECK(!f.runner.current_appdata);   // the manager child
            // The manager of window 1 and window 2 use different request files.
            CHECK(std::any_of(f.runner.args.begin(), f.runner.args.end(),
                              [&](const std::wstring& arg) { return fs::path(arg) == inst / "launcher/next-action.json"; }));
            write_file(inst / "launcher/next-action.json", R"({"action":"launch-profile","profile":"sample","stay_open":true})");
            poll();
            CHECK(!f.runner.current_appdata);
            CHECK(!fs::exists(inst / "launcher/game-running.json"));
        } else {
            CHECK(started && started(99));
            CHECK(f.runner.current_appdata == inst / "appdata");
            CHECK_CONTAINS(read_file(inst / "launcher/game-running.json"), "\"instance\":2");
            CHECK(std::find(f.runner.args.begin(), f.runner.args.end(), std::wstring(L"--eawr-lan-game-port")) != f.runner.args.end());
        }
    };
    CHECK(f.run(options) == kExitOk);
    CHECK(f.runner.calls == 2);
    CHECK(read_file(f.user_data / "launcher/next-action.json") == "{\"action\":\"launch-profile\",\"profile\":\"one\"}");
    CHECK_CONTAINS(read_file(inst / "launcher/launch-result.json"), "\"status\":\"finished\"");
}

void test_manager_self_check() {
    FlowFixture f;
    auto options = f.options();
    options.mods = true;
    options.extra = {L"--eawr-self-check", L"--not-forwarded"};
    write_file(f.package / "launcher/project.godot", "manager");
    const auto request = f.user_data / "launcher/next-action.json";
    write_file(request, "unchanged");
    CHECK(f.run(options) == kExitOk);
    CHECK(std::find(f.runner.args.begin(), f.runner.args.end(), L"--headless") != f.runner.args.end());
    CHECK(std::find(f.runner.args.begin(), f.runner.args.end(), L"--eawr-self-check") != f.runner.args.end());
    CHECK(std::find(f.runner.args.begin(), f.runner.args.end(), L"--not-forwarded") == f.runner.args.end());
    CHECK(read_file(request) == "unchanged");
    const fs::path empty_user = f.scratch.path() / "empty-user";
    fs::create_directories(empty_user);
    options.user_data = empty_user;
    fs::path temporary_user;
    const auto appdata_value = [] {
        std::wstring value(32768, L'\0');
        const DWORD length = GetEnvironmentVariableW(L"APPDATA", value.data(), static_cast<DWORD>(value.size()));
        if (length >= value.size()) return std::wstring();
        value.resize(length);
        return value;
    };
    const std::wstring original_appdata = appdata_value();
    f.runner.on_run = [&] {
#ifdef _WIN32
        std::wstring data(32768, L'\0');
        const DWORD length = GetEnvironmentVariableW(L"APPDATA", data.data(), static_cast<DWORD>(data.size()));
        CHECK(length > 0 && length < data.size());
        if (length > 0 && length < data.size()) {
            data.resize(length);
            temporary_user = fs::path(data);
            write_file(temporary_user / "probe", "temporary");
        }
#else
        const char* data = std::getenv(kDataHomeVariable);
        CHECK(data != nullptr);
        if (data) {
            temporary_user = fs::path(data);
            write_file(temporary_user / "probe", "temporary");
        }
#endif
    };
    CHECK(run_launcher_entry(options, f.registry, f.ui, f.runner) == kExitOk);
    CHECK(!temporary_user.empty());
    CHECK(!fs::exists(temporary_user));
    CHECK(appdata_value() == original_appdata);
    CHECK(fs::is_empty(empty_user));
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 2 && std::string(argv[1]) == "--soak") return takeover_soak(std::atoi(argv[2]));
    CHECK(mods_start_mode({}) == ModsStartMode::launch);
    const std::array<std::wstring_view, 1> shortcut{L"--create-shortcut"};
    const std::array<std::wstring_view, 1> bad{L"--mods"};
    const std::array<std::wstring_view, 2> extra{L"--create-shortcut", L"extra"};
    CHECK(mods_start_mode(shortcut) == ModsStartMode::create_shortcut);
    CHECK(mods_start_mode(bad) == ModsStartMode::invalid);
    CHECK(mods_start_mode(extra) == ModsStartMode::invalid);
    CHECK(mods_launcher_path(L"X:/portable kit/Revised Launcher.exe") == fs::path(L"X:/portable kit/EAWR.exe"));
    CHECK(mods_launcher_path(L"Y:/moved kit/Revised Launcher.exe") == fs::path(L"Y:/moved kit/EAWR.exe"));

    test_steam_launch_decisions();
    test_steam_library_is_only_the_game_folders_own();
    test_flow_unknown_arguments_are_ignored_with_one_line();
    test_flow_launch_option_mods_reach_the_manager_once();

    test_validation();
    test_engine_hash_cache();
    test_engine_hash_cache_folder_spellings();
    test_steam_modern_and_legacy();
    test_steam_manifest_name_must_be_one_folder();
    test_steam_without_manifest_scans_common();
    test_gog_records();
    test_nothing_found();
    test_two_stores_two_installs();
    test_state();
    test_hung_prompt_waits_for_a_sustained_hang();
    test_hung_prompt_ignores_a_gap_in_the_samples();
    test_hung_launcher_is_ended_automatically_after_the_prompt();
    test_prompt_leaves_focus_to_running_game();
    test_flow_restarts_a_manager_ended_by_the_watchdog();
    test_hung_prompt_follows_the_probe_not_the_os_flag();
    test_probe_timing_separates_a_stall_from_a_false_flag();
    test_probe_summary_counts_only_real_answers();
    test_wrapper_waits_are_event_driven();
    test_watchdog_status_is_rewritten_only_when_it_matters();
    test_helper_call();
    test_launch_plan();
    test_flow_explicit_game_root();
    test_render_thread_is_never_passed();
    test_depth_prepass_precedence();
    test_flow_render_driver();
    test_flow_mods();
    test_flow_launch_loop();
    test_stale_running_state_at_start();
    test_flow_stay_open();
    test_flow_profile_arguments();
    test_launch_pending_json();
    test_launch_pending_default_instance_paths();
    test_launch_pending_removed_on_exception();
    test_launch_pending_default_path_transition();
    test_launch_pending_ownership();
    test_launch_pending_writers_use_own_temp_names();
    test_stale_launch_pending_at_start();
    test_flow_stay_open_failures();
    test_flow_start_without_unfit_features();
    test_gpu_reset_and_update_handoff();
    test_flow_launch_loop_invalid();
    test_flow_launch_loop_profile_traversal();
    test_flow_launch_loop_profile_render_thread_is_ignored();
    test_flow_launch_loop_guard_and_failure();
    test_flow_launch_loop_long_sessions_and_unclearable_request();
    test_flow_explicit_game_root_invalid();
    test_flow_saved_choice_revalidated();
    test_flow_one_discovered_install_is_used_silently();
    test_flow_several_installs_ask();
    test_flow_browse_after_nothing_found();
    test_flow_missing_runtime_or_project();
    test_flow_godot_failures();
    g_failures += error_report_failures(Scratch().path());
    test_flow_unknown_build_flag_and_the_viewers_explanation();
    test_flow_unwritable_user_data_and_bad_command_line();
    test_flow_no_fog_option();
    test_flow_skip_intros();
    test_command_line_parsing();
    test_instance_ids_paths_ports();
    test_environment_block();
    test_seeding();
    test_claims();
    test_claim_concurrency();
    test_launch_plan_instance_flags();
    test_flow_instance_two();
    test_flow_instance_vanilla_and_crash();
    test_flow_instance_one_is_unchanged();
    test_flow_instance_claim_conflicts();
    test_flow_instance_with_manager();
    test_manager_self_check();
    test_stale_takeover_never_removes_a_live_claim();
    test_flow_early_failures_release_the_claim();
    test_takeover_lock();
    test_concurrent_takeovers_have_one_winner();
    test_flow_claim_busy_message();
    test_flow_instance_failure_dialog_names_its_own_log();
    test_find_godot();
    test_file_sha256_streams();
    test_engine_match_has_no_flag();
    test_engine_mismatch_flags_and_still_launches();
    test_game_starts_from_one_engine_copy();
    test_engine_copy_failure_starts_the_versions_own_engine();
    test_refused_engine_copy_starts_the_versions_own_engine();
    test_project_option_starts_the_installed_engine();
    test_the_launcher_window_keeps_its_own_engine();
    test_engine_missing_hash_flags();
    test_engine_override_is_hashed_not_blocked();
    test_engine_fallback_order();
    if (argc > 1) test_project_name_matches_godot_project(argv[1]);
    if (g_failures != 0) {
        std::cerr << g_failures << " launcher check(s) failed\n";
        return 1;
    }
    std::cout << "launcher_tests: all checks passed\n";
    return 0;
}
