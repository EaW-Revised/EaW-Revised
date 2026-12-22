#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <cstdint>
#include <optional>

namespace eawr::presentation::ui {

enum class PlayerRosterView : std::uint8_t { hidden, full, compact };

// MPR-01: a skirmish battle has the debug build's three states (hidden, full list, compact list). MPR-07: a campaign battle has no
// retail list (owner addition), so it has the compact list only: one press shows it, the next hides it.
[[nodiscard]] inline PlayerRosterView advance_player_roster(PlayerRosterView view, std::uint64_t presses, const bool compact_only) {
    presses %= compact_only ? 2 : 3;
    while (presses > 0) {
        --presses;
        switch (view) {
        case PlayerRosterView::hidden: view = compact_only ? PlayerRosterView::compact : PlayerRosterView::full; break;
        case PlayerRosterView::full: view = compact_only ? PlayerRosterView::hidden : PlayerRosterView::compact; break;
        case PlayerRosterView::compact: view = PlayerRosterView::hidden; break;
        }
    }
    return view;
}

[[nodiscard]] inline bool player_roster_available(bool skirmish_match, bool campaign_match, bool skin) {
    return skin && (skirmish_match || campaign_match);
}

// Text in the common player-list columns, after the mode has resolved its own names and status.
struct CompactPlayerRow {
    std::array<std::string, 5> columns;
    std::string faction_icon;
    std::optional<std::array<std::uint8_t, 3>> colour;
    bool dimmed{};
    bool indented{};          // a player listed under a faction line: its name column starts one step in
    bool wide{};              // the name column's text may run on through the faction column (a faction line)
    std::int64_t player{};    // the player id the line stands for (a test hook; zero when none)
    bool has_team{};
    std::string action;       // a button on the line with this caption (empty: none); `action_id` comes back when pressed
    std::int64_t action_id{};
    friend bool operator==(const CompactPlayerRow&, const CompactPlayerRow&) = default;
};

template <class Measure>
[[nodiscard]] std::array<float, 5> compact_player_widths(std::span<const CompactPlayerRow> rows, const Measure& measure) {
    std::array<float, 5> widths{};
    for (const auto& row : rows)
        for (std::size_t column = 0; column < widths.size(); ++column)
            if (!row.columns[column].empty())
                widths[column] = std::max(widths[column], static_cast<float>(measure(row.columns[column])));
    return widths;
}

} // namespace eawr::presentation::ui
