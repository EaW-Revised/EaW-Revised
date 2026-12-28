#pragma once

#include "eawr/sim/galactic/types.hpp"
#include "eawr/sim/math/fixed.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// GCMP-07 (#4363): what the multiplayer lobby offers for a campaign, read from the installed content. It is
// plain data so the lobby codec and validation in net need no content library: campaign/mp_lobby_catalog.hpp
// fills it from the galactic data (Is_Listed + Is_Multiplayer, WGP-65) and every peer builds its own copy.
namespace eawr::sim::galactic {

// Credits and tech as the custom settings carry them. Tech is the level players see (a faction's internal level plus its
// Displayed_Tech_Level_Adjustment, WGP-190), the same number for every faction; the start takes the adjustment off again (WGS-13).
struct MpLobbyCustomValues {
    std::int64_t credits{}, starting_tech{}, maximum_tech{};
    friend bool operator==(const MpLobbyCustomValues&, const MpLobbyCustomValues&) = default;
};

// One faction row of a campaign, the lobby's unit of choice. `player` and `faction_id` are the lobby's own
// numbering (the 1-based position in the campaign's faction list); the galaxy derives its real identities
// from the roster these rows become, so they only have to agree between peers.
struct MpLobbyFaction {
    PlayerId player{};
    FactionId faction_id{};
    std::uint32_t flags{};
    std::string name;     // authored faction name; any faction the data declares
    bool playable{};      // Is_Playable: a human may hold it
    bool neutral{};       // Is_Neutral: never gets an AI seat
    // An AI seat on this row runs a native AI controller: a playable faction's Basic_AI on a multiplayer entry, or the
    // entry's AI_Player_Control pair (GCMP-AI-01/03). False for Neutral and for an ambient faction the entry assigns
    // nothing: its seat stays passive, as in the original's multiplayer campaigns, which author no pairs.
    bool ai_controller{};
    // What the campaign authors for this faction: the custom settings' start values while they are off (WGP-70).
    MpLobbyCustomValues authored{};
    friend bool operator==(const MpLobbyFaction&, const MpLobbyFaction&) = default;
};

struct MpLobbyCampaign {
    std::string name;
    // The authored Text_ID and Description_Text keys (#4553); empty when the campaign states none.
    std::string text_id, description_text;
    // The galactic map position of each of the campaign's planets: the staging preview's blips (#4553).
    std::vector<std::pair<math::Fixed, math::Fixed>> planet_points;
    bool supports_custom_settings{};
    // GameConstants AutoResolveVoteDefaultTimeOut in seconds (stock 15): the room's default battle-vote timeout.
    std::int64_t vote_timeout_seconds{};
    // The campaign's own limits for the custom settings (WGP-68/69); a limit the data leaves out has a default (lobby_custom_limits).
    std::optional<std::int64_t> minimum_custom_tech, maximum_custom_tech;
    std::optional<std::int64_t> minimum_custom_credits, maximum_custom_credits;
    std::vector<MpLobbyFaction> factions; // ascending player ID
    // Co-op on a single-player campaign entry (design B2): the entry's authored single-player rules apply and its
    // only playable faction is the Starting_Active_Player, held by every human seat. False for multiplayer entries.
    bool single_player_rules{};
    // The difficulty entry each level (Easy, Normal, Hard) takes in this campaign: the adjustment names the campaign's
    // own AI player types map the level to. An empty name is a level none of them authors. All empty: the campaign states
    // no list (no AI types known), and any authored name is accepted as before.
    std::array<std::string, 3> difficulties;
    // The row's place in the host's list (WGP-66), as authored; the default is the campaign constructor's (WGP-74).
    std::int64_t sort_order{1000};
    friend bool operator==(const MpLobbyCampaign&, const MpLobbyCampaign&) = default;
};

// The limits the custom settings are held to: the authored ones, else the campaign constructor's (WGP-74: credits 0 to 10000,
// tech 1 to 5). A setup takes no negative credits or tech, so an authored negative minimum counts as 0.
struct MpLobbyCustomLimits {
    std::int64_t minimum_credits{0}, maximum_credits{10000}, minimum_tech{1}, maximum_tech{5};
    // Whether any value fits (a mod can author a minimum above the maximum).
    [[nodiscard]] bool usable() const noexcept { return minimum_credits <= maximum_credits && minimum_tech <= maximum_tech; }
    [[nodiscard]] bool admits(const MpLobbyCustomValues& values) const noexcept {
        return values.credits >= minimum_credits && values.credits <= maximum_credits && values.starting_tech >= minimum_tech
            && values.maximum_tech >= values.starting_tech && values.maximum_tech <= maximum_tech;
    }
    // WGP-68/69: credits and starting tech into their limits, maximum tech into starting tech..upper limit. Needs usable limits.
    [[nodiscard]] MpLobbyCustomValues clamp(const MpLobbyCustomValues& values) const noexcept {
        MpLobbyCustomValues out;
        out.credits = std::clamp(values.credits, minimum_credits, maximum_credits);
        out.starting_tech = std::clamp(values.starting_tech, minimum_tech, maximum_tech);
        out.maximum_tech = std::clamp(values.maximum_tech, out.starting_tech, maximum_tech);
        return out;
    }
};
[[nodiscard]] inline MpLobbyCustomLimits lobby_custom_limits(const MpLobbyCampaign& campaign) noexcept {
    MpLobbyCustomLimits out;
    out.minimum_credits = std::max<std::int64_t>(0, campaign.minimum_custom_credits.value_or(out.minimum_credits));
    out.maximum_credits = campaign.maximum_custom_credits.value_or(out.maximum_credits);
    out.minimum_tech = std::max<std::int64_t>(0, campaign.minimum_custom_tech.value_or(out.minimum_tech));
    out.maximum_tech = campaign.maximum_custom_tech.value_or(out.maximum_tech);
    return out;
}

// Whether `difficulty` is one of the campaign's entries (any case, as the AI setup compares); true when it states none.
[[nodiscard]] inline bool lobby_difficulty_offered(const MpLobbyCampaign& campaign, const std::string_view difficulty) noexcept {
    bool any = false;
    for (const auto& entry : campaign.difficulties) {
        if (entry.empty()) continue;
        any = true;
        // ASCII fold: the names are XML identifiers, and a sim header takes no locale function.
        const auto fold = [](const char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c | 0x20) : c; };
        if (entry.size() == difficulty.size() && std::equal(entry.begin(), entry.end(), difficulty.begin(), [&](char a, char b) { return fold(a) == fold(b); }))
            return true;
    }
    return !any;
}
// The level (0 Easy, 1 Normal, 2 Hard) a room difficulty names in this campaign: the position of the entry it equals (any
// ASCII case). A name no entry of the campaign carries has no level here; the caller falls back to its stock caption.
[[nodiscard]] inline std::optional<std::size_t> lobby_difficulty_level(const MpLobbyCampaign& campaign, const std::string_view difficulty) noexcept {
    const auto fold = [](const char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c | 0x20) : c; };
    for (std::size_t level = 0; level < campaign.difficulties.size(); ++level) {
        const auto& entry = campaign.difficulties[level];
        if (!entry.empty() && entry.size() == difficulty.size()
            && std::equal(entry.begin(), entry.end(), difficulty.begin(), [&](char a, char b) { return fold(a) == fold(b); }))
            return level;
    }
    return std::nullopt;
}
// The entry the host's choice of `level` (0 Easy, 1 Normal, 2 Hard) agrees: the campaign's own entry for it, empty when the
// campaign's AI types author none (that level is not offered, as the start would refuse a name no type carries).
[[nodiscard]] inline std::string lobby_difficulty_entry(const MpLobbyCampaign& campaign, const std::size_t level) {
    return level < campaign.difficulties.size() ? campaign.difficulties[level] : std::string{};
}
// The entry a new room starts at: the campaign's Normal entry; when that level has none, the middle one of the entries it
// has (never silently the easiest); `fallback` when it states none.
[[nodiscard]] inline std::string lobby_default_difficulty(const MpLobbyCampaign& campaign, const std::string_view fallback) {
    if (!campaign.difficulties[1].empty()) return campaign.difficulties[1];
    std::array<const std::string*, 3> valid{};
    std::size_t count = 0;
    for (const auto& entry : campaign.difficulties) if (!entry.empty()) valid[count++] = &entry;
    return count == 0 ? std::string(fallback) : *valid[count / 2];
}

} // namespace eawr::sim::galactic
