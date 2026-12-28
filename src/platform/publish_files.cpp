#include "eawr/platform/publish_files.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace eawr::platform {
namespace {

namespace fs = std::filesystem;

constexpr int staging_attempts = 16;

[[nodiscard]] std::string utf8(const fs::path& path) {
    const auto encoded = path.u8string();
    return std::string(encoded.begin(), encoded.end());
}

struct Entry {
    fs::path directory;
    fs::path staged;
    fs::path backup;
    bool staging = false;   // `directory` was created by this call
    bool backed_up = false; // `backup` holds the target's previous contents
    bool published = false;
    bool keep = false;      // a failed restore: the backup and its directory stay
};

struct TargetFile {
    std::string kind;
    fs::path target;
    std::string path;
    std::string text;
    bool flush = false;
};

struct PublishContext {
    const PublishFault& fault;
    bool unicode;

    [[nodiscard]] std::string path_text(const fs::path& path) const {
        return unicode ? utf8(path) : path.string();
    }
    [[nodiscard]] std::error_code inject(const std::string_view step, const fs::path& path) const {
        return fault ? fault(step, path_text(path)) : std::error_code{};
    }
};

[[nodiscard]] std::string random_token() {
    constexpr std::string_view digits = "0123456789abcdef";
    std::random_device device;
    std::string token;
    for (int word = 0; word < 2; ++word) {
        auto value = static_cast<std::uint32_t>(device());
        for (int digit = 0; digit < 8; ++digit) {
            token.push_back(digits[value & 0x0fU]);
            value >>= 4U;
        }
    }
    return token;
}

// A new directory beside the target. A name that something else already holds is skipped,
// never reused.
[[nodiscard]] std::error_code create_staging(
    const fs::path& target, const PublishContext& context, Entry& entry) {
    for (int attempt = 0; attempt < staging_attempts; ++attempt) {
        auto candidate = target;
        candidate += ".eawr-" + random_token() + ".tmp";
        if (const auto error = context.inject("stage", candidate)) {
            return error;
        }
        std::error_code error;
        if (fs::create_directory(candidate, error)) {
            entry.directory = std::move(candidate);
            entry.staging = true;
            return {};
        }
        if (error && error != std::errc::file_exists) {
            return error;
        }
    }
    return std::make_error_code(std::errc::file_exists);
}

[[nodiscard]] bool write_text(const fs::path& path, const std::string& text) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        return false;
    }
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    output.close();
    return static_cast<bool>(output);
}

// Asks the operating system to put a closed file's contents on the disk. A file system that
// has no such request is no failure.
#ifdef _WIN32
[[nodiscard]] std::error_code flush_file(const fs::path& path) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD error = ERROR_SUCCESS;
    if (file == INVALID_HANDLE_VALUE) {
        error = GetLastError();
    } else {
        if (!FlushFileBuffers(file)) {
            error = GetLastError();
        }
        CloseHandle(file);
    }
    if (error == ERROR_INVALID_FUNCTION || error == ERROR_NOT_SUPPORTED) {
        error = ERROR_SUCCESS;
    }
    return {static_cast<int>(error), std::system_category()};
}
#else
[[nodiscard]] std::error_code flush_descriptor(const fs::path& path, const int flags) {
    const int file = ::open(path.c_str(), flags | O_CLOEXEC);
    if (file < 0) {
        return {errno, std::generic_category()};
    }
    int result = 0;
    do {
        result = ::fsync(file);
    } while (result != 0 && errno == EINTR);
    const int error = result == 0 || errno == EINVAL || errno == ENOTSUP || errno == ENOSYS ? 0 : errno;
    ::close(file);
    return {error, std::generic_category()};
}

[[nodiscard]] std::error_code flush_file(const fs::path& path) { return flush_descriptor(path, O_WRONLY); }
#endif

// Puts a rename in `directory` on the disk. Best effort: without it a power loss can bring the
// previous file back, which is still a whole file. Windows has no such request.
void flush_directory([[maybe_unused]] const fs::path& directory) {
#ifndef _WIN32
    static_cast<void>(flush_descriptor(directory.empty() ? fs::path(".") : directory, O_RDONLY | O_DIRECTORY));
#endif
}

// Keeps an existing target's contents in the staging directory. A directory in the way is
// left for the rename to refuse.
[[nodiscard]] std::error_code back_up(
    const fs::path& target, const PublishContext& context, Entry& entry) {
    std::error_code error;
    const auto status = fs::symlink_status(target, error);
    if (status.type() == fs::file_type::not_found || status.type() == fs::file_type::directory) {
        return {};
    }
    if (status.type() == fs::file_type::none) {
        return error ? error : std::make_error_code(std::errc::io_error);
    }
    entry.backup = entry.directory / "previous";
    if (const auto injected = context.inject("backup", entry.backup)) {
        return injected;
    }
    error.clear();
    fs::create_hard_link(target, entry.backup, error);
    if (error) {
        // Some file systems have no hard links; a copy keeps the contents.
        error.clear();
        fs::copy_file(target, entry.backup, error);
    }
    entry.backed_up = !error;
    return error;
}

