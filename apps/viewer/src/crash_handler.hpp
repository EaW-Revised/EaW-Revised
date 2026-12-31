#pragma once

namespace eawr::presentation::godot_backend {
// The character of std::filesystem::path::c_str(): native UTF-16 on Windows, bytes elsewhere.
#ifdef _WIN32
using NativePathChar = wchar_t;
// Effective mode after installation, including a failed helper start.
const char* crash_writer_name() noexcept;
#else
using NativePathChar = char;
#endif
// Called during healthy startup. All state needed after an exception or signal is reserved before the process filter
// (Windows) or the signal handlers (Linux, crash_handler_linux.cpp) are installed. Not available on macOS: false.
bool install_crash_handler(const NativePathChar* log_path, const char* build_id) noexcept;
void uninstall_crash_handler() noexcept;
// The command line must explicitly request --eawr-test-crash before calling.
void deliberate_test_crash() noexcept;
// #10067: the quit began but the process did not end in time. On Windows, when the handler is installed, writes beside the crash
// dumps a report naming each thread, the lock or join it waits on and the thread that owns it (the main thread's lines
// also go to the log), and a small dump with every thread's stack. Then ends the process with `exit_code`. `last_step`
// is the last shutdown step that was logged (may be null). Does not return.
void end_hung_exit(int exit_code, const char* last_step) noexcept;
// Ends the process at once, without writing anything. Does not return.
void end_process_now(int exit_code) noexcept;
}
