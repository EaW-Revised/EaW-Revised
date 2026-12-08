// The mods service's POSIX helper processes (apps/mods_service/src/posix_child.cpp, #9568). A records helper is started
// by a request's worker thread and kept for the next request: it must outlive that thread (PR_SET_PDEATHSIG follows the
// forking thread, not the process) and still die with the service.
#include "posix_child.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <spawn.h>
#include <string>
#include <thread>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace {

namespace child = eawr::mods_service::posix_child;

int g_failures = 0;

#define CHECK(condition)                                                                       \
    do {                                                                                       \
        if (!(condition)) {                                                                    \
            ++g_failures;                                                                      \
            std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK failed: " #condition "\n";    \
        }                                                                                      \
    } while (false)

const char* const kCat = "/bin/cat";

// Reads until `size` bytes came or the stream ended.
std::string read_bytes(int fd, std::size_t size) {
    std::string text;
    char buffer[64];
    while (text.size() < size) {
        const auto got = child::read_some(fd, buffer, std::min(sizeof buffer, size - text.size()));
        if (got == 0) break;
        text.append(buffer, got);
    }
    return text;
}

// Whether `pid` is gone (no such process, or a zombie nobody reaped yet).
bool gone(pid_t pid) {
    if (::kill(pid, 0) != 0) return errno == ESRCH;
#if defined(__APPLE__)
    // No /proc: an orphaned helper is reparented to launchd, which reaps it at once, so a live pid is a live process.
    return false;
#else
    std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
    std::string text((std::istreambuf_iterator<char>(stat)), std::istreambuf_iterator<char>());
    const auto close = text.rfind(')');
    return close != std::string::npos && close + 2 < text.size() && text[close + 2] == 'Z';
#endif
}

void helper_outlives_the_thread_that_started_it() {
    child::Child helper;
    std::thread([&] { helper = child::spawn(kCat, {}, true); }).join();
    // The request thread has ended; give a death signal tied to it time to arrive.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    int status = 0;
    CHECK(helper.pid > 0 && ::waitpid(helper.pid, &status, WNOHANG) == 0);
    CHECK(child::write_all(helper.input, "second request\n"));
    CHECK(read_bytes(helper.output, 15) == "second request\n");
    child::close_fd(helper.input); // cat ends at the end of its input
    CHECK(child::wait_exit(helper.pid) == 0);
    child::close_fd(helper.output);
}

void spawn_from_many_threads() {
    child::Child helpers[4];
    std::thread threads[4];
    for (int index = 0; index < 4; ++index) threads[index] = std::thread([&helpers, index] { helpers[index] = child::spawn(kCat, {}, true); });
    for (auto& thread : threads) thread.join();
    for (auto& helper : helpers) {
        CHECK(child::write_all(helper.input, "x\n"));
        CHECK(read_bytes(helper.output, 2) == "x\n");
        child::kill_group(helper.pid);
        CHECK(child::wait_exit(helper.pid) == 128 + SIGKILL);
        child::close_fd(helper.input);
        child::close_fd(helper.output);
    }
    // exec fails in the child, not in spawn: a started child that ends at once with 127.
    child::Child missing = child::spawn("/nonexistent/helper", {}, false);
    CHECK(child::wait_exit(missing.pid) == 127);
    child::close_fd(missing.output);
}

// --service: a stand-in for the mods service. A request thread starts a helper and ends; the pid goes to stdout, then
// the "service" waits for its own end. The helper (sleep) never reads its input, so only the death signal ends it.
int run_as_service() {
    child::Child helper;
    std::thread([&] { helper = child::spawn("/bin/sleep", {"60"}, false); }).join();
    const std::string line = std::to_string(helper.pid) + "\n";
    if (!child::write_all(1, line)) return 1;
    for (;;) ::pause();
}

extern "C" char** environ;

enum class NameKill { sent, no_pkill, failed };

// pkill -TERM -f <pattern>, run directly: through a shell, the shell's own command line would hold the pattern too.
NameKill kill_by_name(const std::string& pattern) {
    std::string owned[] = {"pkill", "-TERM", "-f", pattern};
    char* arguments[] = {owned[0].data(), owned[1].data(), owned[2].data(), owned[3].data(), nullptr};
    pid_t pkill = 0;
    if (::posix_spawnp(&pkill, "pkill", nullptr, nullptr, arguments, environ) != 0) return NameKill::no_pkill;
    int status = 0;
    pid_t reaped = -1;
    do reaped = ::waitpid(pkill, &status, 0);
    while (reaped < 0 && errno == EINTR);
    if (reaped != pkill) return NameKill::failed;
    constexpr int kSpawnedButNotExecuted = 127;
    if (WIFEXITED(status) && WEXITSTATUS(status) == kSpawnedButNotExecuted) return NameKill::no_pkill;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? NameKill::sent : NameKill::failed;
}

// How the test ends the stand-in service: by its pid alone, by its whole process group (as Ctrl-C in a terminal or a
// supervisor's group kill would), or by name (pkill), which also matches every fork sharing its command line.
enum class ServiceKill { process, group, name };

// This test binary's own file, so the stand-in service is the same build even when started through a renamed link.
std::filesystem::path own_executable() {
#if defined(__APPLE__)
    std::uint32_t size = 0;
    // dyld reports the required buffer size, including the terminating null.
    if (::_NSGetExecutablePath(nullptr, &size) != -1 || size == 0) return {};
    std::vector<char> path(size);
    if (::_NSGetExecutablePath(path.data(), &size) != 0) return {};
    return std::filesystem::canonical(path.data());
#else
    return std::filesystem::read_symlink("/proc/self/exe");
#endif
}

void helper_dies_with_the_service(const ServiceKill kill_scope) {
    const std::filesystem::path self = own_executable();
    CHECK(!self.empty());
    if (self.empty()) return;
    // The trailing "-end" keeps one run's marker from matching another's whose pid it prefixes (1234 and 12345).
    const std::string marker = "eawr-service-" + std::to_string(::getpid()) + "-end";
    child::Child service = child::spawn(self.string(), {"--service", marker}, true);
    std::string line;
    char c = 0;
    while (child::read_some(service.output, &c, 1) == 1 && c != '\n') line += c;
    const pid_t helper = static_cast<pid_t>(std::atoi(line.c_str()));
    CHECK(helper > 0);
    if (helper <= 0) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(!gone(helper)); // alive after the service's request thread ended
    if (kill_scope == ServiceKill::name) {
        const NameKill kill_outcome = kill_by_name(marker);
        if (kill_outcome == NameKill::no_pkill) {
            std::cout << "skipped the kill-by-name case: pkill is not installed\n";
            child::kill_group(service.pid);
            ::kill(helper, SIGKILL);
            child::wait_exit(service.pid);
            child::close_fd(service.input);
            child::close_fd(service.output);
            return;
        }
        CHECK(kill_outcome == NameKill::sent);
    } else if (kill_scope == ServiceKill::group) {
        child::kill_group(service.pid);
    } else {
        ::kill(service.pid, SIGKILL);
    }
    const int killed_by = kill_scope == ServiceKill::name ? SIGTERM : SIGKILL;
    CHECK(child::wait_exit(service.pid) == 128 + killed_by);
    bool ended = false;
    for (int tries = 0; tries < 100 && !ended; ++tries) {
        ended = gone(helper);
        if (!ended) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK(ended); // the service died: its helper with it
    if (!ended) ::kill(helper, SIGKILL);
    child::close_fd(service.input);
    child::close_fd(service.output);
}

} // namespace

int main(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN); // as the service: a dead helper's pipe is a write error
    // --service <marker>: the stand-in service; the marker is only there so a test can kill it by name.
    if (argc == 3 && std::strcmp(argv[1], "--service") == 0) return run_as_service();
    helper_outlives_the_thread_that_started_it();
    spawn_from_many_threads();
    helper_dies_with_the_service(ServiceKill::process);
    helper_dies_with_the_service(ServiceKill::group);
    helper_dies_with_the_service(ServiceKill::name);
    if (g_failures == 0) std::cout << "mods service posix child: ok\n";
    return g_failures == 0 ? 0 : 1;
}
