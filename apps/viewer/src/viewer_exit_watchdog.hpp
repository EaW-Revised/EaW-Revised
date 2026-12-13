#pragma once
// #10067: once the viewer's quit has begun the process must end. A teardown step that never returns (a joined worker, a
// blocked read) used to leave the process "not responding" with the launcher showing "Running". The watchdog is armed
// where the quit is decided (Exit on the main menu, the window's close request, ViewerHost::stop, the host leaving the
// tree); after the limit it writes a report (which thread waits on which lock or join, owned by
// whom) and a small dump with every thread's stack, then ends the process with the exit code the quit asked for. If the
// report itself blocks, the process is ended 30 s later anyway. EAWR_EXIT_WATCHDOG_SECONDS sets the limit (1..3600),
// 0 turns it off.
#include "crash_handler.hpp"
#include "eawr/core/exit_watchdog.hpp"
#include "shutdown_trace.hpp"

#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/variant/string.hpp>

#include <atomic>
#include <chrono>

namespace eawr::presentation::godot_backend {

inline constexpr int exit_watchdog_default_seconds = 45;

// The code the last stop() asked for; 0 when the engine ended the run by itself.
inline std::atomic<int>& exit_watchdog_exit_code() noexcept {
    static std::atomic<int> code{0};
    return code;
}

// Set once the quit cannot be taken back; teardown then leaves unfinished background loads instead of waiting.
inline std::atomic<bool>& quit_decided() noexcept {
    static std::atomic<bool> decided{false};
    return decided;
}

// Call where the quit is decided. Main thread only (reads the environment through Godot).
inline void start_exit_watchdog() {
    quit_decided() = true;
    int seconds = exit_watchdog_default_seconds;
    if (auto* os = godot::OS::get_singleton()) {
        const godot::String text = os->get_environment("EAWR_EXIT_WATCHDOG_SECONDS");
        if (text.is_valid_int()) seconds = static_cast<int>(text.to_int());
    }
    if (seconds <= 0) return;
    if (seconds > 3600) seconds = 3600;
    core::ExitWatchdog::arm(std::chrono::seconds(seconds),
        [] { end_hung_exit(exit_watchdog_exit_code().load(), shutdown_trace::last_step()); },
        std::chrono::seconds(30), [] { end_process_now(exit_watchdog_exit_code().load()); });
}

} // namespace eawr::presentation::godot_backend
