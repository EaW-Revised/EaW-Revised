#pragma once

// Records which files the program asks the system to put on the disk. The test's own fsync takes the place of the
// library's one when the program is linked, so the shipped code needs no hook. Linux only: elsewhere `fsync_probe`
// is false and nothing is recorded. Include it in one source file of a test program.

#include <mutex>
#include <string>
#include <vector>

#ifdef __linux__
#include <filesystem>
#include <system_error>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace eawr::testing {
inline std::mutex fsync_mutex; // programs also save from worker threads
inline std::vector<std::string> fsynced; // generic paths, in call order; read it only while no other thread saves
#ifdef __linux__
inline constexpr bool fsync_probe = true;
#else
inline constexpr bool fsync_probe = false;
#endif
} // namespace eawr::testing

#ifdef __linux__
extern "C" int fsync(const int descriptor) {
    std::error_code error;
    const auto path = std::filesystem::read_symlink("/proc/self/fd/" + std::to_string(descriptor), error);
    if (!error) {
        const std::lock_guard lock(eawr::testing::fsync_mutex);
        eawr::testing::fsynced.push_back(path.generic_string());
    }
    return static_cast<int>(::syscall(SYS_fsync, descriptor));
}
#endif
