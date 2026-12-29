#include "../../support/check.hpp"
#include "journal_append.hpp"
#include "log_path.hpp"

#include <filesystem>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
std::string slurp(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

// #6483: the paths the viewer writes to godot.log (journals, captures, errors) never show the player's account folder.
void log_path_contracts(eawr::testing::Checker& checks) {
    using eawr::presentation::godot_backend::log_path;
    using eawr::presentation::godot_backend::log_text;
    using eawr::presentation::godot_backend::LogFolder;
    const auto same = [&](const std::string& actual, const std::string& expected) {
        checks.check(actual == expected, ("log text '" + actual + "', expected '" + expected + "'").c_str(), std::cerr);
    };
    const std::vector<LogFolder> windows{
        {"user://", "C:/Users/Some Player/AppData/Roaming/Godot/app_userdata/EAWR Viewer"},
        {"<game>/", "D:\\Games\\Some Player\\Star Wars\\"},
        {"<mod Example>/", "D:\\Games\\Some Player\\Star Wars\\corruption\\Mods\\Example"},
        {"<drive>/", "C:\\"}, {"<none>/", ""}};
    const std::vector<LogFolder> linux_folders{
        {"user://", "/home/spieler-m\u00fcller/.local/share/godot/app_userdata/EAWR Viewer"}, {"<game>/", "/srv/games/foc"},
        {"<root>/", "/"}};

    // Inside a known folder: relative to it, either separator, any letter case, the innermost folder.
    same(log_path("C:/Users/Some Player/AppData/Roaming/Godot/app_userdata/EAWR Viewer/logs/gpu-memory-7.jsonl", windows),
        "user://logs/gpu-memory-7.jsonl");
    same(log_path("c:\\users\\SOME player\\AppData\\Roaming\\Godot\\app_userdata\\EAWR Viewer\\saves\\Slot 1.sav", windows),
        "user://saves/Slot 1.sav");
    same(log_path("D:/Games/Some Player/Star Wars/corruption/Data", windows), "<game>/corruption/Data");
    same(log_path("D:/Games/Some Player/Star Wars/corruption/Mods/Example/logo.ico", windows), "<mod Example>/logo.ico");
    same(log_path("D:/Games/Some Player/Star Wars/", windows), "<game>/");
    same(log_path("/home/spieler-m\u00fcller/.local/share/godot/app_userdata/EAWR Viewer/logs/a.jsonl", linux_folders),
        "user://logs/a.jsonl");
    // Outside every known folder, beside one, or climbing out of one: the last name only.
    same(log_path("C:\\Users\\Some Player\\Desktop\\r\u00e9sum\u00e9 \u6218.json.gpu-memory.jsonl", windows), "r\u00e9sum\u00e9 \u6218.json.gpu-memory.jsonl");
    same(log_path("D:/Games/Some Player/Star Wars 2/a.png", windows), "a.png");
    same(log_path("D:/Games/Some Player/Star Wars/../../../Users/Some Player/a.png", windows), "a.png");
    same(log_path("\\\\server\\profiles\\Some Player\\a.png", windows), "a.png");
    same(log_path("/home/spieler-m\u00fcller/a.png", linux_folders), "a.png");
    same(log_path("Users/Some Player/out/a.png", windows), "a.png");
    // A home folder itself is not named; an engine path has no folder to hide.
    same(log_path("C:\\Users\\Some Player\\", windows), "<home>");
    same(log_path("/home/spieler-m\u00fcller", linux_folders), "<home>");
    same(log_path("user://logs/godot.log", windows), "user://logs/godot.log");
    same(log_path("a.png", windows), "a.png");
    same(log_path("", windows), "");

    // Messages: quoted, bracketed, unquoted with words behind, several, and none.
    same(log_text("exists: Access is denied.: \"C:\\Users\\Some Player\\x\\godot.log\"", windows), "exists: Access is denied.: \"godot.log\"");
    same(log_text("filesystem error: cannot remove: Permission denied [/home/spieler-m\u00fcller/x] [/srv/games/foc/y z]", linux_folders),
        "filesystem error: cannot remove: Permission denied [x] [<game>/y z]");
    same(log_text("cannot replace C:/Users/Some Player/eawr settings.cfg: Access is denied.", windows), "cannot replace eawr settings.cfg: Access is denied.");
    same(log_text("MegaFiles.xml is required under 'D:/Games/O'Neil/Data'. Choose the game folder", windows),
        "MegaFiles.xml is required under 'Data'. Choose the game folder");
    same(log_text("cannot copy D:/Games/Some Player/Star Wars/a to C:/Users/Some Player/b", windows), "cannot copy <game>/a to b");
    same(log_text("mount roots=D:/Games/Some Player/Star Wars/corruption/Mods/Example;C:/Users/Some Player/Mods/Two", windows),
        "mount roots=<mod Example>/;Two");
    for (const std::string plain : {"data/xml/a.xml(3): bad value 1/2; and / or", "EAWR-NET-0402: message", "3:/x at http://host/x", ""})
        same(log_text(plain, windows), plain);

    // The folders of the command line. Reading them can throw inside an error handler: the message still comes out, shortened.
    using eawr::presentation::godot_backend::add_argument_log_folders;
    const std::vector<std::string> arguments{"--eawr-game-root", "D:/Some Player/foc", "--eawr-mod-root", "E:/Some Player/One",
        "--eawr-base-root", "D:/Some Player/base", "--eawr-game-root"};
    const std::string message = "cannot read C:/Users/Some Player/data/logs/a: D:/Some Player/foc/b: E:/Some Player/One/c: D:/Some Player/base/d";
    const auto logged = [&](const auto& read, const auto& chain) {
        std::vector<LogFolder> folders{{"user://", "C:/Users/Some Player/data"}};
        try {
            add_argument_log_folders(folders, read, chain);
        } catch (...) {
            checks.check(false, "finding the log folders must not throw", std::cerr);
        }
        return log_text(message, folders);
    };
    const auto read = [&]() -> const std::vector<std::string>& { return arguments; };
    const auto one = [](const std::string& value) { return std::vector<std::string>{value}; };
    same(logged(read, one), "cannot read user://logs/a: <game>/b: <mod One>/c: <base game>/d");
    same(logged([]() -> const std::vector<std::string>& { throw std::runtime_error("profile"); }, one), "cannot read user://logs/a: b: c: d");
    same(logged(read, [](const std::string&) -> std::vector<std::string> { throw std::runtime_error("chain"); }),
        "cannot read user://logs/a: <game>/b: c: d");
}
} // namespace

