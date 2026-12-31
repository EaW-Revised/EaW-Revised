#pragma once

#include "galactic_lan_hud.hpp"
#include "notice_text.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace eawr::viewer::galactic {

// #11147: the disconnect dialog as a pure model, so tests read it without Godot. Retail's popup opens once the match has stood
// still for more than 3000 ms and a waited player is known (WGUI-154), its buttons work from 3000 ms after it opened (WGUI-156),
// and each remote player's bar is 1 - age / 15000 of the time since they were last heard (WGUI-155). Keeping the seat open, the
// 60 s countdown and the dropped wording are our own (owner 12-21). Presentation only.
// The words of the network dialogs, one text-table key each (project TEXT_EAWR_NET_* keys in the built-in table; a language or mod
// text table overrides them). `%s` stands for a name or a time.
struct LanDisconnectWords {
    std::string waiting_for, lost_connection, not_responding, time_waited, game_continues, keeping_open;
    std::string keep_open, quit, chat, you_lost, rejoin, player;
    std::string kick, kick_named, removing, removed, you_removed, continue_alone;
};

inline constexpr std::array<std::string_view, 18> lan_disconnect_word_keys{
    "TEXT_EAWR_NET_WAITING_FOR", "TEXT_EAWR_NET_LOST_CONNECTION", "TEXT_EAWR_NET_NOT_RESPONDING", "TEXT_EAWR_NET_TIME_WAITED",
    "TEXT_EAWR_NET_GAME_CONTINUES", "TEXT_EAWR_NET_KEEPING_OPEN", "TEXT_EAWR_NET_KEEP_OPEN", "TEXT_EAWR_NET_QUIT",
    "TEXT_EAWR_NET_CHAT", "TEXT_EAWR_NET_YOU_LOST", "TEXT_EAWR_NET_REJOIN", "TEXT_EAWR_ROSTER_PLAYER", "TEXT_EAWR_NET_KICK",
    "TEXT_EAWR_NET_KICK_NAMED", "TEXT_EAWR_NET_REMOVING", "TEXT_EAWR_NET_REMOVED", "TEXT_EAWR_NET_YOU_REMOVED",
    "TEXT_EAWR_NET_CONTINUE_ALONE"};

// `text(key)` returns the table's text for a key (a missing key renders as the key, so a gap shows up in the dialog).
template <class Text>
[[nodiscard]] inline LanDisconnectWords lan_disconnect_words(const Text& text) {
    LanDisconnectWords words;
    std::string* const fields[]{&words.waiting_for, &words.lost_connection, &words.not_responding, &words.time_waited,
        &words.game_continues, &words.keeping_open, &words.keep_open, &words.quit, &words.chat, &words.you_lost,
        &words.rejoin, &words.player, &words.kick, &words.kick_named, &words.removing, &words.removed, &words.you_removed,
        &words.continue_alone};
    for (std::size_t index = 0; index < lan_disconnect_word_keys.size(); ++index) {
        std::string value = text(lan_disconnect_word_keys[index]);
        *fields[index] = value.empty() ? std::string(lan_disconnect_word_keys[index]) : std::move(value);
    }
    return words;
}

struct LanDisconnectRow {
    std::string name;
    double bar{1.0};  // 1 = just heard, 0 = silent for 15 s or more
    bool waited{};    // the match waits for this player
    friend bool operator==(const LanDisconnectRow&, const LanDisconnectRow&) = default;
};

struct LanDisconnectDialog {
    bool shown{};
    std::string title;     // "Waiting for <name>"
    std::string detail;    // one line per dropped player: who, what and how long ago
    std::string timing;    // the time waited
    std::string countdown; // "Game continues in N s", or that the others are agreeing
    std::vector<LanDisconnectRow> players;
    bool keep_open_shown{}, keep_open_enabled{}, quit_enabled{};
    std::optional<net::PeerIndex> kick_peer; // the host's Kick: whom it removes (no value: no button)
    std::string kick_caption;                // "Kick", or "Kick <name>" while more than one player is waited for
    bool kick_enabled{};
};

// A player the match stands still for and who will not answer: no link to them, or silent for so long that they count as dropped.
[[nodiscard]] inline bool lan_player_missing(const presentation::godot_backend::GalacticLanPeerWait& peer) {
    return peer.lost || (peer.waited && peer.silent_ms >= presentation::godot_backend::galactic_lan_silent_ms);
}
// The same for the running match (the facts of an ended one are its last and say nothing any more).
[[nodiscard]] inline bool lan_player_missing(const presentation::godot_backend::GalacticLanView& view) {
    return view.phase != presentation::godot_backend::GalacticLanPhase::ended
        && std::any_of(view.disconnect.peers.begin(), view.disconnect.peers.end(), [](const auto& peer) { return lan_player_missing(peer); });
}

