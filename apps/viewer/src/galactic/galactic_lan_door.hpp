#pragma once

#include "galactic_lan_hud.hpp"
#include "galactic_seat_door.hpp"
#include "notice_text.hpp"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace eawr::viewer::galactic {

// Hot join C5: what the players see when somebody new comes into a running campaign, as pure models (tests read them without Godot).
// Our own addition: the original game has no way into a started match. Presentation only.
struct LanDoorWords {
    std::string asks, played, was_removed, time, accept, refuse;
    std::string asking, connecting, loading, battle, returning, joined, failed;
};
inline constexpr std::array<std::string_view, 13> lan_door_word_keys{
    "TEXT_EAWR_JOIN_ASKS", "TEXT_EAWR_JOIN_PLAYED", "TEXT_EAWR_JOIN_WAS_REMOVED",
    "TEXT_EAWR_JOIN_TIME", "TEXT_EAWR_JOIN_ACCEPT", "TEXT_EAWR_JOIN_REFUSE", "TEXT_EAWR_JOIN_ASKING", "TEXT_EAWR_JOIN_CONNECTING",
    "TEXT_EAWR_JOIN_LOADING", "TEXT_EAWR_JOIN_BATTLE", "TEXT_EAWR_JOIN_RETURNING", "TEXT_EAWR_JOIN_JOINED", "TEXT_EAWR_JOIN_FAILED"};
template <class Text>
[[nodiscard]] inline LanDoorWords lan_door_words(const Text& text) {
    LanDoorWords words;
    std::string* const fields[]{&words.asks, &words.played, &words.was_removed, &words.time, &words.accept,
        &words.refuse, &words.asking, &words.connecting, &words.loading, &words.battle, &words.returning, &words.joined, &words.failed};
    for (std::size_t index = 0; index < lan_door_word_keys.size(); ++index) {
        std::string value = text(lan_door_word_keys[index]);
        *fields[index] = value.empty() ? std::string(lan_door_word_keys[index]) : std::move(value);
    }
    return words;
}

// One seat as the players list shows it: the faction in the map's words and who has or had it. `gone`: nobody plays it now.
// `computer`: the computer's, and `player` is no player's name.
struct LanDoorSeat { sim::SeatId seat{}; std::string faction, player; sim::galactic::PlayerId owner{}; bool gone{}, computer{}; };

// Somebody the host said yes to who is on the way in, and the button that takes this person's yes back.
struct LanDoorWaiting {
    sim::SeatId seat{};
    std::string name, caption;
    friend bool operator==(const LanDoorWaiting&, const LanDoorWaiting&) = default;
};

struct LanDoorDialog {
    bool shown{};
    std::uint32_t number{};  // the request; another number is another dialog
    std::string title, detail, timing;
};

// Why an entry failed, in plain words (net::galactic_seat_refusal_reason).
[[nodiscard]] inline std::string lan_entry_failure_line(const std::string& reason) {
    static constexpr std::pair<std::string_view, std::string_view> lines[]{
        {"unavailable", "the game cannot take a new player now"}, {"wrong_build", "another version of the game"}, {"wrong_content", "other mods or game files"},
        {"seat_taken", "the seat is taken again"}, {"busy", "another player is joining"}, {"no_answer", "a player did not answer in time"},
        {"no_link", "no connection"}, {"link_lost", "the connection was lost"}, {"timed_out", "it took too long"},
        {"cancelled", "cancelled"}, {"entry_refused", "their game could not load this match"}};
    for (const auto& [code, line] : lines) if (reason == code) return std::string(line);
    return "an unknown problem";
}

class LanDoorModel final {
public:
    static constexpr std::uint64_t notice_ms = LanNoticeModel::clock_notice_ms;
    static constexpr std::uint64_t failed_notice_ms = LanNoticeModel::refusal_notice_ms;

    LanDoorWords words;

    // The names of the players in the match now; the persons they replace are remembered for the host's dialog. True when one changed.
    // `factions`: the campaign's, for a person on a faction that no human had before.
    bool take_newcomers(std::vector<LanPlayer>& players, const presentation::godot_backend::GalacticLanView& view, std::span<const LanFaction> factions = {}) {
        bool changed = false;
        for (const auto& person : view.newcomers) {
            const auto at = std::find_if(players.begin(), players.end(), [&](const auto& player) { return player.seat == person.seat; });
            if (at == players.end()) { // a seat the match got for this person
                if (!person.player) continue;
                LanPlayer added{person.peer, person.seat, person.name, {}, {}, person.player};
                for (const auto& faction : factions) if (faction.player == person.player) { added.faction = faction.name; added.departure_control = faction.departure_control; }
                for (auto& other : players) if (other.owner == person.player) { added.faction = other.faction; added.departure_control = other.departure_control = lan_shared_departure; }
                players.push_back(std::move(added)); changed = true;
                continue;
            }
            if (at->player == person.name) continue;
            former_.emplace_back(at->player, person.seat);
            at->player = person.name; changed = true;
        }
        return changed;
    }

