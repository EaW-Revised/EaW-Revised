#include "eawr/platform/log_cleanup.hpp"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <system_error>
#include <vector>

namespace {
namespace fs = std::filesystem;
using Clock = fs::file_time_type::clock;

constexpr auto day = std::chrono::hours(24);

bool check(const bool ok, const std::string& what) {
    if (!ok) std::cerr << "FAILED: " << what << '\n';
    return ok;
}

fs::path make(const fs::path& file, const fs::file_time_type now, const std::chrono::hours age) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << "data";
    fs::last_write_time(file, now - age);
    return file;
}

// A directory link: a junction on Windows (no privilege needed), a symlink elsewhere.
bool link_directory(const fs::path& link, const fs::path& target) {
    fs::create_directories(link.parent_path());
#ifdef _WIN32
    const auto command = L"cmd.exe /d /c mklink /J \"" + link.wstring() + L"\" \"" + target.wstring() + L"\" > nul";
    return _wsystem(command.c_str()) == 0;
#else
    std::error_code error;
    fs::create_directory_symlink(target, link, error);
    return !error;
#endif
}

eawr::platform::LogCleanupRequest request_for(const fs::path& user, const fs::file_time_type now) {
    eawr::platform::LogCleanupRequest request;
    request.user_data = user;
    request.current_log = user / "logs" / "godot.log";
    request.process_id = 4242;
    request.now = now;
    return request;
}

bool names_and_ages(const fs::path& base) {
    const auto now = Clock::now();
    const auto user = base / "names" / "Godot" / "app_userdata" / "EAWR Viewer";
    const auto logs = user / "logs";
    const auto instance = user / "instances" / "2";
    const auto instance_logs = instance / "appdata" / "Godot" / "app_userdata" / "EAWR Viewer" / "logs";
    const std::vector<fs::path> removed{
        make(logs / "godot2026-12-01T22.12.22.log", now, 8 * day),
        make(logs / "gpu-memory-17.jsonl", now, 8 * day),
        make(logs / "texture-census-17.jsonl", now, 8 * day),
        make(logs / "crash-1.0.0+abc-0x1dd2f-0xa1.dmp", now, 8 * day),
        make(logs / "crash-report.txt", now, 8 * day),
        make(logs / "exit-hang-1.0.0+abc-0x1f.dmp", now, 8 * day),
        make(logs / "exit-hang-1.0.0+abc-0x1f.txt", now, 8 * day),
        make(logs / "degradation-summary.json", now, 8 * day),
        make(user / "launcher" / "launcher.log", now, 8 * day),
        make(user / "launcher" / "front-end-report.json.gpu-memory.jsonl", now, 8 * day),
        make(instance / "launcher" / "launcher.log", now, 8 * day),
        make(instance_logs / "godot.log", now, 8 * day),
        make(instance_logs / "gpu-memory-17.jsonl", now, 8 * day),
    };
    const std::vector<fs::path> kept{
        // Young enough.
        make(logs / "gpu-memory-18.jsonl", now, 6 * day),
        make(logs / "godot2026-12-08T22.12.22.log", now, 7 * day),
        // This session's own files, however old they look.
        make(logs / "godot.log", now, 30 * day),
        make(logs / "gpu-memory-4242.jsonl", now, 30 * day),
        make(logs / "texture-census-4242.jsonl", now, 30 * day),
        // Replays and their companions, saves, profiles, settings.
        make(logs / "eawr-live-failure-1-pid2-usec3-tick4.eawr-replay", now, 30 * day),
        make(logs / "eawr-live-failure-1-pid2-usec3-tick4.eawr-replay.failure.json", now, 30 * day),
        make(logs / "eawr-live-failure-1-pid2-usec3-tick4.eawr-replay.connection-loss.json", now, 30 * day),
        make(user / "saves" / "godot.log", now, 30 * day),
        make(user / "replays" / "crash-report.txt", now, 30 * day),
        make(user / "eawr-profile.cfg", now, 30 * day),
        make(user / "eawr-settings.cfg", now, 30 * day),
        make(user / "console_history.txt", now, 30 * day),
        make(user / "launcher" / "launcher.json", now, 30 * day),
        make(user / "launcher" / "front-end-report.json", now, 30 * day),
        // Names that are close to ours but are not.
        make(logs / "notes.log", now, 30 * day),
        make(logs / "godot-mine.log", now, 30 * day),
        make(logs / "gpu-memory-mine.jsonl", now, 30 * day),
        make(logs / "crash-mine.dmp", now, 30 * day),
        // No recursion, and no instance folder that is not a number.
        make(logs / "older" / "godot2026-12-01T22.12.22.log", now, 30 * day),
        make(user / "instances" / "mine" / "launcher" / "launcher.log", now, 30 * day),
    };
    const auto report = eawr::platform::remove_old_logs(request_for(user, now));
    bool ok = check(report.failed == 0, "no failures: " + report.first_failure);
    ok = check(report.removed == removed.size() && report.removed_bytes == 4 * removed.size(), "removed count and bytes") && ok;
    for (const auto& file : removed) ok = check(!fs::exists(file), "removed " + file.filename().string()) && ok;
    for (const auto& file : kept) ok = check(fs::exists(file), "kept " + file.filename().string()) && ok;
    return ok;
}

