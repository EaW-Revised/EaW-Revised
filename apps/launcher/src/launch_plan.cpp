#include "launch_plan.hpp"
#ifndef _WIN32
#include "posix_platform.hpp"
#endif

#include <algorithm>
#include <iterator>
#include <string_view>

namespace eawr::launcher {

std::wstring path_argument(const fs::path& path) {
#ifdef _WIN32
    return path.wstring();
#else
    return wide_from_utf8(path.native());
#endif
}

fs::path path_from_argument(const std::wstring& text) {
#ifdef _WIN32
    return fs::path(text);
#else
    return fs::path(utf8_from_wide(text));
#endif
}

namespace {

void append_quoted(std::wstring& line, const std::wstring& argument) {
    if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        line += argument;
        return;
    }
    line.push_back(L'"');
    std::size_t backslashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        if (c == L'"') {
            line.append(backslashes * 2 + 1, L'\\');   // escape the backslashes and the quote
        } else {
            line.append(backslashes, L'\\');
        }
        backslashes = 0;
        line.push_back(c);
    }
    line.append(backslashes * 2, L'\\');   // backslashes before the closing quote
    line.push_back(L'"');
}

} // namespace

bool evidence_requested(const std::vector<std::wstring>& extra) {
    return std::any_of(extra.begin(), extra.end(), [](const std::wstring& arg) {
        return arg == L"--eawr-capture" || arg == L"--eawr-report" || arg == L"--eawr-benchmark"
            || arg == L"--eawr-headless-probe" || arg == L"--eawr-renderer-runtime-test"
            || arg == L"--eawr-camera-input-selftest" || arg == L"--eawr-window-resize-test"
            || arg == L"--eawr-perf-trace";
    });
}

bool player_start_requested(const std::vector<std::wstring>& extra) {
    if (evidence_requested(extra)) return false;
    // The viewer has many more probe and exercise switches (tactical camera, atlas, map, live session, effects,
    // diagnostics ...). The player's start is the one whose extra arguments name no viewer switch beyond these:
    // any other --eawr-* switch keeps the start an evidence run (retail look, no saved settings).
    constexpr std::wstring_view player_switches[] = {
        L"--eawr-render-profile", L"--eawr-depth-prepass", L"--eawr-allow-unknown-build", L"--eawr-engine-unverified",
        L"--eawr-audio", L"--eawr-mod-profile", L"--eawr-save-dir", L"--eawr-digest-cache", L"--eawr-shader-store", L"--eawr-shaders-again", L"--eawr-game-root",
        L"--eawr-base-root", L"--eawr-steam-patches", L"--eawr-shared-files", L"--eawr-front-end", L"--eawr-aa",
        L"--eawr-mod-names-file", L"--eawr-skip-patch", L"--eawr-debug-console=on", L"--eawr-debug-console=off",
        // Frame diagnostics only record (no per-frame render-thread sync), so the player's settings still apply.
        // --eawr-frame-diag-calibrate is not listed: it reads the main-thread getters per frame and stalls the render thread.
        L"--eawr-frame-diag", L"--eawr-frame-diag-csv",
    };
    return std::all_of(extra.begin(), extra.end(), [&](const std::wstring& arg) {
        if (arg.rfind(L"--eawr-", 0) != 0) return true; // a value, an engine switch or another program's switch
        return std::find(std::begin(player_switches), std::end(player_switches), arg) != std::end(player_switches);
    });
}

