#pragma once

// Native file access for the relay's daily statistics. What the files hold and which names are day files is decided in
// src/net/relay_stats.cpp; every name here is a plain file name inside the operator's statistics directory.
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace eawr::platform::relay_stat_files {
[[nodiscard]] bool exists(const std::string& directory, const std::string& name);
// At most `limit` bytes; nothing when the file cannot be opened.
[[nodiscard]] std::optional<std::string> read(const std::string& directory, const std::string& name, std::size_t limit);
// Writes a temporary file and renames it, so a reader sees the old text or the new one.
[[nodiscard]] bool replace(const std::string& directory, const std::string& name, const std::string& text);
[[nodiscard]] std::vector<std::string> names(const std::string& directory);
void remove(const std::string& directory, const std::string& name);
} // namespace eawr::platform::relay_stat_files
