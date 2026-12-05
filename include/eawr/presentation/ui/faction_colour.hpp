#pragma once

// WGUI-187 (legacy #9305): which of a faction's colours the faction colour resolver hands out. One rule for every
// surface that asks the resolver without the "plain" flag (the galaxy and the tactical drag box alike), so the
// simplified-faction-colours option reaches them through one place.

#include <cstdint>
#include <string_view>

namespace eawr::presentation::ui {

enum class FactionColourRole : std::uint8_t {
    ordinary, // the faction's own `Color`
    player,   // GameConstants `Player_Color`: the local faction
    enemy,    // GameConstants `Enemy_Color`: another playable non-neutral faction
};

namespace faction_colour_detail {
[[nodiscard]] constexpr char fold(const char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
[[nodiscard]] constexpr bool same(const std::string_view a, const std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (fold(a[i]) != fold(b[i])) return false;
    return true;
}
} // namespace faction_colour_detail

// `local_faction` is empty without a controllable local player (observer, replay): the ordinary colour then.
// `simplified_or_tutorial` is the profile option or the tutorial player. Neutral and non-playable factions keep
// their ordinary colour.
[[nodiscard]] constexpr FactionColourRole faction_colour_role(const std::string_view faction, const std::string_view local_faction,
                                                              const bool playable, const bool simplified_or_tutorial) noexcept {
    if (local_faction.empty() || !simplified_or_tutorial) return FactionColourRole::ordinary;
    if (faction_colour_detail::same(faction, local_faction)) return FactionColourRole::player;
    if (playable && !faction_colour_detail::same(faction, "neutral")) return FactionColourRole::enemy;
    return FactionColourRole::ordinary;
}

} // namespace eawr::presentation::ui
