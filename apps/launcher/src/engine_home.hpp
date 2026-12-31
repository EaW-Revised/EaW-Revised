#pragma once

// One fixed place per Windows user for the engine that runs the game (#14094). Windows remembers a firewall answer per
// executable path, and every version of the game has its engine in its own folder, so a player who plays on a LAN or online
// was asked again after every update. The launcher keeps one copy of the engine here and starts the game from it. The copy is
// the packaged file byte for byte, replaced only when a version brings another engine. Anything that goes wrong only means
// that the version's own engine is started, as before. Revised Launcher itself keeps running from the version's folder.

#include "launcher_flow.hpp"

#include <string>

namespace eawr::launcher {
namespace fs = std::filesystem;

// The same for every version, also when the engine's version changes. The rig and pool scripts know a running game by a
// process name that starts with Godot or EAWR.
inline constexpr const char* kStableEngineName = "EAWR Engine.exe";

// %LOCALAPPDATA%\EaW Revised\engine; empty when Windows does not say where that is, and on other platforms.
[[nodiscard]] fs::path default_engine_home();

struct StableEngine {
    fs::path exe;         // the engine to start the game with
    bool copied = false;  // this call put the copy there
    std::string problem;  // why `exe` is the version's own engine; empty when it is the copy
};
// `own` is this version's engine as choose_engine() found it. `cache_file` remembers the copy's hash between starts.
[[nodiscard]] StableEngine stable_engine(const fs::path& launcher_dir, const EngineChoice& own, const fs::path& home,
                                         const fs::path& cache_file);

} // namespace eawr::launcher
