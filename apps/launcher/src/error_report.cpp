#include "error_report.hpp"

#include "launcher_flow.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iterator>
#include <system_error>

namespace eawr::launcher {

namespace {

constexpr std::size_t kTailBytes = 256u * 1024u;
constexpr std::size_t kLineBytes = 400;
constexpr std::uintmax_t kLogBytes = 8u * 1024u * 1024u;
constexpr std::uintmax_t kCrashFileBytes = 64u * 1024u * 1024u;
constexpr std::size_t kCrashFiles = 4;

std::tm utc_now() {
    const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm parts{};
#ifdef _WIN32
    gmtime_s(&parts, &now);
#else
    gmtime_r(&now, &parts);
#endif
    return parts;
}

std::string utc_text(const char* format) {
    const std::tm parts = utc_now();
    char buffer[40] = {};
    std::strftime(buffer, sizeof buffer, format, &parts);
    return buffer;
}

std::string hex_code(unsigned code) {
    char buffer[16] = {};
    std::snprintf(buffer, sizeof buffer, "0x%08X", code);
    return buffer;
}

bool present(const fs::path& file) {
    std::error_code error;
    return !file.empty() && fs::is_regular_file(file, error);
}

// The last `limit` bytes of a file, from a line start when it was cut.
std::string read_tail(const fs::path& file, std::uintmax_t limit) {
    std::ifstream stream(file, std::ios::binary | std::ios::ate);
    if (!stream) return {};
    const std::streamoff size = stream.tellg();
    if (size <= 0) return {};
    const bool cut = static_cast<std::uintmax_t>(size) > limit;
    const std::streamoff start = cut ? size - static_cast<std::streamoff>(limit) : 0;
    stream.seekg(start);
    std::string text(static_cast<std::size_t>(size - start), '\0');
    stream.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<std::size_t>(std::max<std::streamsize>(stream.gcount(), 0)));
    if (cut) {
        const std::size_t line = text.find('\n');
        text.erase(0, line == std::string::npos ? 0 : line + 1);
    }
    return text;
}

// The value of `key` in the bundled manager's project file: config/version="0.3.4".
std::string manager_version(const fs::path& launcher_dir) {
    std::ifstream stream(launcher_dir / "launcher" / "project.godot", std::ios::binary);
    const std::string key = "config/version=\"";
    for (std::string line; std::getline(stream, line);) {
        if (!line.starts_with(key)) continue;
        const std::size_t end = line.find('"', key.size());
        return end == std::string::npos ? std::string() : line.substr(key.size(), end - key.size());
    }
    return {};
}

// The game writes crash-report.txt and crash-<build>-<time>.dmp beside its log; only those of this start count.
std::vector<fs::path> crash_files_since(const fs::path& folder, fs::file_time_type start) {
    std::vector<std::pair<fs::file_time_type, fs::path>> found;
    std::error_code error;
    for (fs::directory_iterator at(folder, error), end; !error && at != end; at.increment(error)) {
        const std::string name = path_to_utf8(at->path().filename());
        if (name != "crash-report.txt" && !(name.starts_with("crash-") && name.ends_with(".dmp"))) continue;
        std::error_code entry_error;
        const auto written = fs::last_write_time(at->path(), entry_error);
        if (!entry_error && written >= start && present(at->path())) found.emplace_back(written, at->path());
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    if (found.size() > kCrashFiles) found.resize(kCrashFiles);
    std::vector<fs::path> files;
    for (auto& entry : found) files.push_back(std::move(entry.second));
    return files;
}

void append_u16(std::string& out, std::size_t value) {
    out += static_cast<char>(value & 0xFFu);
    out += static_cast<char>((value >> 8) & 0xFFu);
}

void append_u32(std::string& out, std::size_t value) {
    append_u16(out, value & 0xFFFFu);
    append_u16(out, (value >> 16) & 0xFFFFu);
}

bool word_character(char value) {
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || (value >= '0' && value <= '9') || value == '_';
}

// What may leave the computer: every text of the zip and the clipboard goes through here.
std::string shareable(std::string_view text, const User& user) { return without_secrets(without_user(text, user)); }

} // namespace

std::string windows_exit_meaning(unsigned code, const std::string& program) {
    struct Known {
        unsigned code;
        const char* name;
        const char* words;
    };
    static constexpr std::array<Known, 13> known{{
        {0xC0000005u, "access violation", "crashed. It used memory it had no access to."},
        {0xC0000409u, "internal check failed", "crashed. It found an error inside itself and stopped at once."},
        {0xC0000374u, "damaged memory", "crashed. Its memory was damaged."},
        {0xC00000FDu, "stack overflow", "crashed. It ran out of a small, fixed part of its memory."},
        {0xC000001Du, "illegal instruction", "crashed. It used an instruction this processor does not know."},
        {0xC0000094u, "division by zero", "crashed because of a wrong calculation."},
        {0xC0000006u, "read error", "crashed because Windows could not read one of its files. Check the drive the game is on."},
        {0xC0000017u, "out of memory", "stopped because Windows had no memory left."},
        {0xC000012Du, "out of memory", "stopped because Windows had no memory left."},
        {0xC0000135u, "missing file", "could not start because a program file is missing. Extract the whole EAWR download again."},
        {0xC000007Bu, "wrong file", "could not start because a program file is damaged. Extract the whole EAWR download again."},
        {0xC0000142u, "start failed", "could not start one of its parts. Restart the computer and try again."},
        {0xE06D7363u, "unhandled error", "crashed because of an error it did not handle."},
    }};
    for (const Known& entry : known)
        if (entry.code == code) return "Windows code " + hex_code(code) + " (" + entry.name + "): the " + program + " " + entry.words;
    if (code >= 0xC0000000u) return "Windows code " + hex_code(code) + ": the " + program + " crashed.";
    return {};
}

std::string posix_exit_meaning(unsigned code, const std::string& program) {
    const auto text = [&](const char* name, const char* words) {
        return "Signal " + std::to_string(code - 128u) + " (" + name + "): the " + program + " " + words;
    };
    switch (code) {
    case 128u + 4u: return text("illegal instruction", "crashed. It used an instruction this processor does not know.");
    case 128u + 6u: return text("internal check failed", "crashed. It found an error inside itself and stopped at once.");
    case 128u + 8u: return text("wrong calculation", "crashed because of a wrong calculation.");
    case 128u + 9u: return text("killed", "was ended from outside. This often means the computer had no memory left.");
    case 128u + 11u: return text("access violation", "crashed. It used memory it had no access to.");
    default: return {};
    }
}

std::string graphics_start_hint(std::string_view game_log, bool windows) {
    static constexpr std::array<std::string_view, 2> signs{"Error initializing GLAD", "switching to OpenGL"};
    // Not "D3D12CreateDevice failed": the engine then tries Vulkan, and the game can run.
    if (std::none_of(signs.begin(), signs.end(), [&](std::string_view sign) { return game_log.find(sign) != std::string_view::npos; })) return {};
    if (windows)
        return "Your graphics card or driver could not start the game's graphics (it needs Vulkan or Direct3D 12). Update the graphics "
               "driver from your GPU maker's website (NVIDIA, AMD or Intel), not only through Windows Update. On a remote desktop or "
               "virtual machine the game cannot start.";
    return "Your graphics card or driver could not start the game's graphics. Update your system and its graphics driver. On a remote "
           "desktop or virtual machine the game cannot start.";
}

std::string without_user(std::string_view text, const User& user) {
    const auto separator = [](char value) { return value == '/' || value == '\\'; };
    const auto joined = [](char value) { return (word_character(value) && value != '_') || (static_cast<unsigned char>(value) & 0x80u) != 0; };
    std::vector<std::string> homes;
    for (const fs::path& home : {user.home, user.short_home}) {
        std::string path = lower_ascii(path_to_utf8(home));
        while (!path.empty() && separator(path.back())) path.pop_back();
        if (path.find_first_of("/\\") != std::string::npos) homes.push_back(std::move(path));   // not empty, not a whole drive
    }
    const std::string name = user.name.size() > 1 ? lower_ascii(user.name) : std::string();   // one letter is in every text
    const std::string lower = lower_ascii(text);

    // Where the home folder that starts at `at` ends; `at` when none does.
    const auto home_end = [&](std::size_t at) {
        for (const std::string& home : homes) {
            std::size_t end = at, index = 0;
            while (index < home.size() && end < lower.size() && (separator(home[index]) ? separator(lower[end]) : lower[end] == home[index])) {
                ++end;
                // JSON writes each backslash twice.
                if (separator(home[index]) && lower[end - 1] == '\\' && end < lower.size() && lower[end] == '\\') ++end;
                ++index;
            }
            // A log that stops inside the path can end with a part of the user name.
            if (index == home.size() || (end == lower.size() && index > home.find_last_of("/\\") + 1)) return end;
        }
        return at;
    };
    const auto name_at = [&](std::size_t at) {
        const std::size_t end = at + name.size();
        return !name.empty() && std::string_view(lower).substr(at).starts_with(name) && (at == 0 || !joined(lower[at - 1]))
            && (end == lower.size() || !joined(lower[end]));
    };
    std::string out;
    out.reserve(text.size());
    for (std::size_t at = 0; at < text.size();) {
        if (const std::size_t end = home_end(at); end != at) {
            out += "<home>";
            at = end;
        } else if (name_at(at)) {
            out += "<user>";
            at += name.size();
        } else {
            out += text[at++];
        }
    }
    return out;
}

std::string without_secrets(std::string_view text) {
    static constexpr std::array<std::string_view, 6> words{"token", "password", "passwd", "secret", "bearer", "api_key"};
    static constexpr std::array<std::string_view, 6> prefixes{"ghp_", "gho_", "ghu_", "ghs_", "ghr_", "github_pat_"};
    static constexpr std::string_view removed = "<removed>";
    const std::string lower = lower_ascii(text);
    std::string out;
    out.reserve(text.size());
    const auto value_end = [&](std::size_t at) {
        while (at < text.size() && std::string_view(" \t\r\n\"',;&}").find(text[at]) == std::string_view::npos) ++at;
        return at;
    };
    std::size_t at = 0;
    while (at < text.size()) {
        const std::string_view rest = std::string_view(lower).substr(at);
        const bool word_start = at == 0 || !word_character(text[at - 1]);
        if (word_start && std::any_of(prefixes.begin(), prefixes.end(), [&](std::string_view prefix) { return rest.starts_with(prefix); })) {
            out += removed;
            at = value_end(at);
            continue;
        }
        const auto word = std::find_if(words.begin(), words.end(), [&](std::string_view name) { return rest.starts_with(name); });
        if (word == words.end()) {
            out += text[at++];
            continue;
        }
        // The word, then `:`, `=`, quotes or spaces on the same line, then the value.
        const std::size_t word_end = at + word->size();
        std::size_t next = word_end;
        bool assigned = false;
        while (next < text.size() && std::string_view("\"' \t:=").find(text[next]) != std::string_view::npos) {
            assigned = assigned || text[next] == ':' || text[next] == '=';
            ++next;
        }
        out += text.substr(at, next - at);
        // A match inside an unbroken word cannot introduce a value. Only look back
        // after a separator, so consecutive option scans never cover the same bytes.
        if (next == word_end) {
            at = next;
            continue;
        }
        // "Authorization: Bearer abc": the scheme stays and is looked at by itself.
        const std::string_view following = std::string_view(lower).substr(next);
        if (following.starts_with("bearer ") || following.starts_with("token ")) {
            at = next;
            continue;
        }
        // After a space only, it is a value behind an option (--xyz-token abc) or Bearer, never plain prose or a folder name.
        std::size_t option = at;
        while (option > 0 && (word_character(text[option - 1]) || text[option - 1] == '-')) --option;
        const std::size_t end = value_end(next);
        const bool spaced = *word == "bearer" ? end - next >= 8 : text.substr(option).starts_with("--");
        if (end > next && (assigned || spaced)) {
            out += removed;
            next = end;
        }
        at = next;
    }
    return out;
}

std::string last_lines(const fs::path& file, std::size_t count, const User& user) {
    std::vector<std::string> lines;
    const std::string text = shareable(read_tail(file, kTailBytes), user);   // before a long line is cut inside a path
    for (std::size_t start = 0; start < text.size();) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        std::string line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() > kLineBytes) {
            std::size_t cut = kLineBytes;
            while (cut > 0 && (static_cast<unsigned char>(line[cut]) & 0xC0u) == 0x80u) --cut;   // never inside a character
            line.resize(cut);
            line += "...";
        }
        if (!line.empty()) lines.push_back(std::move(line));
        start = end + 1;
    }
    std::string out;
    for (std::size_t index = lines.size() > count ? lines.size() - count : 0; index < lines.size(); ++index) out += lines[index] + "\n";
    return out;
}

