#include "posix_platform.hpp"

#include "watchdog_policy.hpp"
#include "launcher_state.hpp"
#include "linux_watchdog.hpp"
#include "posix_os.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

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

class PosixProcessRunner final : public ProcessRunner {
public:
    PosixProcessRunner() = default;
    PosixProcessRunner(const PosixProcessRunner&) = delete;
    PosixProcessRunner& operator=(const PosixProcessRunner&) = delete;

    void configure_watchdog(const fs::path& directory, bool show) override { watchdog_.configure(directory, show); }
    std::string watchdog_token() const override { return watchdog_.token(); }
    bool session_closed() const override { return watchdog_.session_closed(); }

    void watch_requests(const fs::path& directory) override {
        watch_.open(directory);
    }
    // Godot's user:// follows kDataHomeVariable, as on Windows it follows APPDATA.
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
        // An extra instance's game: the inherited environment with only kDataHomeVariable replaced.
        std::vector<std::string> environment;
        std::vector<char*> envp;
        if (data_home_) {
            const std::string name = std::string(kDataHomeVariable) + "=";
            for (char** entry = environ; *entry != nullptr; ++entry)
                if (std::strncmp(*entry, name.c_str(), name.size()) != 0) environment.emplace_back(*entry);
            environment.push_back(name + data_home_->string());
            for (auto& entry : environment) envp.push_back(entry.data());
            envp.push_back(nullptr);
        }
        // gate: the child waits on it until the launcher has published it (Windows starts it suspended);
        // report: an exec failure's errno comes back on it, and a successful exec closes it.
        int gate[2] = {-1, -1}, report[2] = {-1, -1};
        if (!make_pipe(gate) || !make_pipe(report)) {
            result.error = "could not prepare the child process: " + error_text(errno);
            close_fd(gate[0]); close_fd(gate[1]); close_fd(report[0]); close_fd(report[1]);
            return result;
        }
        const pid_t parent = ::getpid();
        const auto begin = std::chrono::steady_clock::now();
        const pid_t pid = ::fork();
        if (pid == 0) {
            ::setpgid(0, 0);
            ParentDeathGuard::in_child();
            if (::getppid() != parent) ::_exit(127);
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
        ParentDeathGuard guard;
        guard.in_launcher(pid);

        // Sleep until the child exits and, for the manager (it has a poll), until the request folder changes: a launch
        // request wakes it at once, the timeout is only a safety net. Without an exit watch the timeout is short.
        int exit_watch = open_exit_watch(pid);
        int status = 0;
        int watchdog_reason = 0;
        for (;;) {
            const pid_t done = watchdog_.wait(pid, &status, manager, watchdog_reason);
            if (done == pid) break;
            if (done < 0 && errno != EINTR) { status = 1 << 8; break; }
            pollfd fds[2];
            nfds_t count = 0;
            if (exit_watch >= 0) fds[count++] = {exit_watch, POLLIN, 0};
            const bool watching = static_cast<bool>(poll) && watch_.descriptor() >= 0;
            if (watching) fds[count++] = {watch_.descriptor(), POLLIN, 0};
            const auto timeout = exit_watch >= 0 ? std::min<std::uint64_t>(child_wait_ms(static_cast<bool>(poll), watching), 1000) : 100;
            const int woke = ::poll(fds, count, static_cast<int>(timeout));
            if (woke > 0 && watching && (fds[count - 1].revents & POLLIN) != 0) watch_.drain();
            if (poll && !watchdog_.session_closed()) poll();
        }
        close_fd(exit_watch);
        result.exit_code = static_cast<unsigned>(watchdog_reason ? watchdog_reason : exit_code_of(status));
        result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        return result;
    }

private:
    FolderWatch watch_;
    std::optional<fs::path> data_home_;
    LinuxWatchdog watchdog_;
};

class HeadlessUi final : public Ui {
public:
    void show_error(const std::string& title, const std::string& message) override {
        const std::string text = title + ": " + message + "\n";
        [[maybe_unused]] const auto written = ::write(2, text.data(), text.size());
    }
    Pick pick_install(const std::vector<Install>&, const std::string&) override { return {}; }
    std::optional<fs::path> browse_for_folder(const std::string&) override { return std::nullopt; }
};

} // namespace

std::unique_ptr<ProcessRunner> make_posix_process_runner() { return std::make_unique<PosixProcessRunner>(); }

std::optional<ProgramOutput> run_program(const std::vector<std::string>& command) {
    int out[2] = {-1, -1};
    if (!make_pipe(out)) return std::nullopt;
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
    ProgramOutput output;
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

bool copy_through(const std::vector<std::string>& shell_commands, const std::string& text) {
    for (const auto& command : shell_commands) {
        // A clipboard program stays behind to serve the text: it must not hold our pipe open.
        const auto done = run_program({"/bin/sh", "-c", "printf %s \"$1\" | " + command + " >/dev/null 2>&1", "sh", text});
        if (done && done->code == 0) return true;
    }
    return false;
}

std::unique_ptr<Ui> make_posix_ui() {
    auto dialogs = make_dialog_ui();
    return dialogs ? std::move(dialogs) : make_headless_ui();
}

std::unique_ptr<Ui> make_headless_ui() { return std::make_unique<HeadlessUi>(); }

} // namespace eawr::launcher
