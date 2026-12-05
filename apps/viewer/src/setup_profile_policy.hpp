#pragma once

#include "eawr/presentation/ui/player_profile.hpp"
#include <algorithm>
#include <cstdint>
#include <string>

namespace eawr::presentation::godot_backend {

// A launcher report is normal in the interactive front end; test and capture runs stay isolated.
[[nodiscard]] constexpr bool setup_uses_player_profile(bool named, bool live_front_end, bool report,
                                                        bool capture, bool synthetic) {
    return named || (!synthetic && !capture && (!report || live_front_end));
}

// Compare displayed values so a colour-only edit does not freeze a fallback name.
inline bool record_online_lobby_profile(ui::PlayerProfile& profile, const std::string& name,
                                        std::uint32_t colour, const std::string& previous_name,
                                        std::uint32_t previous_colour) {
    const bool changed = name != previous_name || colour != previous_colour;
    if (name != previous_name) ui::set_network_name(profile, name);
    if (colour != previous_colour) ui::set_lobby_colour(profile, static_cast<int>(std::min<std::uint32_t>(colour, 1000)));
    return changed;
}

} // namespace eawr::presentation::godot_backend
