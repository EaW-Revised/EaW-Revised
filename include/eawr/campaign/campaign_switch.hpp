#pragma once

#include "eawr/core/result.hpp"
#include "eawr/data/galactic/galactic_data.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// The LOAD_CAMPAIGN story reward (WST-44, WST-95): a plot asks the host to end the running campaign and start another.
// The simulation never restarts itself. The reward only records a CampaignSwitchRequest in the step's output; the host
// acts on it between ticks by tearing the session down and starting the named campaign through the same path the setup
// screen uses (the solo start: the campaign entry, the human side the entry seats, the difficulty entry of the level).
namespace eawr::campaign {

// The warning code a refused reward (or a refused target) is published under.
inline constexpr std::string_view campaign_switch_warning_code = "EAWR-SCRIPT-0217";

// The reward's parameters as authored or set by a plot script, first token of each slot, trimmed; empty = absent.
//   Reward_Param1 the campaign entry, Reward_Param2 the faction-table index, Reward_Param3 the difficulty
//   (0 easy, 1 normal, 2 hard), Reward_Param4 the starting tech level (0..5). The values are not checked
//   against campaign data when the reward fires; the viewer currently records tech without applying it.
struct CampaignSwitchRequest {
    std::string campaign, side, difficulty, tech;
    std::uint64_t tick{}; // the completed tick of the step that recorded it
    friend bool operator==(const CampaignSwitchRequest&, const CampaignSwitchRequest&) = default;
};

// A request resolved against the campaign data, ready for the one start path.
struct CampaignSwitchTarget {
    std::string campaign;   // the entry's authored name
    std::string faction;    // the faction the entry seats the human player on, by the data's name
    std::string difficulty; // "easy", "normal" or "hard": the staging dialog's level of the start path
    std::optional<std::int64_t> tech;
    friend bool operator==(const CampaignSwitchTarget&, const CampaignSwitchTarget&) = default;
};

// The reward names an existing campaign and a faction-table index. Resolve the entry in that campaign's set whose
// starting player is the indexed faction; a missing set or matching entry is refused. Empty or out-of-range difficulty
// stays Normal and an empty or out-of-range tech is not applied. Nonempty numeric inputs use their integer prefix.
[[nodiscard]] core::Result<CampaignSwitchTarget> resolve_campaign_switch(
    const data::galactic::GalacticData& data, const CampaignSwitchRequest& request);

// The published text of a refused switch: "EAWR-SCRIPT-0217 [warning]: LOAD_CAMPAIGN refused: <reason>".
[[nodiscard]] std::string campaign_switch_warning(std::string_view reason);

} // namespace eawr::campaign
