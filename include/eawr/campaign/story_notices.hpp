#pragma once

#include "eawr/sim/galactic/story_adapters.hpp"
#include "eawr/sim/galactic/types.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace eawr::campaign {
struct GameStoryNotice {
    std::optional<sim::galactic::story::Player> player; // absence broadcasts to story recipients
    sim::galactic::story::Payload payload;
    // Observer context is separate from the native story's broadcast filter.
    sim::galactic::story::Player old_owner{}, new_owner{};
    sim::galactic::PlanetId observer_planet{}; // nonzero requires current discovery for UI delivery
};
// WST-123: a human's land corruption mission in a story game, queued like a space mission and waiting for its Begin
// (StoryLandMissionBegin), when it is played as won (WST-116). One at a time; saved (campaign owner format 8).
struct PendingLandMission {
    std::uint64_t request{};
    sim::galactic::PlanetId planet{};
    sim::galactic::PlayerId invader{}, defender{};
    std::string attacker, plot; // the attacking faction's name and the mission plot file
    friend bool operator==(const PendingLandMission&, const PendingLandMission&) = default;
};
} // namespace eawr::campaign
