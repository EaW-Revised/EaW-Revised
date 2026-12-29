// Which effects ended an earlier start (docs/behaviour/shader-activation.md, SAC-23..25, SAC-43 and SAC-44).
#include "eawr/platform/effect_attempts.hpp"
#include "../support/check.hpp"
#include "../support/links.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/wait.h>
#endif

namespace {
namespace fs = std::filesystem;
using eawr::platform::EffectAttempts;
eawr::testing::Checker checks;
void check(const bool condition, const std::string_view message) { checks.check(condition, message, std::cerr); }

struct Folder final {
    fs::path path = fs::temp_directory_path() / ("eawr-attempts-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Folder() { fs::create_directories(path); }
    ~Folder() { std::error_code error; fs::remove_all(path, error); }
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;
};
std::string utf8(const fs::path& path) {
    const auto text = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}
std::vector<fs::path> files(const fs::path& folder, const std::string_view ending) {
    std::vector<fs::path> out;
    for (const auto& entry : fs::directory_iterator(folder)) if (entry.path().extension() == ending) out.push_back(entry.path());
    return out;
}
void write(const fs::path& path, const std::string_view text) { std::ofstream(path, std::ios::binary) << text; }
std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

const std::string effect(64, 'a'), other_effect(64, 'b'), package(64, 'c'), other_package(64, 'd');

void a_finished_effect_leaves_nothing() {
    Folder folder;
    const auto key = EffectAttempts::key(effect, package);
    {
        const EffectAttempts attempts(utf8(folder.path / "made"));
        check(attempts.usable() && !attempts.failed(key), "a new folder is made and names nothing");
        const auto marker = attempts.begin(key);
        check(marker && files(folder.path / "made", ".trial").size() == 1, "the marker is there during the work");
    }
    check(files(folder.path / "made", ".trial").empty(), "and gone after it");
    check(!EffectAttempts(utf8(folder.path / "made")).failed(key), "so the next start works on the effect again");
}

// The marker of a process that has ended is the same file without a lock.
void a_lost_marker_refuses_that_effect_only() {
    Folder folder;
    const auto key = EffectAttempts::key(effect, package);
    std::string name;
    {
        const EffectAttempts attempts(utf8(folder.path));
        const auto marker = attempts.begin(key);
        name = files(folder.path, ".trial").at(0).filename().string();
    }
    write(folder.path / name, "");
    for (int start = 0; start < 3; ++start) {
        const EffectAttempts attempts(utf8(folder.path));
        check(attempts.failed(key), "the effect is refused at this start and every later one");
        check(!attempts.failed(EffectAttempts::key(other_effect, package)), "a changed effect is tried again");
        check(!attempts.failed(EffectAttempts::key(effect, other_package)), "and every effect after a translator update");
        check(files(folder.path, ".trial").empty() && files(folder.path, ".failed").size() == 1, "one lasting record takes the marker's place");
    }
}

// SAC-44: versions up to 0.3.16-kit.7 used a folder of another name and marked an effect also while the translator worked.
void what_older_versions_left_is_taken_away() {
    Folder folder;
    const auto old = folder.path / "old";
    const auto key = EffectAttempts::key(effect, package);
    EffectAttempts::discard_old(utf8(old));
    check(!fs::exists(old), "a folder that is not there is not made");
    const auto fill = [&] {
        fs::create_directories(old);
        write(old / ".scan", "");
        write(old / (key + ".failed"), "");
        write(old / (key + "-0123456789abcdef.running"), "");
    };
    fill();
    EffectAttempts::discard_old(utf8(old));
    check(!fs::exists(old), "a folder with our own files only goes");
    fill();
    write(old / "notes.running", "kept");
    write(old / (key + ".notes.failed"), "kept");
    write(old / (key + ".running"), "kept");
    fs::create_directories(old / (std::string(64, 'f') + ".failed"));
    EffectAttempts::discard_old(utf8(old));
    check(read(old / "notes.running") == "kept" && fs::is_directory(old / (std::string(64, 'f') + ".failed"))
        && read(old / (key + ".notes.failed")) == "kept" && read(old / (key + ".running")) == "kept"
        && std::distance(fs::directory_iterator(old), {}) == 4, "anything else stays, and the folder with it");
#ifdef _WIN32
    fill();
    const auto lock = [&](const fs::path& path) { return CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr); };
    HANDLE held = lock(old / (key + "-0123456789abcdef.running"));
    EffectAttempts::discard_old(utf8(old));
    check(files(old, ".running").size() == 3 && !fs::exists(old / (key + ".failed")), "the marker of an older version at work stays");
    CloseHandle(held);
    fill();
    held = lock(old / ".scan");
    const auto before = std::chrono::steady_clock::now();
    EffectAttempts::discard_old(utf8(old));
    check(fs::exists(old / (key + ".failed")) && std::chrono::steady_clock::now() - before < std::chrono::seconds(1), "a folder in use is left alone, without waiting");
    CloseHandle(held);
#endif
}

// SAC-43: a start that is asked to prepare everything again.
void everything_can_be_forgotten() {
    Folder folder;
    const auto key = EffectAttempts::key(effect, package), other = EffectAttempts::key(other_effect, package);
    check(EffectAttempts::forget(utf8(folder.path / "none")) && !fs::exists(folder.path / "none"), "a folder that is not there is empty already");
    write(folder.path / "mine.failed", "kept");
    write(folder.path / (key + ".txt"), "kept");
    const std::vector<std::string> foreign{key + ".notes.failed", key + "-0123456789abcdef.failed", key + ".trial", key + ".notes.trial",
        key + "-0123456789abcdeg.trial", key + "-0123456789abcdef0.trial"};
    for (const auto& name : foreign) write(folder.path / name, "kept");
    fs::create_directories(folder.path / (std::string(64, 'f') + ".failed"));
    const EffectAttempts attempts(utf8(folder.path));
    attempts.remember(key);
    write(folder.path / (other + "-0123456789abcdef.trial"), "");
    const auto working = attempts.begin(other);
    check(EffectAttempts::forget(utf8(folder.path)), "the records can be taken away");
    check(files(folder.path, ".trial").size() == 5, "the marker of a window at work stays");
    for (const auto& name : foreign) check(read(folder.path / name) == "kept", "a name that is only like ours is not ours: " + name);
    const EffectAttempts next(utf8(folder.path));
    check(!next.failed(key) && !next.failed(other), "every effect is tried again");
    check(read(folder.path / "mine.failed") == "kept" && read(folder.path / (key + ".txt")) == "kept"
        && fs::is_directory(folder.path / (std::string(64, 'f') + ".failed")), "nothing else is touched");
}

#ifdef _WIN32
void what_could_not_be_forgotten_is_said() {
    Folder folder;
    const auto key = EffectAttempts::key(effect, package);
    const auto record = folder.path / (key + ".failed");
    write(record, "");
    const HANDLE held = CreateFileW(record.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(!EffectAttempts::forget(utf8(folder.path)) && fs::exists(record), "a record that cannot be deleted");
    CloseHandle(held);
    check(EffectAttempts::forget(utf8(folder.path)) && !fs::exists(record), "goes at the next try");
}
#endif

void a_window_at_work_is_not_a_failure() {
    Folder folder;
    const auto key = EffectAttempts::key(effect, package);
    const EffectAttempts first(utf8(folder.path));
    auto working = first.begin(key);
    check(static_cast<bool>(working), "the first window works on the effect");
    const EffectAttempts second(utf8(folder.path));
    check(second.usable() && !second.failed(key), "a second window sees no failure");
    auto also = second.begin(key);
    check(also && files(folder.path, ".trial").size() == 2, "and marks its own work on the same effect");
    working.reset();
    check(files(folder.path, ".trial").size() == 1, "the first window takes only its own marker away");
    check(!EffectAttempts(utf8(folder.path)).failed(key), "the second one still works");
    also.reset();
    check(!EffectAttempts(utf8(folder.path)).failed(key) && files(folder.path, ".failed").empty(), "both finished: nothing is left");
}

void a_process_that_ends_during_the_work(const std::string& program) {
    Folder folder;
    const auto key = EffectAttempts::key(effect, package);
    std::string command = "\"" + program + "\" --end-during-work \"" + utf8(folder.path) + "\"";
#ifdef _WIN32
    command = "\"" + command + "\""; // the command interpreter takes the outer pair away
#endif
    const int status = std::system(command.c_str());
#ifdef _WIN32
    check(status == 3, "the child exited after marking the effect");
#else
    check(status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 3, "the child exited after marking the effect");
#endif
    check(files(folder.path, ".trial").size() == 1, "the ended process left its marker");
    check(EffectAttempts(utf8(folder.path)).failed(key), "and the next start refuses the effect");
}

// The translator's own process stopped; this one goes on and says so.
void a_remembered_effect_is_refused_from_the_next_start() {
    Folder folder;
    const auto key = EffectAttempts::key(effect, package);
    {
        const EffectAttempts attempts(utf8(folder.path));
        attempts.remember(key);
        attempts.remember(key);
        attempts.remember("../escape");
        check(!attempts.failed(key) && files(folder.path, ".failed").size() == 1, "one lasting record, read by the next start");
    }
    const EffectAttempts next(utf8(folder.path));
    check(next.failed(key) && !next.failed(EffectAttempts::key(other_effect, package)), "the next start refuses that effect only");
}

void trouble_with_the_folder() {
    Folder folder;
    const auto key = EffectAttempts::key(effect, package);
    write(folder.path / "taken", "x");
    const EffectAttempts blocked(utf8(folder.path / "taken"));
    check(!blocked.usable() && !blocked.failed(key) && !blocked.begin(key), "a folder that cannot be made remembers nothing");
    const EffectAttempts none("");
    check(!none.usable() && !none.begin(key), "nor does no folder");
    const EffectAttempts attempts(utf8(folder.path / "open"));
    check(!attempts.begin("../escape") && !attempts.begin(std::string(64, 'A')), "only a key names a marker");
    write(folder.path / "open" / (std::string(63, 'a') + ".failed"), "");
    write(folder.path / "open" / "notes.txt", "kept");
    check(!EffectAttempts(utf8(folder.path / "open")).failed(std::string(63, 'a')) && read(folder.path / "open" / "notes.txt") == "kept", "other files are left alone");
}

void links_are_not_followed() {
    using eawr::testing::is_link;
    using eawr::testing::make_link;
    using eawr::testing::remove_link;
    Folder folder;
    const auto key = EffectAttempts::key(effect, package);
    const auto target = folder.path / "target";
    fs::create_directory(target);
    write(target / "sentinel", "untouched");
    const auto untouched = [&] { return read(target / "sentinel") == "untouched" && std::distance(fs::directory_iterator(target), {}) == 1; };
    if (make_link(target, folder.path / "root", true, "attempts folder")) {
        const EffectAttempts attempts(utf8(folder.path / "root"));
        check(!attempts.usable() && !attempts.begin(key) && untouched(), "a folder that is a link is not used");
        check(!EffectAttempts::forget(utf8(folder.path / "root")) && untouched(), "nor emptied");
        EffectAttempts::discard_old(utf8(folder.path / "root"));
        check(is_link(folder.path / "root") && untouched(), "nor discarded");
        remove_link(folder.path / "root");
    }
    const auto root = folder.path / "own";
    fs::create_directory(root);
    for (const auto* name : {".failed", "-0123456789abcdef.trial", "-0123456789abcdef.running"}) {
        const auto position = root / (key + name);
        if (!make_link(target / "sentinel", position, false, name)) continue;
        check(!EffectAttempts(utf8(root)).failed(key) && is_link(position) && untouched(), "a record or marker that is a link says nothing and stays");
        check(EffectAttempts::forget(utf8(root)) && is_link(position) && untouched(), "also when everything else is forgotten");
        EffectAttempts::discard_old(utf8(root));
        check(is_link(position) && untouched(), "or an old folder is discarded");
        remove_link(position);
    }
    std::error_code error;
    fs::remove(root / ".scan", error);
    if (make_link(target / "sentinel", root / ".scan", false, "scan lock")) {
        check(!EffectAttempts(utf8(root)).usable() && untouched(), "a lock that is a link is not opened");
        remove_link(root / ".scan");
    }
}
} // namespace

int main(const int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--end-during-work") {
        const EffectAttempts attempts(argv[2]);
        const auto marker = attempts.begin(EffectAttempts::key(effect, package));
        std::_Exit(marker ? 3 : 4); // no destructor runs, as in a crash
    }
    a_finished_effect_leaves_nothing();
    a_lost_marker_refuses_that_effect_only();
    what_older_versions_left_is_taken_away();
    everything_can_be_forgotten();
#ifdef _WIN32
    what_could_not_be_forgotten_is_said();
#endif
    a_window_at_work_is_not_a_failure();
    a_process_that_ends_during_the_work(argv[0]);
    a_remembered_effect_is_refused_from_the_next_start();
    trouble_with_the_folder();
    links_are_not_followed();
    return checks.finish();
}
