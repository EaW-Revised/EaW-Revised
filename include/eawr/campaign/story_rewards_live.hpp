#pragma once

#include "eawr/campaign/game_session.hpp"
#include "eawr/campaign/setup_plan.hpp"
#include "eawr/data/galactic/galactic_data.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::campaign {
struct GalacticScriptOrder; // galactic_world_immediate_host.hpp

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
// Pay a live direct transfer after its count. Replay uses the existing credits entry.
[[nodiscard]] core::Result<void> pay_story_capture(sim::galactic::GalacticSession&, sim::galactic::PoliticalControlEffect, bool scripted = false);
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
// #13296: the entries of the completed frontier from the point of view of one author in a replay, a script service or the story, as far as
// the recording says who wrote them. This is the one place that decides whose an entry is; where it does not know, the callers go by the
// kind and the order of the entries, as for an older recording.
class RepeatedAuthors {
public:
    RepeatedAuthors(const sim::galactic::GalacticSession&, sim::galactic::NativeAuthor mine);
    // Surely not this author's: another one's, or an entry without a mark beside marked ones of the same part of the step. A build that marks
    // one script's entry marks all of them, and a save, which can change the build, lies only between the story and the resident scripts.
    [[nodiscard]] bool elsewhere(const sim::galactic::NativeEffect&) const;
    // How many entries of the frontier this author found in the journal. None when the recording does not say.
    [[nodiscard]] std::optional<std::size_t> found() const noexcept { return found_; }
private:
    const sim::galactic::GalacticSession* world_;
    sim::galactic::NativeAuthor mine_;
    std::optional<std::size_t> found_;
    bool marked_{};
};
// A native invasion waits that a replay's script orders only later: its landing entry has not been passed. No battle was pending for what
// the scripts do before that call.
[[nodiscard]] bool landing_to_come(const sim::galactic::GalacticSession&);
// A replay's script ordered this landing again: its operation 8 entry of the completed frontier is passed, when there is one.
void pass_repeated_invasion(sim::galactic::GalacticSession&, sim::galactic::PlanetId, std::span<const sim::EntityId> transports);
// A replay's script made this technology call again (SET_TECH_LEVEL, LOCK_TECH or UNLOCK_TECH): the next such entry of its player at the
// completed frontier is passed, when there is one. The level and the type are not compared: a script of a replay reads the state its
// own call has changed already, so it can ask for another one. A call that the live game declined after it was made wrote no entry, so it
// passes none (#13070, #13477).
void pass_repeated_script_technology(sim::galactic::GalacticSession&, const sim::galactic::GalacticSession::ScriptTechnologyCall&);
// The story of a replay reached this SET_TECH_LEVEL, SET_MAX_TECH_LEVEL, LOCK_UNIT or BUILDABLE_UNIT reward again: the entry it wrote is
// passed. A declined reward wrote none and passes none. The rewards come in the order in which they wrote, so each is compared, with all it
// names, with one entry only: the next one of its kind (level or type lock) and player that was not passed; when they differ the cursor
// stays. That entry cannot be a later reward's equal one: a level past the supported one and an unknown type are always declined, and a
// maximum below the current level is taken only once another level entry of that player has lowered the level. The names are the session's
// story identities.
void pass_repeated_technology_reward(sim::galactic::GalacticSession&, const sim::galactic::story::Triggered& reward,
    const std::map<sim::galactic::PlayerId, std::string>& factions, const std::map<sim::galactic::TypeId, std::string>& types);
// The journal room the live game had when the script service that a replay is repeating now began, so that a replay refuses what the
// live game refused. The replay applied the frontier's entries before its scripts; those written after that point do not count. The
// story writes its entries (landings, rewards, technology and production locks) after the scripts asked, so they do not count from the
// last one on that was passed. A resident script runs after the step's story, whose own technology entries are passed by then: its
// next landing or technology write and what follows do not count. A technology or type-lock entry that no script call writes stood there
// before a resident script's service began, so it and what precedes it count (#13070). `after`: the sequence of the last entry that a
// script call has repeated; it and all before it count.
[[nodiscard]] std::size_t repeated_journal_room(const sim::galactic::GalacticSession&, std::uint64_t after = 0);
// #13070: the entry that this order of a script service wrote in the live game, by sequence: the next one with its player and kind, or with its
// planet and transports. A service commits its technology writes in call order and then its landings, and both after its world
// calls: so the entry comes after `after` (as above), and it is none of `orders`, the entries of the service's earlier orders.
[[nodiscard]] std::optional<std::uint64_t> repeated_order_entry(const sim::galactic::GalacticSession&, const GalacticScriptOrder&,
    std::uint64_t after, const std::set<std::uint64_t>& orders);
// The room that such a service found for an order without an entry. Of a resident script's service, what stands before its first
// landing and is none of `orders` was there or is a world call's. Any other service has the room above.
[[nodiscard]] std::size_t repeated_order_room(const sim::galactic::GalacticSession&, std::uint64_t after, const std::set<std::uint64_t>& orders);
// The sequence of the last technology or type-lock entry of that kind before a resident script's next landing: its service found it and all
// before it in the world, for its reads too (#13295). 0 for another service, or without such an entry.
[[nodiscard]] std::uint64_t entries_before_resident(const sim::galactic::GalacticSession&);
// A technology call that the live game takes and whose write it then declines, so that it has no entry: a faction without an
// active player or account, a type that the reward provider or the production registry does not know. The rule bound
// to the galaxy says so, which is the live write's own check (#13477); without a provider, the galaxy's part of it for a level.
[[nodiscard]] bool writes_no_entry(const sim::galactic::GalacticSession&, const GalacticScriptOrder&);
// #13530: a script's technology call reaches the reward provider as an event of no plot, whose name is this and the call. By that the
// provider tells a script's level, which is held at the player's maximum, from the SET_TECH_LEVEL reward, which raises the maximum first.
inline constexpr std::string_view script_effect_event = "SCRIPT_";
// #13530: the player whose level a Set_Tech_Level writes and the level it leaves, for the reads after the call in its own service. `found` is
// the world as that service found it. None for another call, and for one whose write is declined.
struct ScriptTechnologyLevel { sim::galactic::PlayerId player{}; std::int64_t level{}; };
[[nodiscard]] std::optional<ScriptTechnologyLevel> script_technology_level(const sim::galactic::GalacticSession&,
    const sim::galactic::GalacticSnapshot& found, const GalacticScriptOrder&);

// WST-20: a reward that told the story something is followed in the journal by one entry that names it (its trigger's sequence)
// and says how many of the entries before it are its own. `effects` is the effect a replay is repeating and those after it: the
// sequence of the reward it belongs to, if any.
[[nodiscard]] std::optional<std::uint64_t> story_reward_of_repeated_effect(std::span<const sim::galactic::NativeEffect> effects);

} // namespace eawr::campaign
