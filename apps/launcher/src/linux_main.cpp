// eawr: the Linux and macOS build of the player's launcher (EAWR.exe on Windows). It finds Forces of Corruption (the Steam
// libraries under the home folder, the saved choice, a picker), starts the bundled patched Godot (the game, or
// Revised Launcher with --mods) and reports problems in dialogs (posix_os.hpp) or on stderr. See launcher_flow.cpp.
#include "instance.hpp"
#include "launcher_flow.hpp"
#include "launcher_state.hpp"
#include "posix_os.hpp"
#include "posix_platform.hpp"
#include "wayland_present.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>

namespace {

using namespace eawr::launcher;

std::optional<fs::path> environment_path(const char* name) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') return std::nullopt;
    return path_from_utf8(value);
}

// The kit: the folder of the running executable (also in a mounted AppImage), or Contents/Resources of a macOS app.
fs::path own_directory() {
    const fs::path folder = own_executable().parent_path();
#ifdef __APPLE__
    if (folder.filename() == "MacOS" && folder.parent_path().filename() == "Contents") return folder.parent_path() / "Resources";
#endif
    return folder;
}

#ifdef __APPLE__
constexpr const char* kDefaultUserData = "~/Library/Application Support/Godot/app_userdata/EAWR Viewer";
#else
constexpr const char* kDefaultUserData = "~/.local/share/godot/app_userdata/EAWR Viewer";
#endif

std::string usage() {
    return std::string(
        "eawr [options]\n\n"
        "  --game-root <folder>    use this Forces of Corruption folder (the one holding GameData and corruption)\n"
        "  --game-data <which>     the game files to use: installed, shared (play with disc and GOG players) or steam-patch\n"
        "  --steam-patches <path>  the folder of your Steam game, when EAWR does not find it for steam-patch (remembered)\n"
        "  --choose-game           ask which installation to use even if one is saved\n"
        "  --godot <exe>           use this Godot 4.7.2 runtime instead of the bundled one\n"
        "  --project <folder>      use this game project folder instead of the bundled one\n"
        "  --user-data <folder>    keep the launcher's files here instead of ") + kDefaultUserData + "\n"
        "  --allow-unknown-build   let the game start on a Forces of Corruption build EAWR has not verified\n"
        "  --render-thread MODE    safe or separate; overrides the saved Performance setting\n"
        "  --no-fog                single player only: draw every unit and the whole galaxy (not retail; a mod profile's launch option does the same)\n"
        "  --mods                  open Revised Launcher\n"
        "  --instance <n|auto>     run as game instance n (1-8); auto takes the lowest free one from 2. Instance 1 is the normal layout\n"
        "  --profile <id>          start this mod profile directly (no manager)\n"
        "  --safe-render-thread    start the game with the Safe render thread instead of the default Separate one\n"
        "  --no-dialogs            never open a window; errors go to stderr and the log\n"
        "  --godot-quit-after <n>  close the game after n frames (smoke tests)\n"
        "  -- <args>               passed on to the game\n";
}

} // namespace

int main(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN); // a closed stderr or pipe is a write error, never the launcher's end
    std::vector<std::wstring> arguments;
    for (int index = 1; index < argc; ++index) arguments.push_back(wide_from_utf8(argv[index]));
    Options options = parse_command_line(arguments);
    options.launcher_dir = own_directory();
    if (options.user_data.empty()) options.user_data = default_user_data_dir();
    if (!options.game_root) options.game_root = environment_path("EAWR_EAW_GAME_ROOT");
    if (!options.godot) options.godot = environment_path("EAWR_GODOT_EXECUTABLE");
#ifndef __APPLE__
    // Still single threaded: every child (the game, Revised Launcher, the self-check) inherits it.
    const bool commit_timing_off = wants_mesa_commit_timing_off(std::getenv("WAYLAND_DISPLAY"), std::getenv(kMesaWsiDebugVariable))
        && ::setenv(kMesaWsiDebugVariable, kMesaWsiNoCommitTiming, 0) == 0;
#endif

    if (options.help) {
        std::fputs(usage().c_str(), stdout);
        return kExitOk;
    }
    const std::unique_ptr<RegistryReader> registry = make_home_registry();
    const std::unique_ptr<ProcessRunner> runner = make_posix_process_runner();
    const std::unique_ptr<Ui> ui = options.no_dialogs ? make_headless_ui() : make_posix_ui();
    if (is_self_check(options)) return run_launcher_entry(options, *registry, *ui, *runner);
    ClaimResult auto_claim;
    if (options.instance_auto && options.error.empty() && !options.user_data.empty()) {
        // The lowest free slot; run_launcher sees the claim as its own. Released when run_launcher returns.
        options.instance = claim_next_free(options.user_data, current_process_identity(), kMaxInstanceId, &auto_claim);
        if (!options.instance) {
            ui->show_error("Empire at War Revised", "All " + std::to_string(kMaxInstanceId) + " game instances are already running.");
            return kExitError;
        }
    }
    Log log(options.user_data.empty() ? fs::path()
                                      : instance_launcher_dir(options.user_data, options.instance.value_or(1)) / "launcher.log");
#ifndef __APPLE__
    if (commit_timing_off) {
        log.line(std::string("Wayland: ") + kMesaWsiDebugVariable + "=" + kMesaWsiNoCommitTiming
                 + " for the game (Mesa commit timing off; set the variable yourself to choose otherwise)");
    }
#endif
    if (options.instance_auto && auto_claim.status == ClaimStatus::claimed_after_stale) {
        log.line("instance " + std::to_string(*options.instance) + ": reused a stale slot claim");
    }
    return run_launcher(options, *registry, *ui, *runner, log);
}
