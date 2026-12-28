#include "error_report.hpp"
#include "win_platform.hpp"

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <cstring>

namespace eawr::launcher {

namespace {

constexpr int kBrowseButton = 900;
constexpr int kFirstInstallButton = 1000;
constexpr int kFirstReportButton = 1100;

using TaskDialogIndirectFn = HRESULT(WINAPI*)(const TASKDIALOGCONFIG*, int*, int*, BOOL*);

// comctl32 6 (task dialogs) comes from the manifest. Looked up at run time so a process without that
// manifest, or a Windows without the function, falls back to a plain message box instead of failing to load.
HRESULT task_dialog(const TASKDIALOGCONFIG& config, int& pressed) {
    const HMODULE module = LoadLibraryExW(L"comctl32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (module == nullptr) return E_FAIL;
    const auto function = reinterpret_cast<TaskDialogIndirectFn>(reinterpret_cast<void*>(GetProcAddress(module, "TaskDialogIndirect")));
    if (function == nullptr) return E_NOTIMPL;
    return function(&config, &pressed, nullptr, nullptr);
}

class WindowsDesktop final : public Desktop {
public:
    HWND owner = nullptr;

    bool reveal(const fs::path& file) override {
        fs::path native = file;
        PIDLIST_ABSOLUTE item = nullptr;
        if (SUCCEEDED(SHParseDisplayName(native.make_preferred().c_str(), nullptr, &item, 0, nullptr))) {
            const HRESULT shown = SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
            CoTaskMemFree(item);
            if (SUCCEEDED(shown)) return true;
        }
        return start(native.parent_path().c_str(), nullptr);
    }

    bool open(const fs::path& file) override {
        fs::path native = file;
        native.make_preferred();
        if (start(native.c_str(), nullptr)) return true;
        const std::wstring quoted = L"\"" + native.wstring() + L"\"";   // no program is set for .log files
        return start(L"notepad.exe", quoted.c_str());
    }

    bool copy(const std::string& text) override {
        std::wstring wide;
        for (const wchar_t value : wide_from_utf8(text)) {
            if (value == L'\n') wide += L'\r';
            wide += value;
        }
        bool open = false;
        for (int attempt = 0; attempt < 10 && !open; ++attempt) {   // another program may hold it for a moment
            open = OpenClipboard(owner) != FALSE;
            if (!open) Sleep(20);
        }
        if (!open) return false;
        bool copied = false;
        const std::size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
        if (const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes); memory != nullptr) {
            if (void* target = GlobalLock(memory); target != nullptr) {
                std::memcpy(target, wide.c_str(), bytes);
                GlobalUnlock(memory);
                copied = EmptyClipboard() != FALSE && SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
            }
            if (!copied) GlobalFree(memory);   // otherwise the clipboard owns it
        }
        CloseClipboard();
        return copied;
    }

    fs::path folder() override {
        PWSTR text = nullptr;
        fs::path path;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &text)) && text != nullptr) path = text;
        CoTaskMemFree(text);
        return path;
    }

private:
    [[nodiscard]] bool start(const wchar_t* file, const wchar_t* parameters) const {
        return reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", file, parameters, nullptr, SW_SHOWNORMAL)) > 32;
    }
};

struct ShownReport {
    const ErrorReport& report;
    const std::vector<ErrorChoice>& choices;
    WindowsDesktop desktop;
};

// A log or report button does its work and leaves the dialog open; the line at the bottom says what happened.
HRESULT CALLBACK report_event(HWND window, UINT message, WPARAM button, LPARAM, LONG_PTR data) {
    auto& shown = *reinterpret_cast<ShownReport*>(data);
    if (message == TDN_CREATED) SetForegroundWindow(window);
    if (message != TDN_BUTTON_CLICKED || button < static_cast<WPARAM>(kFirstReportButton)) return S_OK;
    const std::size_t index = button - static_cast<WPARAM>(kFirstReportButton);
    if (index >= shown.choices.size()) return S_OK;
    shown.desktop.owner = window;
    const std::wstring result = wide_from_utf8(run_error_action(shown.choices[index].action, shown.report, shown.desktop));
    SendMessageW(window, TDM_SET_ELEMENT_TEXT, TDE_FOOTER, reinterpret_cast<LPARAM>(result.c_str()));
    return S_FALSE;
}

