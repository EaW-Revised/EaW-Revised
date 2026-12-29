#pragma once

#include <algorithm>
#include <span>
#include <string>
#include <string_view>

namespace eawr::viewer {

// The console is always available (owner 12-28: no setting switches it off). --eawr-debug-console=on|off (DC-11) is a
// command-line choice for one run only: off makes the console unavailable for that run, on is what every run does anyway.
inline constexpr std::string_view debug_console_off_argument = "--eawr-debug-console=off";

[[nodiscard]] inline bool debug_console_available(const std::span<const std::string> arguments) noexcept {
    return std::find(arguments.begin(), arguments.end(), debug_console_off_argument) == arguments.end();
}

} // namespace eawr::viewer