ErrorReport make_error_report(const ErrorInputs& inputs) {
    ErrorReport report;
    report.title = inputs.title;
    report.problem = inputs.problem;
    report.launcher_log = inputs.launcher_log;
    report.game_log = inputs.game_log;
    report.report_folder = inputs.report_folder;
    report.user = inputs.user;

    bool fresh_game_log = false;   // no program ran: a game log that exists is from an earlier start
    if (inputs.stopped) {
#ifdef _WIN32
        report.meaning = windows_exit_meaning(inputs.stopped->exit_code, inputs.stopped->name);
#else
        report.meaning = posix_exit_meaning(inputs.stopped->exit_code, inputs.stopped->name);
#endif
        if (!report.game_log.empty()) {
            // Two seconds of slack: some file systems keep whole or even seconds only.
            const auto ran = std::chrono::duration<double>(std::max(inputs.stopped->seconds, 0.0) + 2.0);
            const auto start = fs::file_time_type::clock::now() - std::chrono::duration_cast<fs::file_time_type::duration>(ran);
            std::error_code error;
            const auto written = fs::last_write_time(report.game_log, error);
            fresh_game_log = !error && written >= start;
            report.crash_files = crash_files_since(report.game_log.parent_path(), start);
#ifdef _WIN32
            constexpr bool windows = true;
#else
            constexpr bool windows = false;
#endif
            if (fresh_game_log && inputs.stopped->exit_code != 0) report.hint = graphics_start_hint(read_tail(report.game_log, kLogBytes), windows);
            if (!report.meaning.empty())
                report.meaning += fresh_game_log ? " The game log shows what it did last." : " It wrote no game log this time.";
        }
    }

    // Each part by itself: our own words stay readable for a user called "game".
    const auto path = [&](const fs::path& file) { return shareable(path_to_utf8(file), report.user); };
    std::string& text = report.details;
    text = "Empire at War Revised error report, " + utc_text("%Y-%m-%d %H:%M:%S UTC") + "\n";
    text += "Game version: " EAWR_LAUNCHER_VERSION "\n";
    const std::string manager = manager_version(inputs.launcher_dir);
    text += "Revised Launcher version: " + (manager.empty() ? std::string("not found") : manager) + "\n";
    text += "Problem: " + shareable(report.problem, report.user) + "\n";
    if (inputs.stopped) {
        text += "Exit code: " + std::to_string(inputs.stopped->exit_code) + " (" + hex_code(inputs.stopped->exit_code) + ")\n";
        if (!report.meaning.empty()) text += "Meaning: " + report.meaning + "\n";
        if (!report.hint.empty()) text += "Likely cause: " + report.hint + "\n";
    }
    text += "Launcher log: " + path(report.launcher_log) + "\n";
    if (!report.game_log.empty())
        text += "Game log: " + path(report.game_log) + (fresh_game_log ? "\n" : " (not written by this start)\n");
    for (const fs::path& file : report.crash_files) text += "Crash file: " + path(file) + "\n";
    // An old game log would tell about another start.
    if (fresh_game_log) text += "\nLast lines of the game log:\n" + last_lines(report.game_log, 30, report.user);
    text += "\nLast lines of the launcher log:\n" + last_lines(report.launcher_log, fresh_game_log ? 10 : 30, report.user);
    return report;
}

