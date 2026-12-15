#pragma once

// Timestamps for the viewer's quit path: how long a window close (or the HUD's Quit Game) takes
// to reach the process exit, and which teardown step the time goes to. Each mark prints one line,
// "EAWR shutdown +<ms> ms <step>", counted from the first mark of the run (the close request).
// The rig suite's live-quit test reads them; a player never sees them (the console build only).

#include <chrono>
#include <cstddef>
#include <string>

#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

namespace eawr::presentation::godot_backend::shutdown_trace {

// Milliseconds since the first mark; the first call starts the clock.
[[nodiscard]] inline double elapsed_ms() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

// The last step marked, for the exit watchdog's report (#10067). A plain buffer: the watchdog reads it without a lock
// while the thread that wrote it is stuck.
[[nodiscard]] inline char* last_step() {
    static char buffer[256]{};
    return buffer;
}

inline void mark(const std::string& step) {
    const double at = elapsed_ms();
    char* const buffer = last_step();
    const std::size_t size = step.size() < 255 ? step.size() : 255;
    for (std::size_t index = 0; index < size; ++index) buffer[index] = step[index];
    buffer[size] = '\0';
    godot::UtilityFunctions::print(godot::String(
        ("EAWR shutdown +" + std::to_string(static_cast<long long>(at)) + " ms " + step).c_str()));
}

} // namespace eawr::presentation::godot_backend::shutdown_trace
