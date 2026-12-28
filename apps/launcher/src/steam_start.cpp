// eawr_steam_start.exe: the stand-in the player may let Revised Launcher put in place of the game's Forces of Corruption
// entry (runme2.exe at the install root, which Steam starts for that Play choice). It opens Revised Launcher (EAWR.exe
// --mods), whose Play starts the game, or starts the kept original game when EAWR is gone. Steam's environment and
// overlay reach the game through ordinary process inheritance: the launcher and the game are children of this process,
// which waits for the launcher. Opt-in: the Windows player kit carries it, Revised Launcher puts it in place only when
// the player asks.

#include "launch_plan.hpp"
#include "paths.hpp"
#include "text_formats.hpp"
#include "eawr/platform/steam_launch.hpp"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

namespace {

namespace steam = eawr::platform::steam_launch;
namespace fs = std::filesystem;

// The launcher, the restore script and the stand-in itself recognise the stand-in by this text in the file.
constexpr char kMarker[] = "EAWR-STEAM-STANDIN-1";
// The part of it every version carries.
constexpr std::string_view kMarkerFamily{kMarker, sizeof "EAWR-STEAM-STANDIN" - 1};

std::wstring environment(const wchar_t* name) {
    const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (size <= 1) return {};
    std::wstring value(size, L'\0');
    const DWORD length = GetEnvironmentVariableW(name, value.data(), size);
    value.resize(length < size ? length : 0);
    return value;
}

fs::path own_path() {
    std::wstring buffer(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) return {};
    buffer.resize(length);
    return buffer;
}

// The command line after the program's own name, byte for byte, so the original game gets exactly what Steam sent.
std::wstring argument_tail() {
    const std::wstring line = GetCommandLineW();
    bool quoted = false;
    std::size_t index = 0;
    for (; index < line.size(); ++index) {
        if (line[index] == L'"') quoted = !quoted;
        else if (!quoted && (line[index] == L' ' || line[index] == L'\t')) break;
    }
    while (index < line.size() && (line[index] == L' ' || line[index] == L'\t')) ++index;
    return line.substr(index);
}

// {"eawr":"<full path of EAWR.exe>"}, written by Revised Launcher; anything else means "no EAWR".
fs::path eawr_from_settings(const fs::path& file) {
    std::ifstream input(file, std::ios::binary);
    if (!input) return {};
    const std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    const auto parsed = eawr::launcher::parse_json(text);
    if (!parsed) return {};
    const std::string* value = parsed->string_member("eawr");
    if (value == nullptr) return {};
    return eawr::launcher::path_from_utf8(*value);
}

// Starts a program and waits, so Steam shows the game as running for as long as it runs. False when it could not start.
bool run(const fs::path& program, std::wstring command_line, const fs::path& folder, DWORD& exit_code) {
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(program.c_str(), command_line.data(), nullptr, nullptr, FALSE, 0, nullptr, folder.c_str(),
                        &startup, &process))
        return false;
    CloseHandle(process.hThread);
    WaitForSingleObject(process.hProcess, INFINITE);
    if (!GetExitCodeProcess(process.hProcess, &exit_code)) exit_code = 2;
    CloseHandle(process.hProcess);
    return true;
}

bool is_file(const fs::path& path) {
    std::error_code error;
    return !path.empty() && fs::is_regular_file(path, error);
}

// True for this program in any version, and for a file that cannot be read to rule that out. Neither is ever
// started: one stand-in starting another would go on without end.
bool may_be_stand_in(const fs::path& program) {
    std::ifstream input(program, std::ios::binary);
    if (!input) return true;
    const std::string bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    return bytes.find(kMarkerFamily) != std::string::npos;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    OutputDebugStringA(kMarker); // keeps the marker text in the file
    const fs::path folder = own_path().parent_path();
    const fs::path original = folder / steam::kKeptOriginal;
    const fs::path eawr = eawr_from_settings(folder / steam::kSettingsFile);
    const std::wstring tail = argument_tail();
    DWORD exit_code = 2;

    const bool eawr_ready = is_file(eawr) && !may_be_stand_in(eawr);
    const bool original_ready = is_file(original) && !may_be_stand_in(original);

    if (steam::choose_route(eawr_ready, original_ready) == steam::Route::eawr) {
        const fs::path library = folder / L"corruption" / L"steam_api64.dll";
        SetEnvironmentVariableW(steam::kLibraryVariable, is_file(library) ? library.c_str() : nullptr);
        auto command = eawr::launcher::quote_command_line(eawr.wstring(), {L"--mods", L"--game-root", folder.wstring()});
        // Everything Steam sent follows unchanged; EAWR hands mod arguments to Revised Launcher and skips what it does
        // not know.
        if (!tail.empty()) command += L" " + tail;
        if (run(eawr, command, eawr.parent_path(), exit_code)) return static_cast<int>(exit_code);
        SetEnvironmentVariableW(steam::kLibraryVariable, nullptr);
    }
    if (original_ready) {
        std::wstring command = L"\"" + original.wstring() + L"\"";
        if (!tail.empty()) command += L" " + tail;
        if (run(original, command, folder, exit_code)) return static_cast<int>(exit_code);
    }
    if (environment(L"EAWR_STEAM_NO_DIALOG").empty()) {
        const std::wstring problem = is_file(original)
            ? L"The kept original game file is not the game's own, so it was not started."
            : L"The original game file is missing.";
        const std::wstring message = problem +
            L"\n\nIn Steam, open the game's properties, Installed Files, and choose \"Verify integrity of game files\".";
        MessageBoxW(nullptr, message.c_str(),
                    L"Empire at War Revised", MB_OK | MB_ICONERROR);
    }
    return 2;
}
