#include "eawr/campaign/mp_lobby_catalog.hpp"
#include "eawr/data/retail_values.hpp"

#include <algorithm>
#include <iterator>
#include <set>
#include <string>

namespace eawr::campaign {
namespace {
std::string upper(std::string_view value) {
    std::string out(value);
    for (auto& c : out) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
}
void name_all(std::set<std::string>& names, const std::vector<data::galactic::FactionNumber>& rows) {
    for (const auto& row : rows) names.insert(upper(row.faction));
}
void name_all(std::set<std::string>& names, const std::vector<data::galactic::FactionName>& rows) {
    for (const auto& row : rows) names.insert(upper(row.faction));
}
void name_all(std::set<std::string>& names, const std::vector<data::galactic::PlacedType>& rows) {
    for (const auto& row : rows) names.insert(upper(row.faction));
}
// Whether a single-player entry's Starting_Active_Player names a faction a player may hold. The test is the faction's
// own authored flags, so no faction or mod name appears here.
bool playable_starter(const data::galactic::GalacticData& data, const std::string& starter) {
    if (starter.empty()) return false;
    const auto wanted = upper(starter);
    return std::any_of(data.factions.begin(), data.factions.end(), [&](const auto& faction) {
        return upper(faction.name) == wanted && faction.is_playable.value_or(false) && !faction.is_neutral.value_or(false);
    });
}

// The difficulty entry per level (Easy, Normal, Hard) for the AI player types a campaign runs. Start reads the types of
// the AI seats only, finds the chosen entry in one of them, and refuses an entry that those types map to two levels. So:
//  - a faction that is never a player (any faction of a single-player entry but its starter, a multiplayer entry's
//    non-playable factions) always has an AI seat, and runs its AI_Player_Control type; neutral factions have none;
//  - a multiplayer entry's playable factions run the entry's own AI_Player_Control type for them, else their Basic_AI
//    (ai_controller_choice), only when the host leaves them to the AI, which the catalog cannot know: with no always-AI
//    type, an entry must be carried by every such type to be safe;
//  - an entry any of those types maps to two levels is left out.
// Per level the entry most always-AI types share wins, the first seen on a tie. No type known: no list.
std::array<std::string, 3> campaign_difficulties(const data::galactic::GalacticData& data, const data::galactic::Campaign& campaign,
    const std::vector<sim::galactic::MpLobbyFaction>& factions, const bool multiplayer, const LobbyAiLevels& ai_levels) {
    std::array<std::string, 3> out;
    if (!ai_levels) return out;
    std::vector<std::string> certain, maybe;
    const auto add = [](std::vector<std::string>& types, const std::string& type) {
        if (!type.empty() && std::find(types.begin(), types.end(), upper(type)) == types.end()) types.push_back(upper(type));
    };
    for (const auto& faction : factions) {
        if (faction.neutral) continue;
        if (faction.playable) {
            // A single-player entry's starter is the human side; a multiplayer entry's playable row may or may not be.
            if (multiplayer) add(maybe, std::string(ai_controller_choice(data, campaign, CampaignRulesFlavour::multiplayer, faction.name).type));
            continue;
        }
        const auto assigned = std::find_if(campaign.ai_player_control.begin(), campaign.ai_player_control.end(),
            [&](const auto& row) { return upper(row.faction) == upper(faction.name); });
        if (assigned != campaign.ai_player_control.end()) add(certain, assigned->name);
    }
    const auto& voters = certain.empty() ? maybe : certain;
    // Every voter must carry a value that is offered when the voters are the uncertain ones; one is enough otherwise.
    const std::size_t needed = certain.empty() ? maybe.size() : 1U;
    std::vector<std::string> all = certain;
    for (const auto& type : maybe) add(all, type);
    struct Entry { std::string name; std::array<std::size_t, 3> mapped{}, voted{}; };
    std::vector<Entry> entries;
    for (const auto& type : all) {
        const bool votes = std::find(voters.begin(), voters.end(), type) != voters.end();
        const auto levels = ai_levels(type);
        for (std::size_t level = 0; level < 3; ++level) {
            if (levels[level].empty()) continue;
            auto found = std::find_if(entries.begin(), entries.end(), [&](const Entry& entry) { return upper(entry.name) == upper(levels[level]); });
            if (found == entries.end()) { entries.push_back({levels[level], {}, {}}); found = std::prev(entries.end()); }
            ++found->mapped[level];
            if (votes) ++found->voted[level];
        }
    }
    for (std::size_t level = 0; level < 3; ++level) {
        std::size_t best = 0;
        for (const auto& entry : entries) {
            const auto levels_used = std::count_if(entry.mapped.begin(), entry.mapped.end(), [](std::size_t count) { return count != 0; });
            if (needed == 0 || levels_used != 1 || entry.voted[level] < needed || entry.voted[level] <= best) continue;
            best = entry.voted[level];
            out[level] = entry.name;
        }
    }
    return out;
}
} // namespace

namespace {
std::int64_t authored_number(const std::vector<data::galactic::FactionNumber>& rows, const std::string_view faction, const std::int64_t missing) {
    const auto found = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return upper(row.faction) == upper(faction); });
    return found == rows.end() ? missing : found->value;
}
// One campaign entry as a lobby row, without its difficulty list (that needs the playable check first).
sim::galactic::MpLobbyCampaign make_row(const data::galactic::GalacticData& data, const data::galactic::Campaign& campaign,
    const bool multiplayer) {
    std::set<std::string> named;
    name_all(named, campaign.home_locations); name_all(named, campaign.starting_credits);
    name_all(named, campaign.starting_tech_levels); name_all(named, campaign.max_tech_levels);
    name_all(named, campaign.starting_forces); name_all(named, campaign.ai_player_control);
    sim::galactic::MpLobbyCampaign row;
    row.name = campaign.name;
    row.text_id = campaign.text_id;
    row.description_text = campaign.description_text;
    row.sort_order = campaign.sort_order.value_or(row.sort_order); // WGP-74
    for (const auto& planet_name : campaign.planets) {
        const auto* planet = data.planet(planet_name);
        if (planet == nullptr || !planet->galactic_position) continue;
        row.planet_points.emplace_back(planet->galactic_position->x, planet->galactic_position->y);
    }
    row.single_player_rules = !multiplayer;
    if (const auto* vote = data.constant("AutoResolveVoteDefaultTimeOut")) row.vote_timeout_seconds = data::retail::integer_constant(vote->text);
    row.minimum_custom_tech = campaign.minimum_custom_tech;
    row.maximum_custom_tech = campaign.maximum_custom_tech;
    row.minimum_custom_credits = campaign.minimum_custom_credits;
    row.maximum_custom_credits = campaign.maximum_custom_credits;
    // WGP-74: a campaign that leaves the tag out supports them. Limits nothing fits in offer no custom settings, as in the
    // single-player dialog.
    row.supports_custom_settings = campaign.supports_custom_settings.value_or(true) && sim::galactic::lobby_custom_limits(row).usable();
    sim::galactic::PlayerId next{};
    for (const auto& faction : data.factions) {
        const bool neutral = faction.is_neutral.value_or(false);
        if (!neutral && !named.contains(upper(faction.name))) continue;
        ++next;
        // A single-player entry names its human faction; every other faction is an AI seat.
        const bool playable = faction.is_playable.value_or(false) && !neutral
            && (multiplayer || upper(faction.name) == upper(campaign.starting_active_player));
        // The controller an AI seat on this row acquires, as the start selects it; a seat the start refuses still counts.
        const auto choice = ai_controller_choice(data, campaign,
            multiplayer ? CampaignRulesFlavour::multiplayer : CampaignRulesFlavour::single_player, faction.name);
        const bool ai_controller = !choice.type.empty() || !choice.missing.empty();
        // WGS-11/73: the faction's first record, without one credits 0, starting tech 0 and maximum tech 5.
        const auto adjustment = faction.displayed_tech_level_adjustment.value_or(0);
        const sim::galactic::MpLobbyCustomValues authored{authored_number(campaign.starting_credits, faction.name, 0),
            authored_number(campaign.starting_tech_levels, faction.name, 0) + adjustment,
            authored_number(campaign.max_tech_levels, faction.name, 5) + adjustment};
        row.factions.push_back({next, next, 0, faction.name, playable, neutral, ai_controller, authored});
    }
    return row;
}

