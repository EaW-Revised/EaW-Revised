// Linux: inotify, pidfd, PR_SET_PDEATHSIG, zenity and kdialog.
#include "posix_os.hpp"
#include "posix_platform.hpp"

#include <algorithm>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <spawn.h>
#include <sys/inotify.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

extern char** environ;

namespace eawr::launcher {

fs::path own_executable() {
    std::error_code error;
    const auto self = fs::read_symlink("/proc/self/exe", error);
    return error ? fs::path() : self;
}

bool make_pipe(int (&ends)[2]) { return ::pipe2(ends, O_CLOEXEC) == 0; }

int open_exit_watch(pid_t child) { return static_cast<int>(::syscall(SYS_pidfd_open, child, 0)); }

void FolderWatch::open(const fs::path& folder) {
    close();
    events_ = ::inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (events_ >= 0 && ::inotify_add_watch(events_, folder.c_str(),
            IN_CREATE | IN_MOVED_TO | IN_CLOSE_WRITE | IN_MODIFY | IN_DELETE) < 0) close();
}

void FolderWatch::close() {
    if (events_ >= 0) ::close(events_);
    events_ = -1;
}

void FolderWatch::drain() const {
    char events[4096];
    while (::read(events_, events, sizeof events) > 0) {}
}

ParentDeathGuard::~ParentDeathGuard() = default;
void ParentDeathGuard::in_child() { ::prctl(PR_SET_PDEATHSIG, SIGTERM); }
void ParentDeathGuard::in_launcher(pid_t) {}

namespace {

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

std::string file_uri(const fs::path& path) {
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string uri = "file://";
    for (const char value : path_to_utf8(path)) {
        const auto byte = static_cast<unsigned char>(value);
        const bool plain = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9')
            || byte == '/' || byte == '-' || byte == '_' || byte == '.' || byte == '~';
        if (plain) uri += value;
        else uri += {'%', digits[byte >> 4], digits[byte & 15]};
    }
    return uri;
}

class LinuxDesktop final : public Desktop {
public:
    bool reveal(const fs::path& file) override {
        // The file managers' own call selects the file; without one that answers, the folder opens.
        if (on_path("dbus-send")) {
            const auto shown = run_program({"dbus-send", "--session", "--print-reply", "--reply-timeout=3000",
                "--dest=org.freedesktop.FileManager1", "--type=method_call", "/org/freedesktop/FileManager1",
                "org.freedesktop.FileManager1.ShowItems", "array:string:" + file_uri(file), "string:"});
            if (shown && shown->code == 0) return true;
        }
        return open(file.parent_path());
    }
    bool open(const fs::path& file) override {
        if (!on_path("xdg-open")) return false;
        // Left behind on purpose: xdg-open may stay until the program it started ends.
        const auto started = run_program({"/bin/sh", "-c", "xdg-open \"$1\" >/dev/null 2>&1 &", "sh", path_to_utf8(file)});
        return started && started->code == 0;
    }
    bool copy(const std::string& text) override {
        std::vector<std::string> commands;
        if (std::getenv("WAYLAND_DISPLAY") != nullptr && on_path("wl-copy")) commands.push_back("wl-copy");
        if (on_path("xclip")) commands.push_back("xclip -selection clipboard");
        if (on_path("xsel")) commands.push_back("xsel --clipboard --input");
        return copy_through(commands, text);
    }
    fs::path folder() override {
        std::error_code error;
        if (on_path("xdg-user-dir")) {
            const auto named = run_program({"xdg-user-dir", "DESKTOP"});
            if (named && named->code == 0 && fs::is_directory(path_from_utf8(named->text), error)) return path_from_utf8(named->text);
        }
        const char* home = std::getenv("HOME");
        if (home == nullptr) return {};
        const fs::path desktop = fs::path(home) / "Desktop";
        return fs::is_directory(desktop, error) ? desktop : fs::path(home);
    }
};

// zenity (GNOME and most desktops) or kdialog (KDE): the picker is a list with one row per install and a last row
// that opens the folder picker.
class DialogUi final : public Ui {
public:
    explicit DialogUi(bool zenity) : zenity_(zenity) {}

    void show_error(const std::string& title, const std::string& message) override {
        const auto shown = zenity_
            ? run_program({"zenity", "--error", "--no-markup", "--width=520", "--title=" + title, "--text=" + message})
            : run_program({"kdialog", "--title", title, "--error", message});
        if (!shown) headless_->show_error(title, message);
    }