std::string report_text(const ErrorReport& report, bool with_buttons) {
    std::string text = report.problem;
    if (!report.hint.empty()) text += "\n\n" + report.hint;
    if (!report.meaning.empty()) text += "\n\n" + report.meaning;
    if (report.launcher_log.empty()) return text;
    if (with_buttons)
        return text + "\n\nWhat to send us if you need help: the report zip (the button below makes it) and what you did just before.";
    text += "\n\nDetails are in " + path_to_utf8(report.launcher_log);
    if (!report.game_log.empty()) text += "\nGame log: " + path_to_utf8(report.game_log);
    return text + "\n\nWhat to send us if you need help: " + (report.game_log.empty() ? "that log file" : "both log files")
        + " and what you did just before.";
}

std::uint32_t crc32_of(std::string_view data) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const char value : data) {
        crc ^= static_cast<unsigned char>(value);
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1u) != 0 ? 0xEDB88320u : 0u);
    }
    return ~crc;
}

bool write_zip(const fs::path& file, const std::vector<ZipEntry>& entries) {
    const std::tm now = utc_now();
    const std::size_t time = static_cast<std::size_t>((now.tm_hour << 11) | (now.tm_min << 5) | (now.tm_sec / 2));
    const std::size_t date = static_cast<std::size_t>((std::max(now.tm_year - 80, 0) << 9) | ((now.tm_mon + 1) << 5) | now.tm_mday);
    fs::path part = file;
    part += ".part";
    std::error_code error;
    {
        std::ofstream stream(part, std::ios::binary | std::ios::trunc);
        std::string directory;
        std::size_t offset = 0;
        for (const ZipEntry& entry : entries) {
            std::string common;                             // the fields both headers share
            append_u16(common, 20);                         // version needed
            append_u16(common, 0);                          // flags
            append_u16(common, 0);                          // stored
            append_u16(common, time);
            append_u16(common, date);
            append_u32(common, crc32_of(entry.data));
            append_u32(common, entry.data.size());
            append_u32(common, entry.data.size());
            append_u16(common, entry.name.size());
            append_u16(common, 0);                          // extra field
            const std::string local = "PK\x03\x04" + common + entry.name;
            stream << local << entry.data;
            directory += "PK\x01\x02";
            append_u16(directory, 20);                      // made by
            directory += common;
            append_u16(directory, 0);                       // comment
            append_u16(directory, 0);                       // disk
            append_u16(directory, 0);                       // internal attributes
            append_u32(directory, 0);                       // external attributes
            append_u32(directory, offset);
            directory += entry.name;
            offset += local.size() + entry.data.size();
        }
        std::string end = "PK\x05\x06";
        append_u16(end, 0);
        append_u16(end, 0);
        append_u16(end, entries.size());
        append_u16(end, entries.size());
        append_u32(end, directory.size());
        append_u32(end, offset);
        append_u16(end, 0);
        stream << directory << end;
        stream.close();
        if (!stream) {
            fs::remove(part, error);
            return false;
        }
    }
    fs::rename(part, file, error);
    if (!error) return true;
    std::error_code ignored;
    fs::remove(part, ignored);
    return false;
}

