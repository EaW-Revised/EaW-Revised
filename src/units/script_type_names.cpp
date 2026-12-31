#include "eawr/units/script_type_names.hpp"

#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/script/script_text.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace eawr::units {
namespace {

// The calls whose first argument names a game object type: Find_Object_Type(name) takes the name alone; Create_Generic_Object(name,
// position, player) (SSU-10) takes it first, then more arguments.
constexpr std::string_view lookup_function = "Find_Object_Type";
constexpr std::string_view creation_function = "Create_Generic_Object";
// Spawn_Unit takes a type object, never a name (SSU-06): a chunk that spawns gets its type from somewhere, so its string
// literals are candidate names like those of a chunk with a built lookup (#9138).
constexpr std::string_view spawn_function = "Spawn_Unit";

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

// A fragment of a built string: an operand of the Lua concatenation operator, on either side.
bool concatenated(const std::string_view text, const std::size_t begin, const std::size_t end) {
    std::size_t before = begin;
    while (before > 0 && space(text[before - 1])) --before;
    if (before >= 2 && text[before - 1] == '.' && text[before - 2] == '.') return true;
    const auto after = skip_space(text, end);
    return after + 1 < text.size() && text[after] == '.' && text[after + 1] == '.';
}

// SSU-09: a station's ship name keys a table of loadouts, one nested table per selector.
// Recognise ['type'] = { selector = { ... without treating ordinary ship references as spawn requests.
bool loadout_key(const std::string_view text, std::size_t begin, std::size_t end) {
    while (begin && space(text[begin - 1])) --begin;
    if (!begin || text[begin - 1] != '[') return false;
    const auto take = [&](const char c) {
        end = skip_space(text, end);
        if (end == text.size() || text[end] != c) return false;
        ++end;
        return true;
    };
    if (!take(']') || !take('=') || !take('{')) return false;
    end = skip_space(text, end);
    if (end == text.size() || !identifier_start(text[end])) return false;
    while (end < text.size() && identifier_part(text[end])) ++end;
    return take('=') && take('{');
}

// What a campaign's dynamic spawners can pick from other modules.
// SSU-09: `keys` are the keys of nested loadout tables.
// CSQ-01: a carrier can pick its wing from a separate data module and append a size suffix before looking it up.
// Limit that cross-module search to declared squadrons and suffixes present in a dynamic spawning chunk.
struct CampaignLookups {
    bool enabled{};
    std::vector<std::string> keys, literals, suffixes;

    void finalize() {
        const auto dedup = [](std::vector<std::string>& items) {
            std::sort(items.begin(), items.end());
            items.erase(std::unique(items.begin(), items.end()), items.end());
        };
        dedup(literals);
        dedup(suffixes);
    }

    static bool has(const std::vector<std::string>& sorted, const std::string_view value) {
        return std::binary_search(sorted.begin(), sorted.end(), value);
    }

    bool matches(const std::string_view name) const {
        if (has(literals, name)) return true;
        if (suffixes.empty()) return false;
        for (auto i = name.find('_', 1); i != std::string_view::npos; i = name.find('_', i + 1))
            if (has(suffixes, name.substr(i)) && has(literals, name.substr(0, i))) return true;
        return false;
    }
};

void scan_chunk(const std::string_view text, ScriptTypeNames& out, CampaignLookups* loadouts) {
    std::size_t index = 0;
    // #9138: the chunk's short string literals that could be a type name, and whether the chunk looks a type up by a name it
    // builds or picks at run time (or spawns one): then those literals are candidate names.
    std::vector<std::string_view> literals;
    bool spawns = false, runtime_lookup = false, dynamic = false;
    while (index < text.size()) {
        const char c = text[index];
        if (c == '-' && index + 1 < text.size() && text[index + 1] == '-') {
            if (const auto level = long_open(text, index + 2)) { index = long_end(text, index + 2, *level); continue; }
            const auto line = text.find('\n', index);
            index = line == std::string_view::npos ? text.size() : line + 1;
            continue;
        }
        if (c == '"' || c == '\'') {
            const auto literal = quoted(text, index);
            if (!literal.escaped && valid_name(literal.body) && !concatenated(text, index, literal.end)) {
                literals.push_back(literal.body);
                if (loadouts && loadout_key(text, index, literal.end)) loadouts->keys.push_back(upper(literal.body));
            }
            index = literal.end;
            continue;
        }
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
        if (word == spawn_function) {
            if (const auto at = skip_space(text, index); at < text.size() && text[at] == '(') spawns = true;
            continue;
        }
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
            dynamic = true;
            if (!creation) runtime_lookup = true;
        }
    }
    const bool spawner = spawns && runtime_lookup;
    const bool record_candidates = dynamic || spawns;
    if (loadouts) loadouts->enabled |= spawner;
    if (literals.empty() || (!loadouts && !record_candidates)) return;
    if (record_candidates) ++out.candidate_chunks;
    for (const auto literal : literals) {
        auto folded = upper(literal);
        if (loadouts) {
            if (spawner && folded.size() > 1 && folded.front() == '_') loadouts->suffixes.push_back(folded);
            loadouts->literals.push_back(folded);
        }
        if (record_candidates) out.candidates.push_back(std::move(folded));
    }
}

} // namespace

