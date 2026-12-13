#include "eawr/campaign/campaign_switch.hpp"

#include "eawr/sim/galactic/story_order.hpp"

#include <charconv>
#include <cstdint>
#include <limits>
#include <utility>

namespace eawr::campaign {
namespace {
std::string upper(std::string_view value) {
    std::string out(value);
    for (auto& c : out) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
}
// Retail uses the integer prefix of each nonempty reward parameter; a string with no digits reads zero.
// Overflow is refused here until the platform conversion's overflow behavior is verified.
std::optional<std::int32_t> integer(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\n'
            || text.front() == '\r' || text.front() == '\f' || text.front() == '\v')) text.remove_prefix(1);
    if (!text.empty() && text.front() == '+') {
        text.remove_prefix(1);
        if (!text.empty() && (text.front() == '-' || text.front() == '+')) return 0;
    }
    if (text.empty()) return 0;
    std::int32_t value{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec == std::errc::result_out_of_range) return std::nullopt;
    return parsed.ec == std::errc::invalid_argument ? std::optional<std::int32_t>{0} : value;
}
core::Result<CampaignSwitchTarget> refused(std::string reason) {
    core::Diagnostic error;
    error.code = std::string(campaign_switch_warning_code);
    error.severity = core::Severity::warning;
    error.message = std::move(reason);
    return core::Result<CampaignSwitchTarget>::failure(std::move(error));
}
} // namespace

std::string campaign_switch_warning(const std::string_view reason) {
    return std::string(campaign_switch_warning_code) + " [warning]: LOAD_CAMPAIGN refused: " + std::string(reason);
}

core::Result<CampaignSwitchTarget> resolve_campaign_switch(const data::galactic::GalacticData& data,
    const CampaignSwitchRequest& request) {
    if (request.campaign.empty()) return refused("the reward names no campaign (Reward_Param1)");
    if (request.side.empty()) return refused("the reward names no faction index (Reward_Param2)");
    const auto* entry = data.campaign(request.campaign);
    if (entry == nullptr) return refused("unknown campaign " + request.campaign);
    if (entry->campaign_set.empty()) return refused("campaign " + entry->name + " has no campaign set");
    const auto index = integer(request.side);
    if (!index || *index < 0 || static_cast<std::uint64_t>(*index) >= data.factions.size())
        return refused("side " + request.side + " is not a faction index of this game's faction table");
    const auto* faction = &data.factions[static_cast<std::size_t>(*index)];
    const auto set_key = sim::galactic::story::name_key(entry->campaign_set);
    const data::galactic::Campaign* selected = nullptr;
    auto selected_key = std::numeric_limits<std::uint32_t>::max();
    for (const auto& candidate : data.campaigns) {
        if (sim::galactic::story::name_key(candidate.campaign_set) != set_key
            || data.faction(candidate.starting_active_player) != faction) continue;
        const auto key = sim::galactic::story::name_key(upper(candidate.name));
        if (!selected || key < selected_key) { selected = &candidate; selected_key = key; }
    }
    if (!selected) return refused("campaign set " + entry->campaign_set + " has no entry for side " + faction->name);

    CampaignSwitchTarget target;
    target.campaign = selected->name;
    target.faction = faction->name;
    // Absent or out-of-range values leave the newly started campaign at Normal.
    target.difficulty = "normal";
    if (const auto level = request.difficulty.empty() ? std::nullopt : integer(request.difficulty)) {
        if (*level == 0) target.difficulty = "easy";
        else if (*level == 2) target.difficulty = "hard";
    }
    if (const auto tech = request.tech.empty() ? std::nullopt : integer(request.tech); tech && *tech >= 0 && *tech <= 5)
        target.tech = *tech;
    return core::Result<CampaignSwitchTarget>::success(std::move(target));
}

} // namespace eawr::campaign
