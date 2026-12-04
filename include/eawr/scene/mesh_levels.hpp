#pragma once

#include <algorithm>
#include <cmath>
#include <limits>
#include <string_view>
#include <array>
#include <utility>

namespace eawr::scene {

struct MeshLevels final {
    int alt{-1};
    int lod{-1};
};

// V-04/V-07: tags are case-sensitive and may appear in either order.
[[nodiscard]] inline MeshLevels mesh_levels(const std::string_view name, const bool fold_case = false) noexcept {
    MeshLevels result;
    const std::array<std::pair<std::string_view, int*>, 2> tags{{{"_ALT", &result.alt}, {"_LOD", &result.lod}}};
    for (const auto& [tag, value] : tags) {
        std::size_t position = 0;
        for (; position + tag.size() <= name.size(); ++position) {
            bool matches = true;
            for (std::size_t i = 0; i < tag.size(); ++i) {
                char character = name[position + i];
                if (fold_case && character >= 'a' && character <= 'z') character = static_cast<char>(character - 'a' + 'A');
                if (character != tag[i]) { matches = false; break; }
            }
            if (matches) break;
        }
        if (position + tag.size() > name.size()) continue;
        std::size_t end = position + tag.size();
        long long parsed = 0;
        while (end < name.size() && name[end] >= '0' && name[end] <= '9') {
            parsed = std::min<long long>(parsed * 10 + (name[end] - '0'), std::numeric_limits<int>::max());
            ++end;
        }
        if (end > position + tag.size()) *value = static_cast<int>(parsed);
    }
    return result;
}

// Mesh detail selects an authored level; an untagged mesh is always eligible.
[[nodiscard]] inline int selected_mesh_lod(const int highest, const float detail) noexcept {
    if (highest < 0) return -1;
    const double safe = std::isfinite(detail) ? std::clamp(static_cast<double>(detail), 0.0, 1.0) : 1.0;
    return static_cast<int>(std::min<double>(std::floor(safe * (static_cast<double>(highest) + 1.0)), highest));
}

[[nodiscard]] inline bool mesh_lod_selected(const MeshLevels levels, const int selected) noexcept {
    return levels.lod < 0 || levels.lod == selected;
}

} // namespace eawr::scene