class LanDisconnectModel {
public:
    static constexpr std::uint64_t popup_ms = 3000;   // WGUI-154: strictly more
    static constexpr std::uint64_t buttons_ms = 3000; // WGUI-156: strictly more, from the dialog's opening
    static constexpr std::uint64_t bar_ms = 15'000;   // WGUI-155

    [[nodiscard]] LanDisconnectDialog update(const presentation::godot_backend::GalacticLanView& view,
        std::span<const LanPlayer> players, const LanDisconnectWords& words, const std::uint64_t now_ms) {
        using presentation::godot_backend::GalacticLanPhase;
        using presentation::godot_backend::GalacticLanRejoinStage;
        LanDisconnectDialog dialog;
        const auto& facts = view.disconnect;
        const bool waited = std::any_of(facts.peers.begin(), facts.peers.end(), [](const auto& peer) { return peer.waited || peer.lost; });
        // A player who lost their own connection has their own screen (lan_rejoin_screen).
        if (view.phase == GalacticLanPhase::ended || view.rejoin.offered || view.rejoin.can_continue_alone
            || view.rejoin.stage != GalacticLanRejoinStage::none
            || facts.waited_ms <= popup_ms || !waited) {
            opened_ms_.reset();
            return dialog;
        }
        if (!opened_ms_) opened_ms_ = now_ms;
        const bool buttons = now_ms > *opened_ms_ + buttons_ms;
        const auto name_of = [&](const net::PeerIndex peer) {
            const auto at = std::find_if(players.begin(), players.end(), [&](const auto& p) { return p.peer == peer; });
            return at != players.end() && !at->player.empty() ? at->player : words.player + " " + std::to_string(peer + 1);
        };
        const auto seconds = [](const std::uint64_t ms) { return std::to_string(ms / 1000) + " s"; };
        const auto line = [](const std::string& format, std::initializer_list<std::string> arguments) {
            return expand_printf_notice(format, std::span<const std::string>(arguments.begin(), arguments.size()));
        };
        dialog.shown = true;
        std::string names, kick_name;
        std::size_t named = 0;
        bool dropped = false;
        for (const auto& peer : facts.peers) {
            const auto name = name_of(peer.peer);
            if (peer.waited || peer.lost) { names += (names.empty() ? "" : ", ") + name; ++named; }
            if (!dialog.kick_peer && peer.can_kick) { dialog.kick_peer = peer.peer; kick_name = name; }
            if (lan_player_missing(peer)) {
                dropped = true;
                if (!dialog.detail.empty()) dialog.detail += '\n';
                dialog.detail += line(peer.lost ? words.lost_connection : words.not_responding,
                    {name, seconds(peer.lost ? peer.lost_ms : peer.silent_ms)});
            }
            dialog.players.push_back({name,
                1.0 - static_cast<double>(std::min(peer.silent_ms, bar_ms)) / static_cast<double>(bar_ms), peer.waited || peer.lost});
        }
        dialog.title = line(words.waiting_for, {names});
        dialog.timing = line(words.time_waited, {seconds(facts.waited_ms)});
        if (facts.removing) dialog.countdown = words.removing;
        else if (facts.keeping_open) dialog.countdown = words.keeping_open;
        else if (facts.remaining_ms) dialog.countdown = line(words.game_continues, {seconds(*facts.remaining_ms + 999)});
        dialog.keep_open_shown = dropped && (facts.can_keep_open || facts.keeping_open);
        dialog.keep_open_enabled = buttons && facts.can_keep_open;
        dialog.quit_enabled = buttons;
        if (dialog.kick_peer) {
            dialog.kick_caption = named > 1 ? line(words.kick_named, {kick_name}) : words.kick;
            dialog.kick_enabled = buttons && !facts.removing;
        }
        return dialog;
    }

private:
    std::optional<std::uint64_t> opened_ms_;
};

// The chat lines of the dialog (WGUI-157): the newest `limit` things the players said, oldest first. Lines the game makes
// itself are not repeated here.
template <class Snapshot>
[[nodiscard]] std::string lan_disconnect_chat(const Snapshot& snapshot, const std::size_t limit, const std::string& unnamed) {
    std::vector<std::string> lines;
    for (auto line = snapshot.lines.rbegin(); line != snapshot.lines.rend() && lines.size() < limit; ++line) {
        if (line->system || line->cheat) continue;
        const auto name = line->former ? line->former->name : line->sender < snapshot.seats.size() ? snapshot.seats[line->sender].name : unnamed;
        lines.push_back(name + ": " + line->text);
    }
    std::string text;
    for (auto line = lines.rbegin(); line != lines.rend(); ++line) text += (text.empty() ? "" : "\n") + *line;
    return text;
}

} // namespace eawr::viewer::galactic
