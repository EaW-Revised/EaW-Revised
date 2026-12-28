#pragma once
// What the launcher remembers between runs, in the launcher subfolder of the Godot user-data folder the
// viewer also uses.
#include "paths.hpp"

#include <optional>
#include <string>

namespace eawr::launcher {

// config/name of apps/viewer/project/project.godot; Godot's per-project user folder is named after it.
inline constexpr const char* kViewerProjectName = "EAWR Viewer";
// The variable Godot's data folder follows, and Godot's own folder under it, as its get_data_path() names it there. The
// launcher's user data and an extra instance's seeded settings (instance_viewer_dir) both sit below it. On macOS Godot
// ignores XDG_DATA_HOME and goes by HOME alone.
#if defined(_WIN32)
inline constexpr const char* kDataHomeVariable = "APPDATA";
inline constexpr const char* kGodotDataFolder = "Godot";
#elif defined(__APPLE__)
inline constexpr const char* kDataHomeVariable = "HOME";
inline constexpr const char* kGodotDataFolder = "Library/Application Support/Godot";
#else
inline constexpr const char* kDataHomeVariable = "XDG_DATA_HOME";
inline constexpr const char* kGodotDataFolder = "godot";
#endif

// %APPDATA%\Godot\app_userdata\EAWR Viewer; on Linux, $XDG_DATA_HOME/godot/app_userdata/EAWR Viewer
// (else ~/.local/share/godot/app_userdata/EAWR Viewer); on macOS,
// ~/Library/Application Support/Godot/app_userdata/EAWR Viewer. Empty if no data folder can be found.
// Godot 4 uses this folder for user:// unless a project sets a custom user dir; ours does not.
[[nodiscard]] fs::path default_user_data_dir();
// USERPROFILE and USERNAME, or HOME and USER on Linux and macOS; empty when not set.
[[nodiscard]] fs::path home_folder();
[[nodiscard]] std::string user_name();
// C:\Users\<SHORT~1> for a folder that exists, as some programs write it; empty on Linux and macOS.
[[nodiscard]] fs::path short_form(const fs::path& path);

struct LauncherState {
    std::optional<fs::path> game_root;
    std::optional<fs::path> base_root;   // a split install's GameData folder
    std::optional<fs::path> steam_patches; // the Steam install whose patch another edition may use
    std::optional<std::string> last_profile;
};

[[nodiscard]] fs::path state_file(const fs::path& user_data);
// Never throws: a missing, unreadable or malformed file is an empty state.
[[nodiscard]] LauncherState load_state(const fs::path& user_data);
// Writes through a temporary file; false (with `error`) when the folder is not writable.
[[nodiscard]] bool save_state(const fs::path& user_data, const LauncherState& state, std::string& error);

} // namespace eawr::launcher
