#include "eawr/core/host_probe.hpp"
#include "volume_extents.hpp"

#include <chrono>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winioctl.h>
#include <psapi.h>
#elif defined(__linux__)
#include <unistd.h>

#include <fstream>
#include <string>
#endif

namespace eawr::core::host {

std::int64_t monotonic_ns() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::uint64_t physical_memory_bytes() noexcept {
#ifdef _WIN32
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory)) return memory.ullTotalPhys;
#endif
    return 0;
}

std::uint64_t available_memory_bytes() noexcept {
#ifdef _WIN32
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory)) return memory.ullAvailPhys;
#elif defined(__linux__)
    try {
        std::ifstream in("/proc/meminfo", std::ios::binary);
        for (std::string line; std::getline(in, line);) {
            if (line.rfind("MemAvailable:", 0) != 0) continue;
            std::uint64_t kib = 0;
            for (const char c : line) if (c >= '0' && c <= '9') kib = kib * 10 + static_cast<std::uint64_t>(c - '0');
            return kib * 1024;
        }
    } catch (...) {
        return 0;
    }
#endif
    return 0;
}

ProcessMemory process_memory_bytes() noexcept {
    ProcessMemory memory;
#ifdef _WIN32
    // K32GetProcessMemoryInfo lives in kernel32 on every supported Windows; looked up by name so no import library is added.
    using Query = BOOL(WINAPI*)(HANDLE, PPROCESS_MEMORY_COUNTERS, DWORD);
    static const Query query = reinterpret_cast<Query>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "K32GetProcessMemoryInfo")));
    if (query == nullptr) return memory;
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (!query(GetCurrentProcess(), reinterpret_cast<PPROCESS_MEMORY_COUNTERS>(&counters), sizeof(counters))) return memory;
    memory.resident_bytes = static_cast<std::uint64_t>(counters.WorkingSetSize);
    memory.private_bytes = static_cast<std::uint64_t>(counters.PrivateUsage);
#elif defined(__linux__)
    std::ifstream in("/proc/self/statm", std::ios::binary);
    std::uint64_t size = 0, resident = 0;
    if (!(in >> size >> resident)) return memory;
    const long page = sysconf(_SC_PAGESIZE);
    const std::uint64_t bytes = page > 0 ? static_cast<std::uint64_t>(page) : 4096;
    memory.resident_bytes = resident * bytes;
    static_cast<void>(size);
    // Linux has no private-bytes counter: the anonymous resident pages (RssAnon, kB) are the closest, the process's own heap and stacks.
    std::ifstream status("/proc/self/status", std::ios::binary);
    for (std::string line; std::getline(status, line);) {
        if (line.rfind("RssAnon:", 0) != 0) continue;
        std::uint64_t kib = 0;
        for (const char c : line) if (c >= '0' && c <= '9') kib = kib * 10 + static_cast<std::uint64_t>(c - '0');
        memory.private_bytes = kib * 1024;
        break;
    }
#endif
    return memory;
}

#ifdef _WIN32
namespace {
// Query metadata only. All handles are closed before any further probe.
DWORD storage_query(const std::wstring& device, const DWORD code, void* input, const DWORD input_size,
                    void* output, const DWORD output_size) noexcept {
    const HANDLE handle = CreateFileW(device.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_EXISTING, 0, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return 0;
    DWORD returned = 0;
    const BOOL ok = DeviceIoControl(handle, code, input, input_size, output, output_size, &returned, nullptr);
    CloseHandle(handle);
    return ok ? returned : 0;
}

std::optional<bool> device_seek_penalty(const std::wstring& device) noexcept {
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceSeekPenaltyProperty;
    query.QueryType = PropertyStandardQuery;
    DEVICE_SEEK_PENALTY_DESCRIPTOR descriptor{};
    if (storage_query(device, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &descriptor, sizeof(descriptor))
        < sizeof(descriptor) || descriptor.Size < sizeof(descriptor)) return std::nullopt;
    return descriptor.IncursSeekPenalty != FALSE;
}
} // namespace
#endif

std::optional<bool> volume_seek_penalty(const wchar_t drive_letter) noexcept {
#ifdef _WIN32
    try {
        if (drive_letter < L'A' || drive_letter > L'Z') return std::nullopt;
        const std::wstring device = std::wstring(L"\\\\.\\") + drive_letter + L':';
        if (const auto direct = device_seek_penalty(device)) return direct;
        // A multi-disk volume can reject the property even when its disks support it.
        // Only a complete set of negative answers permits parallel read-ahead.
        using Reply = detail::VolumeExtents<DISK_EXTENT>;
        static_assert(offsetof(Reply, extents) == offsetof(VOLUME_DISK_EXTENTS, Extents));
        Reply reply{};
        const auto bytes = storage_query(device, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, &reply, sizeof(reply));
        return detail::backing_seek_penalty(reply, bytes, [](const DWORD disk) {
            return device_seek_penalty(L"\\\\.\\PhysicalDrive" + std::to_wstring(disk));
        });
    } catch (...) {
        return std::nullopt;
    }
#else
    (void)drive_letter;
    return std::nullopt;
#endif
}

} // namespace eawr::core::host
