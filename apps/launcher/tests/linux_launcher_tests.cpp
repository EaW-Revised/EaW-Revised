// The Linux and macOS launcher (eawr): the Steam folders under the home folder, discovery through them, process
// identity (/proc, or sysctl on macOS), the POSIX process runner and one whole run against a fake engine. Fixtures are
// empty folders and made-up bytes.
#include "install_discovery.hpp"
#include "instance.hpp"
#include "launch_plan.hpp"
#include "launcher_flow.hpp"
#include "launcher_state.hpp"
#include "linux_heartbeat.hpp"
#include "linux_watchdog.hpp"
#include "posix_platform.hpp"

#include "eawr/mods/steam/library_folders.hpp"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <optional>
#include <spawn.h>
#include <sstream>
#include <thread>
#include <sys/wait.h>
#include <unistd.h>

namespace {

using namespace eawr::launcher;

int g_failures = 0;

#define CHECK(condition)                                                                       \
    do {                                                                                       \
        if (!(condition)) {                                                                    \
            ++g_failures;                                                                      \
            std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK failed: " #condition "\n";    \
        }                                                                                      \
    } while (false)

// A scratch folder whose name has spaces and non-ASCII letters.
class Scratch {
public:
    Scratch() {
        static int counter = 0;
        root_ = fs::temp_directory_path() / ("eawr linux caf\xc3\xa9 " + std::to_string(::getpid()) + "-" + std::to_string(counter++));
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

std::string read(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    std::ostringstream text;
    text << stream.rdbuf();
    return text.str();
}

// A folder validate_install accepts.
fs::path make_game(const fs::path& root) {
    fs::create_directories(root / "GameData" / "Data");
    fs::create_directories(root / "corruption" / "Data");
    write(root / "corruption" / "StarWarsG.exe", "MZ");
    return root;
}

void strings_round_trip() {
    const std::string text = "Caf\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac \xf0\x9f\x9a\x80 plain";
    CHECK(utf8_from_wide(wide_from_utf8(text)) == text);
    CHECK(wide_from_utf8(text).size() == 15); // one wide character per code point
    CHECK(utf8_from_wide(wide_from_utf8("bad \xff byte")) == "bad \xef\xbf\xbd byte"); // U+FFFD
}

void heartbeat_timeout_and_recovery() {
    LinuxHeartbeat heartbeat;
    CHECK(!heartbeat.sample(std::nullopt, 1000).hung);
    CHECK(!heartbeat.sample(1, 2000).hung);
    CHECK(!heartbeat.sample(1, 3999).hung);
    CHECK(heartbeat.sample(1, 4000).hung);
    for (std::uint64_t now = 5000; now < 19000; now += 1000) CHECK(!heartbeat.sample(1, now).prompt);
    CHECK(heartbeat.sample(1, 19000).prompt);
    CHECK(!heartbeat.sample(2, 20000).hung);
}

void heartbeat_missing_first_answer() {
    LinuxHeartbeat heartbeat;
    CHECK(!heartbeat.sample(std::nullopt, 1000).hung);
    for (std::uint64_t now = 2000; now < 31000; now += 1000) CHECK(!heartbeat.sample(std::nullopt, now).hung);
    CHECK(heartbeat.sample(std::nullopt, 31000).hung);
    for (std::uint64_t now = 32000; now < 46000; now += 1000) CHECK(!heartbeat.sample(std::nullopt, now).prompt);
    CHECK(heartbeat.sample(std::nullopt, 46000).prompt);
    CHECK(!heartbeat.sample(1, 47000).hung);
}

void dialog_exit_choices() {
    CHECK(!zenity_needs_fallback(0 << 8, ""));
    CHECK(!zenity_needs_fallback(1 << 8, "Gtk-WARNING: accessibility bus unavailable"));
    CHECK(zenity_needs_fallback(1 << 8, "Gtk-WARNING: cannot open display: invalid"));
    CHECK(zenity_needs_fallback(2 << 8, ""));
    CHECK(zenity_needs_fallback(SIGTERM, ""));
}

void watchdog_ignores_stale_request_and_closes_its_child() {
    Scratch scratch;
    LinuxWatchdog watchdog;
    watchdog.configure(scratch.path(), false);
    const pid_t child = ::fork();
    CHECK(child >= 0);
    if (child == 0) {
        ::setpgid(0, 0);
        for (;;) ::pause();
    }
    if (child < 0) return;
    ::setpgid(child, child);
    watchdog.prepare_manager();
    write(scratch.path() / "heartbeat.json", "first heartbeat");
    watchdog.started(child, true);
    CHECK(read(scratch.path() / "heartbeat.json") == "first heartbeat");
    write(scratch.path() / "force-close.json", "{\"action\":\"force-close\",\"token\":\"stale\"}");
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    CHECK(!watchdog.session_closed());
    write(scratch.path() / "force-close.json", "{\"action\":\"force-close\",\"token\":" + json_quote(watchdog.token()) + "}" + std::string(1024, ' '));
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    CHECK(!watchdog.session_closed());
    write(scratch.path() / "force-close.json", "{\"action\":\"force-close\",\"token\":" + json_quote(watchdog.token()) + "}");
    int status = 0;
    int reason = 0;
    bool reaped = false;
    for (int attempt = 0; attempt < 50; ++attempt) {
        if (watchdog.wait(child, &status, true, reason) == child) { reaped = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK(reaped && watchdog.session_closed());
    if (!reaped) { ::kill(-child, SIGKILL); ::waitpid(child, &status, 0); }
}

void home_steam_roots_follow_the_clients() {
    Scratch home;
    const auto native = home.path() / ".local" / "share" / "Steam";
    const auto flatpak = home.path() / ".var" / "app" / "com.valvesoftware.Steam" / ".local" / "share" / "Steam";
    const auto snap = home.path() / "snap" / "steam" / "common" / ".local" / "share" / "Steam";
    for (const auto& folder : {native, flatpak, snap}) fs::create_directories(folder);
    fs::create_directories(home.path() / ".steam");
    fs::create_directory_symlink(native, home.path() / ".steam" / "steam");
    const auto roots = eawr::mods::steam::home_steam_roots(home.path());
    // The link and its target are one Steam: listed once, by its real path (the spelling libraryfolders.vdf uses).
    CHECK(roots.size() == 3);
    if (roots.size() == 3) {
        CHECK(roots[0] == fs::canonical(native));
        CHECK(roots[1] == fs::canonical(flatpak));
        CHECK(roots[2] == fs::canonical(snap));
    }
    // A library reached through the link and named by its real path is one library.
    std::vector<fs::path> libraries;
    eawr::mods::steam::add_library(libraries, home.path() / ".steam" / "steam");
    eawr::mods::steam::add_library(libraries, native);
    CHECK(libraries.size() == 1);
    CHECK(eawr::mods::steam::home_steam_roots({}).empty());
    CHECK(eawr::mods::steam::home_steam_roots(home.path() / "nobody").empty());
}

void discovery_reads_the_home_steam_libraries() {
    Scratch scratch;
    const auto home = scratch.path() / "home";
    const auto steam = home / ".local" / "share" / "Steam";
    const auto library = scratch.path() / "Games Library";
    write(steam / "steamapps" / "libraryfolders.vdf",
          "\"libraryfolders\"\n{\n \"0\"\n {\n  \"path\" \"" + steam.string() + "\"\n }\n \"1\"\n {\n  \"path\" \""
          + library.string() + "\"\n }\n}\n");
    write(library / "steamapps" / "appmanifest_32470.acf",
          "\"AppState\"\n{\n \"appid\" \"32470\"\n \"installdir\" \"Star Wars Empire at War\"\n}\n");
    const auto game = make_game(library / "steamapps" / "common" / "Star Wars Empire at War");
    const char* previous = std::getenv("HOME");
    const std::string saved = previous != nullptr ? previous : "";
    ::setenv("HOME", home.c_str(), 1);
    const auto registry = make_home_registry();
    const auto installs = discover_installs(*registry);
    ::setenv("HOME", saved.c_str(), 1);
    CHECK(installs.size() == 1);
    if (!installs.empty()) {
        CHECK(fs::equivalent(installs.front().root, game));
        CHECK(installs.front().source == "Steam");
    }
    CHECK(!registry->read_string(RegistryHive::current_user, RegistryView::view64, "Software\\Valve\\Steam", "SteamPath"));
    CHECK(registry->subkeys(RegistryHive::local_machine, RegistryView::view64, "SOFTWARE\\GOG.com\\Games").empty());
}

#if !defined(__APPLE__)
// Linux file names are case-sensitive: /x/SteamLib and /x/steamlib are two libraries, while a link to one is the same.
void case_distinct_steam_libraries_are_kept() {
    Scratch scratch;
    const auto upper = scratch.path() / "SteamLib";
    const auto lower = scratch.path() / "steamlib";
    fs::create_directories(upper);
    fs::create_directories(lower);
    fs::create_directory_symlink(upper, scratch.path() / "alias");
    std::vector<fs::path> libraries;
    eawr::mods::steam::add_library(libraries, upper);
    eawr::mods::steam::add_library(libraries, lower);
    eawr::mods::steam::add_library(libraries, scratch.path() / "alias");
    CHECK(libraries.size() == 2);
    // Discovery end to end: both listed with the game's manifest, the game only in the lower-case one.
    const auto home = scratch.path() / "home";
    const auto steam = home / ".local" / "share" / "Steam";
    write(steam / "steamapps" / "libraryfolders.vdf",
          "\"libraryfolders\"\n{\n \"1\"\n {\n  \"path\" \"" + upper.string() + "\"\n }\n \"2\"\n {\n  \"path\" \""
          + lower.string() + "\"\n }\n}\n");
    for (const auto& library : {upper, lower})
        write(library / "steamapps" / "appmanifest_32470.acf",
              "\"AppState\"\n{\n \"appid\" \"32470\"\n \"installdir\" \"Star Wars Empire at War\"\n}\n");
    const auto game = make_game(lower / "steamapps" / "common" / "Star Wars Empire at War");
    const char* previous = std::getenv("HOME");
    const std::string saved = previous != nullptr ? previous : "";
    ::setenv("HOME", home.c_str(), 1);
    const auto registry = make_home_registry();
    const auto installs = discover_installs(*registry);
    ::setenv("HOME", saved.c_str(), 1);
    CHECK(installs.size() == 1);
    if (!installs.empty()) CHECK(fs::equivalent(installs.front().root, game));
}
#endif

// An extra instance's game runs with its data home (XDG_DATA_HOME; HOME on macOS) = instance_appdata_dir: its settings
// are seeded where Godot reads them there (the folder default_user_data_dir names for that data home).
void extra_instance_seeds_the_folder_its_game_reads() {
    Scratch scratch;
    const auto user_data = scratch.path() / "user data";
    const char* previous = std::getenv(kGodotDataHomeVariable);
    const std::optional<std::string> saved = previous != nullptr ? std::optional<std::string>(previous) : std::nullopt;
    for (const int instance : {2, 8}) {
        ::setenv(kGodotDataHomeVariable, instance_appdata_dir(user_data, instance).c_str(), 1);
        CHECK(instance_viewer_dir(user_data, instance) == default_user_data_dir());
    }
    if (saved) ::setenv(kGodotDataHomeVariable, saved->c_str(), 1); else ::unsetenv(kGodotDataHomeVariable);
}

// Non-ASCII folders (UTF-8 on Linux) through the command line and into the game's and the manager's arguments.
void non_ascii_paths_reach_the_children() {
    const std::string folder = "/srv/caf\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac";
    try {
        const Options options = parse_command_line({L"--game-root", wide_from_utf8(folder + "/game"), L"--godot", wide_from_utf8(folder + "/godot"),
                                                    L"--project", wide_from_utf8(folder + "/project"), L"--user-data", wide_from_utf8(folder + "/user"),
                                                    L"--profile", wide_from_utf8("caf\xc3\xa9")});
        CHECK(options.error.empty());
        CHECK(options.game_root && options.game_root->native() == folder + "/game");
        CHECK(options.godot && options.godot->native() == folder + "/godot");
        CHECK(options.project && options.project->native() == folder + "/project");
        CHECK(options.user_data.native() == folder + "/user");
        CHECK(options.profile == std::optional<std::string>("caf\xc3\xa9"));
    } catch (const std::exception& error) {
        ++g_failures;
        std::cerr << __FILE__ << ":" << __LINE__ << ": parse_command_line threw: " << error.what() << "\n";
    }
    const auto narrow = [](const std::vector<std::wstring>& args) {
        std::string text;
        for (const auto& argument : args) text += utf8_from_wide(argument) + "\n";
        return text;
    };
    try {
        LaunchInputs inputs;
        inputs.project = folder + "/project";
        inputs.game_root = folder + "/game";
        inputs.report = folder + "/report.json";
        inputs.mod_profile = fs::path(folder + "/profile.json");
        inputs.save_dir = fs::path(folder + "/saves");
        const auto game = narrow(godot_arguments(inputs));
        CHECK(game.find("--path\n" + folder + "/project\n") != std::string::npos);
        CHECK(game.find("--eawr-game-root\n" + folder + "/game\n") != std::string::npos);
        CHECK(game.find("--eawr-report\n" + folder + "/report.json\n") != std::string::npos);
        CHECK(game.find("--eawr-mod-profile\n" + folder + "/profile.json\n") != std::string::npos);
        CHECK(game.find("--eawr-save-dir\n" + folder + "/saves\n") != std::string::npos);
        const auto manager = narrow(mods_arguments(folder + "/kit", folder + "/godot", folder + "/project", folder + "/game",
                                                   folder + "/state/next.json"));
        CHECK(manager.find("--eawr-mods-service\n" + folder + "/kit/" + kModsServiceName + "\n") != std::string::npos);
        CHECK(manager.find("--eawr-launch-loop-stay-open\n" + folder + "/state/game-running.json\n") != std::string::npos);
    } catch (const std::exception& error) {
        ++g_failures;
        std::cerr << __FILE__ << ":" << __LINE__ << ": the child arguments threw: " << error.what() << "\n";
    }
}

void process_identity_reads_proc() {
    const auto self = current_process_identity();
    CHECK(self.pid == static_cast<unsigned>(::getpid()));
    CHECK(!self.start_time.empty());
    CHECK(!process_gone(self.pid, self.start_time));
    CHECK(process_gone(self.pid, std::string("1"))); // the same pid with another start: the pid was reused
    CHECK(process_image_name(self.pid) == std::string("linux_launcher_tests"));
    const pid_t child = ::fork();
    if (child == 0) ::_exit(0);
    const auto start = process_start_time(static_cast<unsigned>(child));
    // Exited but not yet collected: gone already, as on Windows.
    siginfo_t info{};
    ::waitid(P_PID, static_cast<id_t>(child), &info, WEXITED | WNOWAIT);
    CHECK(process_gone(static_cast<unsigned>(child), start));
    int status = 0;
    ::waitpid(child, &status, 0);
    CHECK(process_gone(static_cast<unsigned>(child), start));
    CHECK(process_gone(0, std::nullopt));
}

// The slot claim holds this process's real identity: the same process reads it back as its own, and a second live
// process finds it held, never stale (a start time the claim parser rejects would make every claim look stale).
void live_claims_are_kept() {
    Scratch scratch;
    const auto user_data = scratch.path() / "user data";
    const auto self = current_process_identity();
    CHECK(claim_instance(user_data, 2, self).status == ClaimStatus::claimed);
    CHECK(claim_instance(user_data, 2, self).status == ClaimStatus::mine);
    const pid_t other = ::fork();
    if (other == 0) {
        const auto child = current_process_identity();
        ::_exit(claim_instance(user_data, 2, child).status == ClaimStatus::held ? 0 : 1);
    }
    int status = 0;
    ::waitpid(other, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    release_claim(user_data, 2, self);
}

void runner_starts_contains_and_reports() {
    Scratch scratch;
    const auto runner = make_posix_process_runner();
    const fs::path shell = "/bin/sh";
    auto result = runner->run(shell, {L"-c", L"exit 3"}, scratch.path());
    CHECK(result.started);
    CHECK(result.exit_code == 3);
    // A child the launcher could not publish never runs: it is held until then, and ended instead.
    const auto marker = scratch.path() / "ran";
    result = runner->run_monitored(shell, {L"-c", wide_from_utf8("touch '" + marker.string() + "'")}, scratch.path(), {},
                                   [](unsigned) { return false; });
    CHECK(!result.started);
    CHECK(!fs::exists(marker));
    // The published child runs in its working folder, polled while it runs, and its pid is the one announced.
    unsigned announced = 0;
    int polls = 0;
    const auto pid_file = scratch.path() / "pid";
    result = runner->run_monitored(shell, {L"-c", wide_from_utf8("echo $$ > '" + pid_file.string() + "'; sleep 0.3; pwd > cwd")},
                                   scratch.path(), [&] { ++polls; }, [&](unsigned pid) { announced = pid; return true; });
    CHECK(result.started && result.exit_code == 0);
    CHECK(polls > 0);
    CHECK(std::to_string(announced) + "\n" == read(pid_file));
    CHECK(fs::equivalent(path_from_utf8(read(scratch.path() / "cwd").substr(0, read(scratch.path() / "cwd").size() - 1)), scratch.path()));
    // An extra instance's game: only its data home changes.
    runner->set_appdata(scratch.path() / "instance data");
    const auto seen = scratch.path() / "seen";
    const std::string data_home = std::string("$") + kGodotDataHomeVariable;
    const std::string print_data_home = "printf %s \"" + data_home + "\" > '" + seen.string() + "'";
    result = runner->run(shell, {L"-c", wide_from_utf8(print_data_home)}, scratch.path());
    CHECK(read(seen) == (scratch.path() / "instance data").string());
    runner->set_appdata(std::nullopt);
    // A program that does not exist is reported, not started.
    result = runner->run(scratch.path() / "missing", {}, scratch.path());
    CHECK(!result.started);
    CHECK(!result.error.empty());
}

// --launcher <marker>: a stand-in launcher. It starts a long sleep through the runner, prints the sleep's pid, and
// waits for it. The marker is only there so a test can kill this process by name.
int run_as_launcher() {
    const auto runner = make_posix_process_runner();
    const auto announce = [](unsigned pid) {
        const std::string line = std::to_string(pid) + "\n";
        return ::write(STDOUT_FILENO, line.data(), line.size()) == static_cast<ssize_t>(line.size());
    };
    runner->run_monitored("/bin/sleep", {L"60"}, "/", {}, announce);
    return 0;
}

enum class NameKill { sent, no_pkill, failed };

// pkill -TERM -f <pattern>, run directly: through a shell, the shell's own command line would hold the pattern too.
NameKill kill_by_name(const std::string& pattern) {
    std::string owned[] = {"pkill", "-TERM", "-f", pattern};
    char* arguments[] = {owned[0].data(), owned[1].data(), owned[2].data(), owned[3].data(), nullptr};
    pid_t pkill = 0;
    if (::posix_spawnp(&pkill, "pkill", nullptr, nullptr, arguments, environ) != 0) return NameKill::no_pkill;
    int status = 0;
    pid_t reaped = -1;
    do reaped = ::waitpid(pkill, &status, 0);
    while (reaped < 0 && errno == EINTR);
    if (reaped != pkill) return NameKill::failed;
    constexpr int kSpawnedButNotExecuted = 127;
    if (WIFEXITED(status) && WEXITSTATUS(status) == kSpawnedButNotExecuted) return NameKill::no_pkill;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? NameKill::sent : NameKill::failed;
}

// A name-based kill (pkill, killall) ends every process whose command line matches. On macOS that includes the
// death guard, a fork of the launcher with the launcher's own command line: the game must still end with the launcher.
void game_ends_when_the_launcher_is_killed_by_name(const char* program) {
    constexpr int kGuardStartupWaitMs = 300;
    constexpr int kExitPollStepMs = 50;
    constexpr int kExitPollSteps = 100;
    // The trailing "-end" keeps one run's marker from matching another's whose pid it prefixes (1234 and 12345).
    const std::string marker = "eawr-kill-by-name-" + std::to_string(::getpid()) + "-end";
    int out[2] = {-1, -1};
    CHECK(::pipe(out) == 0);
    const pid_t launcher = ::fork();
    if (launcher == 0) {
        ::dup2(out[1], STDOUT_FILENO);
        ::execl(program, program, "--launcher", marker.c_str(), static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::close(out[1]);
    std::string line;
    char c = 0;
    while (::read(out[0], &c, 1) == 1 && c != '\n') line += c;
    ::close(out[0]);
    const pid_t game = static_cast<pid_t>(std::atoi(line.c_str()));
    CHECK(game > 0);
    if (game <= 0) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(kGuardStartupWaitMs));
    const NameKill kill_outcome = kill_by_name(marker);
    if (kill_outcome == NameKill::no_pkill) {
        std::cout << "skipped the kill-by-name case: pkill is not installed\n";
        ::kill(launcher, SIGKILL);
        ::kill(game, SIGKILL);
        ::waitpid(launcher, nullptr, 0);
        return;
    }
    CHECK(kill_outcome == NameKill::sent);
    int status = 0;
    ::waitpid(launcher, &status, 0);
    // The launcher must have died of the kill, not outlived it until its game finished on its own.
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM);
    bool ended = false;
    for (int step = 0; step < kExitPollSteps && !ended; ++step) {
        // process_gone also counts a zombie that a PID 1 without reaping (a container) never collects.
        ended = process_gone(static_cast<unsigned>(game), std::nullopt);
        if (!ended) std::this_thread::sleep_for(std::chrono::milliseconds(kExitPollStepMs));
    }
    CHECK(ended);
    if (!ended) ::kill(game, SIGKILL);
}

void whole_run_starts_the_engine_with_the_front_end() {
    Scratch scratch;
    const auto kit = scratch.path() / "kit";
    const auto engine = kit / "godot" / kGodotExecutableName;
    const auto arguments = scratch.path() / "arguments";
    write(engine, "#!/bin/sh\nfor a in \"$@\"; do printf '%s\\n' \"$a\"; done > '" + arguments.string() + "'\n");
    fs::permissions(engine, fs::perms::owner_all);
    write(kit / "project" / "project.godot", "config_version=5\n");
    Options options;
    options.launcher_dir = kit;
    options.user_data = scratch.path() / "user data";
    options.game_root = make_game(scratch.path() / "Star Wars Empire at War");
    options.no_dialogs = true;
    const auto registry = make_home_registry();
    const auto ui = make_headless_ui();
    const auto runner = make_posix_process_runner();
    Log log(options.user_data / "launcher" / "launcher.log");
    const int code = run_launcher(options, *registry, *ui, *runner, log);
    CHECK(code == kExitOk);
    const auto argv = read(arguments);
    CHECK(argv.find("--path\n" + (kit / "project").string() + "\n") != std::string::npos);
    CHECK(argv.find("--eawr-front-end\n") != std::string::npos);
    // Validation passes on the folder's real path (on macOS, /var is a link to /private/var).
    const std::string real_game_root = fs::weakly_canonical(*options.game_root).string();
    CHECK(argv.find("--eawr-game-root\n" + real_game_root + "\n") != std::string::npos);
    CHECK(argv.find("--eawr-engine-unverified\n") != std::string::npos); // no runtime.json: the engine is not the packaged one
    CHECK(!load_state(options.user_data).game_root.has_value()); // an explicit folder never becomes the saved choice
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--launcher") == 0) return run_as_launcher();
    heartbeat_timeout_and_recovery();
    heartbeat_missing_first_answer();
    dialog_exit_choices();
    watchdog_ignores_stale_request_and_closes_its_child();
    strings_round_trip();
    home_steam_roots_follow_the_clients();
    discovery_reads_the_home_steam_libraries();
#if !defined(__APPLE__)
    case_distinct_steam_libraries_are_kept(); // macOS volumes are case-insensitive by default: the names are one folder
#endif
    extra_instance_seeds_the_folder_its_game_reads();
    non_ascii_paths_reach_the_children();
    process_identity_reads_proc();
    live_claims_are_kept();
    runner_starts_contains_and_reports();
    game_ends_when_the_launcher_is_killed_by_name(argv[0]);
    whole_run_starts_the_engine_with_the_front_end();
    if (g_failures == 0) std::cout << "linux launcher contracts: ok\n";
    return g_failures == 0 ? 0 : 1;
}
