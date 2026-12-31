#pragma once

#include "galactic_lan_hud.hpp"
#include "notice_text.hpp"
#include "eawr/presentation/ui/compact_player_roster.hpp"
#include "eawr/presentation/ui/gc_battle_colours.hpp"
#include "eawr/presentation/ui/roster_groups.hpp"
#include "eawr/presentation/ui/mp_roster.hpp"
#include "eawr/sim/galactic/types.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::viewer::galactic {

// #8803: the roster of a multiplayer galaxy map, who plays which faction in which colour. A project addition: retail has no
// player list on the galaxy map (GREF-03: the multiplayer History chart draws the local faction only; the only name, faction,
// colour and team rows of retail are the lobby's IDC_PLAYER_NAME_n / FACTION_n / COLOR_n / TEAM_n). Presentation only.
//
// Rows come from the admitted match roster (the saved seats, the lobby's names) and the live departures; nothing is read from
// the world, so a fogged fact (planets, credits, fleets) never reaches the list. A faction nobody holds is an AI row.

enum class LanRosterState : std::uint8_t {
    present,    // a human seat in the match
    waiting,    // the shared clock waits for this peer
    left_quit,  // the player left on purpose
    left_lost,  // the connection was lost
    left,       // gone for a reason the match did not record
    ai          // a faction the computer plays
};

struct LanRosterFaction {
    std::string name;
    std::array<std::uint8_t, 3> colour{255, 255, 255};
};

struct LanRosterRow {
    sim::SeatId seat{};
    sim::galactic::PlayerId player{};
    std::string name;     // the lobby name; the word for the computer on an AI row
    std::string faction;  // the faction as the map names it
    std::array<std::uint8_t, 3> colour{255, 255, 255};         // the chip of a row drawn on its own, or of a viewer's-own-side member
    std::array<std::uint8_t, 3> faction_colour{255, 255, 255}; // the faction's own colour: the chip of a grouped faction line
    bool match_colour{};                                       // `colour` is the player's match colour (viewer's own faction only)
    bool human{};
    bool you{};
    bool host{};
    std::uint32_t team{}; // human side; zero means unavailable
    LanRosterState state{LanRosterState::present};
    std::string free_label; // #11147: a departed human's seat, "Seat free - <faction> (last played by <name>)"
    bool removable{};       // #11147: the viewer is the host and may remove whoever last played this free seat
    friend bool operator==(const LanRosterRow&, const LanRosterRow&) = default;
};

[[nodiscard]] inline std::vector<presentation::ui::mp_roster::Row> battle_roster_rows(std::span<const LanRosterRow> rows) {
    namespace roster = presentation::ui::mp_roster;
    std::vector<roster::Row> result;
    result.reserve(rows.size());
    for (const auto& source : rows) {
        roster::Row row;
        row.player = source.player;
        row.seat_id = source.seat.value;
        row.name = source.free_label.empty() ? source.name : source.free_label;
        row.faction = source.faction;
        row.local = source.you;
        row.host = source.host;
        row.ai = source.state == LanRosterState::ai;
        row.colour = source.colour;
        if (source.state == LanRosterState::left || source.state == LanRosterState::left_quit
            || source.state == LanRosterState::left_lost) row.link = roster::Link::departed;
        result.push_back(std::move(row));
    }
    return result;
}

// The words of the list. Each one is a key of the text table (the project's TEXT_EAWR_ROSTER_* keys in the built-in table; a
// mounted language or mod table overrides them): the original's string table has no such words (its lobby rows are lines of the
// lobby dialog). The model holds the keys, the viewer resolves them once; no wording lives in the drawing code.
struct LanRosterWords {
    std::string you, host, waiting, left_quit, left_lost, left, ai, team;
    std::string computer;     // the name of an AI row
    std::string player;       // "Player" + " N": a seat the lobby did not name, a faction the map cannot name
    std::string seat_free, last_played, remove; // #11147: a departed human's seat; `remove` takes the name (%s)
};

inline constexpr std::array<std::string_view, 13> lan_roster_word_keys{
    "TEXT_EAWR_ROSTER_YOU", "TEXT_EAWR_ROSTER_HOST",
    "TEXT_EAWR_ROSTER_WAITING", "TEXT_EAWR_ROSTER_LEFT_QUIT", "TEXT_EAWR_ROSTER_LEFT_LOST", "TEXT_EAWR_ROSTER_LEFT",
    "TEXT_EAWR_ROSTER_AI", "TEXT_EAWR_ROSTER_COMPUTER", "TEXT_EAWR_ROSTER_PLAYER", "TEXT_EAWR_ROSTER_TEAM",
    "TEXT_EAWR_ROSTER_SEAT_FREE", "TEXT_EAWR_ROSTER_LAST_PLAYED", "TEXT_EAWR_ROSTER_REMOVE"};

