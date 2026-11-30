#include "eawr/units/script_type_names.hpp"

#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>

namespace eawr::units {
namespace {

// The calls whose first argument names a game object type: Find_Object_Type(name) takes the name alone; Create_Generic_Object(name,
// position, player) (SSU-10) takes it first, then more arguments.
constexpr std::string_view lookup_function = "Find_Object_Type";
constexpr std::string_view creation_function = "Create_Generic_Object";

bool identifier_start(const char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
bool identifier_part(const char c) { return identifier_start(c) || (c >= '0' && c <= '9'); }
bool space(const char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; }

// The level of a Lua long bracket opening at `at` ("[[", "[=[", ...), or nullopt.
std::optional<std::size_t> long_open(const std::string_view text, const std::size_t at) {
    if (at >= text.size() || text[at] != '[') return std::nullopt;
    std::size_t level = 0;
    std::size_t index = at + 1;
    while (index < text.size() && text[index] == '=') { ++level; ++index; }
    if (index < text.size() && text[index] == '[') return level;
    return std::nullopt;
}

// The index just past the long bracket body that opens at `at` with `level`; text.size() when unterminated.
std::size_t long_end(const std::string_view text, const std::size_t at, const std::size_t level) {
    std::string close = "]";
    close.append(level, '=');
    close.push_back(']');
    const auto found = text.find(close, at + level + 2);
    return found == std::string_view::npos ? text.size() : found + close.size();
}

struct Quoted final {
    std::size_t end{};
    std::string_view body;
    bool escaped{};
};

// A short string opening at `at` with ' or ".
Quoted quoted(const std::string_view text, const std::size_t at) {
    const char quote = text[at];
    Quoted result;
    std::size_t index = at + 1;
    while (index < text.size() && text[index] != quote && text[index] != '\n') {
        if (text[index] == '\\') { result.escaped = true; ++index; }
        ++index;
    }
    result.body = text.substr(at + 1, std::min(index, text.size()) - at - 1);
    result.end = index < text.size() ? index + 1 : text.size();
    return result;
}

std::size_t skip_space(const std::string_view text, std::size_t index) {
    while (index < text.size() && space(text[index])) ++index;
    return index;
}

std::string upper(const std::string_view text) {
    std::string result(text);
    for (char& c : result) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - ('a' - 'A'));
    return result;
}

bool valid_name(const std::string_view name) {
    return !name.empty() && std::none_of(name.begin(), name.end(), [](const char c) { return space(c); });
}

} // namespace

void scan_script_type_names(const std::string_view text, ScriptTypeNames& out) {
    std::size_t index = 0;
    while (index < text.size()) {
        const char c = text[index];
        if (c == '-' && index + 1 < text.size() && text[index + 1] == '-') {
            if (const auto level = long_open(text, index + 2)) { index = long_end(text, index + 2, *level); continue; }
            const auto line = text.find('\n', index);
            index = line == std::string_view::npos ? text.size() : line + 1;
            continue;
        }
        if (c == '"' || c == '\'') { index = quoted(text, index).end; continue; }
        if (c == '[') {
            if (const auto level = long_open(text, index)) { index = long_end(text, index, *level); continue; }
            ++index;
            continue;
        }
        if (!identifier_start(c)) { ++index; continue; }
        const std::size_t start = index;
        while (index < text.size() && identifier_part(text[index])) ++index;
        const auto word = text.substr(start, index - start);
        const bool creation = word == creation_function;
        if (word != lookup_function && !creation) continue;
        std::size_t at = skip_space(text, index);
        if (at >= text.size()) continue;
        bool call = false;
        bool literal = false;
        std::string_view name;
        if (text[at] == '"' || text[at] == '\'') { // call sugar: Find_Object_Type "NAME"
            const auto argument = quoted(text, at);
            call = true;
            literal = !argument.escaped && valid_name(argument.body);
            name = argument.body;
            index = argument.end;
        } else if (text[at] == '(') {
            call = true;
            at = skip_space(text, at + 1);
            if (at < text.size() && (text[at] == '"' || text[at] == '\'')) {
                const auto argument = quoted(text, at);
                const auto close = skip_space(text, argument.end);
                // A creation call carries more arguments after the name; a lookup carries the name alone.
                literal = !argument.escaped && close < text.size() && (text[close] == ')' || (creation && text[close] == ','))
                    && valid_name(argument.body);
                name = argument.body;
                index = literal ? (text[close] == ')' ? close + 1 : close) : argument.end;
            } else {
                index = at;
            }
        }
        if (!call) continue;
        if (literal) {
            ++out.literal_calls;
            out.names.push_back(upper(name));
        } else {
            ++out.other_calls;
        }
    }
}

std::vector<std::string> script_type_directories(const bool land) {
    // The tactical host's search roots (tactical_ai.cpp), plus Miscellaneous (scoring); Story/ and Interventions/ run only in
    // the galactic story host.
    return {"data/scripts/library/", "data/scripts/gameobject/", "data/scripts/freestore/", "data/scripts/miscellaneous/",
        land ? "data/scripts/ai/landmode/" : "data/scripts/ai/spacemode/"};
}

core::Result<ScriptTypeNames> script_type_names(const vfs::Vfs& filesystem, const bool land) {
    using Result = core::Result<ScriptTypeNames>;
    ScriptTypeNames result;
    auto compiled = filesystem.enumerate("data/scripts/", ".lc");
    if (!compiled) return Result::failure(compiled.error());
    result.compiled_files = compiled.value().size();
    auto entries = filesystem.enumerate("data/scripts/", ".lua");
    if (!entries) return Result::failure(entries.error());
    std::vector<std::string> paths;
    paths.reserve(entries.value().size());
    const auto roots = script_type_directories(land);
    for (const auto& entry : entries.value()) {
        std::string lowered = entry.canonical_path;
        std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](const unsigned char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c); });
        if (std::any_of(roots.begin(), roots.end(), [&](const std::string& root) { return lowered.starts_with(root); })) paths.push_back(entry.canonical_path);
    }
    std::sort(paths.begin(), paths.end());
    paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
    for (const auto& path : paths) {
        auto bytes = filesystem.open(path);
        if (!bytes) return Result::failure(bytes.error());
        const auto& data = bytes.value();
        const std::string_view text(reinterpret_cast<const char*>(data.data()), data.size());
        ++result.files;
        result.bytes += data.size();
        scan_script_type_names(text, result);
    }
    std::sort(result.names.begin(), result.names.end());
    result.names.erase(std::unique(result.names.begin(), result.names.end()), result.names.end());
    return Result::success(std::move(result));
}

} // namespace eawr::units
