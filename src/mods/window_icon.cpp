#include "eawr/mods/window_icon.hpp"
#include "eawr/mods/steam/paths.hpp"

#include <algorithm>
#include <system_error>
#include <utility>
#include <vector>

namespace eawr::mods::window_icon {
namespace fs = steam::fs;

std::optional<std::string> pick_in_folder(const std::string_view folder) {
    std::error_code error;
    if (folder.empty()) return std::nullopt;
    const auto root = steam::path_from_utf8(folder);
    if (!fs::is_directory(root, error)) return std::nullopt;
    struct Candidate { std::string lowered; std::string exact; };
    std::vector<Candidate> found;
    for (fs::directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
        std::error_code entry_error;
        if (!it->is_regular_file(entry_error)) continue;
        auto exact = steam::path_to_utf8(it->path().filename());
        auto lowered = steam::lower_ascii(exact);
        if (lowered.size() > 4 && lowered.compare(lowered.size() - 4, 4, ".ico") == 0)
            found.push_back({std::move(lowered), std::move(exact)});
    }
    if (found.empty()) return std::nullopt;
    // Directory order is not stable between hosts: sort by the lowered name, then the exact name.
    std::sort(found.begin(), found.end(), [](const Candidate& a, const Candidate& b) {
        return a.lowered != b.lowered ? a.lowered < b.lowered : a.exact < b.exact;
    });
    const auto named = std::find_if(found.begin(), found.end(), [](const Candidate& c) { return c.lowered == "icon.ico"; });
    const auto& pick = named != found.end() ? *named : found.front();
    return steam::path_to_utf8(root / steam::path_from_utf8(pick.exact));
}

std::optional<std::string> pick_in_mod(const std::string_view mod_folder) {
    if (mod_folder.empty()) return std::nullopt;
    if (auto root = pick_in_folder(mod_folder)) return root;
    return pick_in_folder(steam::path_to_utf8(steam::path_from_utf8(mod_folder) / "Data"));
}

std::optional<Choice> choose(const std::span<const std::string> mod_folders, const std::string_view revised_root) {
    for (const auto& folder : mod_folders)
        if (auto icon = pick_in_mod(folder)) return Choice{std::move(*icon), true};
    if (!revised_root.empty()) {
        std::error_code error;
        const auto fallback = steam::path_from_utf8(revised_root) / std::string(revised_icon_name);
        if (fs::is_regular_file(fallback, error)) return Choice{steam::path_to_utf8(fallback), false};
    }
    return std::nullopt;
}

} // namespace eawr::mods::window_icon
