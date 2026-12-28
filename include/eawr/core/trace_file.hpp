#pragma once

#include <string>
#include <string_view>

namespace eawr::core {
// Appends one line (the newline is added here) to an opt-in diagnostic trace. Code that must not do file I/O itself, such as the
// campaign layer, hands its finished line over. False when the file cannot be opened or written.
[[nodiscard]] bool append_trace_line(const std::string& path, std::string_view line);
} // namespace eawr::core