[[nodiscard]] std::error_code remove_path(const fs::path& path, const PublishContext& context) {
    if (auto error = context.inject("remove", path)) {
        return error;
    }
    std::error_code error;
    fs::remove(path, error);
    return error;
}

// Gives each published target back what it held: its previous file, or nothing.
void roll_back(
    const std::vector<TargetFile>& files,
    std::vector<Entry>& entries,
    const PublishContext& context,
    PublishReport& report) {
    for (std::size_t index = entries.size(); index-- > 0;) {
        auto& entry = entries[index];
        const auto& file = files[index];
        const fs::path target = file.target;
        if (!entry.published) {
            continue;
        }
        if (!entry.backed_up) {
            if (const auto error = remove_path(target, context)) {
                report.leftovers.push_back({file.path,
                    "could not remove the new " + file.kind + " after the failure: " + error.message()});
            }
            continue;
        }
        auto error = context.inject("restore", target);
        if (!error) {
            fs::rename(entry.backup, target, error);
        }
        if (error) {
            entry.keep = true;
            report.leftovers.push_back({context.path_text(entry.backup),
                "could not restore the previous " + file.kind + " to " + file.path
                    + ", which keeps the new one; the previous one is kept here: " + error.message()});
        } else {
            entry.backup.clear();
        }
    }
}

// Removes what the call created and no longer needs: staged files, backups, directories.
void clean_up(
    const std::vector<TargetFile>& files,
    std::vector<Entry>& entries,
    const PublishContext& context,
    PublishReport& report) {
    for (std::size_t index = 0; index < entries.size(); ++index) {
        const auto& entry = entries[index];
        const auto& kind = files[index].kind;
        if (!entry.staging || entry.keep) {
            continue;
        }
        bool emptied = true;
        if (!entry.staged.empty()) {
            if (const auto error = remove_path(entry.staged, context)) {
                report.leftovers.push_back({context.path_text(entry.staged),
                    "could not remove the staged copy of the " + kind + ": " + error.message()});
                emptied = false;
            }
        }
        if (!entry.backup.empty()) {
            if (const auto error = remove_path(entry.backup, context)) {
                report.leftovers.push_back({context.path_text(entry.backup),
                    "could not remove the backup of the previous " + kind + ": " + error.message()});
                emptied = false;
            }
        }
        if (emptied) {
            if (const auto error = remove_path(entry.directory, context)) {
                report.leftovers.push_back({context.path_text(entry.directory),
                    "could not remove the staging directory of the " + kind + ": " + error.message()});
            }
        }
    }
}

PublishReport publish_targets(const std::vector<TargetFile>& files, const PublishContext& context) {
    PublishReport report;
    std::vector<Entry> entries(files.size());
    for (std::size_t index = 0; index < files.size(); ++index) {
        const auto& file = files[index];
        auto& entry = entries[index];
        if (const auto error = create_staging(file.target, context, entry)) {
            report.failure =
                PublishIssue{file.path, "could not stage " + file.kind + ": " + error.message()};
            break;
        }
        entry.staged = entry.directory / "new";
        if (context.inject("write", entry.staged) || !write_text(entry.staged, file.text)) {
            report.failure = PublishIssue{file.path, "could not write complete " + file.kind};
            break;
        }
        if (file.flush) {
            auto error = context.inject("flush", entry.staged);
            if (!error) {
                error = flush_file(entry.staged);
            }
            if (error) {
                report.failure = PublishIssue{
                    file.path, "could not flush " + file.kind + " to disk: " + error.message()};
                break;
            }
        }
        if (const auto error = back_up(file.target, context, entry)) {
            report.failure = PublishIssue{
                file.path, "could not keep the previous " + file.kind + ": " + error.message()};
            break;
        }
    }
    for (std::size_t index = 0; index < files.size() && !report.failure; ++index) {
        const auto& file = files[index];
        auto& entry = entries[index];
        const fs::path target = file.target;
        auto error = context.inject("publish", target);
        if (!error) {
            fs::rename(entry.staged, target, error);
        }
        if (error) {
            report.failure =
                PublishIssue{file.path, "could not publish " + file.kind + ": " + error.message()};
            break;
        }
        entry.staged.clear();
        entry.published = true;
        if (file.flush) {
            flush_directory(target.parent_path());
        }
    }
    if (report.failure) {
        roll_back(files, entries, context, report);
    }
    clean_up(files, entries, context, report);
    return report;
}

} // namespace

PublishReport publish_files(const std::vector<PublishedFile>& files, const PublishFault& fault) {
    std::vector<TargetFile> targets;
    targets.reserve(files.size());
    for (const auto& file : files) {
        targets.push_back({file.kind, fs::path(file.path), file.path, file.text, false});
    }
    return publish_targets(targets, PublishContext{fault, false});
}

PublishReport publish_path_files(const std::vector<PublishedPathFile>& files, const PublishFault& fault) {
    std::vector<TargetFile> targets;
    targets.reserve(files.size());
    for (const auto& file : files) {
        targets.push_back({file.kind, file.path, utf8(file.path), file.text, file.flush});
    }
    return publish_targets(targets, PublishContext{fault, true});
}

} // namespace eawr::platform
