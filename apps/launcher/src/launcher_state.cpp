#include "launcher_state.hpp"

#include "text_formats.hpp"

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#endif

namespace eawr::launcher {

namespace {
constexpr const char* kSchema = "eawr-launcher/1";
}

fs::path default_user_data_dir() {
#ifdef _WIN32
    // Godot's get_data_path() honors APPDATA, including an isolated test profile.
    const DWORD size = GetEnvironmentVariableW(L"APPDATA", nullptr, 0);
    if (size > 1) {
        std::wstring value(size, L'\0');
        const DWORD length = GetEnvironmentVariableW(L"APPDATA", value.data(), size);
        if (length > 0 && length < size) {
            value.resize(length);
            return fs::path(value) / kGodotDataFolder / "app_userdata" / path_from_utf8(kViewerProjectName);
        }
    }
    PWSTR roaming = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DEFAULT, nullptr, &roaming)) || roaming == nullptr) {
        if (roaming != nullptr) CoTaskMemFree(roaming);
        return {};
    }
    fs::path path(roaming);
    CoTaskMemFree(roaming);
    return path / kGodotDataFolder / "app_userdata" / path_from_utf8(kViewerProjectName);
#else
    if (const char* data = std::getenv(kDataHomeVariable); data != nullptr && *data != '\0')
        return path_from_utf8(data) / kGodotDataFolder / "app_userdata" / path_from_utf8(kViewerProjectName);
#ifndef __APPLE__
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0')
        return path_from_utf8(home) / ".local" / "share" / kGodotDataFolder / "app_userdata" / path_from_utf8(kViewerProjectName);
#endif
    return {};
#endif
}

namespace {
fs::path environment_path(const char* name) {
#ifdef _WIN32
    const std::wstring wide = widen_ascii(name);
    const DWORD size = GetEnvironmentVariableW(wide.c_str(), nullptr, 0);
    if (size <= 1) return {};
    std::wstring value(size, L'\0');
    const DWORD length = GetEnvironmentVariableW(wide.c_str(), value.data(), size);
    value.resize(length < size ? length : 0);
    return fs::path(value);
#else
    const char* value = std::getenv(name);
    return value == nullptr ? fs::path() : path_from_utf8(value);
#endif
}
} // namespace

#ifdef _WIN32
fs::path home_folder() { return environment_path("USERPROFILE"); }
std::string user_name() { return path_to_utf8(environment_path("USERNAME")); }
fs::path short_form(const fs::path& path) {
    const DWORD size = GetShortPathNameW(path.c_str(), nullptr, 0);
    if (size == 0) return {};
    std::wstring value(size, L'\0');
    const DWORD length = GetShortPathNameW(path.c_str(), value.data(), size);
    value.resize(length < size ? length : 0);
    return fs::path(value);
}
#else
fs::path home_folder() { return environment_path("HOME"); }
std::string user_name() { return path_to_utf8(environment_path("USER")); }
fs::path short_form(const fs::path&) { return {}; }
#endif

fs::path state_file(const fs::path& user_data) {
    return user_data / "launcher" / "launcher.json";
}

LauncherState load_state(const fs::path& user_data) {
    LauncherState state;
    std::ifstream stream(state_file(user_data), std::ios::binary);
    if (!stream) return state;
    const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    if (text.size() > 64 * 1024) return state;
    const std::optional<JsonValue> json = parse_json(text);
    if (!json || json->kind != JsonValue::Kind::object) return state;
    if (const std::string* root = json->string_member("game_root"); root != nullptr && !root->empty()) {
        fs::path path = path_from_utf8(*root);
        if (!path.empty()) state.game_root = std::move(path);
    }
    if (const std::string* base = json->string_member("base_root"); base != nullptr && !base->empty()) {
        fs::path path = path_from_utf8(*base);
        if (!path.empty()) state.base_root = std::move(path);
    }
    if (const std::string* steam = json->string_member("steam_patches"); steam != nullptr && !steam->empty()) {
        fs::path path = path_from_utf8(*steam);
        if (!path.empty()) state.steam_patches = std::move(path);
    }
    if (const auto* profile = json->string_member("last_profile")) state.last_profile = *profile;
    return state;
}

bool save_state(const fs::path& user_data, const LauncherState& state, std::string& error) {
    std::error_code code;
    const fs::path target = state_file(user_data);
    fs::create_directories(target.parent_path(), code);
    if (code) {
        error = "cannot create " + path_to_utf8(target.parent_path()) + ": " + code.message();
        return false;
    }
    std::string text = "{\n  \"schema\": " + json_quote(kSchema);
    if (state.game_root) text += ",\n  \"game_root\": " + json_quote(path_to_utf8(*state.game_root));
    if (state.base_root) text += ",\n  \"base_root\": " + json_quote(path_to_utf8(*state.base_root));
    if (state.steam_patches) text += ",\n  \"steam_patches\": " + json_quote(path_to_utf8(*state.steam_patches));
    if (state.last_profile) text += ",\n  \"last_profile\": " + json_quote(*state.last_profile);
    text += "\n}\n";
    fs::path temporary = target;
    temporary += ".tmp";
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (!stream) {
            error = "cannot write " + path_to_utf8(temporary);
            return false;
        }
        stream << text;
        stream.flush();
        if (!stream) {
            error = "cannot write " + path_to_utf8(temporary);
            return false;
        }
    }
    fs::rename(temporary, target, code);   // replaces an existing file on Windows
    if (code) {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        error = "cannot replace " + path_to_utf8(target) + ": " + code.message();
        return false;
    }
    return true;
}

} // namespace eawr::launcher
