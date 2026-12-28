#pragma once

// File and folder links for tests of code that must not follow one. Windows needs a privilege for a symbolic link, so a junction
// stands in there; where the host refuses both, make_link says so and returns false.

#include "check.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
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
#include <winioctl.h>
#undef near
#undef far
#undef small
#endif

namespace eawr::testing {
namespace fs = std::filesystem;

#ifdef _WIN32
// Same native fixture pattern as the runtime contracts. A mount-point junction
// does not require the symbolic-link privilege of a Windows test account.
inline bool make_junction(const fs::path& path, const fs::path& target, std::error_code& error) {
    if (!CreateDirectoryW(path.c_str(), nullptr)) {
        error = std::error_code(static_cast<int>(GetLastError()), std::system_category());
        return false;
    }
    const auto handle = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        error = std::error_code(static_cast<int>(GetLastError()), std::system_category());
        RemoveDirectoryW(path.c_str());
        return false;
    }
    const auto substitute = L"\\??\\" + fs::absolute(target).wstring();
    const auto print = fs::absolute(target).wstring();
    struct Header {
        std::uint32_t tag;
        std::uint16_t length, reserved, substitute_offset, substitute_length, print_offset, print_length;
    };
    static_assert(sizeof(Header) == 16);
    const auto path_bytes = (substitute.size() + print.size() + 2) * sizeof(wchar_t);
    if (path_bytes > 16000) {
        CloseHandle(handle); RemoveDirectoryW(path.c_str());
        error = std::make_error_code(std::errc::filename_too_long);
        return false;
    }
    const Header header{IO_REPARSE_TAG_MOUNT_POINT, static_cast<std::uint16_t>(path_bytes + 8), 0, 0,
        static_cast<std::uint16_t>(substitute.size() * sizeof(wchar_t)),
        static_cast<std::uint16_t>((substitute.size() + 1) * sizeof(wchar_t)),
        static_cast<std::uint16_t>(print.size() * sizeof(wchar_t))};
    std::vector<std::byte> buffer(sizeof(header) + path_bytes);
    std::memcpy(buffer.data(), &header, sizeof(header));
    std::memcpy(buffer.data() + sizeof(header), substitute.data(), substitute.size() * sizeof(wchar_t));
    std::memcpy(buffer.data() + sizeof(header) + header.print_offset, print.data(), print.size() * sizeof(wchar_t));
    DWORD returned{};
    const auto result = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, buffer.data(), static_cast<DWORD>(buffer.size()),
        nullptr, 0, &returned, nullptr);
    if (!result) error = std::error_code(static_cast<int>(GetLastError()), std::system_category());
    CloseHandle(handle);
    if (!result) RemoveDirectoryW(path.c_str());
    return result != FALSE;
}
#endif

inline bool is_link(const fs::path& path) {
#ifdef _WIN32
    const auto attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    return fs::is_symlink(fs::symlink_status(path));
#endif
}
inline void remove_link(const fs::path& path) {
#ifdef _WIN32
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 &&
        (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        require(RemoveDirectoryW(path.c_str()) != FALSE, "remove private directory link");
        return;
    }
#endif
    require(fs::remove(path), "remove private file link");
}

inline bool make_link(const fs::path& target, const fs::path& path, const bool is_directory, const std::string_view guard) {
    std::error_code error;
    if (is_directory) fs::create_directory_symlink(target, path, error);
    else fs::create_symlink(target, path, error);
    if (!error) {
        std::cout << "symlink guard " << guard << ": link created\n";
        return true;
    }
#ifdef _WIN32
    const auto symlink_error = error.message();
    // File positions use a junction to the sentinel's private directory. They
    // must refuse any reparse object there without traversing or removing it.
    if (make_junction(path, is_directory ? target : target.parent_path(), error)) {
        std::cout << "junction guard " << guard << ": created after symlink refusal: " << symlink_error << '\n';
        return true;
    }
#endif
    std::cout << "SKIP link guard " << guard << ": host refused link creation: " << error.message() << '\n';
    return false;
}

} // namespace eawr::testing
