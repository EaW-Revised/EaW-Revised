#include "eawr/core/trace_file.hpp"

#include <fstream>

namespace eawr::core {
bool append_trace_line(const std::string& path, const std::string_view line) {
    std::ofstream trace(path, std::ios::app);
    trace << line << '\n';
    trace.close();
    return static_cast<bool>(trace);
}
} // namespace eawr::core