// `text(key)` returns the table's text for a key (a missing key renders as the key, so a gap shows up in the list).
template <class Text>
[[nodiscard]] inline LanRosterWords lan_roster_words(const Text& text) {
    LanRosterWords words;
    std::string* const fields[]{&words.you, &words.host, &words.waiting, &words.left_quit,
        &words.left_lost, &words.left, &words.ai, &words.computer, &words.player, &words.team, &words.seat_free, &words.last_played, &words.remove};
    for (std::size_t index = 0; index < lan_roster_word_keys.size(); ++index) {
        std::string value = text(lan_roster_word_keys[index]);
        *fields[index] = value.empty() ? std::string(lan_roster_word_keys[index]) : std::move(value);
    }
    return words;
}

// #11147: what a departed human's row says instead of the name: the seat is free, and who had it.
[[nodiscard]] inline std::string lan_roster_free_label(const LanRosterRow& row, const LanRosterWords& words) {
    return words.seat_free + " - " + row.faction + " (" + words.last_played + " " + row.name + ")";
}

// The words of a row's state column ("You, Host", "Waiting", "Left the game", "Lost connection", "AI"). Empty for a plain
// present player: the colour, name and faction already say everything.
[[nodiscard]] inline std::string lan_roster_status_text(const LanRosterRow& row, const LanRosterWords& words) {
    std::string text;
    const auto add = [&](const std::string& part) { text += (text.empty() ? "" : ", "); text += part; };
    if (row.you) add(words.you);
    if (row.host) add(words.host);
    if (row.team != 0) add(words.team + " " + std::to_string(row.team));
    switch (row.state) {
    case LanRosterState::waiting: add(words.waiting); break;
    case LanRosterState::left_quit: add(words.left_quit); break;
    case LanRosterState::left_lost: add(words.left_lost); break;
    case LanRosterState::left: add(words.left); break;
    case LanRosterState::ai: add(words.ai); break;
    case LanRosterState::present: break;
    }
    return text;
}

// A cheap fingerprint of everything the rows are made from (the saved seats, the live departures and waits, the local seat). The
// viewer builds the rows only when it changes; it allocates nothing, so checking it every frame costs a few comparisons.
template <class Seats, class View>
[[nodiscard]] inline std::uint64_t lan_roster_signature(const Seats& seats, const View& view, const sim::SeatId local) noexcept {
    std::uint64_t hash = 1469598103934665603ULL;
    const auto mix = [&hash](const std::uint64_t value) { hash = (hash ^ value) * 1099511628211ULL; };
    for (const auto& seat : seats) {
        mix(seat.seat_id.value); mix(seat.player); mix(static_cast<std::uint64_t>(seat.kind)); mix(seat.lobby_slot);
        mix(seat.active ? 1U : 0U); mix(seat.human_side_id);
    }
    mix(0xA5); for (const auto& id : view.departed) mix(id.value);
    mix(0xA6); for (const auto& id : view.departed_quit) mix(id.value);
    mix(0xA7); for (const auto& id : view.departed_lost) mix(id.value);
    mix(0xA8); for (const auto& peer : view.waiting_for) mix(static_cast<std::uint64_t>(peer));
    mix(0xA9); mix(local.value);
    mix(0xAA); for (const auto& id : view.removed_by_host) mix(id.value);
    mix(0xAB); mix(view.may_remove ? 1U : 0U);
    return hash;
}

// The chip colour of every human who shares its faction with another human: the colour its units wear in a battle, one colour per
// player for the whole match (`gc_match_colours`: every faction of the match counts as an enemy of the away-kit rule, the departed
// seats are out). Every other row keeps its faction's colour. `look_of(player)` is that faction's look (`Color`,
// `No_Colorization_Color`, co-op list); `palette` the lobby palette.
template <class LookOf>
[[nodiscard]] inline std::map<sim::SeatId, std::array<std::uint8_t, 3>> lan_roster_seat_colours(
        std::vector<sim::galactic::Seat> seats, const std::vector<sim::SeatId>& departed, const LookOf& look_of,
        const std::span<const std::array<std::uint8_t, 3>> palette) {
    using Look = presentation::ui::GcSideLook;
    std::map<sim::galactic::PlayerId, Look> looks;
    for (auto& seat : seats) {
        if (std::find(departed.begin(), departed.end(), seat.seat_id) != departed.end()) seat.active = false;
        if (seat.player != 0 && !looks.contains(seat.player))
            if (const std::optional<Look> look = look_of(seat.player)) looks.emplace(seat.player, *look);
    }
    return presentation::ui::gc_match_colours(seats, looks, palette);
}

