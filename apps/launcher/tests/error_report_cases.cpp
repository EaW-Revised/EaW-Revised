// The text, the choices and the report zip behind the launcher's error dialogs, on every system the launcher runs on
// (linked into launcher_tests and linux_launcher_tests). The dialogs themselves: launcher_ui_smoke.py.
#include "error_report.hpp"
#include "launcher_flow.hpp"

#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>

using namespace eawr::launcher;

namespace {

int failures = 0;

#define CHECK(condition)                                                                       \
    do {                                                                                       \
        if (!(condition)) {                                                                    \
            ++failures;                                                                        \
            std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK failed: " #condition "\n";    \
        }                                                                                      \
    } while (false)

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

void write(const fs::path& file, const std::string& text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

std::string read(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

class FakeDesktop final : public Desktop {
public:
    std::vector<fs::path> revealed, opened;
    std::string copied;
    fs::path desktop;
    bool works = true;
    bool reveal(const fs::path& file) override { revealed.push_back(file); return works; }
    bool open(const fs::path& file) override { opened.push_back(file); return works; }
    bool copy(const std::string& text) override { copied = text; return works; }
    fs::path folder() override { return desktop; }
};

struct Fixture {
    fs::path root;
    ErrorInputs inputs;
    explicit Fixture(const fs::path& scratch, const char* name) : root(scratch / name) {
        write(root / "user" / "launcher" / "launcher.log", "2026-01-01T00:00:00Z launcher started\n2026-01-01T00:00:01Z error: stopped\n");
        write(root / "kit" / "launcher" / "project.godot", "[application]\nconfig/name=\"x\"\nconfig/version=\"9.8.7\"\n");
        fs::create_directories(root / "desk top");
        inputs.title = "Title";
        inputs.problem = "The game stopped right after starting (exit code 3221225477).";
        inputs.launcher_dir = root / "kit";
        inputs.launcher_log = root / "user" / "launcher" / "launcher.log";
        inputs.game_log = root / "user" / "logs" / "godot.log";
        inputs.stopped = StoppedProgram{"game", 3221225477u, 1.0};
    }
    void game_log(int lines) const {
        std::string text;
        for (int line = 1; line <= lines; ++line) text += "game line " + std::to_string(line) + ".\r\n";
        write(inputs.game_log, text);
    }
};

void exit_codes_in_words() {
    CHECK(windows_exit_meaning(3221225477u, "game") == "Windows code 0xC0000005 (access violation): the game crashed. It used memory it had no access to.");
    CHECK(has(windows_exit_meaning(3221226505u, "mod manager"), "0xC0000409 (internal check failed): the mod manager crashed."));
    CHECK(windows_exit_meaning(0xC0001234u, "game") == "Windows code 0xC0001234: the game crashed.");
    CHECK(windows_exit_meaning(1, "game").empty() && windows_exit_meaning(9, "game").empty());
    CHECK(has(posix_exit_meaning(139, "game"), "Signal 11 (access violation): the game crashed."));
    CHECK(has(posix_exit_meaning(137, "game"), "no memory left"));
    CHECK(posix_exit_meaning(1, "game").empty() && posix_exit_meaning(0, "game").empty());
}

void secrets_never_leave() {
    CHECK(without_secrets("--eawr-watchdog-token 0123abcd next") == "--eawr-watchdog-token <removed> next");
    CHECK(without_secrets("{\"access_token\": \"abc\", \"a\": 1}") == "{\"access_token\": \"<removed>\", \"a\": 1}");
    CHECK(without_secrets("Authorization: Bearer abcdefghijk\nnext") == "Authorization: Bearer <removed>\nnext");
    CHECK(without_secrets("password=secret1") == "password=<removed>");
    CHECK(without_secrets("url ghp_abcdef123 end") == "url <removed> end");
    CHECK(without_secrets("a Token=\nnext line") == "a Token=\nnext line");
    // Ordinary text and folder names stay as they are.
    for (const char* plain : {"Unexpected token in line 4", "C:\\Mods\\Secret Weapons of War\\Data", "no secrets here", "token", ""})
        CHECK(without_secrets(plain) == plain);
}

void long_log_word() {
    // Keep this smaller than a full report so a quadratic regression fails in seconds.
    std::string option = "--";
    for (int i = 0; i < 30000; ++i) option += "token";
    const std::string log = option + " private,token in prose";
    const auto start = std::chrono::steady_clock::now();
    const auto cleaned = without_secrets(log);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
    CHECK(cleaned == option + " <removed>,token in prose");
}

void the_home_folder_never_leaves(const fs::path& scratch) {
    const User windows{path_from_utf8("C:\\Users\\Jane Doe"), {}, {}};
    CHECK(without_user("at C:\\Users\\Jane Doe\\AppData\\x.log.", windows) == "at <home>\\AppData\\x.log.");
    CHECK(without_user("c:/users/JANE DOE/AppData", windows) == "<home>/AppData");
    CHECK(without_user("{\"log\": \"C:\\\\Users\\\\Jane Doe\\\\x.log\"}", windows) == "{\"log\": \"<home>\\\\x.log\"}");
    CHECK(without_user("cut off at C:\\Users\\Jane D", windows) == "cut off at <home>");
    CHECK(without_user("C:\\Users\\Public\\x and C:\\Users\\", windows) == "C:\\Users\\Public\\x and C:\\Users\\");
    CHECK(without_user("/home/jane/.local /home/jane", User{path_from_utf8("/home/jane/"), {}, {}}) == "<home>/.local <home>");
    for (const char* none : {"", "/", "C:\\"}) CHECK(without_user("C:\\Games / x", User{path_from_utf8(none), {}, {}}) == "C:\\Games / x");

    // The details, both logs and the crash report; the files themselves lie under the home folder, as they do for a player.
    Fixture f(scratch, "Jane Doe");
    f.inputs.user.home = f.root;
    const std::string home = path_to_utf8(f.root);
    const fs::path logs = f.inputs.game_log.parent_path();
    f.inputs.problem = "The folder " + home + " cannot be used.";
    write(f.inputs.launcher_log, "launcher line " + home + "/a\n");
    write(f.inputs.game_log, std::string(404 - home.size(), 'x') + home + "/b\ngame line " + home + "/b\n");   // cut after "Jane" if it were cut first
    write(logs / "crash-report.txt", "report line " + home + "/c\r\n");
    const ErrorReport report = make_error_report(f.inputs);
    CHECK(!has(report.details, "Jane") && has(report.details, "Problem: The folder <home> cannot be used."));
    CHECK(has(report.details, "Launcher log: <home>") && has(report.details, "Game log: <home>") && has(report.details, "Crash file: <home>"));
    CHECK(has(report.details, "launcher line <home>/a") && has(report.details, "game line <home>/b"));
    FakeDesktop desktop;
    desktop.desktop = f.root / "desk top";
    CHECK(has(run_error_action(ErrorAction::copy_details, report, desktop), "Copied") && !has(desktop.copied, "Jane"));
    CHECK(has(run_error_action(ErrorAction::save_zip, report, desktop), "Saved " + home));   // the player still sees the real path
    std::size_t zips = 0;
    for (const auto& entry : fs::directory_iterator(desktop.desktop)) {
        ++zips;
        const std::string zip = read(entry.path());
        CHECK(!has(zip, "Jane"));
        for (const char* line : {"launcher line <home>/a", "game line <home>/b", "report line <home>/c"}) CHECK(has(zip, line));
    }
    CHECK(zips == 1);
    CHECK(has(error_choices(report)[2].note, home));
}

void a_crash_names_its_files(const fs::path& scratch) {
    const Fixture f(scratch, "crash");
    f.game_log(50);
    const fs::path logs = f.inputs.game_log.parent_path();
    write(logs / "crash-0.3.16-0x1-0x2.dmp", std::string("MDMP\0data", 9));
    write(logs / "crash-report.txt", "EAWR crash report\r\nBuild: x\r\ntoken=abc\r\n");
    write(logs / "crash-0.3.1-old.dmp", "old");
    fs::last_write_time(logs / "crash-0.3.1-old.dmp", fs::file_time_type::clock::now() - std::chrono::hours(1));
    write(logs / "other.dmp", "not ours");
    const ErrorReport report = make_error_report(f.inputs);
    CHECK(report.crash_files.size() == 2);
#ifdef _WIN32
    CHECK(has(report.meaning, "access violation") && has(report.meaning, "The game log shows what it did last."));
#endif
    CHECK(has(report.details, "Exit code: 3221225477 (0xC0000005)"));
    CHECK(has(report.details, "Game version: ") && has(report.details, "Revised Launcher version: 9.8.7"));
    CHECK(has(report.details, path_to_utf8(f.inputs.launcher_log)) && has(report.details, path_to_utf8(f.inputs.game_log)));
    CHECK(has(report.details, "game line 21.\n") && has(report.details, "game line 50.\n") && !has(report.details, "game line 20."));
    CHECK(has(report.details, "launcher started"));

    const std::string dialog = report_text(report, true);
    CHECK(has(dialog, report.problem) && has(dialog, "What to send us") && !has(dialog, path_to_utf8(f.inputs.launcher_log)));
    const std::string plain = report_text(report, false);
    CHECK(has(plain, "Details are in " + path_to_utf8(f.inputs.launcher_log)) && has(plain, "Game log: " + path_to_utf8(f.inputs.game_log)));

    FakeDesktop desktop;
    desktop.desktop = f.root / "desk top";
    const std::string first = run_error_action(ErrorAction::save_zip, report, desktop);
    const std::string second = run_error_action(ErrorAction::save_zip, report, desktop);
    CHECK(has(first, "Saved ") && has(first, "EAWR-report-") && first != second);   // never replaces a file
    std::size_t zips = 0;
    for (const auto& entry : fs::directory_iterator(desktop.desktop)) {
        ++zips;
        CHECK(entry.path().extension() == ".zip");
        const std::string zip = read(entry.path());
        CHECK(zip.starts_with("PK\x03\x04") && zip.substr(zip.size() - 22, 4) == "PK\x05\x06");
        CHECK(zip[zip.size() - 12] == 5);   // details, two logs, report and dump
        for (const char* name : {"error-details.txt", "launcher.log", "godot.log", "crash-report.txt", "crash-0.3.16-0x1-0x2.dmp"}) CHECK(has(zip, name));
        CHECK(has(zip, std::string("MDMP\0data", 9)) && has(zip, "token=<removed>") && !has(zip, "crash-0.3.1-old.dmp"));
    }
    CHECK(zips == 2);
}

void an_old_game_log_is_not_this_start(const fs::path& scratch) {
    const Fixture f(scratch, "old");
    f.game_log(3);
    fs::last_write_time(f.inputs.game_log, fs::file_time_type::clock::now() - std::chrono::hours(1));
    const ErrorReport report = make_error_report(f.inputs);
    CHECK(has(report.details, "not written by this start") && !has(report.details, "game line"));
#ifdef _WIN32
    CHECK(has(report.meaning, "It wrote no game log this time."));
#endif
}

void the_short_home_folder_never_leaves(const fs::path& scratch) {
    const User user{path_from_utf8("C:\\Users\\Jane Doe"), path_from_utf8("C:\\Users\\JANEDO~1"), {}};
    CHECK(without_user("C:\\Users\\JANEDO~1\\AppData and c:/users/janedo~1/x", user) == "<home>\\AppData and <home>/x");
    CHECK(without_user("\"C:\\\\Users\\\\JANEDO~1\\\\x\" C:\\Users\\Jane Doe\\y", user) == "\"<home>\\\\x\" <home>\\y");
    CHECK(without_user("cut off at C:\\Users\\JANEDO", user) == "cut off at <home>");

    Fixture f(scratch, "short");
    f.inputs.user = user;
    f.inputs.problem = "C:\\Users\\JANEDO~1\\a is missing.";
    write(f.inputs.launcher_log, "launcher line C:\\Users\\JANEDO~1\\b\n");
    write(f.inputs.game_log, "game line C:/Users/JANEDO~1/c\n");
    const ErrorReport report = make_error_report(f.inputs);
    CHECK(has(report.details, "Problem: <home>\\a is missing.") && has(report.details, "launcher line <home>\\b") && has(report.details, "game line <home>/c"));
    const auto zip = save_report_zip(report, f.root / "desk top");
    CHECK(zip && !has(read(*zip), "JANEDO"));
}

void the_user_name_never_leaves(const fs::path& scratch) {
    const User user{path_from_utf8("C:\\Users\\jane"), {}, "Jane"};
    CHECK(without_user("user=JANE, jane's PC, D:\\Jane\\Mods, Jane_old, DESKTOP\\jane", user) == "user=<user>, <user>'s PC, D:\\<user>\\Mods, <user>_old, DESKTOP\\<user>");
    CHECK(without_user("C:\\Users\\Jane\\x", user) == "<home>\\x");
    for (const char* other : {"Janet and Mary-Ann2 janes", "Jane2", "\xC3\xA9jane", ""}) CHECK(without_user(other, user) == other);   // inside a longer word
    CHECK(without_user("a b", User{{}, {}, "a"}) == "a b" && without_user("a b", User{}) == "a b");
    CHECK(without_user("at home, removed", User{{}, {}, "home"}) == "at <user>, removed");

    Fixture f(scratch, "name");
    f.inputs.user.name = "game";   // the hardest name: our own words stay
    f.inputs.problem = "D:\\Game\\x is missing.";
    write(f.inputs.launcher_log, "launcher line for GAME\n");
    write(f.inputs.game_log, "last line for game\n");
    write(f.inputs.game_log.parent_path() / "crash-report.txt", "report line for Game\r\n");
    const ErrorReport report = make_error_report(f.inputs);
    CHECK(has(report.details, "\nGame version: ") && has(report.details, "Problem: D:\\<user>\\x is missing."));
    CHECK(has(report.details, "launcher line for <user>\n") && has(report.details, "last line for <user>\n"));
    const auto zip = save_report_zip(report, f.root / "desk top");
    CHECK(zip && has(read(*zip), "launcher line for <user>") && has(read(*zip), "last line for <user>") && has(read(*zip), "report line for <user>"));
}

// "EAWR could not start the game": nothing ran, so even a log from a moment ago is another start's.
void a_game_that_never_ran_has_no_log(const fs::path& scratch) {
    Fixture f(scratch, "never ran");
    f.game_log(3);
    f.inputs.stopped.reset();
    std::string launcher;
    for (int line = 1; line <= 30; ++line) launcher += "launcher line " + std::to_string(line) + ".\n";
    write(f.inputs.launcher_log, launcher);
    const ErrorReport report = make_error_report(f.inputs);
    CHECK(has(report.details, "not written by this start") && !has(report.details, "game line") && !has(report.details, "Last lines of the game log"));
    CHECK(has(report.details, "launcher line 1.\n") && has(report.details, "launcher line 30.\n"));   // not cut short for the game's
}

// The engine's own lines from a player's PC without a usable driver (game#11336).
constexpr const char* kNoGraphicsLog = "ERROR: D3D12CreateDevice failed with error 0x887a0004.\n"
    "ERROR: Condition \"err != OK\" is true. Returning: ERR_CANT_CREATE\n"
    "ERROR: Failed to initialize driver for device.\n"
    "WARNING: Your video card drivers seem not to support Direct3D 12 or Vulkan, switching to OpenGL 3.\n"
    "WARNING: Your video card drivers are known to have low quality OpenGL 3.3 support, switching to ANGLE.\n"
    "ERROR: Error initializing GLAD.\n";

void a_graphics_failure_says_what_to_do(const fs::path& scratch) {
    const std::string windows = "Your graphics card or driver could not start the game's graphics (it needs Vulkan or Direct3D 12). Update the "
        "graphics driver from your GPU maker's website (NVIDIA, AMD or Intel), not only through Windows Update. On a remote desktop or virtual "
        "machine the game cannot start.";
    CHECK(graphics_start_hint(kNoGraphicsLog, true) == windows);
    for (const char* sign : {"ERROR: Error initializing GLAD.", "Vulkan, switching to OpenGL 3."})
        CHECK(graphics_start_hint(sign, true) == windows);
    CHECK(!graphics_start_hint(kNoGraphicsLog, false).empty() && !has(graphics_start_hint(kNoGraphicsLog, false), "Windows"));
    // Direct3D 12 failed, Vulkan took over and the game ran: a later failure has another cause.
    CHECK(graphics_start_hint("ERROR: D3D12CreateDevice failed with error 0x887a0004.\n"
        "WARNING: Your video card drivers seem not to support Direct3D 12, switching to Vulkan.\n", true).empty());
    CHECK(graphics_start_hint("Godot Engine v4.7.2\nD3D12 12_0 - Forward+ - Using Device #0\n", true).empty());

    Fixture f(scratch, "graphics");
    write(f.inputs.game_log, kNoGraphicsLog);
    ErrorReport report = make_error_report(f.inputs);
    CHECK(!report.hint.empty() && has(report_text(report, true), report.hint) && has(report_text(report, false), report.hint));
    CHECK(has(report.details, "Likely cause: " + report.hint));
    f.inputs.stopped->exit_code = 1;   // any failure, not only a crash
    CHECK(!make_error_report(f.inputs).hint.empty());
    f.inputs.stopped->exit_code = 0;
    CHECK(make_error_report(f.inputs).hint.empty());
    f.inputs.stopped->exit_code = 3221225477u;   // another start's log says nothing about this one
    fs::last_write_time(f.inputs.game_log, fs::file_time_type::clock::now() - std::chrono::hours(1));
    CHECK(make_error_report(f.inputs).hint.empty());
    f.game_log(5);
    CHECK(make_error_report(f.inputs).hint.empty());
}

void choices_follow_the_files(const fs::path& scratch) {
    Fixture f(scratch, "choices");
    const auto labels = [&] {
        std::string text;
        for (const auto& choice : error_choices(make_error_report(f.inputs))) text += choice.label + "|";
        return text;
    };
    CHECK(labels() == "Save a report zip|Copy details|Open log folder|Open launcher.log|");
    f.game_log(1);
    CHECK(labels() == "Save a report zip|Copy details|Open log folder|Open game log|Open launcher.log|");
    f.inputs.launcher_log.clear();   // no user data folder: nothing to offer
    CHECK(labels().empty());
}

void actions_say_what_happened(const fs::path& scratch) {
    const Fixture f(scratch, "actions");
    f.game_log(1);
    ErrorReport report = make_error_report(f.inputs);
    FakeDesktop desktop;
    CHECK(has(run_error_action(ErrorAction::copy_details, report, desktop), "Copied") && desktop.copied == report.details);
    CHECK(has(run_error_action(ErrorAction::open_folder, report, desktop), "Opened the folder"));
    CHECK(desktop.revealed.size() == 1 && desktop.revealed[0] == f.inputs.game_log);
    CHECK(has(run_error_action(ErrorAction::open_game_log, report, desktop), "Opened "));
    CHECK(has(run_error_action(ErrorAction::open_launcher_log, report, desktop), "Opened "));
    CHECK(desktop.opened.size() == 2 && desktop.opened[0] == f.inputs.game_log && desktop.opened[1] == f.inputs.launcher_log);
    desktop.works = false;
    for (const ErrorAction action : {ErrorAction::copy_details, ErrorAction::open_folder, ErrorAction::open_game_log})
        CHECK(has(run_error_action(action, report, desktop), "could not be"));
    // No desktop folder: the zip goes beside the launcher's log.
    CHECK(has(run_error_action(ErrorAction::save_zip, report, desktop), path_to_utf8(f.inputs.launcher_log.parent_path())));
    report.report_folder = f.root / "desk top";
    CHECK(has(run_error_action(ErrorAction::save_zip, report, desktop), path_to_utf8(report.report_folder)));
}

} // namespace

int error_report_failures(const fs::path& scratch) {
    CHECK(crc32_of("123456789") == 0xCBF43926u);
    exit_codes_in_words();
    secrets_never_leave();
    long_log_word();
    the_home_folder_never_leaves(scratch);
    the_short_home_folder_never_leaves(scratch);
    the_user_name_never_leaves(scratch);
    a_crash_names_its_files(scratch);
    an_old_game_log_is_not_this_start(scratch);
    a_game_that_never_ran_has_no_log(scratch);
    a_graphics_failure_says_what_to_do(scratch);
    choices_follow_the_files(scratch);
    actions_say_what_happened(scratch);
    return failures;
}
