#pragma once

// #6483: players attach godot.log to public issues, so its text names a file without the folders above it: those can hold
// the player's account name. Engine free; viewer_log_path.hpp supplies this process's folders.

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {

// A folder a developer knows by name. `label` replaces the folder and its separator: "user://" gives "user://logs/x".
struct LogFolder final {
    std::string label;
    std::string path; // absolute, UTF-8, either separator
};

namespace log_path_detail {
constexpr char folded(const char value) noexcept {
    if (value == '\\') return '/';
    return value >= 'A' && value <= 'Z' ? static_cast<char>(value + ('a' - 'A')) : value;
}
constexpr bool separator(const char value) noexcept { return value == '/' || value == '\\'; }
constexpr bool drive(const std::string_view text) noexcept {
    return text.size() >= 2 && text[1] == ':' && folded(text[0]) >= 'a' && folded(text[0]) <= 'z';
}
constexpr bool same(const std::string_view a, const std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) if (folded(a[i]) != folded(b[i])) return false;
    return true;
}
constexpr std::string_view trimmed(std::string_view path) noexcept {
    while (!path.empty() && separator(path.back())) path.remove_suffix(1);
    return path;
}
// Has a ".." segment, so the text after a known folder can lead out of it.
constexpr bool climbs(const std::string_view path) noexcept {
    for (std::size_t at = path.find(".."); at != std::string_view::npos; at = path.find("..", at + 1))
        if ((at == 0 || separator(path[at - 1])) && (at + 2 == path.size() || separator(path[at + 2]))) return true;
    return false;
}
constexpr bool alphanumeric(const char value) noexcept {
    const char c = folded(value);
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || static_cast<unsigned char>(c) >= 0x80;
}
// An absolute path starts at `at`: a drive, a network share, or a rooted path of two names or more.
constexpr bool starts_path(const std::string_view text, const std::size_t at) noexcept {
    if (at > 0 && std::string_view(" \t\n'\"=([<;,").find(text[at - 1]) == std::string_view::npos) return false;
    const auto rest = text.substr(at);
    if (drive(rest)) return rest.size() > 2 && separator(rest[2]);
    if (rest.size() < 2 || !separator(rest[0]) || rest[1] == ' ') return false;
    if (separator(rest[1])) return rest.size() > 2 && !separator(rest[2]) && rest[2] != ' ';
    return rest.find_first_of("/\\", 1) < rest.find_first_of("\n;");
}
} // namespace log_path_detail

// One file or folder path (UTF-8) as the log shows it: relative to the innermost known folder it lies in, else its last
// name only. A path that is somebody's home folder itself has no name to show.
[[nodiscard]] inline std::string log_path(const std::string_view path, const std::span<const LogFolder> folders) {
    using namespace log_path_detail;
    if (path.starts_with("user://") || path.starts_with("res://")) return std::string(path);
    const auto whole = trimmed(path);
    const LogFolder* best = nullptr;
    std::size_t best_size = 0;
    if (!climbs(whole)) for (const auto& folder : folders) {
        const auto root = trimmed(folder.path);
        // The root of a drive says nothing, and everything lies below it.
        if (root.empty() || (drive(root) && root.size() == 2) || root.size() <= best_size || root.size() > whole.size()) continue;
        if (!same(whole.substr(0, root.size()), root)) continue;
        if (root.size() != whole.size() && !separator(whole[root.size()])) continue;
        best = &folder;
        best_size = root.size();
    }
    if (best != nullptr) {
        std::string result = best->label;
        if (best_size < whole.size()) for (const char c : whole.substr(best_size + 1)) result += c == '\\' ? '/' : c;
        return result;
    }
    const auto last = whole.find_last_of("/\\");
    if (last == std::string_view::npos) return std::string(drive(whole) ? whole.substr(2) : whole);
    const auto parent = trimmed(whole.substr(0, last));
    const auto above = parent.find_last_of("/\\");
    const auto parent_name = above == std::string_view::npos ? parent : parent.substr(above + 1);
    for (const std::string_view homes : {"users", "home", "documents and settings"})
        if (same(parent_name, homes)) return "<home>";
    return std::string(whole.substr(last + 1));
}

// Free text, such as an error message or the text of an exception, with log_path applied to every absolute path in it. An
// unquoted path has no certain end: it runs to the next ": ", ";", line end or path, so words after it stay in the text.
[[nodiscard]] inline std::string log_text(const std::string_view text, const std::span<const LogFolder> folders) {
    using namespace log_path_detail;
    std::string result;
    result.reserve(text.size());
    for (std::size_t at = 0; at < text.size();) {
        if (!starts_path(text, at)) { result += text[at++]; continue; }
        const char open = at > 0 ? text[at - 1] : ' ';
        const char close = open == '\'' || open == '"' ? open : open == '[' ? ']' : open == '(' ? ')' : open == '<' ? '>' : '\0';
        std::size_t end = std::string_view::npos;
        // A quote inside a name (O'Neil) has a letter behind it; the closing one has not.
        if (close != '\0') for (end = text.find(close, at); end != std::string_view::npos; end = text.find(close, end + 1))
            if (end + 1 == text.size() || !alphanumeric(text[end + 1])) break;
        if (end == std::string_view::npos) {
            for (end = at + 1; end < text.size(); ++end) {
                if (text[end] == '\n' || text[end] == ';') break;
                if (text[end] == ':' && end + 1 < text.size() && text[end + 1] == ' ') break;
                if (text[end] == ' ' && starts_path(text, end + 1)) break;
            }
        }
        result += log_path(text.substr(at, end - at), folders);
        at = end;
    }
    return result;
}

// Adds the folders the command line names. `arguments()` gives the expanded arguments, `mod_chain(value)` the UTF-8 folders of
// a --eawr-mod-root value.
template <typename Arguments, typename ModChain>
void add_argument_log_folders(std::vector<LogFolder>& folders, Arguments&& arguments, ModChain&& mod_chain) try {
    const auto& values = arguments();
    for (std::size_t index = 0; index + 1 < values.size(); ++index) {
        const std::string& value = values[index + 1];
        if (values[index] == "--eawr-game-root") folders.push_back({"<game>/", value});
        else if (values[index] == "--eawr-base-root") folders.push_back({"<base game>/", value});
        else if (values[index] == "--eawr-mod-root") {
            // Each mod of the chain under its own folder name (the Workshop number or the Mods name).
            for (std::string path : mod_chain(value)) {
                auto label = "<mod " + log_path(path, {}) + ">/";
                folders.push_back({std::move(label), std::move(path)});
            }
        }
    }
} catch (...) {
    // Error handlers of engine callbacks log through here and must not throw: keep the folders found so far; other paths show their last name only.
}

} // namespace eawr::presentation::godot_backend
