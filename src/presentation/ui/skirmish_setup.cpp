#include "eawr/presentation/ui/skirmish_setup.hpp"
#include "eawr/presentation/ui/layout.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <set>
#include <map>

namespace eawr::presentation::ui {

RcRect staging_status_band(const RcRect& last_name, const RcRect& previous_name,
                          const RcRect& last_team, const std::int32_t footer_top) noexcept {
    // Project spacing in resource units; the loaded rectangles supply every anchor.
    const std::int64_t left = static_cast<std::int64_t>(last_name.x) + 3;
    const std::int64_t top = static_cast<std::int64_t>(last_name.y) * 2 - previous_name.y - 4;
    const std::int64_t right = static_cast<std::int64_t>(last_team.x) + last_team.width - 4;
    const auto bounded = [](const std::int64_t value) {
        return static_cast<std::int32_t>(std::clamp(value,
            static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min()),
            static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max())));
    };
    return {bounded(left), bounded(top), bounded(std::max<std::int64_t>(0, right - left)),
        bounded(std::max<std::int64_t>(0, static_cast<std::int64_t>(footer_top) - top - 6))};
}

namespace {

// The keys are the ones the debug build's string table names for these screens, with the retail
// capture's displayed words (R-SETUP-01): the game-type list, the Open and AI rows, the team word, the
// start checks and the LAN panel's buttons. Values come from the installed text database.
constexpr std::array<SetupTextKey, static_cast<std::size_t>(SetupText::count_)> text_keys{{
    {SetupText::game_type_land, "TEXT_GAME_TYPE_TEAM_LAND"},
    {SetupText::game_type_space, "TEXT_GAME_TYPE_TEAM_SPACE"},
    {SetupText::game_type_land_control, "TEXT_GAME_TYPE_CAPTURE_CONTROL_POINTS"},
    {SetupText::open_player, "TEXT_OPEN_PLAYER"},
    // WSS-14, WSS-36: the AI rows are Easy, Normal and Hard; Normal's caption is the medium one.
    {SetupText::ai_player, "TEXT_AI_MEDIUM_PLAYER_NAME"},
    {SetupText::ai_easy_player, "TEXT_AI_EASY_PLAYER_NAME"},
    {SetupText::ai_hard_player, "TEXT_AI_HARD_PLAYER_NAME"},
    // The local player's own name stands in the first row; this is the fallback when the host gives none.
    {SetupText::host_player, "TEXT_HOST_PREFIX"},
    {SetupText::team_number, "TEXT_MP_TEAM_NUMBER"},
    {SetupText::too_few_players, "TEXT_LAN_HOST_MIN_PLAYERS"},
    {SetupText::too_few_teams, "TEXT_LAN_HOST_NOT_ENOUGH_TEAMS"},
    {SetupText::mixed_factions, "TEXT_LAN_HOST_MISMATCHED_FACTIONS"},
    {SetupText::unavailable, "TEXT_TOOLTIP_GUI_UNAVAILABLE"},
    {SetupText::single_player, "TEXT_BUTTON_SINGLE_PLAYER_GAMES"},
    {SetupText::lan, "TEXT_BUTTON_MULTIPLAYER_LAN"},
    {SetupText::lan_host, "TEXT_BUTTON_HOST_GAME"},
    {SetupText::lan_join, "TEXT_BUTTON_JOIN_GAME"},
    {SetupText::lan_cancel, "TEXT_BUTTON_CANCEL"},
    {SetupText::accept, "TEXT_BUTTON_ACCEPT"},
    {SetupText::start, "TEXT_BUTTON_START_GAME"},
    {SetupText::host_address, "TEXT_HOST_IP"},
}};

constexpr std::array<SetupGameTypeRow, 3> game_types{{
    {SetupGameType::land, SetupText::game_type_land, false},
    {SetupGameType::space, SetupText::game_type_space, true},
    {SetupGameType::land_control, SetupText::game_type_land_control, false},
}};

constexpr std::array<std::string_view, static_cast<std::size_t>(SetupNotice::count_)> notices{{
    "Land battles are not part of this build yet.",
    "Map router port",
    "Opt in to a temporary TCP router mapping for Internet hosting. CGNAT cannot be bypassed.",
    "land battle: no AI yet, every seat is player-controlled",
    "Land battles over the network are not supported yet.",
}};

// WSS-31: all enemy units, then the enemy starbase. The captions are the database's win-condition keys, which
// the debug build forms from the condition's name without its SKIRMISH_ prefix.
constexpr std::array<SetupWinCondition, 2> win_conditions{{
    {"SKIRMISH_ALL_ENEMY_UNITS_DESTROYED", "TEXT_WIN_CONDITION_ALL_ENEMY_UNITS_DESTROYED"},
    {"SKIRMISH_SPACE_ENEMY_STARBASE_DESTROYED", "TEXT_WIN_CONDITION_SPACE_ENEMY_STARBASE_DESTROYED"},
}};

} // namespace

std::span<const SetupTextKey> skirmish_setup_text_keys() noexcept { return text_keys; }

std::string_view skirmish_setup_text_key(const SetupText text) noexcept {
    const auto index = static_cast<std::size_t>(text);
    return index < text_keys.size() ? text_keys[index].key : std::string_view{};
}

std::string setup_team_caption(const std::string_view team_word, const std::uint32_t team_index) {
    std::string caption(team_word);
    if (!caption.empty()) caption += ' ';
    caption += std::to_string(team_index + 1U);
    return caption;
}

std::span<const SetupGameTypeRow> setup_game_types() noexcept { return game_types; }

std::string_view setup_notice(const SetupNotice notice) noexcept {
    const auto index = static_cast<std::size_t>(notice);
    return index < notices.size() ? notices[index] : std::string_view{};
}

