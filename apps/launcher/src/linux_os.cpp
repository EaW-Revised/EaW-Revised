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
