#include "eawr/platform/relay_stat_files.hpp"

#include <filesystem>
#include <fstream>
#include <ios>
#include <system_error>

namespace eawr::platform::relay_stat_files {
namespace fs = std::filesystem;
bool exists(const std::string& directory, const std::string& name) {
    std::error_code failed;
    return fs::exists(fs::path(directory) / name, failed);
}
std::optional<std::string> read(const std::string& directory, const std::string& name, std::size_t limit) {
    std::ifstream input(fs::path(directory) / name, std::ios::binary);
    if (!input) return {};
    std::string text(limit, '\0');
    input.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<std::size_t>(input.gcount()));
    return text;
}
bool replace(const std::string& directory, const std::string& name, const std::string& text) {
    const auto temporary = fs::path(directory) / "relay-stats.tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        output << text;
        output.close();
        if (output.fail()) return false;
    }
    std::error_code failed;
    fs::rename(temporary, fs::path(directory) / name, failed);
    return !failed;
}
std::vector<std::string> names(const std::string& directory) {
    std::vector<std::string> found;
    std::error_code failed;
    for (fs::directory_iterator entry(directory, failed), end; !failed && entry != end; entry.increment(failed)) {
        const auto name = entry->path().filename().u8string(); // string() may throw on Windows for a foreign file's name
        found.emplace_back(name.begin(), name.end());
    }
    return found;
}
void remove(const std::string& directory, const std::string& name) {
    std::error_code ignored;
    fs::remove(fs::path(directory) / name, ignored);
}
} // namespace eawr::platform::relay_stat_files
