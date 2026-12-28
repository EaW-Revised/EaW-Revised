#include "eawr/core/verified_folder.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winternl.h>
#else
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace eawr::core {
namespace fs = std::filesystem;
namespace {

std::atomic<VerifiedFolder::TestHook> test_hook{nullptr};

void before(const std::string_view operation, const fs::path& folder) {
    if (const auto hook = test_hook.load(std::memory_order_acquire)) hook(operation, folder);
}

// One name in the folder itself, never a path out of it.
bool component(const fs::path& name) {
    return !name.empty() && name == name.filename() && name != "." && name != ".."
        && name.native().find(fs::path::value_type{}) == fs::path::string_type::npos;
}

std::error_code bad_name() { return std::make_error_code(std::errc::invalid_argument); }

fs::path temporary_name() {
    static std::atomic<unsigned> counter{0};
    return ".eawr-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-"
        + std::to_string(counter.fetch_add(1, std::memory_order_relaxed)) + ".tmp";
}
constexpr int temporary_attempts = 16;

} // namespace

void VerifiedFolder::set_test_hook(const TestHook hook) noexcept { test_hook.store(hook, std::memory_order_release); }

std::optional<VerifiedFolder> VerifiedFolder::enter(const fs::path& root, const std::initializer_list<std::string_view> parts,
    const Missing missing, std::error_code& error) {
    error.clear();
    if (root.empty()) {
        error = bad_name();
        return std::nullopt;
    }
    if (missing == Missing::create && !fs::is_directory(root, error)) {
        error.clear();
        fs::create_directories(root, error);
        if (error) return std::nullopt;
    }
    auto folder = open_root(root, error);
    for (const auto part : parts) {
        if (!folder) break;
        folder = folder->child(part, missing, error);
    }
    return folder;
}

#ifdef _WIN32

namespace {

std::error_code last_error() { return {static_cast<int>(GetLastError()), std::system_category()}; }

class Handle final {
public:
    explicit Handle(const HANDLE value) noexcept : value_(value) {}
    ~Handle() {
        if (value_ != INVALID_HANDLE_VALUE) CloseHandle(value_);
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    [[nodiscard]] HANDLE get() const noexcept { return value_; }
    [[nodiscard]] bool valid() const noexcept { return value_ != INVALID_HANDLE_VALUE; }

private:
    HANDLE value_;
};

constexpr DWORD folder_access = FILE_LIST_DIRECTORY | FILE_ADD_SUBDIRECTORY | FILE_READ_ATTRIBUTES | SYNCHRONIZE;

} // namespace

// Holding every parent without delete sharing prevents it being moved out of the root while it is used.
struct VerifiedFolder::Level {
    Level(const HANDLE folder, fs::path resolved, std::shared_ptr<const Level> above)
        : handle(folder), path(std::move(resolved)), parent(std::move(above)) {}
    Handle handle;
    fs::path path;
    std::shared_ptr<const Level> parent;
};

std::optional<VerifiedFolder> VerifiedFolder::open_root(const fs::path& root, std::error_code& error) {
    const auto base = CreateFileW(root.c_str(), folder_access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (base == INVALID_HANDLE_VALUE) {
        error = last_error();
        return std::nullopt;
    }
    auto level = std::make_shared<Level>(base, fs::path{}, nullptr);
    const auto length = GetFinalPathNameByHandleW(base, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    std::wstring resolved(length, L'\0');
    const auto written = length ? GetFinalPathNameByHandleW(base, resolved.data(), length, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS) : 0;
    if (!written || written >= length) {
        error = last_error();
        return std::nullopt;
    }
    resolved.resize(written);
    level->path = fs::canonical(fs::path(resolved), error);
    if (error) return std::nullopt;
    if (!fs::is_directory(level->path, error)) {
        if (!error) error = std::make_error_code(std::errc::not_a_directory);
        return std::nullopt;
    }
    return VerifiedFolder(std::move(level));
}

std::optional<VerifiedFolder> VerifiedFolder::child(const std::string_view part, const Missing missing, std::error_code& error) const {
    error.clear();
    const auto name_path = fs::path(part);
    if (!component(name_path)) {
        error = bad_name();
        return std::nullopt;
    }
    using NtCreate = NTSTATUS (NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK,
        PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
    const auto create = reinterpret_cast<NtCreate>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtCreateFile")));
    if (!create) {
        error = last_error();
        return std::nullopt;
    }
    const auto name_text = name_path.wstring();
    UNICODE_STRING name{};
    name.Buffer = const_cast<PWSTR>(name_text.c_str());
    name.Length = static_cast<USHORT>(name_text.size() * sizeof(wchar_t));
    name.MaximumLength = name.Length;
    OBJECT_ATTRIBUTES attributes{};
    attributes.Length = sizeof(attributes);
    attributes.RootDirectory = level_->handle.get();
    attributes.ObjectName = &name;
    attributes.Attributes = OBJ_CASE_INSENSITIVE;
    IO_STATUS_BLOCK result{};
    HANDLE opened{};
    constexpr ULONG open_existing = 1;
    constexpr ULONG open_if = 3;
    constexpr ULONG directory_file = 0x00000001;
    constexpr ULONG synchronous = 0x00000020;
    constexpr ULONG open_reparse_point = 0x00200000;
    if (create(&opened, folder_access, &attributes, &result, nullptr, FILE_ATTRIBUTE_DIRECTORY,
               FILE_SHARE_READ | FILE_SHARE_WRITE, missing == Missing::create ? open_if : open_existing,
               directory_file | synchronous | open_reparse_point, nullptr, 0) < 0) {
        error = std::make_error_code(std::errc::io_error);
        return std::nullopt;
    }
    auto level = std::make_shared<Level>(opened, fs::path{}, level_);
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (!GetFileInformationByHandleEx(opened, FileAttributeTagInfo, &info, sizeof(info))) {
        error = last_error();
        return std::nullopt;
    }
    if ((info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        error = redirected();
        return std::nullopt;
    }
    if ((info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        error = std::make_error_code(std::errc::not_a_directory);
        return std::nullopt;
    }
    level->path = fs::canonical(level_->path / name_path, error);
    if (error) return std::nullopt;
    return VerifiedFolder(std::move(level));
}

// The held levels keep the folder's own path valid, so the operations below may use it. Each still opens the last name
// itself rather than what a link there points at.
std::optional<std::string> VerifiedFolder::read_text(const fs::path& name, std::error_code& error) const {
    error.clear();
    if (!component(name)) {
        error = bad_name();
        return std::nullopt;
    }
    before("read", level_->path);
    const Handle file(CreateFileW((level_->path / name).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (!file.valid() || !GetFileInformationByHandleEx(file.get(), FileAttributeTagInfo, &info, sizeof(info))) {
        error = last_error();
        return std::nullopt;
    }
    if ((info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        error = redirected();
        return std::nullopt;
    }
    std::string text;
    char buffer[16384];
    for (;;) {
        DWORD count = 0;
        if (!ReadFile(file.get(), buffer, sizeof(buffer), &count, nullptr)) {
            error = last_error();
            return std::nullopt;
        }
        if (count == 0) return text;
        text.append(buffer, count);
    }
}

std::error_code VerifiedFolder::replace(const fs::path& name, const std::string_view bytes) const {
    if (!component(name)) return bad_name();
    before("replace", level_->path);
    std::error_code error;
    for (int attempt = 0; attempt < temporary_attempts; ++attempt) {
        const auto temporary = level_->path / temporary_name();
        {
            const Handle file(CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (!file.valid()) {
                error = last_error();
                if (error.value() == ERROR_FILE_EXISTS) continue;
                return error;
            }
            error.clear();
            for (std::size_t done = 0; done < bytes.size() && !error;) {
                const auto part = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - done, 1U << 20U));
                DWORD count = 0;
                if (!WriteFile(file.get(), bytes.data() + done, part, &count, nullptr)) error = last_error();
                else if (count == 0) error = std::make_error_code(std::errc::io_error);
                done += count;
            }
        }
        if (!error && !MoveFileExW(temporary.c_str(), (level_->path / name).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            error = last_error();
        if (error) DeleteFileW(temporary.c_str());
        return error;
    }
    return error;
}

std::error_code VerifiedFolder::erase(const fs::path& name) const {
    if (!component(name)) return bad_name();
    before("erase", level_->path);
    return DeleteFileW((level_->path / name).c_str()) ? std::error_code{} : last_error();
}

bool VerifiedFolder::regular_file(const fs::path& name) const {
    if (!component(name)) return false;
    const auto attributes = GetFileAttributesW((level_->path / name).c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) == 0;
}

std::error_code VerifiedFolder::list(std::vector<Entry>& entries) const {
    entries.clear();
    before("list", level_->path);
    std::error_code error;
    for (fs::directory_iterator it(level_->path, error), end; !error && it != end; it.increment(error)) {
        const auto status = it->symlink_status(error);
        if (error) break;
        entries.push_back({it->path().filename(), fs::is_regular_file(status)});
    }
    if (error) entries.clear();
    return error;
}

#else

namespace {

std::error_code last_error() { return {errno, std::generic_category()}; }

class Descriptor final {
public:
    explicit Descriptor(const int value) noexcept : value_(value) {}
    ~Descriptor() {
        if (value_ >= 0) ::close(value_);
    }
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
    [[nodiscard]] int get() const noexcept { return value_; }
    [[nodiscard]] bool valid() const noexcept { return value_ >= 0; }

private:
    int value_;
};

bool write_all(const int file, std::string_view bytes) {
    while (!bytes.empty()) {
        const auto count = ::write(file, bytes.data(), bytes.size());
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        bytes.remove_prefix(static_cast<std::size_t>(count));
    }
    return true;
}

} // namespace

struct VerifiedFolder::Level {
    Level(const int folder, fs::path resolved) : descriptor(folder), path(std::move(resolved)) {}
    Descriptor descriptor;
    fs::path path;
};

std::optional<VerifiedFolder> VerifiedFolder::open_root(const fs::path& root, std::error_code& error) {
    auto resolved = fs::canonical(root, error);
    if (error) return std::nullopt;
    const int opened = ::open(resolved.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (opened < 0) {
        error = last_error();
        return std::nullopt;
    }
    return VerifiedFolder(std::make_shared<Level>(opened, std::move(resolved)));
}

std::optional<VerifiedFolder> VerifiedFolder::child(const std::string_view part, const Missing missing, std::error_code& error) const {
    error.clear();
    const auto name = fs::path(part);
    if (!component(name)) {
        error = bad_name();
        return std::nullopt;
    }
    const int parent = level_->descriptor.get();
    if (missing == Missing::create && ::mkdirat(parent, name.c_str(), 0777) != 0 && errno != EEXIST) {
        error = last_error();
        return std::nullopt;
    }
    const int opened = ::openat(parent, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (opened < 0) {
        error = last_error();
        // A link is refused with ELOOP or ENOTDIR; name it either way.
        struct stat status {};
        if (::fstatat(parent, name.c_str(), &status, AT_SYMLINK_NOFOLLOW) == 0 && S_ISLNK(status.st_mode)) error = redirected();
        return std::nullopt;
    }
    return VerifiedFolder(std::make_shared<Level>(opened, level_->path / name));
}

std::optional<std::string> VerifiedFolder::read_text(const fs::path& name, std::error_code& error) const {
    error.clear();
    if (!component(name)) {
        error = bad_name();
        return std::nullopt;
    }
    before("read", level_->path);
    // O_NONBLOCK: a pipe in the file's place must not hang the reader.
    const Descriptor file(::openat(level_->descriptor.get(), name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    struct stat status {};
    if (!file.valid() || ::fstat(file.get(), &status) != 0) {
        error = last_error();
        return std::nullopt;
    }
    if (!S_ISREG(status.st_mode)) {
        error = std::make_error_code(std::errc::invalid_argument);
        return std::nullopt;
    }
    std::string text;
    char buffer[16384];
    for (;;) {
        const auto count = ::read(file.get(), buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) {
            error = last_error();
            return std::nullopt;
        }
        if (count == 0) return text;
        text.append(buffer, static_cast<std::size_t>(count));
    }
}

std::error_code VerifiedFolder::replace(const fs::path& name, const std::string_view bytes) const {
    if (!component(name)) return bad_name();
    before("replace", level_->path);
    const int folder = level_->descriptor.get();
    std::error_code error;
    for (int attempt = 0; attempt < temporary_attempts; ++attempt) {
        const auto temporary = temporary_name();
        const int opened = ::openat(folder, temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0666);
        if (opened < 0) {
            error = last_error();
            if (error == std::errc::file_exists) continue;
            return error;
        }
        error.clear();
        if (!write_all(opened, bytes)) error = last_error();
        if (::close(opened) != 0 && !error) error = last_error();
        if (!error && ::renameat(folder, temporary.c_str(), folder, name.c_str()) != 0) error = last_error();
        if (error) ::unlinkat(folder, temporary.c_str(), 0);
        return error;
    }
    return error;
}

std::error_code VerifiedFolder::erase(const fs::path& name) const {
    if (!component(name)) return bad_name();
    before("erase", level_->path);
    return ::unlinkat(level_->descriptor.get(), name.c_str(), 0) == 0 ? std::error_code{} : last_error();
}

bool VerifiedFolder::regular_file(const fs::path& name) const {
    struct stat status {};
    return component(name) && ::fstatat(level_->descriptor.get(), name.c_str(), &status, AT_SYMLINK_NOFOLLOW) == 0
        && S_ISREG(status.st_mode);
}

std::error_code VerifiedFolder::list(std::vector<Entry>& entries) const {
    entries.clear();
    before("list", level_->path);
    // Its own open file description: the read position is not shared with another listing.
    const int opened = ::openat(level_->descriptor.get(), ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (opened < 0) return last_error();
    const std::unique_ptr<DIR, int (*)(DIR*)> folder(::fdopendir(opened), ::closedir);
    if (!folder) {
        const auto error = last_error();
        ::close(opened);
        return error;
    }
    for (;;) {
        errno = 0;
        const auto* entry = ::readdir(folder.get());
        if (entry == nullptr) {
            if (errno == 0) return {};
            const auto error = last_error();
            entries.clear();
            return error;
        }
        const std::string_view name = entry->d_name;
        if (name == "." || name == "..") continue;
        struct stat status {};
        if (::fstatat(opened, entry->d_name, &status, AT_SYMLINK_NOFOLLOW) != 0) {
            if (errno == ENOENT) continue; // removed since it was listed
            const auto error = last_error();
            entries.clear();
            return error;
        }
        entries.push_back({fs::path(name), S_ISREG(status.st_mode)});
    }
}

#endif

const fs::path& VerifiedFolder::path() const noexcept { return level_->path; }

} // namespace eawr::core
