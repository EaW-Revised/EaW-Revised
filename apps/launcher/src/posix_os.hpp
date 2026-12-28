#pragma once

#include "error_report.hpp"
#include "launcher_flow.hpp"

#include <optional>
#include <string>
#include <sys/types.h>
#include <vector>

// What posix_platform.cpp needs from the operating system: linux_os.cpp and macos_os.cpp.
namespace eawr::launcher {

// The path of the running program; empty when unknown.
[[nodiscard]] fs::path own_executable();

// A pipe no other program inherits.
[[nodiscard]] bool make_pipe(int (&ends)[2]);

// A descriptor poll() reports as readable once the child has exited; -1 when there is none (then the caller polls).
[[nodiscard]] int open_exit_watch(pid_t child);

// A descriptor poll() reports as readable after a change in a folder.
class FolderWatch {
public:
    FolderWatch() = default;
    FolderWatch(const FolderWatch&) = delete;
    FolderWatch& operator=(const FolderWatch&) = delete;
    ~FolderWatch() { close(); }
    void open(const fs::path& folder);
    void close();
    void drain() const;
    [[nodiscard]] int descriptor() const { return events_; }
private:
    int events_ = -1;
    [[maybe_unused]] int folder_ = -1; // used by the macOS implementation only
};

// Ends the child's process group with SIGTERM when the launcher dies, however it dies.
class ParentDeathGuard {
public:
    ParentDeathGuard() = default;
    ParentDeathGuard(const ParentDeathGuard&) = delete;
    ParentDeathGuard& operator=(const ParentDeathGuard&) = delete;
    ~ParentDeathGuard();
    static void in_child();       // after the fork, before the program starts
    void in_launcher(pid_t child);
private:
    [[maybe_unused]] pid_t helper_ = -1; // used by the macOS implementation only
    [[maybe_unused]] int link_ = -1;
};

// The text a program printed and its exit code; nullopt when it could not run.
struct ProgramOutput {
    int code = 1;
    std::string text;
};
[[nodiscard]] std::optional<ProgramOutput> run_program(const std::vector<std::string>& command);

// Puts the text on the clipboard with the first of these shell commands that works; each reads the text from its input.
[[nodiscard]] bool copy_through(const std::vector<std::string>& shell_commands, const std::string& text);

// The system's dialogs; nullptr when it has none.
[[nodiscard]] std::unique_ptr<Ui> make_dialog_ui();

// Asks whether to end a busy manager; exit code 0 is yes. `first` is the first choice of program, false the fallback.
// Returns the dialog's pid, or 0. Its error text goes to `error_log`.
[[nodiscard]] pid_t spawn_busy_prompt(bool first, const fs::path& error_log, const char* title, const char* text);

} // namespace eawr::launcher
