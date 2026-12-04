#include "mods_start.hpp"
#include "launch_plan.hpp"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <cwchar>
#include <iterator>
#include <string>
#include <vector>

namespace {

[[maybe_unused]] int fail(const wchar_t* message) {
    MessageBoxW(nullptr, message, L"Revised Launcher", MB_OK | MB_ICONERROR);
    return 2;
}

[[maybe_unused]] std::filesystem::path own_path() {
    std::wstring buffer(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) return {};
    buffer.resize(length);
    return buffer;
}

// A matching target alone is not enough: preserve player-created links.
HRESULT shortcut_matches(IShellLinkW* link, const std::filesystem::path& executable, bool& matches) {
    wchar_t target[32768]{}, working[32768]{}, icon[32768]{}, arguments[32768]{}, description[256]{};
    int icon_index = 0;
    HRESULT result = link->GetPath(target, static_cast<int>(std::size(target)), nullptr, SLGP_RAWPATH);
    if (SUCCEEDED(result)) result = link->GetWorkingDirectory(working, static_cast<int>(std::size(working)));
    if (SUCCEEDED(result)) result = link->GetIconLocation(icon, static_cast<int>(std::size(icon)), &icon_index);
    if (SUCCEEDED(result)) result = link->GetArguments(arguments, static_cast<int>(std::size(arguments)));
    if (SUCCEEDED(result)) result = link->GetDescription(description, static_cast<int>(std::size(description)));
    const auto kit = executable.parent_path();
    matches = SUCCEEDED(result) && _wcsicmp(target, executable.c_str()) == 0 &&
        _wcsicmp(working, kit.c_str()) == 0 && _wcsicmp(icon, (kit / L"EAWR.exe").c_str()) == 0 &&
        icon_index == 0 && arguments[0] == L'\0' &&
        std::wcscmp(description, L"Choose mods and play Empire at War Revised") == 0;
    return result;
}

// Only migrate a link that points to the old starter in this same installation.
// A supplied desktop is a test seam; real starts use Windows' known desktop folder.
int migrate_shortcut(const std::filesystem::path& self, const std::filesystem::path& test_desktop = {}) {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized)) return 2;
    PWSTR desktop = nullptr;
    HRESULT result = test_desktop.empty() ? SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop) : S_OK;
    std::filesystem::path old_link, new_link;
    if (SUCCEEDED(result)) {
        const auto folder = test_desktop.empty() ? std::filesystem::path(desktop) : test_desktop;
        old_link = folder / L"EAWR Mods.lnk";
        new_link = folder / L"Revised Launcher.lnk";
    }
    CoTaskMemFree(desktop);
    if (SUCCEEDED(result) && std::filesystem::exists(old_link)) {
        IShellLinkW* link = nullptr;
        IPersistFile* file = nullptr;
        result = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link));
        if (SUCCEEDED(result)) result = link->QueryInterface(IID_PPV_ARGS(&file));
        if (SUCCEEDED(result)) result = file->Load(old_link.c_str(), STGM_READ);
        bool ours = false;
        if (SUCCEEDED(result)) result = shortcut_matches(link, self.parent_path() / L"EAWR Mods.exe", ours);
        if (SUCCEEDED(result) && ours) {
            if (std::filesystem::exists(new_link)) {
                // A previous attempt may have saved the new link but failed to delete the old one.
                result = file->Load(new_link.c_str(), STGM_READ);
                bool already_migrated = false;
                if (SUCCEEDED(result)) result = shortcut_matches(link, self, already_migrated);
                if (SUCCEEDED(result) && !already_migrated) result = HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
            } else {
                result = link->SetPath(self.c_str());
                if (SUCCEEDED(result)) result = file->Save(new_link.c_str(), TRUE);
            }
            if (SUCCEEDED(result) && !DeleteFileW(old_link.c_str())) result = HRESULT_FROM_WIN32(GetLastError());
        }
        if (file != nullptr) file->Release();
        if (link != nullptr) link->Release();
    }
    CoUninitialize();
    return FAILED(result) ? 2 : 0;
}

[[maybe_unused]] int create_shortcut(const std::filesystem::path& self) {
    const auto kit = self.parent_path();
    if (!std::filesystem::is_regular_file(kit / L"EAWR.exe") ||
        !std::filesystem::is_regular_file(kit / L"launcher/project.godot") ||
        !std::filesystem::is_regular_file(kit / L"eawr_mods_service.exe"))
        return fail(L"Revised Launcher is missing or incomplete. Extract the whole EAWR download and try again.");
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized)) return fail(L"Windows could not initialize desktop shortcut creation.");
    PWSTR desktop = nullptr;
    HRESULT result = SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop);
    std::filesystem::path target;
    if (SUCCEEDED(result)) target = std::filesystem::path(desktop) / L"Revised Launcher.lnk";
    CoTaskMemFree(desktop);
    if (SUCCEEDED(result) && std::filesystem::exists(target) &&
        MessageBoxW(nullptr, L"A Revised Launcher desktop shortcut already exists. Replace it?", L"Revised Launcher",
                    MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) {
        CoUninitialize();
        return 0;
    }
    IShellLinkW* link = nullptr;
    IPersistFile* file = nullptr;
    if (SUCCEEDED(result)) result = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link));
    if (SUCCEEDED(result)) result = link->SetPath(self.c_str());
    if (SUCCEEDED(result)) result = link->SetWorkingDirectory(kit.c_str());
    if (SUCCEEDED(result)) result = link->SetDescription(L"Choose mods and play Empire at War Revised");
    if (SUCCEEDED(result)) result = link->SetIconLocation((kit / L"EAWR.exe").c_str(), 0);
    if (SUCCEEDED(result)) result = link->QueryInterface(IID_PPV_ARGS(&file));
    if (SUCCEEDED(result)) result = file->Save(target.c_str(), TRUE);
    if (file != nullptr) file->Release();
    if (link != nullptr) link->Release();
    CoUninitialize();
    return FAILED(result) ? fail(L"Windows could not save the Revised Launcher desktop shortcut.") : 0;
}

} // namespace

#ifndef EAWR_SHORTCUT_TEST
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    using namespace eawr::launcher;
    try {
        int count = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &count);
        if (argv == nullptr) return fail(L"Windows could not read the command line.");
        std::vector<std::wstring_view> arguments;
        for (int index = 1; index < count; ++index) arguments.emplace_back(argv[index]);
        const auto mode = mods_start_mode(arguments);
        LocalFree(argv);
        if (mode == ModsStartMode::invalid) return fail(L"Usage: Revised Launcher.exe [--create-shortcut]");
        const auto self = own_path();
        if (self.empty()) return fail(L"Windows could not locate Revised Launcher.exe.");
        if (mode == ModsStartMode::create_shortcut) return create_shortcut(self);
        if (mode == ModsStartMode::migrate_shortcut) return migrate_shortcut(self);
        const auto exe = mods_launcher_path(self);
        auto command = quote_command_line(exe.wstring(), {L"--mods"});
        STARTUPINFOW startup{};
        startup.cb = sizeof startup;
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE,
                            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, nullptr,
                            self.parent_path().c_str(), &startup, &process))
            return fail(L"EAWR.exe could not start. Extract the whole EAWR download and try again.");
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return 0;
    } catch (...) {
        return fail(L"Revised Launcher could not access the kit or desktop folder.");
    }
}

#endif // EAWR_SHORTCUT_TEST
