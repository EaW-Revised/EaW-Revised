#include "eawr/core/host_probe.hpp"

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

std::optional<bool> volume_seek_penalty(const wchar_t drive_letter) noexcept {
    std::optional<bool> answer; // empty unless the query answered
#ifdef _WIN32
    try {
        const std::wstring device = std::wstring(L"\\\\.\\") + drive_letter + L':';
        const HANDLE handle = CreateFileW(device.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (handle != INVALID_HANDLE_VALUE) {
            STORAGE_PROPERTY_QUERY query{};
            query.PropertyId = StorageDeviceSeekPenaltyProperty;
            query.QueryType = PropertyStandardQuery;
            DEVICE_SEEK_PENALTY_DESCRIPTOR descriptor{};
            DWORD returned = 0;
            const BOOL ok = DeviceIoControl(handle, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &descriptor,
                sizeof(descriptor), &returned, nullptr);
            CloseHandle(handle);
            if (ok && returned >= sizeof(descriptor)) answer = descriptor.IncursSeekPenalty != FALSE;
        }
    } catch (...) {
        answer.reset(); // the device name allocation failed: unknown
    }
#else
    (void)drive_letter;
#endif
    return answer;
}

} // namespace eawr::core::host
