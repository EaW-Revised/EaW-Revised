#include "eawr/platform/log_cleanup.hpp"

#include <algorithm>
#include <chrono>
#include <string_view>
#include <system_error>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace eawr::platform {
namespace {
namespace fs = std::filesystem;

constexpr auto kept_age = std::chrono::hours(24 * 7);

enum class Folder { logs, launcher };

// A link, junction or other redirection: never followed, never removed. Unknown counts as redirected.
bool redirected(const fs::path& path) {
    std::error_code error;
    if (fs::is_symlink(fs::symlink_status(path, error)) || error) return true;
#ifdef _WIN32
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return true;
#endif
    return false;
}

bool plain_directory(const fs::path& path) {
    std::error_code error;
    return !redirected(path) && fs::is_directory(fs::symlink_status(path, error)) && !error;
}

// `root`/<each part>, only when every part is a real directory; empty otherwise. `root` itself is the application's own.
fs::path descend(fs::path root, const std::vector<fs::path>& parts) {
    for (const auto& part : parts) {
        root /= part;
        if (!plain_directory(root)) return {};
    }
    return root;
}

// Our file names are ASCII; any other name is not ours.
std::string ascii_name(const fs::path& path) {
    std::string name;
    const fs::path filename = path.filename(); // keep it alive: native() returns a reference into it
    for (const auto c : filename.native()) {
        if (c < 32 || c > 126) return {};
        name.push_back(static_cast<char>(c));
    }
    return name;
}

bool digits(const std::string_view text) {
    return !text.empty() && std::all_of(text.begin(), text.end(), [](const char c) { return c >= '0' && c <= '9'; });
}

bool hex_number(const std::string_view text) {
    return text.size() > 2 && text.starts_with("0x") && std::all_of(text.begin() + 2, text.end(), [](const char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

// The middle of `name` between `prefix` and `suffix`, empty when the name is not of that shape.
std::string_view between(const std::string_view name, const std::string_view prefix, const std::string_view suffix) {
    if (name.size() <= prefix.size() + suffix.size() || !name.starts_with(prefix) || !name.ends_with(suffix)) return {};
    return name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
}

// Godot's rotated log: godot<YYYY-MM-DDTHH.MM.SS>.log.
bool rotated_log(const std::string_view name) {
    constexpr std::string_view shape = "0000-00-00T00.00.00";
    const auto stamp = between(name, "godot", ".log");
    if (stamp.size() != shape.size()) return false;
    for (std::size_t i = 0; i < shape.size(); ++i) {
        const bool digit = stamp[i] >= '0' && stamp[i] <= '9';
        if (shape[i] == '0' ? !digit : stamp[i] != shape[i]) return false;
    }
    return true;
}

// <prefix><build>-0x<time or pid>[-0x<pid>]: the crash handler's dump and exit-hang names. `numbers` trailing hex parts.
bool numbered_report(std::string_view stem, const int numbers) {
    for (int i = 0; i < numbers; ++i) {
        const auto dash = stem.rfind('-');
        if (dash == std::string_view::npos || !hex_number(stem.substr(dash + 1))) return false;
        stem = stem.substr(0, dash);
    }
    return !stem.empty();
}

bool ours(const std::string_view name, const Folder folder, const std::uint64_t process_id) {
    if (folder == Folder::launcher)
        return name == "launcher.log" || name == "front-end-report.json.gpu-memory.jsonl"
            || name == "front-end-report.json.texture-census.jsonl";
    for (const std::string_view prefix : {"gpu-memory-", "texture-census-"}) {
        const auto pid = between(name, prefix, ".jsonl");
        if (digits(pid)) return pid != std::to_string(process_id);
    }
    return name == "godot.log" || name == "crash-report.txt" || name == "degradation-summary.json" || rotated_log(name)
        || numbered_report(between(name, "crash-", ".dmp"), 2) || numbered_report(between(name, "exit-hang-", ".dmp"), 1)
        || numbered_report(between(name, "exit-hang-", ".txt"), 1);
}

void fail(LogCleanupReport& report, const std::string& what, const std::error_code& error) {
    if (report.failed++ == 0) report.first_failure = what + ": " + error.message();
}

// The entries of one folder; an unreadable folder is a failure, a missing one is not.
std::vector<fs::path> entries(const fs::path& folder, LogCleanupReport& report) {
    std::vector<fs::path> found;
    if (folder.empty()) return found;
    std::error_code error;
    for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) found.push_back(it->path());
    if (error) fail(report, ascii_name(folder), error);
    return found;
}

void clean(const fs::path& folder, const Folder kind, const LogCleanupRequest& request, LogCleanupReport& report) {
    for (const auto& file : entries(folder, report)) {
        const auto name = ascii_name(file);
        if (!ours(name, kind, request.process_id) || redirected(file)) continue;
        std::error_code error;
        if (!fs::is_regular_file(fs::symlink_status(file, error))) continue;
        const auto written = fs::last_write_time(file, error);
        if (error) {
            fail(report, name, error);
            continue;
        }
        if (request.now - written <= kept_age) continue;
        std::error_code same;
        if (!request.current_log.empty() && fs::equivalent(file, request.current_log, same) && !same) continue;
        const auto size = fs::file_size(file, error);
        const auto bytes = error ? 0 : size;
        if (fs::remove(file, error)) {
            ++report.removed;
            report.removed_bytes += bytes;
        } else if (error) fail(report, name, error);
    }
}
} // namespace

LogCleanupReport remove_old_logs(const LogCleanupRequest& request) {
    LogCleanupReport report;
    auto root = request.user_data.lexically_normal();
    if (!root.has_filename()) root = root.parent_path();
    if (root.empty()) return report;
    clean(descend(root, {"logs"}), Folder::logs, request, report);
    clean(descend(root, {"launcher"}), Folder::launcher, request, report);
    // An extra instance's user:// repeats the last three parts of the first one under its own application-data folder
    // (<Godot data folder>/app_userdata/<project>).
    const auto apps = root.parent_path();
    const auto instances = descend(root, {"instances"});
    for (const auto& instance : entries(instances, report)) {
        const auto number = ascii_name(instance);
        if (!digits(number) || !plain_directory(instance)) continue;
        clean(descend(instance, {"launcher"}), Folder::launcher, request, report);
        clean(descend(instance, {"appdata", apps.parent_path().filename(), apps.filename(), root.filename(), "logs"}),
              Folder::logs, request, report);
    }
    return report;
}
} // namespace eawr::platform
