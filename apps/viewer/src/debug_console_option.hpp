#pragma once

#include <algorithm>
#include <span>
#include <string>
#include <string_view>

namespace eawr::viewer {

// --eawr-debug-console=on|off (DC-11): the Revised Launcher's "Debug console" switch for this one run.
// Off makes the console unavailable whatever Options > Tweaks says. On, or no switch at all, leaves the saved Tweaks
// switch in charge. The run never writes the choice to the settings file.
inline constexpr std::string_view debug_console_off_argument = "--eawr-debug-console=off";

[[nodiscard]] inline bool debug_console_available(const std::span<const std::string> arguments, const bool tweaks_switch) noexcept {
    return tweaks_switch && std::find(arguments.begin(), arguments.end(), debug_console_off_argument) == arguments.end();
}

} // namespace eawr::viewer