bool links(const fs::path& base) {
    const auto now = Clock::now();
    const auto user = base / "links" / "user";
    const auto outside = base / "links" / "outside";
    const auto in_logs = make(outside / "gpu-memory-1.jsonl", now, 30 * day);
    const auto in_launcher = make(outside / "launcher.log", now, 30 * day);
    const auto in_instance = make(outside / "launcher" / "launcher.log", now, 30 * day);
    if (!check(link_directory(user / "logs", outside) && link_directory(user / "launcher", outside)
                   && link_directory(user / "instances" / "3", outside),
               "create directory links"))
        return false;
    const auto report = eawr::platform::remove_old_logs(request_for(user, now));
    bool ok = check(report.removed == 0 && fs::exists(in_logs) && fs::exists(in_launcher) && fs::exists(in_instance),
                    "linked folders are not followed");
    fs::remove(user / "logs");
    fs::remove(user / "launcher");
    fs::remove(user / "instances" / "3");
    // A file link with our name: neither it nor its target goes. Windows may refuse to create one without privilege.
    fs::create_directories(user / "logs");
    std::error_code error;
    fs::create_symlink(fs::absolute(in_logs), user / "logs" / "gpu-memory-9.jsonl", error);
    if (!error) {
        const auto second = eawr::platform::remove_old_logs(request_for(user, now));
        ok = check(second.removed == 0 && fs::exists(in_logs) && fs::is_symlink(user / "logs" / "gpu-memory-9.jsonl"),
                   "a linked file stays")
            && ok;
    }
    return ok;
}

bool failures(const fs::path& base) {
    const auto now = Clock::now();
    const auto user = base / "failures" / "user";
    bool ok = check(eawr::platform::remove_old_logs(request_for(user, now)).failed == 0, "a missing folder is not a failure");
    ok = check(eawr::platform::remove_old_logs(request_for({}, now)).removed == 0, "no user folder, nothing to do") && ok;
#ifdef _WIN32
    // An open file cannot be removed on Windows: counted once, and the others still go.
    const auto held = make(user / "logs" / "gpu-memory-1.jsonl", now, 30 * day);
    const auto free = make(user / "logs" / "gpu-memory-2.jsonl", now, 30 * day);
    const std::ifstream holder(held, std::ios::binary);
    const auto report = eawr::platform::remove_old_logs(request_for(user, now));
    ok = check(report.failed == 1 && !report.first_failure.empty() && report.removed == 1 && fs::exists(held) && !fs::exists(free),
               "a held file is reported and does not stop the rest")
        && ok;
#endif
    return ok;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    // A fresh folder per run, so an earlier run's leftovers cannot decide the outcome.
    const auto base = fs::absolute(fs::path(argv[1]) / std::to_string(static_cast<long long>(Clock::now().time_since_epoch().count())));
    const bool a = names_and_ages(base);
    const bool b = links(base);
    const bool c = failures(base);
    std::error_code ignored;
    if (a && b && c) fs::remove_all(base, ignored);
    return a && b && c ? 0 : 1;
}
