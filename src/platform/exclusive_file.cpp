#include "exclusive_file.hpp"

#include <filesystem>
#include <random>
#include <string_view>
#include <system_error>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace eawr::platform {
namespace fs = std::filesystem;
namespace {
fs::path native_path(const std::string& utf8) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}
} // namespace

ExclusiveFile::ExclusiveFile(std::string path, const State state, const std::intptr_t handle)
    : path_(std::move(path)), state_(state), handle_(handle) {}

ExclusiveFile::ExclusiveFile(ExclusiveFile&& other) noexcept
    : path_(std::move(other.path_)), state_(std::exchange(other.state_, State::refused)), handle_(std::exchange(other.handle_, -1)) {}

ExclusiveFile::~ExclusiveFile() { close(); }

#ifdef _WIN32
namespace {
HANDLE native(const std::intptr_t handle) { return reinterpret_cast<HANDLE>(handle); }

// No sharing: a second opener is refused until this handle closes, which the end of the process does too.
std::pair<ExclusiveFile::State, std::intptr_t> acquire(const std::string& path, const DWORD disposition) {
    using State = ExclusiveFile::State;
    const HANDLE handle = CreateFileW(native_path(path).c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, 0, nullptr, disposition,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_SHARING_VIOLATION) return {State::busy, -1};
        return {error == ERROR_FILE_NOT_FOUND ? State::absent : State::refused, -1};
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info)
        || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
        CloseHandle(handle);
        return {State::refused, -1};
    }
    return {State::held, reinterpret_cast<std::intptr_t>(handle)};
}
} // namespace

ExclusiveFile ExclusiveFile::create(const std::string& path) {
    const auto [state, handle] = acquire(path, CREATE_NEW);
    return {path, state, handle};
}

ExclusiveFile ExclusiveFile::open(const std::string& path, const bool create_if_missing) {
    const auto [state, handle] = acquire(path, create_if_missing ? OPEN_ALWAYS : OPEN_EXISTING);
    return {path, state, handle};
}

bool ExclusiveFile::write_byte() {
    DWORD written{};
    return held() && WriteFile(native(handle_), "x", 1, &written, nullptr) != FALSE && written == 1 && FlushFileBuffers(native(handle_)) != FALSE;
}

void ExclusiveFile::remove() noexcept {
    if (!held()) return;
    // Through the handle: the name cannot be given to another file in between.
    FILE_DISPOSITION_INFO info{};
    info.DeleteFile = TRUE;
    static_cast<void>(SetFileInformationByHandle(native(handle_), FileDispositionInfo, &info, sizeof info));
    close();
}

void ExclusiveFile::close() noexcept {
    if (held()) CloseHandle(native(handle_));
    handle_ = -1;
    state_ = State::refused;
}
#else
namespace {
std::pair<ExclusiveFile::State, std::intptr_t> acquire(const std::string& path, const int flags) {
    using State = ExclusiveFile::State;
    const int handle = ::open(path.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW | flags, S_IRUSR | S_IWUSR);
    if (handle < 0) return {errno == ENOENT ? State::absent : State::refused, -1};
    if (::flock(handle, LOCK_EX | LOCK_NB) != 0) {
        const bool busy = errno == EWOULDBLOCK;
        ::close(handle);
        return {busy ? State::busy : State::refused, -1};
    }
    struct stat info{};
    const bool read = ::fstat(handle, &info) == 0;
    if (!read || !S_ISREG(info.st_mode) || info.st_nlink == 0) { // no link left: its owner deleted it before the lock was ours
        ::close(handle);
        return {read && S_ISREG(info.st_mode) ? State::absent : State::refused, -1};
    }
    return {State::held, handle};
}
} // namespace

ExclusiveFile ExclusiveFile::create(const std::string& path) {
    // Creating and locking are two steps here, so the file gets its name only once it is locked.
    const auto temporary = path + ".new";
    const auto [state, handle] = acquire(temporary, O_CREAT | O_EXCL);
    if (state != State::held) return {path, state, handle};
    std::error_code error;
    fs::create_hard_link(native_path(temporary), native_path(path), error); // refuses a taken name
    std::error_code ignored;
    fs::remove(native_path(temporary), ignored);
    if (error) {
        ::close(static_cast<int>(handle));
        return {path, State::refused, -1};
    }
    return {path, state, handle};
}

ExclusiveFile ExclusiveFile::open(const std::string& path, const bool create_if_missing) {
    const auto [state, handle] = acquire(path, create_if_missing ? O_CREAT : 0);
    return {path, state, handle};
}

bool ExclusiveFile::write_byte() { return held() && ::write(static_cast<int>(handle_), "x", 1) == 1; }

void ExclusiveFile::remove() noexcept {
    if (!held()) return;
    ::unlink(path_.c_str());
    close();
}

void ExclusiveFile::close() noexcept {
    if (held()) ::close(static_cast<int>(handle_));
    handle_ = -1;
    state_ = State::refused;
}
#endif

std::string random_name_part() {
    constexpr std::string_view digits = "0123456789abcdef";
    std::random_device random;
    std::string out;
    for (unsigned word = 0; word < 2; ++word) {
        std::uint32_t value = random();
        for (unsigned digit = 0; digit < 8; ++digit, value >>= 4U) out.push_back(digits[value & 15U]);
    }
    return out;
}

bool plain_directory(const std::string& path) {
    std::error_code error;
    const auto status = fs::symlink_status(native_path(path), error);
    return !error && fs::is_directory(status); // a link or a junction has a type of its own
}

bool plain_file(const std::string& path) {
    std::error_code error;
    const auto status = fs::symlink_status(native_path(path), error);
    return !error && fs::is_regular_file(status);
}

} // namespace eawr::platform