    // "<name> wants to play <faction>". The new person chose the faction; the host only says yes or no.
    [[nodiscard]] LanDoorDialog dialog(const std::optional<presentation::godot_backend::GalacticSeatDoor::Request>& request,
        const presentation::godot_backend::GalacticLanView& view, std::span<const LanDoorSeat> seats) {
        for (const auto seat : view.removed_by_host) {
            const auto name = player_of(seats, seat);
            if (!name.empty() && std::find(removed_.begin(), removed_.end(), name) == removed_.end()) removed_.push_back(name);
        }
        LanDoorDialog dialog;
        if (!request || request->answering) return dialog;
        dialog.shown = true; dialog.number = request->number;
        const auto wanted = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.owner == request->faction && !row.faction.empty(); });
        dialog.title = line(words.asks, {request->name, wanted == seats.end() ? "faction " + std::to_string(request->faction) : wanted->faction});
        // A name is no proof, but the host should know what it stood for here.
        for (const auto& row : seats)
            if (!row.computer && row.player == request->name) { dialog.detail = line(words.played, {request->name, row.faction}); break; }
        if (dialog.detail.empty()) for (const auto& [name, seat] : former_) {
            const auto at = std::find_if(seats.begin(), seats.end(), [&, held = seat](const auto& row) { return row.seat == held; });
            if (name == request->name && at != seats.end()) { dialog.detail = line(words.played, {name, at->faction}); break; }
        }
        if (std::find(removed_.begin(), removed_.end(), request->name) != removed_.end())
            dialog.detail += (dialog.detail.empty() ? "" : "\n") + line(words.was_removed, {request->name});
        dialog.timing = line(words.time, {std::to_string((request->remaining_ms + 999) / 1000) + " s"});
        return dialog;
    }

    // Everybody the host said yes to who is not in yet: until then the host may still refuse each of them, also while the match waits for one.
    // `returning_only`: those the match may stand still for.
    [[nodiscard]] std::vector<LanDoorWaiting> waiting(const presentation::godot_backend::GalacticLanView& view, const bool returning_only = false) const {
        std::vector<LanDoorWaiting> people;
        for (const auto& entry : view.entries)
            if (returning_only ? entry.stage == presentation::godot_backend::GalacticLanEntryStage::returning : on_the_way(entry.stage))
                people.push_back({entry.seat, entry.name, words.refuse + " (" + entry.name + ")"});
        return people;
    }

    // The lines for the notice area: how an entry goes (the host) and who joined (everybody).
    [[nodiscard]] std::string notice(const presentation::godot_backend::GalacticLanView& view, const std::uint64_t now_ms) {
        using Stage = presentation::godot_backend::GalacticLanEntryStage;
        std::string text;
        const auto append = [&](const std::string& more) { text += (text.empty() ? "" : "\n") + more; };
        const auto& entry = view.entry;
        if (entry.stage != Stage::failed) failed_since_.reset();
        else if (!failed_since_) failed_since_ = now_ms;
        // Each who is on the way in has a line, because each can be refused; of those whose entry ended only the latest.
        for (const auto& person : view.entries) if (person.seat != entry.seat && on_the_way(person.stage)) append(stage_line(person));
        if (on_the_way(entry.stage)) append(stage_line(entry));
        else if (entry.stage == Stage::failed && now_ms - std::min(now_ms, *failed_since_) < failed_notice_ms)
            append(line(words.failed, {entry.name, lan_entry_failure_line(entry.refusal)}));
        if (view.newcomers_joined != joined_seen_) { joined_seen_ = view.newcomers_joined; joined_since_ = now_ms; }
        if (joined_since_ && !view.newcomers.empty() && now_ms - std::min(now_ms, *joined_since_) < notice_ms)
            append(line(words.joined, {view.newcomers.back().name}));
        return text;
    }
private:
    [[nodiscard]] static bool on_the_way(const presentation::godot_backend::GalacticLanEntryStage stage) {
        using Stage = presentation::godot_backend::GalacticLanEntryStage;
        return stage != Stage::none && stage != Stage::joined && stage != Stage::failed;
    }
    [[nodiscard]] std::string stage_line(const presentation::godot_backend::GalacticLanEntryView& entry) const {
        using Stage = presentation::godot_backend::GalacticLanEntryStage;
        switch (entry.stage) {
        case Stage::asking: case Stage::confirming: return line(words.asking, {entry.name});
        case Stage::connecting: return line(words.connecting, {entry.name});
        case Stage::loading: return line(words.loading, {entry.name});
        case Stage::waiting_battle: return line(words.battle, {entry.name});
        case Stage::returning: return line(words.returning, {entry.name});
        case Stage::none: case Stage::joined: case Stage::failed: break;
        }
        return {};
    }
    [[nodiscard]] static std::string line(const std::string& format, const std::initializer_list<std::string> arguments) {
        return expand_printf_notice(format, std::span<const std::string>(arguments.begin(), arguments.size()));
    }
    [[nodiscard]] static std::string player_of(const std::span<const LanDoorSeat> seats, const sim::SeatId seat) {
        const auto at = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.seat == seat; });
        return at == seats.end() ? std::string{} : at->player;
    }
    std::vector<std::pair<std::string, sim::SeatId>> former_;
    std::vector<std::string> removed_;
    std::uint64_t joined_seen_{};
    std::optional<std::uint64_t> joined_since_, failed_since_;
};
} // namespace eawr::viewer::galactic
