// macOS: kqueue for the child's exit and the request folder, a helper process for the launcher's death, and the
// system's dialogs through osascript (texts are passed as arguments, never as script source).
#include "posix_os.hpp"
#include "posix_platform.hpp"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <sys/event.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace eawr::launcher {

namespace {

constexpr const char* kOsascript = "/usr/bin/osascript";

int new_queue() {
    const int queue = ::kqueue();
    if (queue >= 0) ::fcntl(queue, F_SETFD, FD_CLOEXEC);
    return queue;
}

// osascript with one -e per line; the arguments are `argv` in the script.
std::vector<std::string> script(const std::vector<std::string>& lines, const std::vector<std::string>& arguments) {
    std::vector<std::string> command{kOsascript, "-e", "on run argv"};
    for (const auto& line : lines) command.insert(command.end(), {"-e", line});
    command.insert(command.end(), {"-e", "end run"});
    command.insert(command.end(), arguments.begin(), arguments.end());
    return command;
}

class MacDesktop final : public Desktop {
public:
    bool reveal(const fs::path& file) override { return ran({"/usr/bin/open", "-R", path_to_utf8(file)}); }
    bool open(const fs::path& file) override { return ran({"/usr/bin/open", path_to_utf8(file)}); }
    bool copy(const std::string& text) override { return copy_through({"LC_CTYPE=UTF-8 /usr/bin/pbcopy"}, text); }
    fs::path folder() override {
        const char* home = std::getenv("HOME");
        return home == nullptr ? fs::path() : fs::path(home) / "Desktop";
    }

private:
    static bool ran(const std::vector<std::string>& command) {
        const auto done = run_program(command);
        return done && done->code == 0;
    }
};

class ScriptUi final : public Ui {
public:
    // An alert has three buttons at most: OK, and one that opens the list of choices.
    void show_report(const ErrorReport& report) override {
        const auto choices = error_choices(report);
        if (choices.empty()) return show_error(report.title, report_text(report, false));
        const std::string more = "Logs and Report...";
        const auto answer = run_program(script({"activate",
            "set answer to display alert (item 1 of argv) message (item 2 of argv) as critical buttons {item 3 of argv, \"OK\"} default button \"OK\"",
            "return button returned of answer"}, {report.title, report_text(report, true) + "\n\n" + kPrivacyNote, more}));
        if (!answer || answer->code != 0) return show_error(report.title, report_text(report, false));
        if (answer->text != more) return;
        MacDesktop desktop;
        std::string status = "What do you want to do?";
        for (;;) {
            std::vector<std::string> arguments{report.title, status};
            for (const auto& choice : choices) arguments.push_back(choice.label);
            const auto picked = run_program(script({"activate", "set rows to items 3 thru -1 of argv",
                "set picked to choose from list rows with title (item 1 of argv) with prompt (item 2 of argv) default items {item 1 of rows} cancel button name \"Close\"",
                "if picked is false then return \"\"", "return item 1 of picked"}, arguments));
            if (!picked || picked->code != 0) return;
            const auto chosen = std::find_if(choices.begin(), choices.end(), [&](const ErrorChoice& choice) { return choice.label == picked->text; });
            if (chosen == choices.end()) return;
            status = run_error_action(chosen->action, report, desktop);
        }
    }

    void show_error(const std::string& title, const std::string& message) override {
        const auto shown = run_program(script({"activate", "display alert (item 1 of argv) message (item 2 of argv) as critical"}, {title, message}));
        if (!shown || shown->code != 0) headless_->show_error(title, message); // no window server: a remote login
    }

    std::optional<bool> ask(const std::string& title, const std::string& message, const std::string& yes,
                            const std::string& no) override {
        const auto answer = run_program(script({"activate", "return button returned of (display alert (item 1 of argv) message (item 2 of argv)"
            " as critical buttons {item 4 of argv, item 3 of argv} default button (item 3 of argv))"}, {title, message, yes, no}));
        if (!answer || answer->code != 0) return std::nullopt;
        return answer->text == yes;
    }

    Pick pick_install(const std::vector<Install>& installs, const std::string& heading) override {
        // The answer is the chosen row itself, so every row starts with its number.
        std::vector<std::string> arguments{heading};
        for (std::size_t index = 0; index < installs.size(); ++index)
            arguments.push_back(std::to_string(index + 1) + ". " + path_to_utf8(installs[index].root) + " (" + installs[index].source + ")");
        arguments.push_back("Choose the folder...");
        const auto chosen = run_program(script({"activate", "set rows to items 2 thru -1 of argv",
            "set picked to choose from list rows with title \"Empire at War Revised\" with prompt (item 1 of argv) default items {item 1 of rows}",
            "if picked is false then return \"\"", "return item 1 of picked"}, arguments));
        Pick pick;
        if (!chosen || chosen->code != 0) return pick;
        for (std::size_t row = 1; row < arguments.size(); ++row) {
            if (chosen->text != arguments[row]) continue;
            pick.kind = row <= installs.size() ? Pick::Kind::install : Pick::Kind::browse;
            if (pick.kind == Pick::Kind::install) pick.index = row - 1;
        }
        return pick;
    }