int main() {
    using eawr::presentation::godot_backend::append_journal;
    eawr::testing::Checker checks;
    const auto check = [&](const bool value, const char* message) { checks.check(value, message, std::cerr); };
    const std::filesystem::path path = "journal_append_contract.jsonl";
    std::filesystem::remove(path);
    {
        // A previous run left lines behind under the same path.
        std::ofstream stale(path, std::ios::binary);
        stale << "stale-1\nstale-2\n";
    }
    bool first = true;
    check(append_journal(path, "a\n", first), "the first write must succeed");
    check(slurp(path) == "a\n", "the first write of a process must replace a previous run's lines");
    check(!first, "a successful first write must clear the flag");
    check(append_journal(path, "b\nc\n", first), "a later write must succeed");
    check(slurp(path) == "a\nb\nc\n", "later writes must append");
    bool second_process = true;
    check(append_journal(path, "z\n", second_process) && slurp(path) == "z\n",
        "a new process (fresh flag) must start the journal again");
    bool refused = true;
    check(!append_journal(std::filesystem::path("no_such_directory_for_journal") / "x.jsonl", "q\n", refused),
        "an unwritable path must report failure");
    check(refused, "a failed open must leave the truncate flag set for the next attempt");
    std::filesystem::remove(path);
    log_path_contracts(checks);
    return checks.finish();
}
