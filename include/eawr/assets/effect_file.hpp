#pragma once

// The one answer to "which mounted file does this effect name mean" (RGC-120, CEV-11). The fingerprint, the translator, the choice
// between our own shaders, the fog and the clouds and the look for a missing effect all ask here, so they cannot speak of two files.

#include "eawr/vfs/vfs_fwd.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::assets {

inline constexpr std::string_view effect_folder = "data/art/shaders/";

// The canonical paths the name can stand for, the first mounted one wins: in the shader folder, then in its Terrain folder. As in
// the original the name loses every suffix of its last part and keeps a folder it carries. Unlike the original (decision Q-L2)
// the compiled files come before the source texts. Empty for a name that is no path.
[[nodiscard]] std::vector<std::string> effect_file_candidates(std::string_view name);

// The winning file over all mounts, or none. The second one looks at compiled files only.
[[nodiscard]] std::optional<vfs::AssetRecord> find_effect_file(const vfs::Vfs& filesystem, std::string_view name);
[[nodiscard]] std::optional<vfs::AssetRecord> find_compiled_effect(const vfs::Vfs& filesystem, std::string_view name);

// The other way round: the name, without suffix, that a material finds this canonical path by. Empty for a file in any other folder.
[[nodiscard]] std::string_view effect_file_name(std::string_view canonical_path) noexcept;

} // namespace eawr::assets