std::vector<sim::galactic::MpLobbyCampaign> list_campaigns(const data::galactic::GalacticData& data, bool single_player_sets,
    const LobbyAiLevels& ai_levels) {
    std::vector<sim::galactic::MpLobbyCampaign> out;
    for (const auto& campaign : data.campaigns) {
        if (!campaign.is_listed.value_or(true) || campaign.tutorial.value_or(false)) continue;
        const bool multiplayer = campaign.is_multiplayer.value_or(false);
        if (multiplayer == single_player_sets) continue;
        // Co-op on a single-player entry (design D3): story campaigns stay out, and an entry without a human
        // faction has nothing to seat the players on: no starter, or a starter that is not a playable faction.
        if (!multiplayer && (campaign.is_story_campaign.value_or(false) || !playable_starter(data, campaign.starting_active_player))) continue;
        auto row = make_row(data, campaign, multiplayer);
        // The starter must also be one of the entry's own factions, or no row could seat a player.
        if (!multiplayer && std::none_of(row.factions.begin(), row.factions.end(), [](const auto& faction) { return faction.playable; })) continue;
        row.difficulties = campaign_difficulties(data, campaign, row.factions, multiplayer, ai_levels);
        out.push_back(std::move(row));
    }
    return out;
}
} // namespace

std::vector<sim::galactic::MpLobbyCampaign> list_mp_lobby_campaigns(const data::galactic::GalacticData& data, const LobbyAiLevels& ai_levels) {
    return list_campaigns(data, false, ai_levels);
}
std::vector<sim::galactic::MpLobbyCampaign> list_coop_sp_lobby_campaigns(const data::galactic::GalacticData& data, const LobbyAiLevels& ai_levels) {
    return list_campaigns(data, true, ai_levels);
}
std::vector<sim::galactic::MpLobbyCampaign> list_all_lobby_campaigns(const data::galactic::GalacticData& data, const LobbyAiLevels& ai_levels) {
    auto out = list_campaigns(data, false, ai_levels);
    auto coop = list_campaigns(data, true, ai_levels);
    out.insert(out.end(), std::make_move_iterator(coop.begin()), std::make_move_iterator(coop.end()));
    return out;
}