    std::optional<bool> ask(const std::string& title, const std::string& message, const std::string& yes,
                            const std::string& no) override {
        const auto answer = zenity_
            ? run_program({"zenity", "--question", "--no-markup", "--width=520", "--title=" + title, "--text=" + message,
                           "--ok-label=" + yes, "--cancel-label=" + no})
            : run_program({"kdialog", "--title", title, "--yes-label", yes, "--no-label", no, "--warningyesno", message});
        // 0 and 1 are the buttons (1 also a closed window); anything else is a dialog that did not show.
        if (!answer || (answer->code != 0 && answer->code != 1)) return std::nullopt;
        return answer->code == 0;
    }

    void show_report(const ErrorReport& report) override {
        const auto choices = error_choices(report);
        const bool shown = !choices.empty() && (zenity_ ? zenity_report(report, choices) : kdialog_report(report, choices));
        if (!shown) show_error(report.title, report_text(report, false));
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
        const auto chosen = run_program(command);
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
            ? run_program({"zenity", "--file-selection", "--directory", "--title=" + prompt})
            : run_program({"kdialog", "--title", prompt, "--getexistingdirectory", home != nullptr ? home : "/"});
        if (!chosen || chosen->code != 0 || chosen->text.empty()) return std::nullopt;
        return path_from_utf8(chosen->text);
    }

private:
    // One button per choice beside OK. The dialog closes with every button, so it comes back with what happened. False
    // when it could not be shown at all (a zenity older than the extra buttons).
    static bool zenity_report(const ErrorReport& report, const std::vector<ErrorChoice>& choices) {
        LinuxDesktop desktop;
        std::string status = kPrivacyNote;
        for (bool first = true;; first = false) {
            std::vector<std::string> command{"zenity", "--error", "--no-markup", "--width=640", "--title=" + report.title,
                                             "--text=" + report_text(report, true) + "\n\n" + status, "--ok-label=OK"};
            for (const auto& choice : choices) command.push_back("--extra-button=" + choice.label);
            const auto answer = run_program(command);
            if (!answer || (answer->code != 0 && answer->code != 1)) return !first;
            const auto chosen = std::find_if(choices.begin(), choices.end(), [&](const ErrorChoice& choice) { return choice.label == answer->text; });
            if (chosen == choices.end()) return true;   // OK, or closed
            status = run_error_action(chosen->action, report, desktop);
        }
    }

    // kdialog's messages have two buttons at most: OK, and one that opens the list of choices.
    static bool kdialog_report(const ErrorReport& report, const std::vector<ErrorChoice>& choices) {
        const auto answer = run_program({"kdialog", "--title", report.title, "--yes-label", "OK", "--no-label", "Logs and report...",
                                         "--warningyesno", report_text(report, true) + "\n\n" + kPrivacyNote});
        if (!answer || answer->code > 2) return false;
        if (answer->code != 1) return true;
        LinuxDesktop desktop;
        std::string status = "What do you want to do?";
        for (;;) {
            std::vector<std::string> command{"kdialog", "--title", report.title, "--menu", status};
            for (std::size_t index = 0; index < choices.size(); ++index) {
                command.push_back(std::to_string(index));
                command.push_back(choices[index].label);
            }
            const auto picked = run_program(command);
            if (!picked || picked->code != 0) return true;
            const auto chosen = std::find_if(choices.begin(), choices.end(), [&](const ErrorChoice& choice) {
                return std::to_string(&choice - choices.data()) == picked->text;
            });
            if (chosen == choices.end()) return true;
            status = run_error_action(chosen->action, report, desktop);
        }
    }

    bool zenity_;
    std::unique_ptr<Ui> headless_ = make_headless_ui();
};

} // namespace

std::unique_ptr<Ui> make_dialog_ui() {
    if (on_path("zenity")) return std::make_unique<DialogUi>(true);
    if (on_path("kdialog")) return std::make_unique<DialogUi>(false);
    return nullptr;
}

pid_t spawn_busy_prompt(bool first, const fs::path& error_log, const char* title, const char* text) {
    const auto spawn = [&](std::vector<std::string> command, const posix_spawn_file_actions_t* actions) -> pid_t {
        std::vector<char*> argv;
        for (auto& argument : command) argv.push_back(argument.data());
        argv.push_back(nullptr);
        pid_t pid = 0;
        return ::posix_spawnp(&pid, argv[0], actions, nullptr, argv.data(), environ) == 0 ? pid : 0;
    };
    if (!first) return spawn({"kdialog", "--title", title, "--yes-label", "Force close", "--no-label", "Wait", "--yesno", text}, nullptr);
    posix_spawn_file_actions_t actions;
    if (::posix_spawn_file_actions_init(&actions) != 0) return 0;
    const bool ready = ::posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, error_log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600) == 0;
    const pid_t pid = ready ? spawn({"zenity", "--question", "--title=" + std::string(title), "--ok-label=Force close", "--cancel-label=Wait",
                                     "--text", text}, &actions) : 0;
    ::posix_spawn_file_actions_destroy(&actions);
    return pid;
}

} // namespace eawr::launcher
