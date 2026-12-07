#pragma once
// The POSIX (Linux and macOS) implementations behind launcher_flow's interfaces (win_platform.hpp holds the Windows ones).
#include "launcher_flow.hpp"

#include <memory>
#include <string>

namespace eawr::launcher {

[[nodiscard]] std::string utf8_from_wide(const std::wstring& text);
[[nodiscard]] std::wstring wide_from_utf8(const std::string& text);

// fork/exec: every child runs in a process group of its own, held until the launcher has published it, and gets
// SIGTERM when the launcher dies. The manager's request folder and the child's exit are watched (inotify and a pidfd
// on Linux, kqueue on macOS), so the launch loop sleeps instead of polling on a short timer.
[[nodiscard]] std::unique_ptr<ProcessRunner> make_posix_process_runner();
// macOS: the system's dialogs (osascript). Linux: zenity, else kdialog, when one is installed; otherwise
// make_headless_ui().
[[nodiscard]] std::unique_ptr<Ui> make_posix_ui();
// No windows: errors go to stderr, nothing is ever asked.
[[nodiscard]] std::unique_ptr<Ui> make_headless_ui();

} // namespace eawr::launcher
