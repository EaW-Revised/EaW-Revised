#include "game_data.hpp"

#include "eawr/mods/game_layout.hpp"
#include "eawr/mods/steam/paths.hpp"
#include "eawr/vfs/vfs.hpp"

namespace eawr::loadcheck {

core::Result<void> use_game_data(const std::string_view choice, const std::string_view steam_root) {
    const bool steam = choice == mods::game_data::steam_patch;
    if (auto off = vfs::use_shared_files(false); !off) return off;
    const auto folders = steam && !steam_root.empty() ? mods::game_folders(mods::steam::path_from_utf8(steam_root)) : mods::GameFolders{};
    if (steam && steam_root.empty()) return core::Result<void>::failure(core::Diagnostic{
        std::string(vfs::diagnostic_codes::mount_invalid), core::Severity::error,
        "this profile uses the Steam version's patch, and no Steam installation is known", {}, {}, {}, {}});
    auto patches = vfs::use_steam_patches(steam ? folders.expansion / "Data" : std::filesystem::path{},
        steam ? folders.base / "Data" : std::filesystem::path{});
    if (!patches) return patches;
    return vfs::use_shared_files(choice == mods::game_data::shared);
}

} // namespace eawr::loadcheck
