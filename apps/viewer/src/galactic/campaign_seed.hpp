#pragma once
#include <cstdint>
#include <optional>

namespace eawr::viewer::galactic {

// #10153 (WGS-03/134): the setup seed of a campaign this PC prepares itself. A network match never asks: its host's seed
// travels with the room options.
struct LocalCampaignSeed {
    std::optional<std::uint64_t> saved;     // a restore: the seed in the save's header
    std::optional<std::uint64_t> requested; // --eawr-galactic-seed
    bool all_ai_proof{};                    // --eawr-galactic-all-ai: 1 unless requested
    bool fixed_run{};                       // a capture, proof or fixture run: 0 unless requested
};

// `draw` is called only for a player's new campaign, once.
template <class Draw>
[[nodiscard]] std::uint64_t local_campaign_seed(const LocalCampaignSeed& start, Draw&& draw) {
    if (start.saved) return *start.saved;
    if (start.requested) return *start.requested;
    if (start.all_ai_proof) return 1;
    if (start.fixed_run) return 0;
    return draw();
}

} // namespace eawr::viewer::galactic
