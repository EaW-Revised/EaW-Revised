#pragma once
// What an error dialog tells and offers beside OK: the exit code in plain words, what to send us, the logs, a text to
// paste and one zip with everything. Free of any window API; `Desktop` is the part each system does its own way.
#include "paths.hpp"   // include-guard: keep (the fs alias)

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::launcher {

// What names the user in a path or a log; an empty part is not looked for.
struct User {
    fs::path home;
    fs::path short_home;   // the same folder in Windows' short form (C:\Users\<SHORT~1>)
    std::string name;
};

struct ErrorReport {
    std::string title;
    std::string problem;                // one or more sentences for the player
    std::string hint;                   // what the player can do about a known cause; else empty
    std::string meaning;                // the exit code in words; empty when there is nothing to add
    fs::path launcher_log;              // empty: no log could be kept, the dialog then has only OK
    fs::path game_log;                  // empty: the game was not involved
    std::vector<fs::path> crash_files;  // written by the start that failed
    std::string details;                // for the clipboard and the zip
    fs::path report_folder;             // where the zip goes; empty = the desktop
    User user;                          // never in the details or the zip's texts
};

struct StoppedProgram {
    std::string name;       // "game" or "mod manager"
    unsigned exit_code = 0;
    double seconds = 0;     // how long it ran
};

struct ErrorInputs {
    std::string title;
    std::string problem;
    fs::path launcher_dir;
    fs::path launcher_log;
    fs::path game_log;
    fs::path report_folder;
    User user;
    std::optional<StoppedProgram> stopped;
};
[[nodiscard]] ErrorReport make_error_report(const ErrorInputs& inputs);

// "Windows code 0xC0000005 (access violation): the game crashed."; empty for a code that says nothing by itself.
[[nodiscard]] std::string windows_exit_meaning(unsigned code, const std::string& program);
// The same for the 128 + signal codes of Linux and macOS.
[[nodiscard]] std::string posix_exit_meaning(unsigned code, const std::string& program);

// What to do when the engine's log says the graphics could not start (no Vulkan or Direct3D 12); else empty.
[[nodiscard]] std::string graphics_start_hint(std::string_view game_log, bool windows);

// The whole text. With buttons: what stands above them. Without (stderr, a plain message box): the log paths too.
[[nodiscard]] std::string report_text(const ErrorReport& report, bool with_buttons);

// Values that follow words such as token or password, and GitHub tokens, become <removed>.
[[nodiscard]] std::string without_secrets(std::string_view text);
// The home folder becomes <home>: any case, any slashes, also as JSON writes them. The user name by itself becomes <user>,
// in any case, but not inside a longer word.
[[nodiscard]] std::string without_user(std::string_view text, const User& user);
// Already without secrets and the user.
[[nodiscard]] std::string last_lines(const fs::path& file, std::size_t count, const User& user);

[[nodiscard]] std::uint32_t crc32_of(std::string_view data);
struct ZipEntry {
    std::string name;   // plain ASCII
    std::string data;
};
// Uncompressed. Written beside the target first, so a failed write never leaves half a zip under the final name.
[[nodiscard]] bool write_zip(const fs::path& file, const std::vector<ZipEntry>& entries);
// A new EAWR-report-<time>.zip in `folder`; nullopt when it cannot be written.
[[nodiscard]] std::optional<fs::path> save_report_zip(const ErrorReport& report, const fs::path& folder);

enum class ErrorAction { save_zip, copy_details, open_folder, open_game_log, open_launcher_log };
struct ErrorChoice {
    ErrorAction action;
    std::string label;
    std::string note;
};
// Only what can work: a log that does not exist gets no button.
[[nodiscard]] std::vector<ErrorChoice> error_choices(const ErrorReport& report);
inline constexpr const char* kPrivacyNote =
    "Nothing is sent by itself. The zip holds the error details, the logs and any crash files of this start. Your user name is removed "
    "from the texts; other folder names stay. A crash dump (.dmp) goes in unchanged: it can hold your user name and parts of the "
    "game's memory.";

class Desktop {
public:
    virtual ~Desktop() = default;
    virtual bool reveal(const fs::path& file) = 0;   // its folder in the file manager, the file selected where possible
    virtual bool open(const fs::path& file) = 0;
    virtual bool copy(const std::string& text) = 0;
    virtual fs::path folder() = 0;                   // the desktop folder; empty when there is none
};
// Does it and returns the sentence that says what happened.
[[nodiscard]] std::string run_error_action(ErrorAction action, const ErrorReport& report, Desktop& desktop);

} // namespace eawr::launcher