// One row per human seat (a co-op faction lists each of its humans) in lobby order, then one row per AI seat, skipping the
// neutral player and system (script) seats. `faction_of` names a faction and its colour (the owner colour the map draws its
// planets in); an unknown player gets "Player N" and white. `seat_colours` replaces the faction colour of the seats in it (the
// chips of a side shared by several humans, `lan_roster_seat_colours`).
template <class FactionOf>
[[nodiscard]] inline std::vector<LanRosterRow> lan_roster_rows(const std::span<const sim::galactic::Seat> seats,
        const std::span<const LanPlayer> players, const presentation::godot_backend::GalacticLanView& view,
        const sim::SeatId local, const FactionOf& faction_of, const LanRosterWords& words,
        const std::map<sim::SeatId, std::array<std::uint8_t, 3>>& seat_colours = {}) {
    using sim::SeatKind;
    std::vector<const sim::galactic::Seat*> humans, computers;
    for (const auto& seat : seats) {
        if (seat.player == 0) continue;
        if (seat.kind == SeatKind::human) humans.push_back(&seat);
        else if (seat.kind == SeatKind::ai) {
            // The computer's seat rests while a human plays its faction (hot join A4, or a loaded save): it is no player then.
            const bool taken_over = !seat.active && std::any_of(seats.begin(), seats.end(), [&](const auto& other) {
                return other.kind == SeatKind::human && other.active && other.player == seat.player; });
            if (!taken_over) computers.push_back(&seat);
        }
    }
    std::sort(humans.begin(), humans.end(), [](const auto* a, const auto* b) {
        return a->lobby_slot != b->lobby_slot ? a->lobby_slot < b->lobby_slot : a->seat_id < b->seat_id;
    });
    std::sort(computers.begin(), computers.end(), [](const auto* a, const auto* b) { return a->seat_id < b->seat_id; });
    const auto listed = [](const std::vector<sim::SeatId>& seats_, const sim::SeatId seat) {
        return std::find(seats_.begin(), seats_.end(), seat) != seats_.end();
    };
    std::vector<LanRosterRow> rows;
    const auto fill = [&](LanRosterRow& row, const sim::galactic::Seat& seat) {
        row.seat = seat.seat_id; row.player = seat.player;
        row.team = seat.human_side_id;
        const std::optional<LanRosterFaction> faction = faction_of(seat.player);
        row.faction = faction ? faction->name : words.player + " " + std::to_string(seat.player);
        if (faction) row.colour = faction->colour;
        row.faction_colour = row.colour;
        const auto viewer = std::find_if(seats.begin(), seats.end(), [&](const auto& entry) { return entry.seat_id == local; });
        if (viewer != seats.end() && viewer->player == seat.player)
            if (const auto own = seat_colours.find(seat.seat_id); own != seat_colours.end()) {
                row.colour = own->second;
                row.match_colour = true;
            }
    };
    for (const auto* seat : humans) {
        LanRosterRow row;
        fill(row, *seat);
        row.human = true;
        const auto at = std::find_if(players.begin(), players.end(), [&](const auto& p) { return p.seat == seat->seat_id; });
        row.name = at != players.end() && !at->player.empty() ? at->player : words.player + " " + std::to_string(seat->seat_id.value);
        row.you = seat->seat_id == local;
        row.host = at != players.end() && at->peer == 0;
        const bool gone = !seat->active || listed(view.departed, seat->seat_id);
        if (gone) row.free_label = lan_roster_free_label(row, words);
        // #11147: only someone of this match (they have a connection to deny), and only once.
        row.removable = gone && view.may_remove && at != players.end() && at->peer != 0
            && !listed(view.removed_by_host, seat->seat_id);
        if (gone) row.state = listed(view.departed_quit, seat->seat_id) ? LanRosterState::left_quit
            : listed(view.departed_lost, seat->seat_id) ? LanRosterState::left_lost : LanRosterState::left;
        else if (at != players.end() && std::find(view.waiting_for.begin(), view.waiting_for.end(), at->peer) != view.waiting_for.end())
            row.state = LanRosterState::waiting;
        rows.push_back(std::move(row));
    }
    for (const auto* seat : computers) {
        LanRosterRow row;
        fill(row, *seat);
        row.name = words.computer;
        row.state = LanRosterState::ai;
        rows.push_back(std::move(row));
    }
    return rows;
}

