#pragma once

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace eawr::script {

// L-03, for both script hosts: a configured search directory gets a slash when it ends in neither slash kind, and a
// directory that is already listed (exact text) is dropped. The order stays.
[[nodiscard]] inline std::vector<std::string> normalised_script_directories(std::vector<std::string> directories) {
    std::vector<std::string> result;
    result.reserve(directories.size());
    for (auto& directory : directories) {
        if (!directory.empty() && directory.back() != '/' && directory.back() != '\\') directory.push_back('/');
        if (std::find(result.begin(), result.end(), directory) == result.end()) result.push_back(std::move(directory));
    }
    return result;
}

} // namespace eawr::script
