#pragma once
// Display names for installed mods on the Load Game screens (#8999). Game side only: the game never reads the launcher's
// known-chains.json; the launcher may pass the names it resolved at launch as a small UTF-8 file
// (--eawr-mod-names-file <path>): {"version":1,"names":{"workshop:<id>":"Name",...}}. Order: modinfo name > launcher-resolved name > mod manager Workshop cache title > folder name > (caller falls back to the id).
// The launcher caches no Workshop titles on disk today, so there is no step for them.
#include "eawr/mods/steam/library_folders.hpp"
#include "eawr/mods/steam/paths.hpp"
#include "eawr/mods/steam/text_formats.hpp"

#include <cstddef>
#include <map>
#include <string>
#include <string_view>

namespace eawr::mods {

inline constexpr std::string_view launcher_mod_names_flag = "--eawr-mod-names-file";
inline constexpr std::size_t max_display_name_bytes = 160;
inline constexpr std::size_t max_launcher_names_bytes = 64 * 1024; // a larger argument is ignored whole

// A name the player can read: not empty, not the "Workshop item <id>" placeholder, no control characters.
[[nodiscard]] inline std::string clean_display_name(std::string_view text) {
    std::string out;
    for (const char c : text) out += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
    const auto begin = out.find_first_not_of(' ');
    if (begin == std::string::npos) return {};
    out = out.substr(begin, out.find_last_not_of(' ') - begin + 1);
    if (out.size() > max_display_name_bytes) out.resize(max_display_name_bytes);
    return out.rfind("Workshop item ", 0) == 0 ? std::string{} : out;
}

// Parses the launcher's names document {"version":1,"names":{...}}. Keys "workshop:<id>" or a bare numeric id (stored as
// "workshop:<id>"). Malformed, oversized or another version -> empty.
[[nodiscard]] inline std::map<std::string, std::string> parse_launcher_mod_names(std::string_view json) {
    std::map<std::string, std::string> names;
    if (json.size() > max_launcher_names_bytes) return names;
    const auto document = steam::parse_json(json);
    if (!document || document->kind != steam::JsonValue::Kind::object) return names;
    const auto* version = document->member("version");
    const auto* table = document->member("names");
    if (!version || version->kind != steam::JsonValue::Kind::number || version->number != 1.0) return names;
    if (!table || table->kind != steam::JsonValue::Kind::object) return names;
    const auto* parsed = table;
    for (std::size_t i = 0; i < parsed->keys.size(); ++i) {
        const auto& value = parsed->values[i];
        if (value.kind != steam::JsonValue::Kind::string) continue;
        auto key = parsed->keys[i];
        const bool numeric = !key.empty() && key.find_first_not_of("0123456789") == std::string::npos;
        if (numeric) key = "workshop:" + key;
        if (auto name = clean_display_name(value.string); !name.empty()) names.emplace(std::move(key), std::move(name));
    }
    return names;
}

// Reads the launcher's names file; nothing readable, too large or malformed -> empty (the caller logs one line).
[[nodiscard]] inline std::map<std::string, std::string> read_launcher_mod_names_file(const std::string& path_utf8) {
    const auto text = steam::read_text_file(steam::path_from_utf8(path_utf8), max_launcher_names_bytes);
    return text ? parse_launcher_mod_names(*text) : std::map<std::string, std::string>{};
}

// The mod manager's Workshop details cache (user data of the "EAWR Mods" app: mods/workshop-cache.json): {"<id>":{"title":"..",...},...}.
// It holds the title of every Workshop mod the manager has listed, mounted or not, so it names the mods a save used that the
// launcher's per-launch names file (mounted mods only) does not carry (#10337). Keys become "workshop:<id>".
inline constexpr std::size_t max_workshop_cache_bytes = 16 * 1024 * 1024;
[[nodiscard]] inline std::map<std::string, std::string> parse_workshop_cache_titles(std::string_view json) {
    std::map<std::string, std::string> names;
    if (json.size() > max_workshop_cache_bytes) return names;
    const auto document = steam::parse_json(json);
    if (!document || document->kind != steam::JsonValue::Kind::object) return names;
    for (std::size_t i = 0; i < document->keys.size(); ++i) {
        const auto& key = document->keys[i];
        const auto& value = document->values[i];
        if (key.empty() || key.find_first_not_of("0123456789") != std::string::npos || value.kind != steam::JsonValue::Kind::object) continue;
        const auto* title = value.member("title");
        if (!title || title->kind != steam::JsonValue::Kind::string) continue;
        if (auto name = clean_display_name(title->string); !name.empty()) names.emplace("workshop:" + key, std::move(name));
    }
    return names;
}
[[nodiscard]] inline std::map<std::string, std::string> read_workshop_cache_file(const std::string& path_utf8) {
    const auto text = steam::read_text_file(steam::path_from_utf8(path_utf8), max_workshop_cache_bytes);
    return text ? parse_workshop_cache_titles(*text) : std::map<std::string, std::string>{};
}

// One mod's name by the fixed order; empty when nothing but the id is known.
[[nodiscard]] inline std::string resolve_display_name(std::string_view key, std::string_view modinfo_name,
    const std::map<std::string, std::string>& launcher_names, std::string_view folder_name) {
    if (auto name = clean_display_name(modinfo_name); !name.empty()) return name;
    if (const auto found = launcher_names.find(std::string(key)); found != launcher_names.end()) return found->second;
    // A Workshop folder is named by its id: that is no better than the id.
    if (key.rfind("workshop:", 0) == 0) return {};
    return clean_display_name(folder_name);
}

} // namespace eawr::mods