std::string solo_difficulty_entry(const data::galactic::GalacticData& data, const std::string_view campaign,
    const std::string_view level, const LobbyAiLevels& ai_levels) {
    // The staging dialog's three radios; an empty or unknown level is the engine's default level, Normal.
    std::size_t index = 1;
    std::string folded = upper(level);
    if (folded == "EASY") index = 0;
    else if (folded == "HARD") index = 2;
    // CGS-26 fallback: a campaign whose AI types name no entry for the level runs on the stock name of that level.
    static constexpr std::array<const char*, 3> stock{"Easy_Default", "Normal_Default", "Hard_Default"};
    const auto entries = campaign_difficulty_entries(data, campaign, ai_levels);
    return entries[index].empty() ? std::string(stock[index]) : entries[index];
}

std::array<std::string, 3> campaign_difficulty_entries(const data::galactic::GalacticData& data, const std::string_view campaign,
    const LobbyAiLevels& ai_levels) {
    const auto* authored = data.campaign(campaign);
    if (authored == nullptr) return {};
    const auto row = make_row(data, *authored, authored->is_multiplayer.value_or(false));
    return campaign_difficulties(data, *authored, row.factions, authored->is_multiplayer.value_or(false), ai_levels);
}

AiControllerChoice ai_controller_choice(const data::galactic::GalacticData& data, const data::galactic::Campaign& campaign,
    const CampaignRulesFlavour rules, const std::string_view faction_name) {
    const auto* faction = data.faction(faction_name);
    if (!faction) return {{}, "AI faction relations"};
    if (faction->is_neutral.value_or(false)) return {};
    if (rules == CampaignRulesFlavour::multiplayer && faction->is_playable.value_or(false)) {
        // #8289: an AI seat on a playable faction runs the same galactic AI single player gives that faction: the type the
        // entry's AI_Player_Control names for it. The entry's starter row names the human side's type, never an AI's, and a
        // multiplayer entry that authors no row for the faction (stock authors none) falls back to the faction's Basic_AI.
        const auto row = std::find_if(campaign.ai_player_control.begin(), campaign.ai_player_control.end(),
            [&](const auto& candidate) { return upper(candidate.faction) == upper(faction_name); });
        if (row != campaign.ai_player_control.end() && !row->name.empty()
            && upper(campaign.starting_active_player) != upper(faction_name))
            return {row->name, {}};
        if (faction->basic_ai.empty()) return {{}, "multiplayer playable faction Basic_AI"};
        return {faction->basic_ai, {}};
    }
    const auto assignment = std::find_if(campaign.ai_player_control.begin(), campaign.ai_player_control.end(),
        [&](const auto& row) { return upper(row.faction) == upper(faction_name); });
    if (assignment == campaign.ai_player_control.end()) return {};
    return {assignment->name, {}};
}

