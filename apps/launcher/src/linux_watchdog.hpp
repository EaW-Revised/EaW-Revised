#pragma once

#include "instance.hpp"
#include "linux_heartbeat.hpp"
#include "launcher_flow.hpp"
#include "text_formats.hpp" // include-guard: keep (declares JsonValue and json_quote)

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cctype>
#include <csignal>
#include <fcntl.h>
#include <mutex>
#include <spawn.h>
#include <string>
#include <system_error>
#include <thread>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace eawr::launcher {

std::optional<JsonValue> read_watchdog_document(const fs::path& path, std::size_t limit);
bool write_watchdog_document(const fs::path& path, const std::string& text);

// Zenity also returns 1 on GTK initialization errors, so inspect its diagnostics for those errors.
inline bool zenity_needs_fallback(int status, std::string diagnostics) {
    if (!WIFEXITED(status)) return true;
    if (WEXITSTATUS(status) == 0) return false;
    if (WEXITSTATUS(status) != 1) return true;
    std::transform(diagnostics.begin(), diagnostics.end(), diagnostics.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return diagnostics.find("cannot open display") != std::string::npos
        || diagnostics.find("can't open display") != std::string::npos
        || diagnostics.find("failed to initialize") != std::string::npos
        || diagnostics.find("error:") != std::string::npos;
}

// Runs independently of the manager and of the launch loop, including while that loop waits for a game.
class LinuxWatchdog {
public:
    ~LinuxWatchdog() {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
        if (directory_.empty()) return;
        std::error_code error;
        for (const char* name : {"watchdog.json", "watchdog.json.tmp", "heartbeat.json", "heartbeat.json.tmp", "force-close.json", "zenity-error.log"})
            fs::remove(directory_ / name, error);
        if (!directory_.empty()) fs::remove(directory_, error);
    }
    void configure(const fs::path& directory, bool show) {
        directory_ = directory;
        show_ = show;
        const auto self = current_process_identity();
        token_ = std::to_string(self.pid) + ":" + self.start_time;
        std::error_code error;
        fs::remove(directory_ / "force-close.json", error);
        try { thread_ = std::thread([this] { run(); }); }
        catch (const std::system_error&) { token_.clear(); }
    }
    const std::string& token() const { return token_; }
    bool session_closed() const { return session_closed_; }
    void prepare_manager() {
        if (directory_.empty()) return;
        std::error_code error;
        fs::remove(directory_ / "heartbeat.json", error);
    }
    void started(pid_t pid, bool manager) {
        std::lock_guard lock(mutex_);
        children_.push_back(pid);
        if (session_closed_) ::kill(-pid, SIGKILL);
        if (manager && !directory_.empty()) {
            watched_ = pid;
            generation_++;
        }
    }
    // waitpid and removal share the lock with the watchdog's signals, preventing signalling a recycled PID.
    pid_t wait(pid_t pid, int* status, bool manager, int& reason) {
        std::lock_guard lock(mutex_);
        const pid_t result = ::waitpid(pid, status, WNOHANG);
        if (result == pid || (result < 0 && errno != EINTR)) {
            children_.erase(std::remove(children_.begin(), children_.end(), pid), children_.end());
            if (manager && watched_ == pid) { watched_ = 0; generation_++; }
            if (manager) { reason = reason_; reason_ = 0; }
        }
        return result;
    }
private:
    std::optional<JsonValue> read(const char* name, std::size_t limit = 4096) const {
        return read_watchdog_document(directory_ / name, limit);
    }
    std::optional<std::uint64_t> heartbeat() const {
        const auto document = read("heartbeat.json");
        if (!document || document->kind != JsonValue::Kind::object) return std::nullopt;
        const auto* token = document->string_member("token");
        const auto* version = document->member("version");
        const auto* sequence = document->member("sequence");
        if (!token || *token != token_ || !version || version->kind != JsonValue::Kind::number || version->number != 1
            || !sequence || sequence->kind != JsonValue::Kind::number || sequence->number < 1 || sequence->number > 9007199254740991.0)
            return std::nullopt;
        return static_cast<std::uint64_t>(sequence->number);
    }
    void check_request() {
        if (session_closed_) return;
        const auto request = read("force-close.json", 1024);
        if (!request || request->kind != JsonValue::Kind::object) return;
        const auto* token = request->string_member("token");
        const auto* action = request->string_member("action");
        if (!token || *token != token_ || !action || *action != "force-close") return;
        std::lock_guard lock(mutex_);
        session_closed_ = true;
        for (const pid_t child : children_) ::kill(-child, SIGKILL);
    }
    bool end_manager(int reason, pid_t pid, unsigned generation) {
        std::lock_guard lock(mutex_);
        if (watched_ != pid || generation_ != generation || watched_ == 0) return false;
        if (::kill(-watched_, SIGKILL) != 0) return false;
        reason_ = reason;
        return true;
    }
    bool status(const HangVerdict& verdict, pid_t pid, std::uint64_t elapsed, const std::string& ended) const {
        const std::string document = "{\"version\":1,\"token\":" + json_quote(token_)
            + ",\"hung\":" + (verdict.hung ? "true" : "false") + ",\"hung_ms\":" + std::to_string(verdict.hung_ms)
            + ",\"prompt\":" + (verdict.prompt ? "true" : "false") + ",\"auto_end\":" + (verdict.auto_end ? "true" : "false")
            + ",\"ended\":" + json_quote(ended) + ",\"pid\":" + std::to_string(verdict.hung ? pid : 0)
            + ",\"probe_ms\":" + std::to_string(verdict.hung ? kProbeTimeoutMs : 0)
            + ",\"since_answer_ms\":" + std::to_string(elapsed) + "}\n";
        return write_watchdog_document(directory_ / "watchdog.json", document);
    }
    static constexpr const char* kBusyPromptText =
        "The mod manager window has not answered for a while. It may just be busy, so you can wait. "
        "Force close ends the mod manager and starts it again; a running game is not affected.";
#if defined(__APPLE__)
    static constexpr const char* kBusyPromptScript =
        "display dialog (item 1 of argv) with title (item 2 of argv) with icon caution "
        "buttons {\"Wait\", \"Force close\"} default button \"Wait\" cancel button \"Wait\"";
#endif
    pid_t prompt(bool use_zenity) const {
        pid_t pid = 0;
        const char* text = kBusyPromptText;
        char* zenity[] = {const_cast<char*>("zenity"), const_cast<char*>("--question"), const_cast<char*>("--title=Revised Launcher is busy"), const_cast<char*>("--ok-label=Force close"), const_cast<char*>("--cancel-label=Wait"), const_cast<char*>("--text"), const_cast<char*>(text), nullptr};
        if (use_zenity) {
            const int error_log = ::open((directory_ / "zenity-error.log").c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
            if (error_log < 0) return 0;
            posix_spawn_file_actions_t actions;
            if (::posix_spawn_file_actions_init(&actions) != 0) { ::close(error_log); return 0; }
            const int setup = ::posix_spawn_file_actions_adddup2(&actions, error_log, STDERR_FILENO);
            const int result = setup == 0 ? ::posix_spawnp(&pid, "zenity", &actions, nullptr, zenity, environ) : setup;
            ::posix_spawn_file_actions_destroy(&actions);
            ::close(error_log);
            return result == 0 ? pid : 0;
        }
        char* kdialog[] = {const_cast<char*>("kdialog"), const_cast<char*>("--title"), const_cast<char*>("Revised Launcher is busy"), const_cast<char*>("--yes-label"), const_cast<char*>("Force close"), const_cast<char*>("--no-label"), const_cast<char*>("Wait"), const_cast<char*>("--yesno"), const_cast<char*>(text), nullptr};
        return ::posix_spawnp(&pid, "kdialog", nullptr, nullptr, kdialog, environ) == 0 ? pid : 0;
    }
#if defined(__APPLE__)
    // macOS has neither zenity nor kdialog: osascript's dialog, where Wait is the cancel button, so it exits 1 and only
    // Force close exits 0, as zenity's --question does. The text reaches the script as an argument, never as source.
    pid_t spawn_osascript_prompt() const {
        std::vector<std::string> arguments{"/usr/bin/osascript", "-e", "on run argv", "-e", kBusyPromptScript,
                                           "-e", "end run", "--", kBusyPromptText, "Revised Launcher is busy"};
        std::vector<char*> osascript;
        for (std::string& argument : arguments) osascript.push_back(argument.data());
        osascript.push_back(nullptr);
        // This thread spawns while the launch loop's thread may hold a just-made pipe that is not yet close-on-exec
        // (posix_platform.cpp, open_cloexec_pipe): the dialog inherits no descriptor but the standard ones.
        posix_spawnattr_t attributes;
        if (::posix_spawnattr_init(&attributes) != 0) return 0;
        posix_spawn_file_actions_t actions;
        if (::posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT) != 0
            || ::posix_spawn_file_actions_init(&actions) != 0) {
            ::posix_spawnattr_destroy(&attributes);
            return 0;
        }
        bool ready = true;
        for (const int standard : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
            // Inheriting a closed descriptor makes posix_spawn fail (EBADF); a launcher started without one still asks.
            const bool is_open = ::fcntl(standard, F_GETFD) != -1;
            if (is_open) ready = ready && ::posix_spawn_file_actions_addinherit_np(&actions, standard) == 0;
        }
        pid_t pid = 0;
        const bool spawned =
            ready && ::posix_spawn(&pid, osascript[0], &actions, &attributes, osascript.data(), environ) == 0;
        ::posix_spawn_file_actions_destroy(&actions);
        ::posix_spawnattr_destroy(&attributes);
        return spawned ? pid : 0;
    }
#endif
    static void close_prompt(pid_t& pid) {
        if (pid <= 0) return;
        ::kill(pid, SIGKILL);
        while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
        pid = 0;
    }
    void run() {
        LinuxHeartbeat state;
        unsigned generation = 0;
        pid_t dialog = 0;
        bool shown = false;
        bool zenity = false;
        std::uint64_t last_sample = 0;
        std::uint64_t last_write = 0;
        StatusSignature written;
        HangVerdict verdict;
        std::string ended;
        while (!stop_) {
            const auto now = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
            check_request();
            pid_t watched;
            unsigned current;
            { std::lock_guard lock(mutex_); watched = watched_; current = generation_; }
            if (current != generation) {
                state = {}; verdict = {}; generation = current; shown = false; last_sample = 0; last_write = 0;
                close_prompt(dialog);
            }
            if (last_sample == 0 || now - last_sample >= sample_interval_ms(verdict.hung || verdict.prompt)) {
                last_sample = now;
                verdict = watched ? state.sample(heartbeat(), now) : HangVerdict{};
                const StatusSignature signature{verdict.hung, verdict.prompt, verdict.auto_end, ended.empty() ? '\0' : ended.front(), static_cast<std::uint32_t>(verdict.hung ? watched : 0)};
                if (should_write_status(signature, written, now, last_write)) {
                    if (status(verdict, watched, state.answered_at_ms && now >= state.answered_at_ms ? now - state.answered_at_ms : 0, ended)) {
                        written = signature;
                        last_write = now;
                    }
                }
            }
            if (!verdict.prompt) { close_prompt(dialog); shown = false; }
            else if (!shown && show_) {
#if defined(__APPLE__)
                zenity = false;
                dialog = spawn_osascript_prompt();
#else
                zenity = true;
                dialog = prompt(true);
                if (!dialog) { zenity = false; dialog = prompt(false); }
#endif
                shown = true;
            }
            if (dialog > 0) {
                int result = 0;
                if (::waitpid(dialog, &result, WNOHANG) == dialog) {
                    dialog = 0;
                    if (WIFEXITED(result) && WEXITSTATUS(result) == 0 && end_manager(kExitLauncherForceClosed, watched, current)) ended = "force";
                    else if (zenity && zenity_needs_fallback(result, zenity_diagnostics())) {
                        zenity = false;
                        dialog = prompt(false);
                    }
                }
            }
            if (verdict.auto_end && end_manager(kExitLauncherAutoEnded, watched, current)) ended = "auto";
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
        close_prompt(dialog);
    }
    std::string zenity_diagnostics() const {
        const int fd = ::open((directory_ / "zenity-error.log").c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return {};
        std::string text(4096, '\0');
        const ssize_t count = ::read(fd, text.data(), text.size());
        ::close(fd);
        text.resize(count > 0 ? static_cast<std::size_t>(count) : 0);
        return text;
    }
    fs::path directory_;
    std::string token_;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> session_closed_{false};
    bool show_ = false;
    std::mutex mutex_;
    std::vector<pid_t> children_;
    pid_t watched_ = 0;
    unsigned generation_ = 0;
    int reason_ = 0;
};
} // namespace eawr::launcher
