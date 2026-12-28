#include "eawr/assets/effect_file.hpp"

#include "eawr/vfs/vfs.hpp"

#include <utility>

namespace eawr::assets {
namespace {

constexpr std::string_view terrain_folder = "terrain/", compiled_suffix = ".fxo", source_suffix = ".fx";

[[nodiscard]] std::optional<vfs::AssetRecord> first_mounted(const vfs::Vfs& filesystem, const std::string_view name, const bool sources) {
    for (const std::string& path : effect_file_candidates(name)) {
        if (!sources && !path.ends_with(compiled_suffix)) continue;
        if (auto file = filesystem.stat(path)) return std::move(file).value();
    }
    return std::nullopt;
}

} // namespace

std::vector<std::string> effect_file_candidates(const std::string_view name) {
    auto canonical = vfs::canonicalize(name);
    if (!canonical) return {};
    std::string stem = std::move(canonical).value();
    const std::size_t slash = stem.rfind('/');
    if (const std::size_t dot = stem.find('.', slash == std::string::npos ? 0U : slash + 1U); dot != std::string::npos) stem.resize(dot);
    if (stem.empty() || stem.back() == '/') return {};
    const bool whole_path = stem.starts_with("data/");
    std::vector<std::string> paths;
    for (const std::string_view suffix : {compiled_suffix, source_suffix}) {
        if (whole_path) {
            paths.push_back(stem + std::string(suffix));
            continue;
        }
        paths.push_back(std::string(effect_folder) + stem + std::string(suffix));
        paths.push_back(std::string(effect_folder) + std::string(terrain_folder) + stem + std::string(suffix));
    }
    return paths;
}

std::optional<vfs::AssetRecord> find_effect_file(const vfs::Vfs& filesystem, const std::string_view name) {
    return first_mounted(filesystem, name, true);
}

std::optional<vfs::AssetRecord> find_compiled_effect(const vfs::Vfs& filesystem, const std::string_view name) {
    return first_mounted(filesystem, name, false);
}

std::string_view effect_file_name(std::string_view canonical_path) noexcept {
    if (!canonical_path.starts_with(effect_folder)) return {};
    canonical_path.remove_prefix(effect_folder.size());
    if (canonical_path.starts_with(terrain_folder)) canonical_path.remove_prefix(terrain_folder.size());
    if (canonical_path.find('/') != std::string_view::npos) return {};
    return canonical_path.substr(0U, canonical_path.find('.'));
}

} // namespace eawr::assets
