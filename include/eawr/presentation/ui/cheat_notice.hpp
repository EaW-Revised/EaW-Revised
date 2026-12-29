#pragma once

// DC-7 #8374: what a game tells its players about cheats, and when. Engine free, so the galaxy map, the battle, the results and
// the console all say the same and a headless test can check it.
#include <string_view>

namespace eawr::presentation::ui {

enum class CheatNotice { none, allowed, used };

// `multiplayer`: the game has a lobby host. `permitted`: the agreed setup lets debug commands run. `used`: one was applied.
// A multiplayer game whose host allowed cheats says so to every player from its first frame, and counts as cheated from then on.
// Single player always permits them, so it says nothing until one is used.
[[nodiscard]] constexpr CheatNotice cheat_notice(const bool multiplayer, const bool permitted, const bool used) noexcept {
    if (used) return CheatNotice::used;
    return multiplayer && permitted ? CheatNotice::allowed : CheatNotice::none;
}

// A text key of the built-in table and the English line shown when nothing knows the key.
struct CheatText {
    std::string_view key, fallback;
};

// The label on the galaxy map and in the battle.
[[nodiscard]] constexpr CheatText cheat_label(const CheatNotice notice) noexcept {
    switch (notice) {
    case CheatNotice::used: return {"TEXT_EAWR_CHEATS_MARKER", "CHEATS"};
    case CheatNotice::allowed: return {"TEXT_EAWR_CHEATS_ALLOWED", "Cheats allowed"};
    case CheatNotice::none: break;
    }
    return {};
}

// The line on a battle's results screen.
[[nodiscard]] constexpr CheatText cheat_battle_result(const CheatNotice notice) noexcept {
    switch (notice) {
    case CheatNotice::used: return {"TEXT_EAWR_CHEATS_RESULTS", "Cheats were used in this battle."};
    case CheatNotice::allowed: return {"TEXT_EAWR_CHEATS_RESULTS_ALLOWED", "Cheats were allowed in this battle."};
    case CheatNotice::none: break;
    }
    return {};
}

// The line on a campaign's score screen.
[[nodiscard]] constexpr CheatText cheat_campaign_result(const CheatNotice notice) noexcept {
    switch (notice) {
    case CheatNotice::used: return {"TEXT_EAWR_CHEATS_VICTORY", "Cheats were used in this game."};
    case CheatNotice::allowed: return {"TEXT_EAWR_CHEATS_VICTORY_ALLOWED", "Cheats were allowed in this game."};
    case CheatNotice::none: break;
    }
    return {};
}

} // namespace eawr::presentation::ui