std::vector<std::wstring> godot_arguments(const LaunchInputs& inputs) {
    std::vector<std::wstring> args = {L"--path", path_argument(inputs.project)};
    if (inputs.quit_after) {
        args.push_back(L"--quit-after");
        args.push_back(std::to_wstring(*inputs.quit_after));
    }
#ifdef _WIN32
    if (inputs.direct3d12) args.insert(args.end(), {L"--rendering-driver", L"d3d12"});   // Direct3D 12 exists on Windows only
#endif
    args.insert(args.end(), {L"--", L"--eawr-game-root", path_argument(inputs.game_root), L"--eawr-front-end"});
    if (inputs.base_root) args.insert(args.end(), {L"--eawr-base-root", path_argument(*inputs.base_root)});
    if (inputs.steam_patches) args.insert(args.end(), {L"--eawr-steam-patches", path_argument(*inputs.steam_patches)});
    if (inputs.shared_files) args.push_back(L"--eawr-shared-files");
    if (player_start_requested(inputs.extra)) args.push_back(L"--eawr-launcher-start");
    if (inputs.allow_unknown_build) args.push_back(L"--eawr-allow-unknown-build");
    if (inputs.engine_unverified) args.push_back(L"--eawr-engine-unverified");
    if (inputs.skip_intros) args.push_back(L"--eawr-skip-intros");
    if (inputs.no_fog) args.push_back(L"--eawr-no-fog");
    args.insert(args.end(), {L"--eawr-report", path_argument(inputs.report)});
    if (inputs.depth_prepass_off) args.insert(args.end(), {L"--eawr-depth-prepass", L"off"});
    if (inputs.mod_profile) args.insert(args.end(), {L"--eawr-mod-profile", path_argument(*inputs.mod_profile)});
    std::error_code names_error;
    if (inputs.mod_names_file && fs::is_regular_file(*inputs.mod_names_file, names_error))
        args.insert(args.end(), {L"--eawr-mod-names-file", path_argument(*inputs.mod_names_file)});
    for (const auto& name : inputs.skip_patches) args.insert(args.end(), {L"--eawr-skip-patch", path_argument(path_from_utf8(name))});
    if (inputs.save_dir) args.insert(args.end(), {L"--eawr-save-dir", path_argument(*inputs.save_dir)});
    if (inputs.digest_cache) args.insert(args.end(), {L"--eawr-digest-cache", path_argument(*inputs.digest_cache)});
    if (inputs.shader_store) args.insert(args.end(), {L"--eawr-shader-store", path_argument(*inputs.shader_store)});
    if (inputs.helper_program) args.insert(args.end(), {L"--eawr-helper-program", path_argument(*inputs.helper_program)});
    if (inputs.font_cache) args.insert(args.end(), {L"--eawr-font-cache", path_argument(*inputs.font_cache)});
    if (inputs.lan_game_port) args.insert(args.end(), {L"--eawr-lan-game-port", std::to_wstring(*inputs.lan_game_port)});
    if (inputs.debug_console) args.push_back(*inputs.debug_console ? L"--eawr-debug-console=on" : L"--eawr-debug-console=off");
    args.insert(args.end(), inputs.extra.begin(), inputs.extra.end());
    return args;
}

std::vector<std::wstring> mods_arguments(const fs::path& kit, const fs::path& godot,
                                         const fs::path& project, const fs::path& game_root, const fs::path& next_action,
                                         bool self_check) {
    std::vector<std::wstring> args = {L"--path", path_argument(kit / "launcher"), L"--", L"--eawr-mods-service",
            path_argument(kit / kModsServiceName), L"--eawr-godot", path_argument(godot),
            L"--eawr-game-project", path_argument(project), L"--eawr-game-root", path_argument(game_root),
            L"--eawr-launch-loop", path_argument(next_action),
            L"--eawr-launch-loop-stay-open", path_argument(next_action.parent_path() / "game-running.json")};
    if (self_check) {
#ifdef _WIN32
        args.insert(args.begin(), {L"--log-file", L"NUL"});
#else
        args.insert(args.begin(), {L"--log-file", L"/dev/null"});
#endif
        args.insert(args.begin(), L"--headless");
        args.insert(args.begin() + 1, {L"--script", L"res://src/updater/self_check.gd"});
        args.push_back(L"--eawr-self-check");
    }
    return args;
}

std::wstring quote_command_line(const std::wstring& program, const std::vector<std::wstring>& args) {
    std::wstring line;
    append_quoted(line, program);
    for (const std::wstring& argument : args) {
        line.push_back(L' ');
        append_quoted(line, argument);
    }
    return line;
}

} // namespace eawr::launcher
