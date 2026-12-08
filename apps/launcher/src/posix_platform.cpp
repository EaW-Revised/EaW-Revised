// The POSIX implementations behind launcher_flow's interfaces: Linux, and macOS where its kernel differs (kqueue for
// pidfd, inotify and PR_SET_PDEATHSIG; osascript dialogs for zenity and kdialog). Windows is win_*.cpp.
#include "posix_platform.hpp"

#include "launcher_state.hpp"
#include "watchdog_policy.hpp"
#include "linux_watchdog.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/event.h>
#else
#include <poll.h>
#include <sys/inotify.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif

extern char** environ;

namespace eawr::launcher {

std::optional<JsonValue> read_watchdog_document(const fs::path& path, std::size_t limit) {
    std::ifstream input(path, std::ios::binary);
    std::string text(limit + 1, '\0');
    input.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<std::size_t>(input.gcount()));
    if (text.size() > limit) return std::nullopt;
    return parse_json(text);
}

bool write_watchdog_document(const fs::path& path, const std::string& text) {
    const fs::path temporary = path.string() + ".tmp";
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    output << text;
    output.close();
    if (!output) return false;
    std::error_code error;
    fs::rename(temporary, path, error);
    return !error;
}

std::string utf8_from_wide(const std::wstring& text) {
    std::string out;
    for (const wchar_t wide : text) {
        auto c = static_cast<std::uint32_t>(wide);
        if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) c = 0xFFFD;
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else if (c < 0x800) {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xE0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

std::wstring wide_from_utf8(const std::string& text) {
    std::wstring out;
    for (std::size_t index = 0; index < text.size();) {
        const auto lead = static_cast<unsigned char>(text[index]);
        const std::size_t length = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xE ? 3 : (lead >> 3) == 0x1E ? 4 : 0;
        std::uint32_t c = length == 1 ? lead : length == 2 ? (lead & 0x1F) : length == 3 ? (lead & 0x0F) : (lead & 0x07);
        bool valid = length != 0 && index + length <= text.size();
        for (std::size_t part = 1; valid && part < length; ++part) {
            const auto next = static_cast<unsigned char>(text[index + part]);
            valid = (next & 0xC0) == 0x80;
            c = (c << 6) | (next & 0x3F);
        }
        if (!valid || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) {
            out += static_cast<wchar_t>(0xFFFD);
            ++index;
            continue;
        }
        out += static_cast<wchar_t>(c);
        index += length;
    }
    return out;
}

namespace {

std::string error_text(int code) { return std::string(std::strerror(code)) + " (errno " + std::to_string(code) + ")"; }

// Owned argv strings and the pointer array execv takes.
struct Arguments {
    std::vector<std::string> owned;
    std::vector<char*> pointers;
    Arguments(const fs::path& program, const std::vector<std::wstring>& args) {
        owned.push_back(program.string());
        for (const auto& argument : args) owned.push_back(utf8_from_wide(argument));
        for (auto& argument : owned) pointers.push_back(argument.data());
        pointers.push_back(nullptr);
    }
};

void close_fd(int& fd) {
    if (fd >= 0) ::close(fd);
    fd = -1;
}

int exit_code_of(int status) {
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

// pipe2 needs macOS 27; the build targets older releases. The two-step form is safe here: the launch loop's thread is
// the only one that forks, and the watchdog thread's prompt is spawned with POSIX_SPAWN_CLOEXEC_DEFAULT.
bool open_cloexec_pipe(int (&ends)[2]) {
#if defined(__APPLE__)
    if (::pipe(ends) != 0) return false;
    if (::fcntl(ends[0], F_SETFD, FD_CLOEXEC) == 0 && ::fcntl(ends[1], F_SETFD, FD_CLOEXEC) == 0) return true;
    close_fd(ends[0]);
    close_fd(ends[1]);
    return false;
#else
    return ::pipe2(ends, O_CLOEXEC) == 0;
#endif
}

#if defined(__APPLE__)
// macOS has no PR_SET_PDEATHSIG. A sentinel process stands in for it: it watches the launcher and the child with
// kqueue, sends the child SIGTERM when the launcher ends first (as PR_SET_PDEATHSIG does on Linux) and exits quietly
// when the child ends first. Double-forked so launchd reaps it; the launcher is threaded, so the sentinel and the
// intermediate call only async-signal-safe system calls. The mods service has the same guard (posix_child.cpp).
[[noreturn]] void watch_for_launcher_exit(const pid_t launcher, const pid_t child, const int descriptor_limit) {
    // Its own session: Ctrl-C or a group kill that ends the launcher must not end the sentinel in the same instant.
    ::setsid();
    // Nor a kill by name (pkill, killall): this fork has the launcher's command line, so it matches too. SIGKILL still
    // ends it, so only a deliberate hard kill can orphan the child.
    struct sigaction ignore{};
    ignore.sa_handler = SIG_IGN;
    for (const int termination_signal : {SIGTERM, SIGINT, SIGHUP, SIGQUIT})
        ::sigaction(termination_signal, &ignore, nullptr);
    // An inherited gate pipe end would keep the held child from ever seeing the launcher's end.
    for (int fd = 0; fd < descriptor_limit; ++fd) ::close(fd);
    const int queue = ::kqueue();
    if (queue < 0) {
        ::kill(child, SIGTERM); // cannot watch: end the child now rather than risk an orphan
        ::_exit(1);
    }
    struct kevent watched[2];
    EV_SET(&watched[0], launcher, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, nullptr);
    EV_SET(&watched[1], child, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, nullptr);
    // A process that is already gone fails to register (ESRCH) and is reported by kevent as an error event.
    struct kevent fired{};
    int fired_count = -1;
    do fired_count = ::kevent(queue, watched, static_cast<int>(std::size(watched)), &fired, 1, nullptr);
    while (fired_count < 0 && errno == EINTR);
    // A failed wait, or a registration that failed for any reason but ESRCH, ends the child too, as above: a guard
    // that cannot watch must not leave an orphan behind.
    const bool watch_failed = fired_count < 0 || ((fired.flags & EV_ERROR) != 0 && fired.data != ESRCH);
    const bool launcher_ended = watch_failed || fired.ident == static_cast<std::uintptr_t>(launcher);
    if (launcher_ended) ::kill(child, SIGTERM);
    ::_exit(0);
}

// False when a fork failed: the child then has no death guard.
bool start_launcher_exit_sentinel(const pid_t child) {
    const pid_t launcher = ::getpid();
    // Read before the fork: getdtablesize is not async-signal-safe, so the forked sentinel must not call it.
    const int descriptor_limit = ::getdtablesize();
    const pid_t intermediate = ::fork();
    if (intermediate < 0) return false;
    if (intermediate == 0) {
        const pid_t sentinel = ::fork();
        if (sentinel == 0) watch_for_launcher_exit(launcher, child, descriptor_limit);
        ::_exit(sentinel < 0 ? 1 : 0);
    }
    int status = 0;
    pid_t reaped = -1;
    do reaped = ::waitpid(intermediate, &status, 0);
    while (reaped < 0 && errno == EINTR);
    // A failed wait proves nothing about the sentinel's fork: only a reaped, clean exit does.
    return reaped == intermediate && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

// The manager's request folder, watched for added, removed and renamed entries (a request is written and renamed in).
int open_request_watch(const fs::path& directory) { return ::open(directory.c_str(), O_EVTONLY | O_CLOEXEC); }

// Sleeps until the child exits, a watched request folder changes or the timeout passes.
class ChildWakeups {
public:
    ChildWakeups(const pid_t child, const int request_watch) : queue_(::kqueue()) {
        if (queue_ < 0) return; // a kqueue is never inherited across fork, so it needs no close-on-exec flag
        struct kevent exit_event{};
        EV_SET(&exit_event, child, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, nullptr);
        sees_exit_ = ::kevent(queue_, &exit_event, 1, nullptr, 0, nullptr) == 0;
        if (request_watch < 0) return;
        struct kevent folder_event{};
        EV_SET(&folder_event, request_watch, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_WRITE, 0, nullptr);
        watches_requests_ = ::kevent(queue_, &folder_event, 1, nullptr, 0, nullptr) == 0;
    }
    ChildWakeups(const ChildWakeups&) = delete;
    ChildWakeups& operator=(const ChildWakeups&) = delete;
    ~ChildWakeups() { close_fd(queue_); }

    bool sees_exit() const { return sees_exit_; }
    bool watches_requests() const { return watches_requests_; }
    void sleep(const std::uint64_t timeout_ms) {
        const timespec timeout{static_cast<time_t>(timeout_ms / kMillisecondsPerSecond),
                               static_cast<long>((timeout_ms % kMillisecondsPerSecond) * kNanosecondsPerMillisecond)};
        if (queue_ < 0) {
            ::nanosleep(&timeout, nullptr);
            return;
        }
        struct kevent fired{};
        ::kevent(queue_, nullptr, 0, &fired, 1, &timeout); // EV_CLEAR: nothing to drain after a folder change
    }

private:
    static constexpr std::uint64_t kMillisecondsPerSecond = 1000;
    static constexpr long kNanosecondsPerMillisecond = 1000000;
    int queue_ = -1;
    bool sees_exit_ = false;
    bool watches_requests_ = false;
};
#else
int open_request_watch(const fs::path& directory) {
    int watch = ::inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (watch >= 0 && ::inotify_add_watch(watch, directory.c_str(),
            IN_CREATE | IN_MOVED_TO | IN_CLOSE_WRITE | IN_MODIFY | IN_DELETE) < 0) close_fd(watch);
    return watch;
}

// Sleeps on the child's pidfd and the request folder's inotify descriptor until one fires or the timeout passes.
class ChildWakeups {
public:
    ChildWakeups(const pid_t child, const int request_watch)
        : pidfd_(static_cast<int>(::syscall(SYS_pidfd_open, child, 0))), request_watch_(request_watch) {}
    ChildWakeups(const ChildWakeups&) = delete;
    ChildWakeups& operator=(const ChildWakeups&) = delete;
    ~ChildWakeups() { close_fd(pidfd_); }

    // Without a pidfd (an old kernel) the caller sleeps in short steps instead.
    bool sees_exit() const { return pidfd_ >= 0; }
    bool watches_requests() const { return request_watch_ >= 0; }
    void sleep(const std::uint64_t timeout_ms) {
        pollfd fds[2];
        nfds_t count = 0;
        if (pidfd_ >= 0) fds[count++] = {pidfd_, POLLIN, 0};
        if (request_watch_ >= 0) fds[count++] = {request_watch_, POLLIN, 0};
        const int woke = ::poll(fds, count, static_cast<int>(timeout_ms));
        if (woke <= 0 || request_watch_ < 0 || (fds[count - 1].revents & POLLIN) == 0) return;
        char events[4096];
        while (::read(request_watch_, events, sizeof events) > 0) {}
    }

private:
    int pidfd_ = -1;
    int request_watch_ = -1;
};
#endif

class PosixProcessRunner final : public ProcessRunner {
public:
    PosixProcessRunner() = default;
    PosixProcessRunner(const PosixProcessRunner&) = delete;
    PosixProcessRunner& operator=(const PosixProcessRunner&) = delete;
    ~PosixProcessRunner() override { close_fd(watch_); }

    void configure_watchdog(const fs::path& directory, bool show) override { watchdog_.configure(directory, show); }
    std::string watchdog_token() const override { return watchdog_.token(); }
    bool session_closed() const override { return watchdog_.session_closed(); }

    void watch_requests(const fs::path& directory) override {
        close_fd(watch_);
        watch_ = open_request_watch(directory);
    }
    // Godot's user:// follows XDG_DATA_HOME on Linux and HOME on macOS, as on Windows it follows APPDATA.
    void set_appdata(const std::optional<fs::path>& folder) override { data_home_ = folder; }

    bool start_detached(const fs::path& exe, const std::vector<std::wstring>& args, const fs::path& cwd) override {
        // A session of its own, reparented to init by the double fork: it survives this launcher.
        Arguments argv(exe, args);
        const pid_t first = ::fork();
        if (first < 0) return false;
        if (first == 0) {
            ::setsid();
            if (::fork() != 0) ::_exit(0);
            if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) ::_exit(127);
            ::execv(argv.pointers[0], argv.pointers.data());
            ::_exit(127);
        }
        int status = 0;
        while (::waitpid(first, &status, 0) < 0 && errno == EINTR) {}
        return WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }

    ChildResult run(const fs::path& exe, const std::vector<std::wstring>& args, const fs::path& working_directory) override {
        return run_monitored(exe, args, working_directory, {}, {});
    }

    ChildResult run_monitored(const fs::path& exe, const std::vector<std::wstring>& args, const fs::path& working_directory,
                              const std::function<void()>& poll, const std::function<bool(unsigned)>& started) override {
        ChildResult result;
        Arguments argv(exe, args);
        // An extra instance's game: the inherited environment with only kGodotDataHomeVariable replaced.
        std::vector<std::string> environment;
        std::vector<char*> envp;
        if (data_home_) {
            const std::string data_home_prefix = std::string(kGodotDataHomeVariable) + "=";
            for (char** entry = environ; *entry != nullptr; ++entry) {
                const bool is_data_home = std::strncmp(*entry, data_home_prefix.c_str(), data_home_prefix.size()) == 0;
                if (!is_data_home) environment.emplace_back(*entry);
            }
            environment.push_back(data_home_prefix + data_home_->string());
            for (auto& entry : environment) envp.push_back(entry.data());
            envp.push_back(nullptr);
        }
        // gate: the child waits on it until the launcher has published it (Windows starts it suspended);
        // report: an exec failure's errno comes back on it, and a successful exec closes it.
        int gate[2] = {-1, -1}, report[2] = {-1, -1};
        if (!open_cloexec_pipe(gate) || !open_cloexec_pipe(report)) {
            result.error = "could not prepare the child process: " + error_text(errno);
            close_fd(gate[0]); close_fd(gate[1]); close_fd(report[0]); close_fd(report[1]);
            return result;
        }
        const pid_t parent = ::getpid();
        const auto begin = std::chrono::steady_clock::now();
        const pid_t pid = ::fork();
        if (pid == 0) {
            ::setpgid(0, 0);
#if !defined(__APPLE__)
            ::prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif
            if (::getppid() != parent) ::_exit(127);
            // Only the launcher may hold the gate's write end: if it dies before releasing the gate (on macOS, before
            // its sentinel exists), this read then ends instead of waiting forever.
            close_fd(gate[1]);
            char go = 0;
            if (::read(gate[0], &go, 1) != 1) ::_exit(127);
            int failure = 0;
            const int null = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
            if (null < 0 || ::dup2(null, 0) < 0) failure = errno;
            else if (!working_directory.empty() && ::chdir(working_directory.c_str()) != 0) failure = errno;
            else {
                if (data_home_) ::execve(argv.pointers[0], argv.pointers.data(), envp.data());
                else ::execv(argv.pointers[0], argv.pointers.data());
                failure = errno;
            }
            [[maybe_unused]] const auto written = ::write(report[1], &failure, sizeof failure);
            ::_exit(127);
        }
        close_fd(gate[0]);
        close_fd(report[1]);
        if (pid < 0) {
            result.error = error_text(errno);
            close_fd(gate[1]); close_fd(report[0]);
            return result;
        }
        ::setpgid(pid, pid);
        const auto abandon = [&](std::string why) {
            ::kill(-pid, SIGKILL);
            int status = 0;
            while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            close_fd(gate[1]); close_fd(report[0]);
            result.started = false;
            result.error = std::move(why);
            return result;
        };
#if defined(__APPLE__)
        if (!start_launcher_exit_sentinel(pid))
            return abandon("could not guard the child process against the launcher's end");
#endif
        const bool manager = static_cast<bool>(poll);
        if (manager) watchdog_.prepare_manager();
        if (started && !started(static_cast<unsigned>(pid))) return abandon("could not publish the running game state");
        if (::write(gate[1], "g", 1) != 1) return abandon("could not start the child: " + error_text(errno));
        close_fd(gate[1]);
        int failure = 0;
        ssize_t got = 0;
        while ((got = ::read(report[0], &failure, sizeof failure)) < 0 && errno == EINTR) {}
        close_fd(report[0]);
        if (got == static_cast<ssize_t>(sizeof failure)) return abandon(error_text(failure));
        result.started = true;
        watchdog_.started(pid, manager);

        // Sleep until the child exits and, for the manager (it has a poll), until the request folder changes: a launch
        // request wakes it at once, the timeout is only a safety net. Unable to see the exit, the timeout is short.
        ChildWakeups wakeups(pid, manager ? watch_ : -1);
        int status = 0;
        int watchdog_reason = 0;
        for (;;) {
            const pid_t done = watchdog_.wait(pid, &status, manager, watchdog_reason);
            if (done == pid) break;
            if (done < 0 && errno != EINTR) { status = 1 << 8; break; }
            const auto timeout = wakeups.sees_exit()
                ? std::min<std::uint64_t>(child_wait_ms(manager, wakeups.watches_requests()), 1000) : 100;
            wakeups.sleep(timeout);
            if (poll && !watchdog_.session_closed()) poll();
        }
        result.exit_code = static_cast<unsigned>(watchdog_reason ? watchdog_reason : exit_code_of(status));
        result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        return result;
    }

private:
    int watch_ = -1;
    std::optional<fs::path> data_home_;
    LinuxWatchdog watchdog_;
};

// The text a dialog program printed and its exit code; nullopt when it could not run.
struct Output {
    int code = 1;
    std::string text;
};
std::optional<Output> capture(const std::vector<std::string>& command) {
    int out[2] = {-1, -1};
    if (!open_cloexec_pipe(out)) return std::nullopt;
    std::vector<std::string> owned(command);
    std::vector<char*> argv;
    for (auto& argument : owned) argv.push_back(argument.data());
    argv.push_back(nullptr);
    const pid_t pid = ::fork();
    if (pid == 0) {
        if (::dup2(out[1], 1) < 0) ::_exit(127);
        ::execvp(argv[0], argv.data());
        ::_exit(127);
    }
    close_fd(out[1]);
    if (pid < 0) { close_fd(out[0]); return std::nullopt; }
    Output output;
    char buffer[4096];
    for (;;) {
        const ssize_t got = ::read(out[0], buffer, sizeof buffer);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        output.text.append(buffer, static_cast<std::size_t>(got));
    }
    close_fd(out[0]);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    output.code = exit_code_of(status);
    if (output.code == 127) return std::nullopt;
    while (!output.text.empty() && (output.text.back() == '\n' || output.text.back() == '\r')) output.text.pop_back();
    return output;
}

#if !defined(__APPLE__)
bool on_path(const std::string& program) {
    const char* path = std::getenv("PATH");
    if (path == nullptr) return false;
    std::string folders(path);
    for (std::size_t start = 0; start <= folders.size();) {
        const auto end = std::min(folders.find(':', start), folders.size());
        const auto folder = folders.substr(start, end - start);
        if (!folder.empty() && ::access((fs::path(folder) / program).c_str(), X_OK) == 0) return true;
        start = end + 1;
    }
    return false;
}

#endif

class HeadlessUi final : public Ui {
public:
    void show_error(const std::string& title, const std::string& message) override {
        const std::string text = title + ": " + message + "\n";
        [[maybe_unused]] const auto written = ::write(2, text.data(), text.size());
    }
    Pick pick_install(const std::vector<Install>&, const std::string&) override { return {}; }
    std::optional<fs::path> browse_for_folder(const std::string&) override { return std::nullopt; }
};

#if !defined(__APPLE__)
// zenity (GNOME and most desktops) or kdialog (KDE): the picker is a list with one row per install and a last row
// that opens the folder picker.
class DialogUi final : public Ui {
public:
    explicit DialogUi(bool zenity) : zenity_(zenity) {}

    void show_error(const std::string& title, const std::string& message) override {
        const auto shown = zenity_
            ? capture({"zenity", "--error", "--no-markup", "--width=520", "--title=" + title, "--text=" + message})
            : capture({"kdialog", "--title", title, "--error", message});
        if (!shown) headless_.show_error(title, message);
    }

    Pick pick_install(const std::vector<Install>& installs, const std::string& heading) override {
        const std::string browse = "Browse for the folder...";
        std::vector<std::string> command;
        if (zenity_) {
            command = {"zenity", "--list", "--title=Empire at War Revised", "--text=" + heading, "--width=720", "--height=360",
                       "--column=#", "--column=Folder", "--column=Found by", "--hide-column=1", "--print-column=1"};
            for (std::size_t index = 0; index < installs.size(); ++index)
                command.insert(command.end(), {std::to_string(index), path_to_utf8(installs[index].root), installs[index].source});
            command.insert(command.end(), {"browse", browse, ""});
        } else {
            command = {"kdialog", "--title", "Empire at War Revised", "--menu", heading};
            for (std::size_t index = 0; index < installs.size(); ++index)
                command.insert(command.end(), {std::to_string(index), path_to_utf8(installs[index].root) + " (" + installs[index].source + ")"});
            command.insert(command.end(), {"browse", browse});
        }
        const auto chosen = capture(command);
        Pick pick;
        if (!chosen) {
            pick.kind = Pick::Kind::cancel;
            return pick;
        }
        if (chosen->code != 0 || chosen->text.empty()) return pick;
        if (chosen->text == "browse") {
            pick.kind = Pick::Kind::browse;
            return pick;
        }
        char* end = nullptr;
        const unsigned long index = std::strtoul(chosen->text.c_str(), &end, 10);
        if (end != nullptr && *end == '\0' && index < installs.size()) {
            pick.kind = Pick::Kind::install;
            pick.index = index;
        }
        return pick;
    }

    std::optional<fs::path> browse_for_folder(const std::string& prompt) override {
        const char* home = std::getenv("HOME");
        const auto chosen = zenity_
            ? capture({"zenity", "--file-selection", "--directory", "--title=" + prompt})
            : capture({"kdialog", "--title", prompt, "--getexistingdirectory", home != nullptr ? home : "/"});
        if (!chosen || chosen->code != 0 || chosen->text.empty()) return std::nullopt;
        return path_from_utf8(chosen->text);
    }

private:
    bool zenity_;
    HeadlessUi headless_;
};
#endif

#if defined(__APPLE__)
// The system's own dialogs through osascript. Every text reaches the script as an argument (`item n of argv`), never
// inside the script source, so a folder name can not change what the script does.
class AppleScriptUi final : public Ui {
public:
    void show_error(const std::string& title, const std::string& message) override {
        const auto shown = run_script(kAlertScript, {title, message});
        // OK exits 0; anything else means no alert was seen (no GUI session, for example over SSH).
        if (!shown || shown->code != 0) headless_.show_error(title, message);
    }

    Pick pick_install(const std::vector<Install>& installs, const std::string& heading) override {
        // One numbered row per install ("1. <folder> (Steam)") and the Browse row; the number leads the chosen row back
        // to its install, as the rows themselves need not be unique.
        // argv items 1 and 2 are the title and heading; the rows start at item 3.
        std::vector<std::string> script_arguments{kDialogTitle, heading};
        for (std::size_t index = 0; index < installs.size(); ++index) {
            const Install& install = installs[index];
            const std::string number = std::to_string(index + 1);
            script_arguments.push_back(number + ". " + path_to_utf8(install.root) + " (" + install.source + ")");
        }
        script_arguments.push_back(kBrowseRow);
        const auto chosen = run_script(kPickInstallScript, script_arguments);
        Pick pick;
        if (!chosen || chosen->code != 0 || chosen->text.empty()) return pick;
        if (chosen->text == kBrowseRow) {
            pick.kind = Pick::Kind::browse;
            return pick;
        }
        char* end = nullptr;
        const unsigned long number = std::strtoul(chosen->text.c_str(), &end, 10);
        if (end != nullptr && *end == '.' && number >= 1 && number <= installs.size()) {
            pick.kind = Pick::Kind::install;
            pick.index = number - 1;
        }
        return pick;
    }

    std::optional<fs::path> browse_for_folder(const std::string& prompt) override {
        const auto chosen = run_script(kChooseFolderScript, {prompt});
        if (!chosen || chosen->code != 0 || chosen->text.empty()) return std::nullopt;
        std::string folder = chosen->text;
        if (folder.size() > 1 && folder.back() == '/') folder.pop_back(); // osascript ends a folder's path with '/'
        return path_from_utf8(folder);
    }

private:
    static constexpr const char* kDialogTitle = "Empire at War Revised";
    static constexpr const char* kBrowseRow = "Browse for the folder...";

    // The scripts, as the lines between "on run argv" and "end run". Texts are only ever `item n of argv`.
    inline static const std::vector<std::string> kAlertScript{
        "display alert (item 1 of argv) message (item 2 of argv) as critical"};
    inline static const std::vector<std::string> kPickInstallScript{
        "set picked to choose from list (items 3 thru -1 of argv) with title (item 1 of argv) "
        "with prompt (item 2 of argv) default items {item 3 of argv}",
        "if picked is false then return \"\"",
        "return item 1 of picked"};
    inline static const std::vector<std::string> kChooseFolderScript{
        "return POSIX path of (choose folder with prompt (item 1 of argv))"};

    // Runs one of the scripts above with `texts` as its arguments; a cancelled dialog exits 1.
    static std::optional<Output> run_script(const std::vector<std::string>& body,
                                            const std::vector<std::string>& texts) {
        std::vector<std::string> command{"/usr/bin/osascript", "-e", "on run argv"};
        for (const std::string& line : body) command.insert(command.end(), {"-e", line});
        // "--": a text that starts with "-" stays an argument, never an osascript option or script source.
        command.insert(command.end(), {"-e", "end run", "--"});
        command.insert(command.end(), texts.begin(), texts.end());
        return capture(command);
    }

    HeadlessUi headless_;
};
#endif

} // namespace

std::unique_ptr<ProcessRunner> make_posix_process_runner() { return std::make_unique<PosixProcessRunner>(); }

std::unique_ptr<Ui> make_posix_ui() {
#if defined(__APPLE__)
    return std::make_unique<AppleScriptUi>();
#else
    if (on_path("zenity")) return std::make_unique<DialogUi>(true);
    if (on_path("kdialog")) return std::make_unique<DialogUi>(false);
    return make_headless_ui();
#endif
}

std::unique_ptr<Ui> make_headless_ui() { return std::make_unique<HeadlessUi>(); }

} // namespace eawr::launcher
