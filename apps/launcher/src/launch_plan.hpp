#pragma once
// The Godot command line the launcher starts: the front end (main menu) with the player's game root.
// The viewer extracts the fonts itself at startup (no --eawr-font-cache) and keeps its settings in
// user data (no --eawr-settings-file). Layout contract with the package: EAWR.exe at the root,
// godot\Godot_v4.7.2-stable_win64.exe and project\ beside it.
#include "paths.hpp"

#include <optional>
#include <string>
#include <vector>

namespace eawr::launcher {

// The mod manager's service beside the launcher in the kit.
#ifdef _WIN32
inline constexpr const char* kModsServiceName = "eawr_mods_service.exe";
#else
inline constexpr const char* kModsServiceName = "eawr_mods_service";
#endif

struct LaunchInputs {
    fs::path project;              // the Godot project folder (contains project.godot)
    fs::path game_root;
    std::optional<fs::path> base_root;   // --eawr-base-root: a split install's GameData folder
    std::optional<fs::path> steam_patches; // --eawr-steam-patches: a GOG or disc game uses this Steam install's patch
    bool shared_files = false;           // --eawr-shared-files: the files every edition has
    fs::path report;               // --eawr-report: the viewer writes {"status":"failed","failure":...} here
    bool depth_prepass_off = false; // Saved Off only; otherwise project default.
    bool engine_unverified = false;   // --eawr-engine-unverified: the engine SHA-256 is not the packaged one
    bool skip_intros = false;          // --eawr-skip-intros: skip startup movies
    bool no_fog = false;              // --eawr-no-fog: owner convenience (not retail), the viewer draws every unit
    bool direct3d12 = false;          // profile launch.render_driver "d3d12": Godot's --rendering-driver d3d12 (an engine argument, before "--")
    bool allow_unknown_build = false; // --eawr-allow-unknown-build: accept a game build the viewer has not verified
    std::optional<fs::path> mod_profile; // selected by the manager loop
    std::optional<fs::path> mod_names_file; // optional launch-profile display names
    std::vector<std::string> skip_patches; // --eawr-skip-patch: submod features this one game starts without
    std::optional<fs::path> save_dir;    // instance n >= 2: --eawr-save-dir (the primary's saves, shared)
    std::optional<fs::path> digest_cache; // instance n >= 2: shared content digest cache
    std::optional<fs::path> shader_store; // instance n >= 2: --eawr-shader-store (the primary's user folder: a mod's prepared shaders, shared)
    std::optional<fs::path> helper_program; // --eawr-helper-program: this launcher's own file, which the game starts as its helper for shaders and films (Windows)
    std::optional<fs::path> font_cache;  // instance n >= 2: --eawr-font-cache (the primary's fonts, shared)
    std::optional<unsigned> lan_game_port; // instance n >= 2: --eawr-lan-game-port (47624 + 2*(n-1))
    std::optional<int> quit_after; // smoke checks: Godot --quit-after N frames
    std::vector<std::wstring> extra; // appended after the viewer arguments (after "--")
    std::optional<bool> debug_console; // the manager's "Debug console" switch: --eawr-debug-console=on|off; none = not passed
};

// A path as a command-line argument of the launcher and its children, and back. Windows: the path's own wide text. POSIX:
// the native bytes (UTF-8) as code points, never fs::path's wide conversions, which go through the C locale there and
// throw on any non-ASCII character.
[[nodiscard]] std::wstring path_argument(const fs::path& path);
[[nodiscard]] fs::path path_from_argument(const std::wstring& text);

[[nodiscard]] bool evidence_requested(const std::vector<std::wstring>& extra);

// Whether the start is a player's view and carries --eawr-launcher-start: no evidence switch (above) and no
// viewer switch other than the few a player run takes (the other probe and exercise switches make an evidence run).
[[nodiscard]] bool player_start_requested(const std::vector<std::wstring>& extra);

// argv[1..] for the Godot executable.
[[nodiscard]] std::vector<std::wstring> godot_arguments(const LaunchInputs& inputs);

[[nodiscard]] std::vector<std::wstring> mods_arguments(const fs::path& kit, const fs::path& godot,
                                                        const fs::path& project, const fs::path& game_root,
                                                        const fs::path& next_action, bool self_check = false);

// One CreateProcess command line that CommandLineToArgvW / the MSVC CRT parse back into
// program + args exactly (spaces, quotes and trailing backslashes included).
[[nodiscard]] std::wstring quote_command_line(const std::wstring& program, const std::vector<std::wstring>& args);

} // namespace eawr::launcher
