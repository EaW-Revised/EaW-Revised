// The Linux launcher (eawr): the Steam folders under the home folder, discovery through them, /proc process identity,
// the POSIX process runner (with what macOS does differently, posix_os.hpp) and one whole run against a fake engine. Fixtures are empty folders and made-up bytes.
#include "install_discovery.hpp"
#include "instance.hpp"
#include "launch_plan.hpp"
#include "launcher_flow.hpp"
#include "launcher_state.hpp"
#include "linux_heartbeat.hpp"
#include "linux_watchdog.hpp"
#include "posix_os.hpp"
#include "posix_platform.hpp"
#include "wayland_present.hpp"

#include "eawr/mods/steam/library_folders.hpp"

#include <csignal>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iostream>
#include <optional>
#include <sstream>
#include <poll.h>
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
        root_ = fs::canonical(fs::temp_directory_path()) / ("eawr linux caf\xc3\xa9 " + std::to_string(::getpid()) + "-" + std::to_string(counter++));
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

// Linux file names are case-sensitive: /x/SteamLib and /x/steamlib are two libraries, while a link to one is the same. A
// Mac's disk usually ignores case: then they are one.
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
    CHECK(libraries.size() == (fs::equivalent(upper, lower) ? 1u : 2u));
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

// An extra instance's game runs with kDataHomeVariable = instance_appdata_dir: its settings are seeded where Godot reads
// them there (the folder default_user_data_dir names for it).
void extra_instance_seeds_the_folder_its_game_reads() {
    Scratch scratch;
    const auto user_data = scratch.path() / "user data";
    const char* previous = std::getenv(kDataHomeVariable);
    const std::optional<std::string> saved = previous != nullptr ? std::optional<std::string>(previous) : std::nullopt;
    for (const int instance : {2, 8}) {
        ::setenv(kDataHomeVariable, instance_appdata_dir(user_data, instance).c_str(), 1);
        CHECK(instance_viewer_dir(user_data, instance) == default_user_data_dir());
    }
    if (saved) ::setenv(kDataHomeVariable, saved->c_str(), 1); else ::unsetenv(kDataHomeVariable);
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

void mesa_commit_timing_off_only_under_wayland() {
    CHECK(wants_mesa_commit_timing_off("wayland-0", nullptr));
    CHECK(!wants_mesa_commit_timing_off(nullptr, nullptr));        // X11 session
    CHECK(!wants_mesa_commit_timing_off("", nullptr));
    CHECK(!wants_mesa_commit_timing_off("wayland-0", "noshm"));    // the player's value stays
    CHECK(!wants_mesa_commit_timing_off("wayland-0", ""));         // so does an empty one
    CHECK(std::string(kMesaWsiDebugVariable) == "MESA_VK_WSI_DEBUG");
    CHECK(std::string(kMesaWsiNoCommitTiming) == "nowlts");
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
    CHECK(start && !start->empty() && start->find_first_not_of("0123456789") == std::string::npos);
    // Exited but not yet collected: gone already, as on Windows.
    siginfo_t info{};
    ::waitid(P_PID, static_cast<id_t>(child), &info, WEXITED | WNOWAIT);
    CHECK(process_gone(static_cast<unsigned>(child), start));
    int status = 0;
    ::waitpid(child, &status, 0);
    CHECK(process_gone(static_cast<unsigned>(child), start));
    CHECK(own_executable().filename() == "linux_launcher_tests");
    CHECK(process_gone(0, std::nullopt));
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
    // An extra instance's game: only kDataHomeVariable changes.
    runner->set_appdata(scratch.path() / "instance data");
    const auto seen = scratch.path() / "seen";
    result = runner->run(shell, {L"-c", wide_from_utf8("printf %s \"$" + std::string(kDataHomeVariable) + "\" > '" + seen.string() + "'")}, scratch.path());
    CHECK(read(seen) == (scratch.path() / "instance data").string());
    runner->set_appdata(std::nullopt);
    // A program that does not exist is reported, not started.
    result = runner->run(scratch.path() / "missing", {}, scratch.path());
    CHECK(!result.started);
    CHECK(!result.error.empty());
}

// The launch loop's two wake-ups: the child's exit and a change in the request folder.
void watches_wake_the_launch_loop() {
    const auto ready = [](int descriptor, int timeout) {
        pollfd entry{descriptor, POLLIN, 0};
        return ::poll(&entry, 1, timeout) == 1;
    };
    Scratch scratch;
    FolderWatch folder;
    folder.open(scratch.path());
    CHECK(folder.descriptor() >= 0);
    CHECK(!ready(folder.descriptor(), 0));
    write(scratch.path() / "request.tmp", "{}");
    fs::rename(scratch.path() / "request.tmp", scratch.path() / "request.json");
    CHECK(ready(folder.descriptor(), 2000));
    folder.drain();
    CHECK(!ready(folder.descriptor(), 0));
    folder.open(scratch.path() / "missing");
    CHECK(folder.descriptor() < 0);

    int hold[2];
    CHECK(make_pipe(hold));
    const pid_t child = ::fork();
    if (child == 0) {
        ::close(hold[1]);
        char end = 0;
        [[maybe_unused]] const auto got = ::read(hold[0], &end, 1);
        ::_exit(0);
    }
    ::close(hold[0]);
    const int exit_watch = open_exit_watch(child);
    CHECK(exit_watch >= 0);
    CHECK(!ready(exit_watch, 0));
    ::close(hold[1]);
    CHECK(ready(exit_watch, 2000));
    ::close(exit_watch);
    ::waitpid(child, nullptr, 0);
}

// A killed launcher takes its game with it.
void child_ends_with_the_launcher() {
    Scratch scratch;
    const auto pid_file = scratch.path() / "pid";
    const pid_t launcher = ::fork();
    if (launcher == 0) {
        const auto runner = make_posix_process_runner();
        runner->run("/bin/sh", {L"-c", wide_from_utf8("echo $$ > '" + pid_file.string() + ".tmp'; mv '" + pid_file.string() + ".tmp' '"
            + pid_file.string() + "'; exec sleep 60")}, scratch.path());
        ::_exit(0);
    }
    const auto wait_until = [](const std::function<bool()>& done) {
        for (int tries = 0; tries < 200 && !done(); ++tries) ::usleep(25000);
        return done();
    };
    CHECK(wait_until([&] { return fs::exists(pid_file); }));
    const auto game = static_cast<unsigned>(std::strtoul(read(pid_file).c_str(), nullptr, 10));
    const auto start = process_start_time(game);
    CHECK(game != 0 && !process_gone(game, start));
    ::usleep(200000); // the launcher has passed the start and waits for the exit
    ::kill(launcher, SIGKILL);
    ::waitpid(launcher, nullptr, 0);
    CHECK(game == 0 || wait_until([&] { return process_gone(game, start); }));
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
    CHECK(argv.find("--eawr-game-root\n" + options.game_root->string() + "\n") != std::string::npos);
    CHECK(argv.find("--eawr-engine-unverified\n") != std::string::npos); // no runtime.json: the engine is not the packaged one
    CHECK(!load_state(options.user_data).game_root.has_value()); // an explicit folder never becomes the saved choice
}

} // namespace

int main() {
    heartbeat_timeout_and_recovery();
    heartbeat_missing_first_answer();
    dialog_exit_choices();
    watchdog_ignores_stale_request_and_closes_its_child();
    strings_round_trip();
    home_steam_roots_follow_the_clients();
    discovery_reads_the_home_steam_libraries();
    case_distinct_steam_libraries_are_kept();
    extra_instance_seeds_the_folder_its_game_reads();
    non_ascii_paths_reach_the_children();
    mesa_commit_timing_off_only_under_wayland();
    process_identity_reads_proc();
    runner_starts_contains_and_reports();
    watches_wake_the_launch_loop();
    child_ends_with_the_launcher();
    whole_run_starts_the_engine_with_the_front_end();
    if (g_failures == 0) std::cout << "linux launcher contracts: ok\n";
    return g_failures == 0 ? 0 : 1;
}