std::optional<fs::path> save_report_zip(const ErrorReport& report, const fs::path& folder) {
    std::error_code error;
    if (folder.empty() || !fs::is_directory(folder, error)) return std::nullopt;
    std::vector<ZipEntry> entries{{"error-details.txt", report.details}};
    // Read now, not when the dialog opened: the zip holds the logs as they are.
    if (present(report.launcher_log)) entries.push_back({"launcher.log", shareable(read_tail(report.launcher_log, kLogBytes), report.user)});
    if (present(report.game_log)) entries.push_back({"godot.log", shareable(read_tail(report.game_log, kLogBytes), report.user)});
    for (const fs::path& file : report.crash_files) {
        const std::uintmax_t size = fs::file_size(file, error);
        if (error || size > kCrashFileBytes) continue;
        std::ifstream stream(file, std::ios::binary);
        std::string data((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
        if (stream.bad() || data.empty()) continue;
        const std::string name = path_to_utf8(file.filename());
        entries.push_back({name, name.ends_with(".txt") ? shareable(data, report.user) : std::move(data)});
    }
    const std::string stem = "EAWR-report-" + utc_text("%Y%m%d-%H%M%S");
    for (int number = 1; number <= 99; ++number) {
        const fs::path file = folder / (stem + (number == 1 ? std::string() : "-" + std::to_string(number)) + ".zip");
        if (fs::exists(file, error) || error) continue;     // never replaces a file
        if (write_zip(file, entries)) return file;
        return std::nullopt;
    }
    return std::nullopt;
}

std::vector<ErrorChoice> error_choices(const ErrorReport& report) {
    std::vector<ErrorChoice> choices;
    if (report.launcher_log.empty()) return choices;
    const bool game_log = present(report.game_log);
    const bool launcher_log = present(report.launcher_log);
    choices.push_back({ErrorAction::save_zip, "Save a report zip", "One file on your desktop with the logs, crash files and versions"});
    choices.push_back({ErrorAction::copy_details, "Copy details", "The error, the versions and the last log lines, to paste in a message"});
    if (game_log || launcher_log)
        choices.push_back({ErrorAction::open_folder, "Open log folder", path_to_utf8((game_log ? report.game_log : report.launcher_log).parent_path())});
    if (game_log) choices.push_back({ErrorAction::open_game_log, "Open game log", path_to_utf8(report.game_log)});
    if (launcher_log) choices.push_back({ErrorAction::open_launcher_log, "Open launcher.log", path_to_utf8(report.launcher_log)});
    return choices;
}

std::string run_error_action(ErrorAction action, const ErrorReport& report, Desktop& desktop) {
    const auto opened = [&](const fs::path& file) {
        return desktop.open(file) ? "Opened " + path_to_utf8(file) : "It could not be opened. The file is " + path_to_utf8(file);
    };
    switch (action) {
    case ErrorAction::save_zip: {
        auto saved = save_report_zip(report, report.report_folder.empty() ? desktop.folder() : report.report_folder);
        if (!saved) saved = save_report_zip(report, report.launcher_log.parent_path());
        return saved ? "Saved " + path_to_utf8(*saved) : std::string("The zip could not be saved. Send us the log files instead.");
    }
    case ErrorAction::copy_details:
        return desktop.copy(report.details) ? "Copied. Paste it in your message to us." : "It could not be copied. Use Save a report zip instead.";
    case ErrorAction::open_folder: {
        const fs::path& file = present(report.game_log) ? report.game_log : report.launcher_log;
        return desktop.reveal(file) ? "Opened the folder " + path_to_utf8(file.parent_path())
                                    : "It could not be opened. The folder is " + path_to_utf8(file.parent_path());
    }
    case ErrorAction::open_game_log: return opened(report.game_log);
    case ErrorAction::open_launcher_log: return opened(report.launcher_log);
    }
    return {};
}

void Ui::show_report(const ErrorReport& report) { show_error(report.title, report_text(report, false)); }

} // namespace eawr::launcher