std::string_view campaign_assigned_ai_type(const data::galactic::Campaign& campaign, const std::string_view faction) {
    std::string_view assigned;
    for (const auto& row : campaign.ai_player_control)
        if (!row.name.empty() && upper(row.faction) == upper(faction)) assigned = row.name;
    return upper(assigned) == "HUMAN" ? std::string_view{} : assigned;
}

CampaignRulesFlavour campaign_rules_flavour(const data::galactic::Campaign& campaign) noexcept {
    return campaign.is_multiplayer.value_or(false) ? CampaignRulesFlavour::multiplayer : CampaignRulesFlavour::single_player;
}

std::string local_start_faction(const data::galactic::GalacticData& data, const data::galactic::Campaign& campaign) {
    const bool multiplayer = campaign.is_multiplayer.value_or(false);
    if (!multiplayer) return campaign.starting_active_player;
    for (const auto& faction : make_row(data, campaign, true).factions)
        if (faction.playable && !faction.neutral) return faction.name;
    return {};
}

const sim::galactic::MpLobbyCampaign* find_mp_lobby_campaign(const std::vector<sim::galactic::MpLobbyCampaign>& campaigns,
    std::string_view name) noexcept {
    const auto wanted = upper(name);
    for (const auto& campaign : campaigns) if (upper(campaign.name) == wanted) return &campaign;
    return nullptr;
}

const sim::galactic::MpLobbyCampaign* first_hostable_lobby_campaign(const std::vector<sim::galactic::MpLobbyCampaign>& campaigns) noexcept {
    for (const auto& campaign : campaigns)
        for (const auto& faction : campaign.factions)
            if (faction.playable && !faction.neutral) return &campaign;
    return nullptr;
}

std::string lobby_campaign_row_title(const sim::galactic::MpLobbyCampaign& campaign, const std::string_view title) {
    std::string out(title);
    if (!campaign.single_player_rules) return out;
    // The faction leads: the list cuts a long caption at its end, and the faction is what tells the rows of one set apart.
    for (const auto& faction : campaign.factions) {
        if (!faction.playable) continue;
        return faction.name + " - " + out;
    }
    return out;
}

void sort_lobby_campaign_rows(std::vector<LobbyCampaignRow>& rows) {
    // The fold is ASCII and to lower case, as the single-player list folds its titles.
    const auto fold = [](const char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    std::stable_sort(rows.begin(), rows.end(), [&](const LobbyCampaignRow& a, const LobbyCampaignRow& b) {
        if (a.campaign->sort_order != b.campaign->sort_order) return a.campaign->sort_order < b.campaign->sort_order;
        return std::lexicographical_compare(a.title.begin(), a.title.end(), b.title.begin(), b.title.end(),
            [&](const char x, const char y) { return fold(x) < fold(y); });
    });
}

MpLobbyCampaignLabels label_mp_lobby_campaign(const sim::galactic::MpLobbyCampaign& campaign, const MpLobbyTextResolver& resolve) {
    MpLobbyCampaignLabels out;
    out.title = campaign.name;
    const auto lookup = [&](const std::string& key) -> std::optional<std::string> {
        if (key.empty()) return std::nullopt;
        auto value = resolve(key);
        if (!value || value->empty()) out.missing.push_back(key);
        return value && !value->empty() ? value : std::nullopt;
    };
    if (auto title = lookup(campaign.text_id)) out.title = std::move(*title);
    if (auto description = lookup(campaign.description_text)) {
        // The text database writes a line break inside a description as the two characters backslash and n.
        for (std::size_t at = 0; (at = description->find("\\n", at)) != std::string::npos; ++at) description->replace(at, 2, "\n");
        out.description = std::move(*description);
    }
    return out;
}

} // namespace eawr::campaign
