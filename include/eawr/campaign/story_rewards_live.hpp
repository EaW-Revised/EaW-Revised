#pragma once

#include "eawr/campaign/game_session.hpp"
#include "eawr/campaign/setup_plan.hpp"
#include "eawr/data/galactic/galactic_data.hpp"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::campaign {

// #683 part 2: the stock plot rewards that change the galaxy, applied to a fresh or restored owner.
//   SPAWN_HERO, UNIQUE_UNIT   WST-40  units created for the owning player at the resolved planet
//   BUILDABLE_UNIT, LOCK_UNIT WST-40/64  production unlock/lock lists and the faction's slicer post-check
//   LOCK_TECH, UNLOCK_TECH     a script's Player.Lock_Tech / Unlock_Tech (not XML rewards): lock lists only
//   SET_TECH_LEVEL, SET_MAX_TECH_LEVEL  WST-41
//   CREDITS                   WST-41
//   GIVE_BLACK_MARKET         WGEP-139  one registered item joins the owner's black-market unlock list (no debit)
//   SWITCH_CONTROL            WST-49/75, WGS-136  (#6917) hands the AI player type change to the native AI's inbox
// Every other reward type is declined by name (the doc lists them). Each applied reward is a journaled native
// effect (kinds 12, 19, 20), so a recording replays it without the engine; the replayer is registered here.
// WST-40: how many of the `found` objects a CHANGE_OWNER reward takes, from its third parameter.
[[nodiscard]] std::size_t change_owner_count(std::string_view parameter, std::size_t found);
// The native journal entry of one applied planet owner change, which a replay applies as the reward's.
[[nodiscard]] std::vector<std::uint8_t> story_planet_faction_journal(sim::galactic::PlayerId, sim::galactic::PlanetId);
// A story script's Change_Owner journals its two halves apart (GA-20).
[[nodiscard]] std::vector<std::uint8_t> story_planet_site_journal(sim::galactic::PlayerId new_owner, sim::galactic::PlanetId);
[[nodiscard]] std::vector<std::uint8_t> story_planet_departure_journal(sim::galactic::PlayerId previous, sim::galactic::PlanetId);
[[nodiscard]] core::Result<void> bind_story_rewards(GameSession&, const CampaignSetupPlan&,
    const data::galactic::GalacticData&, std::vector<std::string> black_market_items = {});

// WST-57: a story script's Invade(): the local player's invasion order for all the fleet's transports, the plots told first
// (WST-118). A fleet of another player lands nothing. Journaled as story_reward operation 8 whatever the order decided, so a
// replay tells the plots and decides the same. The entry's player is 0, who owns no fleet, when there is no local player or
// the session has no owner for the invasion queue. True when an invasion was queued. Not inside a native action phase.
[[nodiscard]] core::Result<bool> land_scripted_invasion(sim::galactic::GalacticSession&,
    std::optional<sim::galactic::PlayerId> local_player, sim::galactic::PlanetId, std::span<const sim::EntityId> transports);
// Replays the operation 8 entry land_scripted_invasion wrote; refuses any other entry.
[[nodiscard]] core::Result<void> replay_scripted_invasion(sim::galactic::GalacticSession&, const sim::galactic::NativeEffect&);

} // namespace eawr::campaign
