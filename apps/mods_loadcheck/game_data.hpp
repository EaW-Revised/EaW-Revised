#pragma once
#include "eawr/core/result.hpp"

#include <string_view>

namespace eawr::loadcheck {

// Makes every later mount of this process use the game files of a profile's launch.game_data. `steam_root` is the Steam
// installation (UTF-8) whose patch "steam-patch" uses; without one that choice fails.
[[nodiscard]] core::Result<void> use_game_data(std::string_view choice, std::string_view steam_root);

} // namespace eawr::loadcheck