class WindowsUi final : public Ui {
public:
    void show_report(const ErrorReport& report) override {
        const std::vector<ErrorChoice> choices = error_choices(report);
        std::vector<std::wstring> labels;
        for (const ErrorChoice& choice : choices) labels.push_back(wide_from_utf8(choice.label + "\n" + choice.note));
        std::vector<TASKDIALOG_BUTTON> buttons;
        for (std::size_t index = 0; index < labels.size(); ++index)
            buttons.push_back({kFirstReportButton + static_cast<int>(index), labels[index].c_str()});
        const std::wstring title = wide_from_utf8(report.title);
        const std::wstring content = wide_from_utf8(report_text(report, true));
        const std::wstring footer = wide_from_utf8(kPrivacyNote);
        ShownReport shown{report, choices, {}};
        TASKDIALOGCONFIG config{};
        config.cbSize = sizeof config;
        config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION;
        if (!buttons.empty()) config.dwFlags |= TDF_USE_COMMAND_LINKS;
        config.dwCommonButtons = TDCBF_OK_BUTTON;
        config.nDefaultButton = IDOK;
        config.pszWindowTitle = title.c_str();
        config.pszMainIcon = TD_ERROR_ICON;
        config.pszContent = content.c_str();
        config.cButtons = static_cast<UINT>(buttons.size());
        config.pButtons = buttons.empty() ? nullptr : buttons.data();
        if (!buttons.empty()) config.pszFooter = footer.c_str();
        config.cxWidth = 320;   // dialog units: room for a path under a button
        config.pfCallback = report_event;
        config.lpCallbackData = reinterpret_cast<LONG_PTR>(&shown);
        int pressed = 0;
        if (FAILED(task_dialog(config, pressed))) show_error(report.title, report_text(report, false));
    }

    void show_error(const std::string& title, const std::string& message) override {
        MessageBoxW(nullptr, wide_from_utf8(message).c_str(), wide_from_utf8(title).c_str(),
                    MB_OK | MB_ICONERROR | MB_TASKMODAL | MB_SETFOREGROUND);
    }

    std::optional<bool> ask(const std::string& title, const std::string& message, const std::string& yes,
                            const std::string& no) override {
        const std::wstring caption = wide_from_utf8(title), content = wide_from_utf8(message);
        const std::wstring accept = wide_from_utf8(yes), refuse = wide_from_utf8(no);
        const TASKDIALOG_BUTTON buttons[] = {{IDYES, accept.c_str()}, {IDNO, refuse.c_str()}};
        TASKDIALOGCONFIG config{};
        config.cbSize = sizeof config;
        config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
        config.pszWindowTitle = caption.c_str();
        config.pszMainIcon = TD_WARNING_ICON;
        config.pszContent = content.c_str();
        config.cButtons = 2;
        config.pButtons = buttons;
        config.nDefaultButton = IDYES;
        int pressed = 0;
        if (FAILED(task_dialog(config, pressed)))
            pressed = MessageBoxW(nullptr, (content + L"\n\nYes: " + accept + L".  No: " + refuse + L".").c_str(), caption.c_str(),
                                  MB_YESNO | MB_ICONWARNING | MB_TASKMODAL | MB_SETFOREGROUND);
        return pressed == IDYES;
    }

