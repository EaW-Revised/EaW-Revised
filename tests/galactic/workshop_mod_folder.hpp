#pragma once

#include "../support/env.hpp"
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace galactic_test {
inline std::vector<std::filesystem::path> workshop_roots(const std::filesystem::path& game) {
    std::vector<std::filesystem::path> roots;
    if (const auto workshop = eawr::testing::environment("EAWR_WORKSHOP_ROOT")) roots.emplace_back(*workshop);
    if (const auto mod = eawr::testing::environment("EAWR_REMAKE_MOD_ROOT")) roots.push_back(std::filesystem::path(*mod).parent_path());
    roots.push_back(game.parent_path().parent_path() / "workshop" / "content" / "32470");
    roots.push_back(game.parent_path() / "workshop" / "content" / "32470");
    roots.push_back(game.parent_path().parent_path() / "mods" / "workshop" / "content" / "32470");
    return roots;
}

inline std::vector<std::filesystem::path> resolve_workshop_chain(const std::vector<std::string>& ids,
    const std::vector<std::filesystem::path>& roots, const std::vector<std::optional<std::string>>& overrides) {
    std::vector<std::filesystem::path> folders(ids.size());
    bool needs_root = false;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (!overrides[i]) { needs_root = true; continue; }
        std::error_code ec;
        if (!std::filesystem::is_directory(*overrides[i], ec) || ec) return {};
        folders[i] = *overrides[i];
    }
    if (!needs_root) return folders;
    for (const auto& root : roots) {
        bool all = true;
        for (std::size_t i = 0; i < ids.size(); ++i) if (!overrides[i]) {
            std::error_code ec;
            if (!std::filesystem::is_directory(root / ids[i], ec) || ec) { all = false; break; }
        }
        if (!all) continue;
        for (std::size_t i = 0; i < ids.size(); ++i) if (!overrides[i]) folders[i] = root / ids[i];
        return folders;
    }
    return {};
}

inline std::vector<std::filesystem::path> workshop_mod_chain(const std::vector<std::string>& ids,
    const std::filesystem::path& game) {
    std::vector<std::optional<std::string>> overrides;
    for (const auto& id : ids) overrides.push_back(eawr::testing::environment(("EAWR_MOD_ROOT_" + id).c_str()));
    return resolve_workshop_chain(ids, workshop_roots(game), overrides);
}

inline std::filesystem::path workshop_mod_folder(const std::string& id, const std::filesystem::path& game) {
    const auto folders = workshop_mod_chain({id}, game);
    return folders.empty() ? std::filesystem::path{} : folders.front();
}
}
