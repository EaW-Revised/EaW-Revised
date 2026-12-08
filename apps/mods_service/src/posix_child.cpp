#include "posix_child.hpp"
#ifndef _WIN32
#include <cerrno>
#include <condition_variable>
#include <csignal>
#include <deque>
#include <fcntl.h>
#include <filesystem>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <cstdint>
#include <mach-o/dyld.h>
#include <sys/event.h>
#else
#include <sys/prctl.h>
#endif

namespace eawr::mods_service::posix_child {

std::string own_directory() {
#if defined(__APPLE__)
    std::uint32_t size = 0;
    // dyld reports the required buffer size, including the terminating null.
    if (::_NSGetExecutablePath(nullptr, &size) != -1 || size == 0) return std::string();
    std::vector<char> buffer(size);
    if (::_NSGetExecutablePath(buffer.data(), &size) != 0) return std::string();
    // dyld gives the path as launched (it may be relative); canonical matches what /proc/self/exe gives on Linux.
    std::error_code error;
    const auto self = std::filesystem::canonical(buffer.data(), error);
    return error ? std::string() : self.parent_path().string();
#else
    std::error_code error;
    const auto self = std::filesystem::read_symlink("/proc/self/exe", error);
    return error ? std::string() : self.parent_path().string();
#endif
}

namespace {

// pipe2 needs macOS 27; the build targets older releases. The two-step form is safe here because every fork in the
// service happens on the Spawner thread, so no other fork can inherit the pipe between pipe() and fcntl().
bool open_cloexec_pipe(int (&ends)[2]) {
#if defined(__APPLE__)
    if (::pipe(ends) != 0) return false;
    if (::fcntl(ends[0], F_SETFD, FD_CLOEXEC) == 0 && ::fcntl(ends[1], F_SETFD, FD_CLOEXEC) == 0) return true;
    ::close(ends[0]); ::close(ends[1]);
    ends[0] = ends[1] = -1;
    return false;
#else
    return ::pipe2(ends, O_CLOEXEC) == 0;
#endif
}

#if defined(__APPLE__)
// macOS has no PR_SET_PDEATHSIG. A sentinel process stands in for it: it watches the service and the helper with
// kqueue, kills the helper's process group when the service ends first, and exits quietly when the helper ends first.
// It is double-forked so launchd, not the service, reaps it. Because the service is threaded, the sentinel and the
// intermediate call only async-signal-safe system calls.
[[noreturn]] void watch_for_service_exit(const pid_t service, const pid_t helper, const int descriptor_limit) {
    // Leave the service's session and group: a group signal (Ctrl-C, a supervisor's group kill) that ends the service
    // must not end its sentinels in the same instant, or the helpers it guards are orphaned.
    ::setsid();
    // Nor a kill by name (pkill, killall): this fork has the service's command line, so it matches too. SIGKILL still
    // ends it, so only a deliberate hard kill can orphan the helper.
    struct sigaction ignore{};
    ignore.sa_handler = SIG_IGN;
    for (const int termination_signal : {SIGTERM, SIGINT, SIGHUP, SIGQUIT})
        ::sigaction(termination_signal, &ignore, nullptr);
    // Inherited pipe ends (other helpers' stdin) would keep those helpers from ever seeing end of input.
    for (int fd = 0; fd < descriptor_limit; ++fd) ::close(fd);
    const int queue = ::kqueue();
    if (queue < 0) {
        ::kill(-helper, SIGKILL); // cannot watch: end the helper now rather than risk an orphan
        ::_exit(1);
    }
    struct kevent watched[2];
    EV_SET(&watched[0], service, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, nullptr);
    EV_SET(&watched[1], helper, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, nullptr);
    // A process that is already gone fails to register (ESRCH) and is reported by kevent as an error event.
    struct kevent fired{};
    int fired_count = -1;
    do fired_count = ::kevent(queue, watched, 2, &fired, 1, nullptr);
    while (fired_count < 0 && errno == EINTR);
    // A registration that failed for any reason but ESRCH means no watch at all, as a failed wait does.
    const bool watch_failed = fired_count < 0 || ((fired.flags & EV_ERROR) != 0 && fired.data != ESRCH);
    if (watch_failed) {
        ::kill(-helper, SIGKILL); // cannot watch: end the helper now rather than risk an orphan
        ::_exit(1);
    }
    const bool service_ended = fired.ident == static_cast<std::uintptr_t>(service);
    if (service_ended) ::kill(-helper, SIGKILL);
    ::_exit(0);
}

// Starts the sentinel for `helper`; false when the fork failed (the helper then has no death guard).
bool start_service_exit_sentinel(const pid_t helper) {
    const pid_t service = ::getpid();
    // Read before the fork: getdtablesize is not async-signal-safe, so the forked sentinel must not call it.
    const int descriptor_limit = ::getdtablesize();
    const pid_t intermediate = ::fork();
    if (intermediate < 0) return false;
    if (intermediate == 0) {
        const pid_t sentinel = ::fork();
        if (sentinel == 0) watch_for_service_exit(service, helper, descriptor_limit);
        ::_exit(sentinel < 0 ? 1 : 0);
    }
    int status = 0;
    pid_t reaped = -1;
    do reaped = ::waitpid(intermediate, &status, 0);
    while (reaped < 0 && errno == EINTR);
    // A failed wait proves nothing about the sentinel's fork: only a reaped, clean exit does.
    return reaped == intermediate && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
#endif

Child start_child(const std::string& executable, const std::vector<std::string>& arguments, const bool with_input) {
    int out[2] = {-1, -1}, in[2] = {-1, -1};
    if (!open_cloexec_pipe(out)) throw std::runtime_error("cannot create helper pipe");
    if (with_input && !open_cloexec_pipe(in)) {
        ::close(out[0]); ::close(out[1]);
        throw std::runtime_error("cannot create helper pipe");
    }
    // Built before fork: the child only calls async-signal-safe functions.
    std::vector<std::string> owned{executable};
    owned.insert(owned.end(), arguments.begin(), arguments.end());
    std::vector<char*> argv;
    for (auto& argument : owned) argv.push_back(argument.data());
    argv.push_back(nullptr);
    const pid_t parent = ::getpid();
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::setpgid(0, 0);
#if !defined(__APPLE__)
        ::prctl(PR_SET_PDEATHSIG, SIGKILL);
#endif
        if (::getppid() != parent) ::_exit(127); // the service died before the line above
        const int null = ::open("/dev/null", O_RDWR | O_CLOEXEC);
        if (null < 0 || ::dup2(with_input ? in[0] : null, 0) < 0 || ::dup2(out[1], 1) < 0 || ::dup2(null, 2) < 0) ::_exit(127);
        ::execv(argv[0], argv.data());
        ::_exit(127);
    }
    ::close(out[1]);
    if (with_input) ::close(in[0]);
    if (pid < 0) {
        ::close(out[0]);
        if (with_input) ::close(in[1]);
        throw std::runtime_error("cannot start helper");
    }
    ::setpgid(pid, pid); // also from here: the group exists before anyone signals it
#if defined(__APPLE__)
    if (!start_service_exit_sentinel(pid)) {
        // A helper that would outlive a crashed service is worse than a failed request.
        ::kill(-pid, SIGKILL);
        int status = 0;
        ::waitpid(pid, &status, 0);
        ::close(out[0]);
        if (with_input) ::close(in[1]);
        throw std::runtime_error("cannot start helper death sentinel");
    }
#endif
    return Child{pid, with_input ? in[1] : -1, out[0]};
}

// PR_SET_PDEATHSIG fires when the THREAD that forked the child ends, not only the process. Requests run on worker
// threads that end with their request, while a records helper is kept for the next one: every fork happens on this
// one thread, which lives as long as the service, so a helper dies with the service and never with a request.
class Spawner {
public:
    Spawner() { std::thread([this] { serve(); }).detach(); }