// The lines the list draws (owner 12-03): the rows grouped by faction (`presentation::ui::roster_group_lines`, keyed by the faction's
// player): a faction held by several rows is one faction line (name and chip once) with its players listed under it by name.
[[nodiscard]] inline std::vector<presentation::ui::RosterLine> lan_roster_lines(const std::vector<LanRosterRow>& rows) {
    std::vector<sim::galactic::PlayerId> keys;
    keys.reserve(rows.size());
    for (const auto& row : rows) keys.push_back(row.player);
    return presentation::ui::roster_group_lines(keys);
}

// What the board draws for those lines: the shared player-list board takes one `CompactPlayerRow` per line (icon | name |
// faction | state). A faction line is the faction's icon, colour chip and name once (its name runs on through the faction
// column, and it is dimmed once every one of its players is gone); a grouped player is its name, indented, and its state tags;
// a lone row is icon, chip, name, faction and state. The chip rule is GLR-09: a grouped player shows a colour only for the
// viewer's own faction, whose match colours differ.
[[nodiscard]] inline std::vector<presentation::ui::CompactPlayerRow> lan_roster_board_rows(
        const std::vector<LanRosterRow>& rows, const LanRosterWords& words) {
    using Kind = presentation::ui::RosterLineKind;
    const auto is_gone = [](const LanRosterRow& row) {
        return row.state == LanRosterState::left || row.state == LanRosterState::left_quit || row.state == LanRosterState::left_lost;
    };
    const auto lines = lan_roster_lines(rows);
    std::vector<presentation::ui::CompactPlayerRow> result;
    result.reserve(lines.size());
    for (std::size_t at = 0; at < lines.size(); ++at) {
        const auto& line = lines[at];
        const auto& row = rows[line.row];
        presentation::ui::CompactPlayerRow entry;
        entry.player = static_cast<std::int64_t>(row.player);
        entry.has_team = row.team != 0;
        entry.dimmed = is_gone(row);
        if (line.kind == Kind::header) {
            entry.dimmed = true;
            for (std::size_t member = 1; member <= line.count; ++member) entry.dimmed = entry.dimmed && is_gone(rows[lines[at + member].row]);
            entry.colour = row.faction_colour;
            entry.faction_icon = row.faction;
            entry.columns[1] = row.faction;
            entry.wide = true;
        } else {
            if (line.kind == Kind::member) entry.indented = true;
            else entry.faction_icon = row.faction;
            if (line.kind != Kind::member || row.match_colour) entry.colour = row.colour;
            // #11147: a free seat's words take the name and faction columns (the faction is part of them).
            entry.columns[1] = row.free_label.empty() ? row.name : row.free_label;
            entry.wide = !row.free_label.empty();
            if (line.kind == Kind::single && row.free_label.empty()) entry.columns[2] = row.faction;
            entry.columns[3] = lan_roster_status_text(row, words);
            if (row.removable) {
                entry.action = expand_printf_notice(words.remove, std::span<const std::string>(&row.name, 1));
                entry.action_id = static_cast<std::int64_t>(row.seat.value);
            }
        }
        result.push_back(std::move(entry));
    }
    return result;
}

// The capture fixture of the list (`--eawr-galactic-roster-fixture N`, N = 1..8): made-up players for the eye sheet of the full
// roster (long names, every state). Never a session fact; the real list reads the match roster only.
[[nodiscard]] inline std::vector<LanRosterRow> lan_roster_fixture_rows(const std::size_t count, const LanRosterWords& words) {
    struct Sample { const char* name; const char* faction; std::array<std::uint8_t, 3> colour; LanRosterState state; bool you, host; };
    static const Sample samples[8]{
        {"Commander Whitaker", "Empire", {200, 40, 40}, LanRosterState::present, true, true},
        {"Admiral Bridgewater-Longname-The-Third", "Rebel", {60, 120, 220}, LanRosterState::present, false, false},
        {"Guest Pilot", "Underworld", {200, 160, 40}, LanRosterState::waiting, false, false},
        {"Quitter", "Empire", {230, 120, 40}, LanRosterState::left_quit, false, false},
        {"Dropped Link", "Rebel", {40, 180, 120}, LanRosterState::left_lost, false, false},
        {"Computer", "Hutt Cartel With A Long Name", {150, 70, 200}, LanRosterState::ai, false, false},
        {"Computer", "Pirates", {120, 120, 120}, LanRosterState::ai, false, false},
        {"R\303\251sistance Fighter Number Eight", "Rebel", {40, 200, 220}, LanRosterState::present, false, false}};
    std::vector<LanRosterRow> rows;
    for (std::size_t index = 0; index < std::min<std::size_t>(count, 8); ++index) {
        LanRosterRow row;
        row.seat = sim::SeatId{static_cast<std::uint32_t>(index + 1)};
        row.player = static_cast<sim::galactic::PlayerId>(index + 2);
        row.name = samples[index].state == LanRosterState::ai ? words.computer : samples[index].name; row.faction = samples[index].faction; row.colour = samples[index].colour;
        row.faction_colour = row.colour;
        row.state = samples[index].state; row.you = samples[index].you; row.host = samples[index].host;
        row.human = row.state != LanRosterState::ai;
        if (row.human) row.team = static_cast<std::uint32_t>(index % 2 + 1);
        if (row.state == LanRosterState::left_quit || row.state == LanRosterState::left_lost)
            row.free_label = lan_roster_free_label(row, words);
        rows.push_back(std::move(row));
    }
    return rows;
}

