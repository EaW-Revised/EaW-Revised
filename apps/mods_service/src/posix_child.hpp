#pragma once
// The service's helper processes on a POSIX system (the Windows build uses job objects and CreateProcess in place).
// A child runs in a process group of its own, so ending it ends what it started, and gets SIGKILL when the service
// dies, as a Windows job closed by the service's exit kills its members (Linux: PR_SET_PDEATHSIG; macOS: a kqueue
// sentinel process per helper).
#ifndef _WIN32
#include <cstddef>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>

namespace eawr::mods_service::posix_child {

// The folder of the running executable (/proc/self/exe, or dyld's path on macOS), UTF-8; empty when it cannot be read.
[[nodiscard]] std::string own_directory();

struct Child {
    pid_t pid = -1;
    int input = -1;  // the child's stdin when started with input, else -1 (the child reads /dev/null)
    int output = -1; // the child's stdout
};

// Starts `executable` (a UTF-8 path) with `arguments` (argv[1..]): stdout to a pipe, stdin to a pipe when `with_input`, stderr to
// /dev/null, every other descriptor closed. Throws std::runtime_error when it cannot start. Safe from any thread; the
// child outlives the calling thread (the fork happens on one service-lifetime thread) and dies with the service.
[[nodiscard]] Child spawn(const std::string& executable, const std::vector<std::string>& arguments, bool with_input);

// Kills the child's whole process group; nothing for pid <= 0. Safe from any thread.
void kill_group(pid_t pid);

// Waits for the child and answers its exit code (128 + signal when a signal ended it, 1 when it cannot be read).
int wait_exit(pid_t pid);

// Writes all of `bytes`; false when the pipe closed.
[[nodiscard]] bool write_all(int fd, std::string_view bytes);

// Reads what is there (blocking until something is); 0 at the end of the stream or on an error.
[[nodiscard]] std::size_t read_some(int fd, char* buffer, std::size_t size);

// Closes `fd` when it is open and sets it to -1.
void close_fd(int& fd);

} // namespace eawr::mods_service::posix_child
#endif
