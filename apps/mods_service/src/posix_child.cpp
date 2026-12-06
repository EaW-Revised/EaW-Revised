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
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace eawr::mods_service::posix_child {

std::string own_directory() {
    std::error_code error;
    const auto self = std::filesystem::read_symlink("/proc/self/exe", error);
    return error ? std::string() : self.parent_path().string();
}

namespace {

Child start_child(const std::string& executable, const std::vector<std::string>& arguments, const bool with_input) {
    int out[2] = {-1, -1}, in[2] = {-1, -1};
    if (::pipe2(out, O_CLOEXEC) != 0) throw std::runtime_error("cannot create helper pipe");
    if (with_input && ::pipe2(in, O_CLOEXEC) != 0) {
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
        ::prctl(PR_SET_PDEATHSIG, SIGKILL);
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