void scan_script_type_names(const std::string_view text, ScriptTypeNames& out) {
    scan_chunk(text, out, nullptr);
}

void scan_script_literals(const std::string_view text, ScriptLiterals& out) {
    std::size_t index = 0;
    while (index < text.size()) {
        const char c = text[index];
        if (c == '-' && index + 1 < text.size() && text[index + 1] == '-') {
            if (const auto level = long_open(text, index + 2)) { index = long_end(text, index + 2, *level); continue; }
            const auto line = text.find('\n', index);
            index = line == std::string_view::npos ? text.size() : line + 1;
            continue;
        }
        if (c == '"' || c == '\'') {
            const auto literal = quoted(text, index);
            if (!literal.escaped && valid_name(literal.body)) out.strings.emplace_back(literal.body);
            index = literal.end;
            continue;
        }
        if (c == '[') {
            if (const auto level = long_open(text, index)) { index = long_end(text, index, *level); continue; }
            ++index;
            continue;
        }
        if (!identifier_start(c)) { ++index; continue; }
        const std::size_t start = index;
        while (index < text.size() && identifier_part(text[index])) ++index;
        if (text.substr(start, index - start) != "require") continue;
        std::size_t at = skip_space(text, index);
        if (at < text.size() && text[at] == '(') at = skip_space(text, at + 1);
        if (at >= text.size() || (text[at] != '"' && text[at] != '\'')) continue;
        const auto module = quoted(text, at);
        if (!module.escaped && valid_name(module.body)) out.modules.emplace_back(module.body);
        // The literal itself is scanned as a string on the next pass of the loop.
        index = at;
    }
}

std::vector<std::string> story_script_literals(const vfs::Vfs& filesystem, const std::string_view script) {
    const auto lua = [](std::string path) {
        std::string lower = path;
        for (char& c : lower) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
        if (!lower.ends_with(".lua")) path += ".lua";
        return path;
    };
    const auto first = script.find_first_not_of(" \t\r\n");
    const auto trimmed = first == std::string_view::npos ? std::string_view{}
        : script.substr(first, script.find_last_not_of(" \t\r\n") - first + 1);
    std::vector<std::string> pending{lua("Data/Scripts/Story/" + std::string(trimmed))};
    std::vector<std::string> out;
    std::set<std::string> seen;
    // Every module is read once (the seen set), so the walk ends with the mounted files: no cap leaves a module unread.
    while (!pending.empty()) {
        const auto path = std::move(pending.back());
        pending.pop_back();
        if (!seen.insert(upper(path)).second) continue;
        const auto module_script = script::read_script(filesystem, path);
        if (!module_script) continue;
        ScriptLiterals literals;
        const script::SearchableScript source(module_script.value());
        scan_script_literals(source.text(), literals);
        out.insert(out.end(), literals.strings.begin(), literals.strings.end());
        for (const auto& module : literals.modules)
            for (const auto& root : script_type_directories(false))
                if (const auto candidate = lua(root + module); filesystem.stat(candidate)) { pending.push_back(candidate); break; }
    }
    return out;
}

std::vector<std::string> script_type_directories(const bool land) {
    // The tactical host's search roots (tactical_ai.cpp), plus Miscellaneous (scoring); Story/ and Interventions/ run only in
    // the galactic story host.
    return {"data/scripts/library/", "data/scripts/gameobject/", "data/scripts/freestore/", "data/scripts/miscellaneous/",
        land ? "data/scripts/ai/landmode/" : "data/scripts/ai/spacemode/"};
}

core::Result<ScriptTypeNames> script_type_names(const vfs::Vfs& filesystem, const bool land,
    const data::Catalog* campaign_catalog) {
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
    CampaignLookups loadouts;
    for (const auto& path : paths) {
        const auto module_script = script::read_script(filesystem, path);
        if (!module_script) return Result::failure(module_script.error());
        const script::SearchableScript source(module_script.value());
        ++result.files;
        result.bytes += module_script.value().size();
        scan_chunk(source.text(), result, campaign_catalog && !land ? &loadouts : nullptr);
    }
    if (campaign_catalog && loadouts.enabled) {
        for (const auto& name : loadouts.keys) {
            const auto* type = campaign_catalog->find(name, data::Category::game_object);
            if (type && (core::iequals(type->type_name, "Squadron") || core::iequals(type->type_name, "SpaceUnit")
                || core::iequals(type->type_name, "SkirmishSpaceUnit"))) result.candidates.push_back(name);
        }
        loadouts.finalize();
        for (const auto& definition : campaign_catalog->definitions()) {
            if (definition.category != data::Category::game_object || !definition.namespace_winner
                || !core::iequals(definition.type_name, "Squadron")) continue;
            auto name = upper(definition.id);
            if (loadouts.matches(name)) result.candidates.push_back(std::move(name));
        }
    }
    std::sort(result.names.begin(), result.names.end());
    result.names.erase(std::unique(result.names.begin(), result.names.end()), result.names.end());
    std::sort(result.candidates.begin(), result.candidates.end());
    result.candidates.erase(std::unique(result.candidates.begin(), result.candidates.end()), result.candidates.end());
    std::erase_if(result.candidates,
        [&](const std::string& name) { return std::binary_search(result.names.begin(), result.names.end(), name); });
    return Result::success(std::move(result));
}

} // namespace eawr::units
