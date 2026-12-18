#include "steam_library.hpp"

#ifdef _WIN32
#include "eawr/platform/steam_launch.hpp"
#include "eawr/platform/steam_library_path.hpp"
#include "viewer_path.hpp"

#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <windows.h>

#include <string>
#endif

namespace eawr::presentation::godot_backend {

#ifdef _WIN32
namespace {

// The two calls of the public Steam API this uses. No Steamworks SDK header or binary is part of EAWR.
using InitFunction = bool(__cdecl*)();
using ShutdownFunction = void(__cdecl*)();
ShutdownFunction shutdown_function = nullptr;

std::wstring environment(const wchar_t* name) {
    const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (size <= 1) return {};
    std::wstring value(size, L'\0');
    const DWORD length = GetEnvironmentVariableW(name, value.data(), size);
    value.resize(length < size ? length : 0);
    return value;
}

// The game folder the launcher resolved and passed to the viewer.
std::wstring named_game_root() {
    const godot::PackedStringArray arguments = godot::OS::get_singleton()->get_cmdline_user_args();
    std::wstring root;
    for (int64_t index = 0; index + 1 < arguments.size(); ++index) {
        if (arguments[index] != "--eawr-game-root") continue;
        root = ViewerPath{std::string(arguments[++index].utf8().get_data())}.native().wstring();
    }
    return root;
}

} // namespace
#endif

void load_player_steam_library() {
#ifdef _WIN32
    namespace steam = eawr::platform::steam_launch;
    const std::wstring named = environment(steam::kLibraryVariable);
    if (!steam::library_requested(environment(steam::kAppIdVariable), named)) return;
    const std::wstring library = steam::trusted_library(named, named_game_root());
    if (library.empty()) {
        godot::UtilityFunctions::print("EAWR-STEAM: refused a Steam library that is not the game folder's own");
        return;
    }
    // The resolved full path; its own folder is searched for what it depends on, never the current one.
    const HMODULE module = LoadLibraryExW(library.c_str(), nullptr,
                                          LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (module == nullptr) {
        godot::UtilityFunctions::print("EAWR-STEAM: the installed Steam library did not load, error ",
                                       static_cast<int64_t>(GetLastError()));
        return;
    }
    const auto initialize = reinterpret_cast<InitFunction>(
        reinterpret_cast<void*>(GetProcAddress(module, "SteamAPI_Init")));
    const auto shutdown = reinterpret_cast<ShutdownFunction>(
        reinterpret_cast<void*>(GetProcAddress(module, "SteamAPI_Shutdown")));
    if (initialize == nullptr || shutdown == nullptr) {
        godot::UtilityFunctions::print("EAWR-STEAM: the installed Steam library lacks the start calls");
        return;
    }
    if (!initialize()) {
        godot::UtilityFunctions::print("EAWR-STEAM: the Steam library did not initialise");
        return;
    }
    shutdown_function = shutdown;
    godot::UtilityFunctions::print("EAWR-STEAM: started by Steam, the installed Steam library is loaded");
#endif
}

void unload_player_steam_library() {
#ifdef _WIN32
    if (shutdown_function != nullptr) shutdown_function();
    shutdown_function = nullptr;
#endif
}

} // namespace eawr::presentation::godot_backend