// The named capture fixtures of the grouped list (`--eawr-galactic-roster-fixture-set NAME`), for the eye sheets of co-op
// grouping. `coop`: the owner's K1203 list (two Rebel humans listed around an Empire human, and an AI faction). `three`: three
// factions with several humans each, the viewer's own faction with match colours, one waiting, one gone. Never a session fact.
[[nodiscard]] inline std::vector<LanRosterRow> lan_roster_fixture_set_rows(const std::string_view set, const LanRosterWords& words) {
    using Rgb = std::array<std::uint8_t, 3>;
    struct Sample { const char* name; const char* faction; sim::galactic::PlayerId player; Rgb colour; LanRosterState state; bool you, host, own; };
    const Rgb empire{20, 130, 255}, rebel{200, 40, 40}, underworld{250, 200, 20}, hutt{150, 70, 200};
    std::vector<Sample> samples;
    if (set == "coop") {
        samples = {{"Fordo #2", "Rebel", 3, rebel, LanRosterState::present, false, true, false},
            {"Fordo #3", "Empire", 2, empire, LanRosterState::present, true, false, false},
            {"Fordo", "Rebel", 3, rebel, LanRosterState::present, false, false, false},
            {"Computer", "Underworld", 4, underworld, LanRosterState::ai, false, false, false}};
    } else if (set == "three") {
        samples = {{"Commander Whitaker", "Empire", 2, {200, 215, 235}, LanRosterState::present, true, true, true},
            {"Admiral Bridgewater-Longname-The-Third", "Empire", 2, {255, 120, 60}, LanRosterState::present, false, false, true},
            {"Guest Pilot", "Rebel", 3, rebel, LanRosterState::waiting, false, false, false},
            {"Quitter", "Rebel", 3, rebel, LanRosterState::left_quit, false, false, false},
            {"Dropped Link", "Rebel", 3, rebel, LanRosterState::left_lost, false, false, false},
            {"Wheeler Dealer", "Underworld", 4, underworld, LanRosterState::present, false, false, false},
            {"Computer", "Hutt Cartel", 5, hutt, LanRosterState::ai, false, false, false}};
    }
    std::vector<LanRosterRow> rows;
    std::uint32_t seat = 0;
    for (const auto& sample : samples) {
        LanRosterRow row;
        row.seat = sim::SeatId{++seat}; row.player = sample.player;
        row.name = sample.state == LanRosterState::ai ? words.computer : sample.name;
        row.faction = sample.faction; row.colour = sample.colour; row.state = sample.state;
        row.faction_colour = sample.own ? Rgb{20, 130, 255} : sample.colour; row.match_colour = sample.own;
        row.you = sample.you; row.host = sample.host; row.human = sample.state != LanRosterState::ai;
        if (row.human) row.team = sample.player;
        if (row.state == LanRosterState::left_quit || row.state == LanRosterState::left_lost)
            row.free_label = lan_roster_free_label(row, words);
        rows.push_back(std::move(row));
    }
    return rows;
}

// A name that does not fit its column: cut at a code point boundary and ended with three dots. `limit` counts code points.
[[nodiscard]] inline std::string lan_roster_clip(const std::string& text, const std::size_t limit) {
    std::vector<std::size_t> starts;
    for (std::size_t at = 0; at < text.size(); ++at)
        if ((static_cast<unsigned char>(text[at]) & 0xC0U) != 0x80U) starts.push_back(at);
    if (starts.size() <= limit) return text;
    const std::size_t keep = limit > 3 ? limit - 3 : 0;
    return text.substr(0, starts[keep]) + "...";
}

} // namespace eawr::viewer::galactic