    Pick pick_install(const std::vector<Install>& installs, const std::string& heading) override {
        // Command links: one per installation (folder as the title, its source as the note), then Browse.
        std::vector<std::wstring> labels;
        std::vector<TASKDIALOG_BUTTON> buttons;
        for (std::size_t index = 0; index < installs.size() && index < 16; ++index) {
            labels.push_back(installs[index].root.wstring() + L"\n" + wide_from_utf8(installs[index].source));
        }
        for (std::size_t index = 0; index < labels.size(); ++index) {
            buttons.push_back({static_cast<int>(kFirstInstallButton + index), labels[index].c_str()});
        }
        const std::wstring browse = L"Browse for the folder\nChoose the folder where Forces of Corruption is installed";
        buttons.push_back({kBrowseButton, browse.c_str()});

        const std::wstring instruction = installs.empty() ? L"Forces of Corruption was not found" : L"Choose your game folder";
        const std::wstring content = wide_from_utf8(heading);
        TASKDIALOGCONFIG config{};
        config.cbSize = sizeof config;
        config.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION;
        config.dwCommonButtons = TDCBF_CANCEL_BUTTON;
        config.pszWindowTitle = L"Empire at War Revised";
        config.pszMainIcon = installs.empty() ? TD_WARNING_ICON : TD_INFORMATION_ICON;
        config.pszMainInstruction = instruction.c_str();
        config.pszContent = content.c_str();
        config.cButtons = static_cast<UINT>(buttons.size());
        config.pButtons = buttons.data();
        int pressed = 0;
        if (FAILED(task_dialog(config, pressed))) return fallback_pick(installs, heading);
        Pick pick;
        if (pressed == kBrowseButton) {
            pick.kind = Pick::Kind::browse;
        } else if (pressed >= kFirstInstallButton && pressed < kFirstInstallButton + static_cast<int>(labels.size())) {
            pick.kind = Pick::Kind::install;
            pick.index = static_cast<std::size_t>(pressed - kFirstInstallButton);
        }
        return pick;
    }

    std::optional<fs::path> browse_for_folder(const std::string& prompt) override {
        Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return std::nullopt;
        DWORD options = 0;
        dialog->GetOptions(&options);
        dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        const std::wstring title = wide_from_utf8(prompt);
        dialog->SetTitle(title.c_str());
        if (FAILED(dialog->Show(nullptr))) return std::nullopt;
        Microsoft::WRL::ComPtr<IShellItem> item;
        if (FAILED(dialog->GetResult(&item))) return std::nullopt;
        PWSTR text = nullptr;
        if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &text)) || text == nullptr) return std::nullopt;
        fs::path path(text);
        CoTaskMemFree(text);
        return path;
    }

private:
    // Comctl32 v6 missing (a broken manifest): still let the player use the first install or Browse.
    Pick fallback_pick(const std::vector<Install>& installs, const std::string& heading) {
        Pick pick;
        std::wstring text = wide_from_utf8(heading) + L"\n\n";
        if (!installs.empty()) text += L"Use " + installs.front().root.wstring() + L"?\n\nYes: use it.  No: browse for another folder.";
        else text += L"Browse for the folder now?";
        const int answer = MessageBoxW(nullptr, text.c_str(), L"Empire at War Revised",
                                       (installs.empty() ? MB_OKCANCEL : MB_YESNOCANCEL) | MB_ICONQUESTION | MB_TASKMODAL);
        if (answer == IDYES) pick.kind = Pick::Kind::install;
        else if (answer == IDNO || answer == IDOK) pick.kind = Pick::Kind::browse;
        return pick;
    }
};

class HeadlessUi final : public Ui {
public:
    void show_error(const std::string& title, const std::string& message) override {
        const HANDLE error = GetStdHandle(STD_ERROR_HANDLE);
        if (error == nullptr || error == INVALID_HANDLE_VALUE) return;
        const std::string text = title + ": " + message + "\n";
        DWORD written = 0;
        WriteFile(error, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    }
    Pick pick_install(const std::vector<Install>&, const std::string&) override { return {}; }
    std::optional<fs::path> browse_for_folder(const std::string&) override { return std::nullopt; }
};

} // namespace

std::unique_ptr<Ui> make_windows_ui() {
    return std::make_unique<WindowsUi>();
}

std::unique_ptr<Ui> make_headless_ui() {
    return std::make_unique<HeadlessUi>();
}

} // namespace eawr::launcher
