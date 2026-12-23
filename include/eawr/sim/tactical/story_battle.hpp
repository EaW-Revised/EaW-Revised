#pragma once

#include "eawr/sim/tactical/tsw.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <cstdint>
#include <vector>

// A story battle's own world state (WST-45, WGS-18/32/130): the victory waits the battle's story plot holds, the victory
// tests held while it waits, the players whose retreat or reinforcement the plot has blocked, and its fog switch. Only a battle whose setup carries a story
// has it; it is saved and hashed with the world then, and absent otherwise (every other battle keeps its bytes and hashes).
namespace eawr::sim::tactical {

// The setup marker of a story battle (the replay's STRY extension, version 1). It carries no data yet.
struct StoryBattleSetup {
    friend constexpr bool operator==(const StoryBattleSetup&, const StoryBattleSetup&) noexcept = default;
};

// The story-forced victory delay (WGS-130): 7 s, or 1 s when the reward suppresses its text.
inline constexpr std::uint32_t story_victory_frames = 210;
inline constexpr std::uint32_t story_quiet_victory_frames = 30;

// TL-24: a player whose team a script stance change moved (Make_Ally / Make_Enemy), with the team it now plays on.
struct StoryTeam {
    PlayerId player{};
    TeamId team{};
    friend constexpr bool operator==(const StoryTeam&, const StoryTeam&) noexcept = default;
};
struct StoryWorld {
    // WGS-18/32: while above zero the battle's victory tests are recorded in `deferred` instead of deciding anything.
    std::uint32_t victory_waits{};
    std::vector<TswDeferredVictory> deferred; // in the order recorded, one unit test per owner
    std::vector<PlayerId> retreat_blocked;    // ascending
    std::vector<StoryTeam> teams;             // TL-24: players off their battle-start team, ascending player
    bool opening_released{};                  // OA-05: the script released the held opening arrival
    std::vector<PlayerId> reinforcement_blocked{}; // WST-43 DISABLE_REINFORCEMENTS, ascending
    bool fog_off{};                                // WST-42 ENABLE_FOW 0: nothing is fogged for anyone
    friend bool operator==(const StoryWorld&, const StoryWorld&) = default;
};

} // namespace eawr::sim::tactical
