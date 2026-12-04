#define EAWR_SHORTCUT_TEST
#include "../src/mods_start.cpp"

#include <iostream>

namespace fs = std::filesystem;

bool write_link(const fs::path& path, const fs::path& executable) {
    IShellLinkW* link = nullptr;
    IPersistFile* file = nullptr;
    HRESULT result = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link));
    if (SUCCEEDED(result)) result = link->SetPath(executable.c_str());
    if (SUCCEEDED(result)) result = link->SetWorkingDirectory(executable.parent_path().c_str());
    if (SUCCEEDED(result)) result = link->SetDescription(L"Choose mods and play Empire at War Revised");
    if (SUCCEEDED(result)) result = link->SetIconLocation((executable.parent_path() / L"EAWR.exe").c_str(), 0);
    if (SUCCEEDED(result)) result = link->QueryInterface(IID_PPV_ARGS(&file));
    if (SUCCEEDED(result)) result = file->Save(path.c_str(), TRUE);
    if (file != nullptr) file->Release();
    if (link != nullptr) link->Release();
    return SUCCEEDED(result);
}

int main() {
    wchar_t temp[MAX_PATH]{}, unique[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, temp) || !GetTempFileNameW(temp, L"eaw", 0, unique)) return 1;
    DeleteFileW(unique);
    const fs::path folder(unique);
    fs::create_directories(folder);
    const auto old_exe = folder / L"EAWR Mods.exe";
    const auto new_exe = folder / L"Revised Launcher.exe";
    const auto old_link = folder / L"EAWR Mods.lnk";
    const auto new_link = folder / L"Revised Launcher.lnk";
    int failures = 0;
    auto check = [&](bool ok, const char* message) { if (!ok) { std::cerr << message << '\n'; ++failures; } };
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(com)) return 1;
    check(write_link(old_link, old_exe), "create old shortcut");
    HANDLE held = CreateFileW(old_link.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(held != INVALID_HANDLE_VALUE, "hold old shortcut against deletion");
    check(migrate_shortcut(new_exe, folder) != 0, "first migration must report failed delete");
    check(fs::exists(old_link) && fs::exists(new_link), "both shortcuts remain after failed delete");
    if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
    const auto before = fs::last_write_time(new_link);
    check(migrate_shortcut(new_exe, folder) == 0, "retry must finish migration");
    check(!fs::exists(old_link) && fs::exists(new_link), "retry removes only old shortcut");
    check(fs::last_write_time(new_link) == before, "retry does not rewrite new shortcut");
    fs::remove(new_link);
    check(write_link(old_link, old_exe), "recreate old shortcut");
    check(write_link(new_link, folder / L"other.exe"), "create unrelated destination");
    check(migrate_shortcut(new_exe, folder) != 0, "unrelated destination blocks migration");
    check(fs::exists(old_link) && fs::exists(new_link), "unrelated destination and old shortcut remain");
    fs::remove(old_link);
    check(write_link(old_link, folder / L"other.exe"), "create unrelated old shortcut");
    check(migrate_shortcut(new_exe, folder) == 0, "unrelated old shortcut is ignored");
    check(fs::exists(old_link) && fs::exists(new_link), "unrelated shortcuts are untouched");
    CoUninitialize();
    std::error_code ec;
    fs::remove_all(folder, ec);
    return failures == 0 ? 0 : 1;
}
