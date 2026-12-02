#pragma once

#include "galactic_lan_hud.hpp"
#include "eawr/sim/galactic/types.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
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
    std::array<std::uint8_t, 3> colour{255, 255, 255};
    bool human{};
    bool you{};
    bool host{};
    LanRosterState state{LanRosterState::present};
    friend bool operator==(const LanRosterRow&, const LanRosterRow&) = default;
};

// The words of the list. Each one is a key of the text table (the project's TEXT_EAWR_ROSTER_* keys in the built-in table; a
// mounted language or mod table overrides them): the original's string table has no such words (its lobby rows are lines of the
// lobby dialog). The model holds the keys, the viewer resolves them once; no wording lives in the drawing code.
struct LanRosterWords {
    std::string button;       // the closed button
    std::string button_open;  // the button while the list is open
    std::string you, host, waiting, left_quit, left_lost, left, ai;
    std::string computer;     // the name of an AI row
    std::string player;       // "Player" + " N": a seat the lobby did not name, a faction the map cannot name
};

inline constexpr std::array<std::string_view, 11> lan_roster_word_keys{
    "TEXT_EAWR_ROSTER_BUTTON", "TEXT_EAWR_ROSTER_BUTTON_OPEN", "TEXT_EAWR_ROSTER_YOU", "TEXT_EAWR_ROSTER_HOST",
    "TEXT_EAWR_ROSTER_WAITING", "TEXT_EAWR_ROSTER_LEFT_QUIT", "TEXT_EAWR_ROSTER_LEFT_LOST", "TEXT_EAWR_ROSTER_LEFT",
    "TEXT_EAWR_ROSTER_AI", "TEXT_EAWR_ROSTER_COMPUTER", "TEXT_EAWR_ROSTER_PLAYER"};

// `text(key)` returns the table's text for a key (a missing key renders as the key, so a gap shows up in the list).
template <class Text>
[[nodiscard]] inline LanRosterWords lan_roster_words(const Text& text) {
    LanRosterWords words;
    std::string* const fields[]{&words.button, &words.button_open, &words.you, &words.host, &words.waiting, &words.left_quit,
        &words.left_lost, &words.left, &words.ai, &words.computer, &words.player};
    for (std::size_t index = 0; index < lan_roster_word_keys.size(); ++index) {
        std::string value = text(lan_roster_word_keys[index]);
        *fields[index] = value.empty() ? std::string(lan_roster_word_keys[index]) : std::move(value);
    }
    return words;
}

// The words of a row's state column ("You, Host", "Waiting", "Left the game", "Lost connection", "AI"). Empty for a plain
// present player: the colour, name and faction already say everything.
[[nodiscard]] inline std::string lan_roster_status_text(const LanRosterRow& row, const LanRosterWords& words) {
    std::string text;
    const auto add = [&](const std::string& part) { text += (text.empty() ? "" : ", "); text += part; };
    if (row.you) add(words.you);
    if (row.host) add(words.host);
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
        mix(seat.seat_id.value); mix(seat.player); mix(static_cast<std::uint64_t>(seat.kind)); mix(seat.lobby_slot); mix(seat.active ? 1U : 0U);
    }
    mix(0xA5); for (const auto& id : view.departed) mix(id.value);
    mix(0xA6); for (const auto& id : view.departed_quit) mix(id.value);
    mix(0xA7); for (const auto& id : view.departed_lost) mix(id.value);
    mix(0xA8); for (const auto& peer : view.waiting_for) mix(static_cast<std::uint64_t>(peer));
    mix(0xA9); mix(local.value);
    return hash;
}

// One row per human seat (a co-op faction lists each of its humans) in lobby order, then one row per AI seat, skipping the
// neutral player and system (script) seats. `faction_of` names a faction and its colour (the owner colour the map draws its
// planets in); an unknown player gets "Player N" and white.
template <class FactionOf>
[[nodiscard]] inline std::vector<LanRosterRow> lan_roster_rows(const std::span<const sim::galactic::Seat> seats,
        const std::span<const LanPlayer> players, const presentation::godot_backend::GalacticLanView& view,
        const sim::SeatId local, const FactionOf& faction_of, const LanRosterWords& words) {
    using sim::SeatKind;
    std::vector<const sim::galactic::Seat*> humans, computers;
    for (const auto& seat : seats) {
        if (seat.player == 0) continue;
        if (seat.kind == SeatKind::human) humans.push_back(&seat);
        else if (seat.kind == SeatKind::ai) computers.push_back(&seat);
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
        const std::optional<LanRosterFaction> faction = faction_of(seat.player);
        row.faction = faction ? faction->name : words.player + " " + std::to_string(seat.player);
        if (faction) row.colour = faction->colour;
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
        row.state = samples[index].state; row.you = samples[index].you; row.host = samples[index].host;
        row.human = row.state != LanRosterState::ai;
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