    Child run(const std::string& executable, const std::vector<std::string>& arguments, const bool with_input) {
        std::packaged_task<Child()> task([&] { return start_child(executable, arguments, with_input); });
        auto result = task.get_future();
        {
            std::lock_guard lock(mutex_);
            tasks_.push_back(std::move(task));
        }
        wake_.notify_one();
        return result.get(); // rethrows start_child's error
    }

private:
    [[noreturn]] void serve() {
        for (;;) {
            std::packaged_task<Child()> task;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [this] { return !tasks_.empty(); });
                task = std::move(tasks_.front());
                tasks_.pop_front();
            }
            task();
        }
    }

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::packaged_task<Child()>> tasks_;
};

} // namespace

Child spawn(const std::string& executable, const std::vector<std::string>& arguments, const bool with_input) {
    // Never destroyed: its thread serves until the process ends (a static destructor would race the detached thread).
    static Spawner* const spawner = new Spawner();
    return spawner->run(executable, arguments, with_input);
}

void kill_group(const pid_t pid) {
    if (pid > 0) ::kill(-pid, SIGKILL);
}

int wait_exit(const pid_t pid) {
    if (pid <= 0) return 1;
    int status = 0;
    for (;;) {
        if (::waitpid(pid, &status, 0) == pid) break;
        if (errno != EINTR) return 1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

bool write_all(const int fd, std::string_view bytes) {
    while (!bytes.empty()) {
        const ssize_t written = ::write(fd, bytes.data(), bytes.size());
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return false;
        bytes.remove_prefix(static_cast<std::size_t>(written));
    }
    return true;
}

std::size_t read_some(const int fd, char* buffer, const std::size_t size) {
    for (;;) {
        const ssize_t got = ::read(fd, buffer, size);
        if (got < 0 && errno == EINTR) continue;
        return got > 0 ? static_cast<std::size_t>(got) : 0;
    }
}

void close_fd(int& fd) {
    if (fd >= 0) ::close(fd);
    fd = -1;
}

} // namespace eawr::mods_service::posix_child
#endif