    std::optional<fs::path> browse_for_folder(const std::string& prompt) override {
        const auto chosen = run_program(script({"activate", "return POSIX path of (choose folder with prompt (item 1 of argv))"}, {prompt}));
        if (!chosen || chosen->code != 0 || chosen->text.empty()) return std::nullopt;
        std::string folder = chosen->text;
        while (folder.size() > 1 && folder.back() == '/') folder.pop_back();
        return path_from_utf8(folder);
    }

private:
    std::unique_ptr<Ui> headless_ = make_headless_ui();
};

} // namespace

fs::path own_executable() {
    std::string path(4096, '\0');
    auto size = static_cast<std::uint32_t>(path.size());
    if (::_NSGetExecutablePath(path.data(), &size) != 0) return {};
    std::error_code error;
    const auto real = fs::canonical(path.c_str(), error);
    return error ? fs::path() : real;
}

bool make_pipe(int (&ends)[2]) {
    if (::pipe(ends) != 0) return false;
    for (const int end : ends) ::fcntl(end, F_SETFD, FD_CLOEXEC);
    return true;
}

int open_exit_watch(pid_t child) {
    int queue = new_queue();
    if (queue < 0) return -1;
    struct kevent change;
    EV_SET(&change, child, EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, nullptr);
    if (::kevent(queue, &change, 1, nullptr, 0, nullptr) == 0) return queue;
    ::close(queue);
    return -1;
}

void FolderWatch::open(const fs::path& folder) {
    close();
    folder_ = ::open(folder.c_str(), O_EVTONLY | O_CLOEXEC);
    events_ = folder_ >= 0 ? new_queue() : -1;
    if (events_ < 0) return close();
    struct kevent change;
    EV_SET(&change, folder_, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_WRITE | NOTE_EXTEND | NOTE_RENAME | NOTE_DELETE, 0, nullptr);
    if (::kevent(events_, &change, 1, nullptr, 0, nullptr) != 0) close();
}

void FolderWatch::close() {
    if (events_ >= 0) ::close(events_);
    if (folder_ >= 0) ::close(folder_);
    events_ = folder_ = -1;
}

void FolderWatch::drain() const {
    struct kevent event;
    const timespec now{0, 0};
    while (::kevent(events_, nullptr, 0, &event, 1, &now) > 0) {}
}

void ParentDeathGuard::in_child() {}

// macOS has no signal for a parent's death. A helper waits on a pipe whose other end only the launcher holds: its end of
// file means the launcher is gone. Only calls that are safe after a fork in a threaded program.
void ParentDeathGuard::in_launcher(pid_t child) {
    int ends[2] = {-1, -1};
    if (!make_pipe(ends)) return;
    helper_ = ::fork();
    if (helper_ == 0) {
        ::setsid();
        ::close(ends[1]);
        char done = 0;
        ssize_t got = 0;
        while ((got = ::read(ends[0], &done, 1)) < 0 && errno == EINTR) {}
        if (got == 0) ::kill(-child, SIGTERM);
        ::_exit(0);
    }
    ::close(ends[0]);
    link_ = ends[1];
    if (helper_ < 0) {
        ::close(link_);
        link_ = -1;
    }
}

ParentDeathGuard::~ParentDeathGuard() {
    if (helper_ <= 0) return;
    [[maybe_unused]] const auto written = ::write(link_, "x", 1); // the child has ended: nothing to signal
    ::close(link_);
    while (::waitpid(helper_, nullptr, 0) < 0 && errno == EINTR) {}
}

std::unique_ptr<Ui> make_dialog_ui() { return std::make_unique<ScriptUi>(); }

pid_t spawn_busy_prompt(bool first, const fs::path& error_log, const char* title, const char* text) {
    if (!first) return 0;
    auto command = script({"activate", "display dialog (item 2 of argv) with title (item 1 of argv) buttons {\"Wait\", \"Force close\"} "
                                       "default button \"Wait\" cancel button \"Wait\" with icon caution"}, {title, text});
    std::vector<char*> argv;
    for (auto& argument : command) argv.push_back(argument.data());
    argv.push_back(nullptr);
    posix_spawn_file_actions_t actions;
    if (::posix_spawn_file_actions_init(&actions) != 0) return 0;
    pid_t pid = 0;
    const bool started = ::posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, error_log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600) == 0
        && ::posix_spawn(&pid, kOsascript, &actions, nullptr, argv.data(), environ) == 0;
    ::posix_spawn_file_actions_destroy(&actions);
    return started ? pid : 0;
}

} // namespace eawr::launcher
