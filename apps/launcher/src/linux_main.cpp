// eawr: the Linux and macOS build of the player's launcher (EAWR.exe on Windows). It finds Forces of Corruption (the
// Steam libraries under the home folder, the saved choice, a picker), starts the bundled patched Godot (the game, or
// Revised Launcher with --mods) and reports problems in dialogs (zenity or kdialog; osascript on macOS) or on stderr.
// See launcher_flow.cpp.
#include "instance.hpp"
#include "launcher_flow.hpp"
#include "launcher_state.hpp"
#include "posix_platform.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#if defined(__APPLE__)
#include <cstdint>
#include <mach-o/dyld.h>
#include <vector>
#endif

namespace {

using namespace eawr::launcher;

std::optional<fs::path> environment_path(const char* name) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') return std::nullopt;
    return path_from_utf8(value);
}

// The folder of the running executable: the kit, or the mounted AppImage.
fs::path own_directory() {
#if defined(__APPLE__)
    std::uint32_t size = 0;
    // dyld reports the required buffer size, including the terminating null.
    if (::_NSGetExecutablePath(nullptr, &size) != -1 || size == 0) return {};
    std::vector<char> buffer(size);
    if (::_NSGetExecutablePath(buffer.data(), &size) != 0) return {};
    // dyld gives the path as launched (it may be relative or through a link); canonical matches /proc/self/exe.
    std::error_code error;
    const auto self = fs::canonical(buffer.data(), error);
#else
    std::error_code error;
    const auto self = fs::read_symlink("/proc/self/exe", error);
#endif
    return error ? fs::path() : self.parent_path();
}

const char* const kUsage =
    "eawr [options]\n\n"
    "  --game-root <folder>    use this Forces of Corruption folder (the one holding GameData and corruption)\n"
    "  --game-data <which>     the game files to use: installed, shared (play with disc and GOG players) or steam-patch\n"
    "  --steam-patches <path>  the folder of your Steam game, when EAWR does not find it for steam-patch (remembered)\n"
    "  --choose-game           ask which installation to use even if one is saved\n"
    "  --godot <exe>           use this Godot 4.7.2 runtime instead of the bundled one\n"
    "  --project <folder>      use this game project folder instead of the bundled one\n"
#if defined(__APPLE__)
    "  --user-data <folder>    keep the launcher's files here instead of "
    "~/Library/Application Support/Godot/app_userdata/EAWR Viewer\n"
#else
    "  --user-data <folder>    keep the launcher's files here instead of ~/.local/share/godot/app_userdata/EAWR Viewer\n"
#endif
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

} // namespace

int main(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN); // a closed stderr or pipe is a write error, never the launcher's end
    // An ignored SIGCHLD inherited from the parent would reap the game before waitpid could report it.
    std::signal(SIGCHLD, SIG_DFL);
    std::vector<std::wstring> arguments;
    for (int index = 1; index < argc; ++index) arguments.push_back(wide_from_utf8(argv[index]));
    Options options = parse_command_line(arguments);
    options.launcher_dir = own_directory();
    if (options.user_data.empty()) options.user_data = default_user_data_dir();
    if (!options.game_root) options.game_root = environment_path("EAWR_EAW_GAME_ROOT");
    if (!options.godot) options.godot = environment_path("EAWR_GODOT_EXECUTABLE");

    if (options.help) {
        std::fputs(kUsage, stdout);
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
    if (options.instance_auto && auto_claim.status == ClaimStatus::claimed_after_stale) {
        log.line("instance " + std::to_string(*options.instance) + ": reused a stale slot claim");
    }
    return run_launcher(options, *registry, *ui, *runner, log);
}
