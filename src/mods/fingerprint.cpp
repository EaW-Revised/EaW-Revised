#include "eawr/mods/fingerprint.hpp"
#include "eawr/mods/game_layout.hpp"
#include "eawr/mods/profile.hpp"

#include "eawr/core/sha256.hpp"

#include <algorithm>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

namespace eawr::mods {

namespace fs = steam::fs;

std::string loadcheck_chain_fingerprint(const Profile& profile, const fs::path& game, std::string_view engine) {
    std::string material(engine);
    const auto append = [&](const fs::path& root) {
        const auto tree = tree_fingerprint(root);
        if (tree.capped || tree.incomplete || tree.tree.empty()) return false;
        std::error_code error;
        const auto canonical = fs::weakly_canonical(root, error);
        if (error) return false;
        material += '\n' + steam::path_to_utf8(canonical) + '\n' + tree.tree;
        return true;
    };
    for (const auto& layer : profile.layers) {
        material += '\n' + layer.key;
        if (!append(steam::path_from_utf8(layer.root))) return {};
    }
    if (!profile.launch.game_data.empty()) material += "\ngame_data:" + profile.launch.game_data;
    const auto folders = game_folders(game);
    if (!append(folders.expansion / "Data") || !append(folders.base / "Data")) return {};
    return core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(material.data()), material.size()));
}

TreeListing list_tree(const fs::path& root, std::uint64_t entry_cap) {
    TreeListing result;
    std::error_code error;
    if (!fs::is_directory(root, error)) return result;
    result.root_exists = true;

    std::vector<std::pair<fs::path, std::string>> pending{{root, std::string()}};
    std::uint64_t visited = 0;
    while (!pending.empty() && !result.capped) {
        auto [directory, prefix] = std::move(pending.back());
        pending.pop_back();
        std::error_code list_error;
        fs::directory_iterator iterator(directory, fs::directory_options::skip_permission_denied, list_error);
        for (fs::directory_iterator end; !list_error && iterator != end; iterator.increment(list_error)) {
            if (visited++ >= entry_cap) {
                result.capped = true;
                break;
            }
            const fs::directory_entry& entry = *iterator;
            const std::string relative = prefix + steam::path_to_utf8(entry.path().filename());
            std::error_code status_error;
            // symlink_status: links and junctions are neither walked into nor hashed.
            const fs::file_type type = entry.symlink_status(status_error).type();
            if (status_error) {
                result.incomplete = true;
                continue;
            }
            if (type == fs::file_type::directory) {
                pending.emplace_back(entry.path(), relative + "/");
            } else if (type == fs::file_type::regular) {
                std::error_code size_error;
                std::error_code time_error;
                const std::uintmax_t size = entry.file_size(size_error);
                const fs::file_time_type time = entry.last_write_time(time_error);
                if (size_error || time_error) {
                    result.incomplete = true;
                    continue;
                }
                result.files.push_back({relative, size, static_cast<std::int64_t>(time.time_since_epoch().count())});
            }
        }
        if (list_error) result.incomplete = true;
    }
    std::sort(result.files.begin(), result.files.end(), [](const TreeFile& left, const TreeFile& right) { return left.relative < right.relative; });
    return result;
}

TreeFingerprint tree_fingerprint(const fs::path& root, std::uint64_t entry_cap) {
    TreeFingerprint result;
    const TreeListing listing = list_tree(root, entry_cap);
    if (!listing.root_exists) return result;
    result.capped = listing.capped;
    result.incomplete = listing.incomplete;
    std::string text;
    std::string portable;
    for (const TreeFile& file : listing.files) {
        portable += file.relative + "\t" + std::to_string(file.size) + "\n";
        text += file.relative;
        text += "\t" + std::to_string(file.size) + "\t" + std::to_string(file.mtime) + "\n";
    }
    if (!listing.capped && !listing.incomplete)
        result.portable_tree = core::sha256_hex(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(portable.data()), portable.size()));
    result.files = listing.files.size();
    result.tree = core::sha256_hex(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
    return result;
}

} // namespace eawr::mods
