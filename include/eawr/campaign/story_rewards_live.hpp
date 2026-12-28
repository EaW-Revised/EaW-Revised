#pragma once

#include "eawr/campaign/game_session.hpp"
#include "eawr/campaign/setup_plan.hpp"
#include "eawr/data/galactic/galactic_data.hpp"

#include <cstdint>
#include <optional>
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
// Call it after install_story: it also tells the plots of the campaign's starting forces (starting_creation_notices).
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
// (WST-118). A fleet of another player lands nothing. Journaled as story_reward operation 8 whatever the order decided, with
// the plots' answer, so a replay tells the plots and decides the same even when its plots would answer differently. The entry's player is 0, who owns no fleet, when there is no local player or
// the session has no owner for the invasion queue. True when an invasion was queued. Not inside a native action phase.
[[nodiscard]] core::Result<bool> land_scripted_invasion(sim::galactic::GalacticSession&,
    std::optional<sim::galactic::PlayerId> local_player, sim::galactic::PlanetId, std::span<const sim::EntityId> transports);
// Replays the operation 8 entry land_scripted_invasion wrote; refuses any other entry.
[[nodiscard]] core::Result<void> replay_scripted_invasion(sim::galactic::GalacticSession&, const sim::galactic::NativeEffect&);
// The order of the operation 8 entry that a replay is repeating now (`effects`: repeated_native_effects), when the entry holds the
// plots' answer. Such a landing need not ask the plots at once: a replay with its scripts tells them at the script's own Invade.
struct ScriptedInvasionOrder {
    sim::galactic::PlanetId planet{};
    std::vector<sim::EntityId> transports;
};
[[nodiscard]] std::optional<ScriptedInvasionOrder> answered_scripted_invasion(std::span<const sim::galactic::NativeEffect> effects);
// A replay's script ordered this landing again: its operation 8 entry of the completed frontier is passed, when there is one.
void pass_repeated_invasion(sim::galactic::GalacticSession&, sim::galactic::PlanetId, std::span<const sim::EntityId> transports);
// The journal room the live game had when the script service that a replay is repeating now began, so that a replay refuses what the
// live game refused. The replay applied the frontier's entries before its scripts; those written after that point do not count. The
// story writes its entries (landings, rewards, technology and production locks) after the scripts asked, so they count from the last
// landing a script has ordered again. A resident script runs after the step's story: only its own next landing and what follows do
// not count, with the technology writes right before that landing, which the same commit makes first.
[[nodiscard]] std::size_t repeated_journal_room(const sim::galactic::GalacticSession&);

// WST-20: a reward that told the story something is followed in the journal by one entry that names it (its trigger's sequence)
// and says how many of the entries before it are its own. `effects` is the effect a replay is repeating and those after it: the
// sequence of the reward it belongs to, if any.
[[nodiscard]] std::optional<std::uint64_t> story_reward_of_repeated_effect(std::span<const sim::galactic::NativeEffect> effects);

} // namespace eawr::campaign
