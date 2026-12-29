#pragma once

#include "eawr/campaign/setup_plan.hpp"
#include "eawr/data/galactic/galactic_data.hpp"
#include "eawr/sim/galactic/mp_lobby_catalog.hpp"

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// GCMP-07 (#4363): the campaigns the multiplayer lobby lists, from the installed galactic data.
namespace eawr::campaign {

// The entry names an AI player type maps Easy, Normal and Hard to (an empty name where it authors none), by type name in
// any case. The lists below ask it for the AI types a campaign uses; absent, no campaign carries a difficulty list.
using LobbyAiLevels = std::function<std::array<std::string, 3>(std::string_view player_type)>;

// The campaign menu's filter (WGP-65) for the multiplayer game type: Is_Listed (absent = listed), Is_Multiplayer
// true and no tutorial flag. Registry order is kept. Each campaign lists the factions its own records name
// (home locations, starting credits and tech, forces, AI control) plus every neutral faction, in the data's
// faction order; a mod that adds or renames factions needs no change here.
[[nodiscard]] std::vector<sim::galactic::MpLobbyCampaign> list_mp_lobby_campaigns(
    const data::galactic::GalacticData& data, const LobbyAiLevels& ai_levels = {});

// The second list, for the lobby's separate co-op tab: listed, non-tutorial, non-story single-player entries
// (single_player_rules) whose Starting_Active_Player names a playable, non-neutral faction of the data. An entry
// whose starter is not playable (a dummy or filler entry that starts as a hostile faction) has no seat for a player
// and stays out; the data itself is not changed. Each keeps its authored entry and only that starter is playable.
[[nodiscard]] std::vector<sim::galactic::MpLobbyCampaign> list_coop_sp_lobby_campaigns(
    const data::galactic::GalacticData& data, const LobbyAiLevels& ai_levels = {});

// Both lists in tab order (multiplayer first), for a lobby that offers both tabs: lobby validation looks a
// campaign up in whatever catalog it is given, so such a lobby passes this one.
[[nodiscard]] std::vector<sim::galactic::MpLobbyCampaign> list_all_lobby_campaigns(
    const data::galactic::GalacticData& data, const LobbyAiLevels& ai_levels = {});

// The difficulty adjustment name a single-player start runs at for the staging dialog's level ("easy", "normal" or
// "hard", any case; empty or anything else reads Normal). It is the entry the campaign's own AI player types map the
// level to (the same pick the lobby offers); a campaign that states none for the level, or no such campaign, falls back
// to the level's stock name (CGS-26). Any campaign entry works, listed or not.
[[nodiscard]] std::string solo_difficulty_entry(const data::galactic::GalacticData& data, std::string_view campaign,
    std::string_view level, const LobbyAiLevels& ai_levels = {});

// The three difficulty entries (Easy, Normal, Hard; empty where none) the lobby offers for one campaign: the pick
// solo_difficulty_entry reads before its stock-name fallback. An unknown campaign, or no `ai_levels`, gives three empties.
[[nodiscard]] std::array<std::string, 3> campaign_difficulty_entries(const data::galactic::GalacticData& data,
    std::string_view campaign, const LobbyAiLevels& ai_levels);

// One campaign of the list by authored name (case-insensitive), or nullptr.
[[nodiscard]] const sim::galactic::MpLobbyCampaign* find_mp_lobby_campaign(
    const std::vector<sim::galactic::MpLobbyCampaign>& campaigns, std::string_view name) noexcept;

// The first row of a catalog a room can open on (one with a playable faction for a human seat), or nullptr when no
// row can host. The host opens its room on this row; the catalog order (multiplayer rows first) decides which.
[[nodiscard]] const sim::galactic::MpLobbyCampaign* first_hostable_lobby_campaign(
    const std::vector<sim::galactic::MpLobbyCampaign>& campaigns) noexcept;

// The rules a campaign entry runs under when nothing overrides them: a multiplayer entry uses multiplayer rules, a
// single-player entry the authored single-player rules (every peer derives the same value from the agreed campaign).
[[nodiscard]] CampaignRulesFlavour campaign_rules_flavour(const data::galactic::Campaign& campaign) noexcept;

// The controller an AI seat on `faction` acquires (WGA-02 / WGS-08 under single-player rules, GCMP-AI-01/03 under
// multiplayer rules). `type` is the AI player type, empty when the seat acquires none (Neutral, or an ambient faction the
// campaign assigns nothing). Under multiplayer rules a playable faction runs the entry's AI_Player_Control type for it (the
// single-player galactic AI, #8289; never the starter row, which names the human side's type), else its own Basic_AI.
// `missing` names the input the start refuses without (an unknown faction, or a playable multiplayer faction with neither
// an AI_Player_Control row nor a Basic_AI, GCMP-AI-04), empty otherwise. The start's AI selection and the lobby's row
// caption both read it, so they cannot disagree.
struct AiControllerChoice {
    std::string_view type;
    std::string_view missing;
};
[[nodiscard]] AiControllerChoice ai_controller_choice(const data::galactic::GalacticData& data,
    const data::galactic::Campaign& campaign, CampaignRulesFlavour rules, std::string_view faction);

// The AI player type the campaign assigns `faction` (WGS-136), whoever holds the seat: the last complete AI_Player_Control pair for
// it. Empty without one, and for the literal `Human`, which takes the AI away. The caller checks that the type is defined.
[[nodiscard]] std::string_view campaign_assigned_ai_type(const data::galactic::Campaign& campaign, std::string_view faction);

// The faction a start with one local human (no lobby to choose) seats that player on. A single-player entry names it
// (Starting_Active_Player); a multiplayer entry authors none, so it is the first faction the entry's lobby row lets a
// player hold (the row's playable flag, in the data's faction order). Empty when the entry has no such faction.
[[nodiscard]] std::string local_start_faction(const data::galactic::GalacticData& data,
    const data::galactic::Campaign& campaign);

// The caption of a campaign's row in the lobby list: the localized title, and for a co-op row (single-player rules)
// the faction the players take, as "FACTION - Title", since one set is listed once per starting faction (the list cuts a
// long caption at its end, so the faction goes first).
[[nodiscard]] std::string lobby_campaign_row_title(const sim::galactic::MpLobbyCampaign& campaign, std::string_view title);

// One row of the host's campaign list: a campaign of the catalog and its localized name (label_mp_lobby_campaign's title,
// without the co-op faction prefix).
struct LobbyCampaignRow {
    const sim::galactic::MpLobbyCampaign* campaign{};
    std::string title;
};
// The order the list shows them in (WGP-66): ascending Sort_Order, equal numbers by name ignoring case, then the catalog's own
// order. Display only: the names are in this player's language, so nothing the room agrees on may depend on this order. The
// catalog itself keeps the data's order, and with it the campaign a new room opens on (first_hostable_lobby_campaign).
void sort_lobby_campaign_rows(std::vector<LobbyCampaignRow>& rows);

// What the lobby shows for one campaign (#4553): the localized name and description. `resolve` returns the text of a
// key, or nullopt when the text database has none. A missing Text_ID falls back to the campaign's ID and a missing
// Description_Text to no description; each missing key is named in `missing` for the caller's log line.
struct MpLobbyCampaignLabels {
    std::string title, description;
    std::vector<std::string> missing;
};
using MpLobbyTextResolver = std::function<std::optional<std::string>(std::string_view key)>;
[[nodiscard]] MpLobbyCampaignLabels label_mp_lobby_campaign(
    const sim::galactic::MpLobbyCampaign& campaign, const MpLobbyTextResolver& resolve);

} // namespace eawr::campaign
