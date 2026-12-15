#pragma once

namespace eawr::presentation::godot_backend {
// Called during healthy startup. Paths are native UTF-16 on Windows; all state
// needed after an exception is reserved before installing the process filter.
bool install_crash_handler(const wchar_t* log_path, const char* build_id) noexcept;
void uninstall_crash_handler() noexcept;
// The command line must explicitly request --eawr-test-crash before calling.
void deliberate_test_crash() noexcept;
// #10067: the quit began but the process did not end in time. When the handler is installed, writes beside the crash
// dumps a report naming each thread, the lock or join it waits on and the thread that owns it (the main thread's lines
// also go to the log), and a small dump with every thread's stack. Then ends the process with `exit_code`. `last_step`
// is the last shutdown step that was logged (may be null). Does not return.
void end_hung_exit(int exit_code, const char* last_step) noexcept;
// Ends the process at once, without writing anything. Does not return.
void end_process_now(int exit_code) noexcept;
}
