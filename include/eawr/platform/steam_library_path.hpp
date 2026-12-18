#pragma once

// Which file the viewer may load as the player's Steam library (opt-in Steam start, steam_launch.hpp).

#include <string>
#include <string_view>

namespace eawr::platform::steam_launch {

// The named file, resolved, only when with every link and junction resolved it is corruption\steam_api64.dll of the
// game folder the start resolved; an empty string for anything else (relative or missing paths included).
[[nodiscard]] std::wstring trusted_library(std::wstring_view library, std::wstring_view game_root);

} // namespace eawr::platform::steam_launch