namespace {

// The first EAWR-... code in the text: upper-case letters, digits and hyphens, without a trailing hyphen.
std::string first_error_code(const std::string_view text) {
    constexpr std::string_view prefix = "EAWR-";
    for (std::size_t at = text.find(prefix); at != std::string_view::npos; at = text.find(prefix, at + 1)) {
        std::size_t end = at + prefix.size();
        while (end < text.size() && ((text[end] >= 'A' && text[end] <= 'Z') || (text[end] >= '0' && text[end] <= '9') || text[end] == '-')) ++end;
        while (end > at + prefix.size() && text[end - 1] == '-') --end;
        if (end > at + prefix.size()) return std::string(text.substr(at, end - at));
    }
    return {};
}

// The first line with text, trimmed, and cut to what the box can show (never inside a UTF-8 sequence). The box wraps the
// text and grows with it. The limit holds the longest refusal of a saved battle: the stage and code prefixes, the cause
// with both record tags, and both build names (at most 128 characters each).
std::string first_text_line(const std::string_view text) {
    constexpr std::size_t limit = 800;
    std::size_t begin = 0;
    while (begin < text.size()) {
        std::size_t end = text.find('\n', begin);
        if (end == std::string_view::npos) end = text.size();
        auto line = text.substr(begin, end - begin);
        const auto blank = [](const char c) { return c == ' ' || c == '\t' || c == '\r'; };
        while (!line.empty() && blank(line.front())) line.remove_prefix(1);
        while (!line.empty() && blank(line.back())) line.remove_suffix(1);
        if (!line.empty()) {
            if (line.size() <= limit) return std::string(line);
            std::size_t cut = limit;
            while (cut > 0 && (static_cast<unsigned char>(line[cut]) & 0xC0U) == 0x80U) --cut;
            return std::string(line.substr(0, cut)) + "...";
        }
        begin = end + 1;
    }
    return {};
}

} // namespace

SetupStartRefusal setup_start_refusal(const std::string_view reason, const std::string_view headline) {
    SetupStartRefusal refusal;
    refusal.code = first_error_code(reason);
    refusal.first_line = first_text_line(reason);
    if (refusal.first_line.empty()) refusal.first_line = "No reason was reported.";
    refusal.lines[0] = std::string(headline) + (refusal.code.empty() ? std::string{} : " (" + refusal.code + ")");
    refusal.lines[1] = refusal.first_line;
    refusal.lines[2] = "The full error is in the viewer log and the run report.";
    return refusal;
}

std::span<const SetupWinCondition> setup_win_conditions() noexcept { return win_conditions; }

std::optional<std::size_t> setup_win_condition_index(const std::string_view name) noexcept {
    for (std::size_t i = 0; i < win_conditions.size(); ++i) {
        if (win_conditions[i].name == name) return i;
    }
    return std::nullopt;
}

std::int64_t setup_credits_clamp(const SetupCreditsRange range, const std::int64_t value) noexcept {
    if (range.maximum < range.minimum) return range.minimum;
    return std::clamp(value, range.minimum, range.maximum);
}

std::int64_t setup_credits_edit(const SetupCreditsRange range, const double value) noexcept {
    if (range.maximum <= range.minimum || !std::isfinite(value)) return range.minimum;
    // WSS-25: the data loader admits nonnegative fixed-point bounds, so the difference and
    // bucket fit an integer. The bucket size is a debug-build constant, not a stock choice list.
    const auto offset = static_cast<std::int64_t>(std::floor(std::clamp(value,
        static_cast<double>(range.minimum), static_cast<double>(range.maximum))
        - static_cast<double>(range.minimum) + 0.5));
    return range.minimum + ((offset + 999) / 1000) * 1000;
}

double setup_credits_button_step(const SetupCreditsRange range) noexcept {
    if (range.maximum <= range.minimum) return 0.0;
    const auto span = range.maximum - range.minimum;
    return static_cast<double>(span) / static_cast<double>(std::max<std::int64_t>(1, span / 1000));
}

std::string_view setup_preview_faction(const std::span<const SetupRow> occupied,
                                     const std::uint32_t team) noexcept {
    const std::string* faction = nullptr;
    for (const auto& row : occupied) {
        if (row.team != team) continue;
        if (!faction) faction = &row.faction;
        else if (*faction != row.faction) return {};
    }
    return faction ? std::string_view(*faction) : std::string_view{};
}

PreviewFraction setup_preview_position(const bool corner_origin, const float x, const float y,
                                       const float width, const float height) noexcept {
    const float origin = corner_origin ? 0.0F : 0.5F;
    const auto place = [](const float fraction) { return 0.05F + 0.9F * std::clamp(fraction, 0.0F, 1.0F); };
    return {place(origin + x / width), place(1.0F - (origin + y / height))};
}

SetupBlocker setup_blocker(const std::span<const SetupRow> occupied) {
    if (occupied.size() < 2U) return SetupBlocker::too_few_players;
    std::map<std::uint32_t, std::set<std::string>> factions;
    for (const auto& row : occupied) factions[row.team].insert(row.faction);
    if (factions.size() < 2U) return SetupBlocker::too_few_teams;
    const bool mixed = std::any_of(factions.begin(), factions.end(),
        [](const auto& team) { return team.second.size() > 1U; });
    return mixed ? SetupBlocker::mixed_factions : SetupBlocker::none;
}

std::optional<SetupText> setup_blocker_text(const SetupBlocker blocker) noexcept {
    switch (blocker) {
    case SetupBlocker::too_few_players: return SetupText::too_few_players;
    case SetupBlocker::too_few_teams: return SetupText::too_few_teams;
    case SetupBlocker::mixed_factions: return SetupText::mixed_factions;
    default: return std::nullopt;
    }
}

} // namespace eawr::presentation::ui
