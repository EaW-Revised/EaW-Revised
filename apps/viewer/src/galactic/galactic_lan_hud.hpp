#pragma once

#include "clock_input.hpp"
#include "galactic_lan_match.hpp"
#include "notice_text.hpp"
#include "eawr/presentation/ui/match_chat_window.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::viewer::galactic {

// Lobby identities are presentation data; neither names nor notices enter the simulation.
struct LanPlayer {
    net::PeerIndex peer{};
    sim::SeatId seat{};
    std::string player;
    std::string faction;
    // The lobby supplies the configured fallback (including a remaining co-op human).
    std::string departure_control;
    sim::galactic::PlayerId owner{}; // the faction's player number in the campaign
};
// A faction of the campaign, and what the notice of a departure says when its only player leaves.
struct LanFaction { sim::galactic::PlayerId player{}; std::string name, departure_control; };
inline constexpr std::string_view lan_shared_departure = "remaining players control the faction";

// Used by both campaign handoff paths and the battle HUD: peer IDs belong to
// chat, seat IDs belong to the controller policy and its colour table.
[[nodiscard]] inline std::vector<std::pair<std::uint32_t, sim::SeatId>> battle_chat_seats(std::span<const LanPlayer> players) {
    std::vector<std::pair<std::uint32_t, sim::SeatId>> result;
    for (const auto& player : players) result.emplace_back(player.peer, player.seat);
    return result;
}

template <class ColourOf>
void update_battle_chat_colours(std::vector<presentation::ui::match_chat::SeatColour>& colours,
        const std::vector<std::pair<std::uint32_t, sim::SeatId>>& peers,
        const sim::tactical::BattleControllerPolicy* policy, std::span<const sim::galactic::Seat> seats,
        const ColourOf& colour_of) {
    namespace chat = presentation::ui::match_chat;
    chat::update_peer_colours(colours, peers, [&](sim::SeatId seat) {
        sim::tactical::PlayerId owner{};
        bool active = false;
        if (policy) for (const auto& binding : policy->seats)
            if (binding.seat == seat && binding.active) { owner = binding.player; active = true; break; }
        if (!owner) for (const auto& binding : seats)
            if (binding.seat_id == seat) { owner = binding.player; break; }
        return chat::PeerColour{active, owner ? colour_of(seat, owner) : chat::SeatColour{}};
    });
}

// A refused recovery names its reason in plain words (#6040). The codes come from net::galactic_recovery_reason.
// A standing code says that no recovery can happen, also when nobody asked for one (#6174).
[[nodiscard]] inline std::string lan_recovery_refusal_line(const std::string& code) {
    if (code.empty()) return {};
    struct Row { const char* code; const char* text; bool standing{}; };
    static constexpr Row rows[]{
        {"checkpoint_unavailable", "no saved checkpoint is available"},
        {"divergent_epoch", "the campaigns have already split", true},
        {"anchor_hash_mismatch", "the saved checkpoint does not match this campaign"},
        {"log_too_old", "too much play has passed since the checkpoint"},
        {"authenticated_seat_mismatch", "the returning player does not match the saved seat"},
        {"malformed_catchup", "the catch-up data was invalid"},
        {"catchup_limit", "the catch-up data is too large"},
        {"private_restore_failed", "the catch-up could not be restored"},
        {"private_replay_failed", "the catch-up could not be replayed"},
        {"catchup_state_hash_mismatch", "the catch-up state does not match"},
        {"stale_publication_barrier", "the catch-up took too long or was overtaken by the match"},
        {"catchup_in_progress", "another recovery is already in progress"},
        {"catchup_cancelled", "the recovery was cancelled"},
        {"recovery_source_lost", "the player helping with the return was lost; the attempt was dropped and can be tried again"},
        {"battle_running", "the players are in a battle"},
    };
    for (const auto& row : rows)
        if (code == row.code) return std::string(row.standing ? "No recovery possible: " : "Recovery refused: ") + row.text + ".";
    return "Recovery refused (" + code + ").";
}

// #5355 (TP-MP06): the battle-speed notice of a LAN GC battle child, polled per HUD refresh. `events` is the match's
// lock-free clock event count and `since` its value when the battle opened; `known` is the count the notice last took.
// Only a count the notice has not taken reads the view (`read_view`: owner lock and copy), once, and then `line` gets
// "<name> set the battle speed to 2x" when that event is a battle speed change (empty for a pause or a galactic speed).
// Returns the count to remember. Events from before the battle never name anyone in it.
template <class ReadView>
[[nodiscard]] std::uint64_t battle_speed_notice(const std::uint64_t events, const std::uint64_t since, const std::uint64_t known,
    ReadView&& read_view, std::span<const LanPlayer> players, std::string& line) {
    if (events == known || events <= since) return known;
    const presentation::godot_backend::GalacticLanView view = read_view();
    if (!view.clock_action.starts_with("set the battle speed")) return events;
    const auto at = std::find_if(players.begin(), players.end(), [&](const auto& p) { return p.seat == view.clock_actor; });
    line = (at != players.end() && !at->player.empty() ? at->player : "Player " + std::to_string(view.clock_actor.value))
        + " " + view.clock_action;
    return events;
}

// #6276: a child HUD reads the owner snapshot and formats a pause line only when its pause revision changes.
// The first refresh includes an already paused match; the line stays until the agreed pause or gameplay state changes.
class BattlePauseNotice final {
public:
    template <class ReadView>
    [[nodiscard]] const std::string& refresh(const std::uint64_t revision, ReadView&& read_view,
        std::span<const LanPlayer> players) {
        if (revision_ && *revision_ == revision) return text_;
        const presentation::godot_backend::GalacticLanView view = read_view();
        revision_ = revision;
        text_.clear();
        if (!view.clock_paused || !presentation::godot_backend::galactic_lan_gameplay_enabled(view)) return text_;
        const auto at = std::find_if(players.begin(), players.end(), [&](const auto& player) { return player.seat == view.clock_actor; });
        text_ = "Paused by " + (at != players.end() ? at->player : "Player " + std::to_string(view.clock_actor.value));
        return text_;
    }
private:
    std::optional<std::uint64_t> revision_;
    std::string text_;
};

// Hot join PR A: why a lost connection offers no Rejoin, in plain words. Empty when the player may rejoin or lost nothing.
[[nodiscard]] inline std::string lan_rejoin_unavailable_line(const std::string& code) {
    if (code == "two_player") return "Rejoin is not possible: this two-player match is over.";
    if (code == "divergent") return "Rejoin is not possible: the players' games already went separate ways.";
    if (code == "quarantined") return "Rejoin was tried and failed; this player cannot return to the match.";
    if (code == "seat_released") return "Rejoin is not possible: the room no longer holds your seat.";
    if (code == "no_base") return "Rejoin is not possible: no agreed save of this match is available to return from.";
    return {};
}

// The Rejoin entry and its progress screen (hot join PR A). A pure function of the view so tests read it without Godot.
// `synced_recent` shows the short "back in sync" line after a completed rejoin; `joined`: it was the way in of a new person.
struct LanRejoinScreen {
    bool shown{};
    bool button{};               // the Rejoin button is offered
    bool quit{};                 // #11147: the dropped player may leave from this screen
    bool alone{};                // the guest of a two-player match may go on without the host, as a separate campaign
    bool lost{};                 // #11147: the player's own connection is gone; the dialog words name it (TEXT_EAWR_NET_YOU_LOST)
    std::string title, detail, timing;
    std::optional<double> progress; // 0..1 of the current stage, when it has a measure
};
[[nodiscard]] inline LanRejoinScreen lan_rejoin_screen(const presentation::godot_backend::GalacticLanView& view,
    std::span<const LanPlayer> players, const bool synced_recent, const bool joined = false) {
    using presentation::godot_backend::GalacticLanPhase;
    using presentation::godot_backend::GalacticLanReason;
    using Stage = presentation::godot_backend::GalacticLanRejoinStage;
    const auto& rejoin = view.rejoin;
    const auto name_of = [&](const std::uint32_t peer) {
        const auto at = std::find_if(players.begin(), players.end(), [&](const auto& p) { return p.peer == peer; });
        return at != players.end() && !at->player.empty() ? at->player : "player " + std::to_string(peer + 1);
    };
    const auto seconds = [](const std::uint64_t ms) { return std::to_string((ms + 500) / 1000) + " s"; };
    const auto kib = [](const std::uint64_t bytes) { return std::to_string((bytes + 1023) / 1024) + " KiB"; };
    LanRejoinScreen screen;
    // Hot join C4: a person who was never in this match comes in by the same steps, but has nothing to go back to.
    if (view.entering && (rejoin.stage == Stage::none || view.recovery_refusal == "battle_running")) {
        screen.shown = screen.quit = true;
        screen.title = "Joining the game";
        screen.detail = view.recovery_refusal == "battle_running" ? "The players are in a battle. You join when it is over."
            : "Asking the host for the current state...";
        if (rejoin.elapsed_ms) screen.timing = "Elapsed: " + seconds(rejoin.elapsed_ms);
        return screen;
    }
    if (rejoin.stage != Stage::none) {
        screen.shown = true;
        screen.quit = true;
        screen.alone = !view.entering && rejoin.can_continue_alone;
        screen.title = view.entering ? "Joining the game" : "Rejoining the match";
        switch (rejoin.stage) {
        case Stage::waiting: screen.detail = view.entering ? "Connecting to the other players..." : "Reconnecting to the other players..."; break;
        case Stage::requesting: screen.detail = "Asking " + name_of(rejoin.source) + " for the match as it stands..."; break;
        case Stage::receiving:
            screen.detail = "Receiving the match from " + name_of(rejoin.source) + ": " + kib(rejoin.received_bytes) + " of " + kib(rejoin.total_bytes);
            if (rejoin.total_bytes) screen.progress = static_cast<double>(rejoin.received_bytes) / static_cast<double>(rejoin.total_bytes);
            break;
        case Stage::restoring:
            screen.detail = "Restoring the match";
            if (rejoin.restore_steps) {
                screen.detail += ": step " + std::to_string(rejoin.restore_step) + " of " + std::to_string(rejoin.restore_steps);
                screen.progress = static_cast<double>(rejoin.restore_step) / static_cast<double>(rejoin.restore_steps);
            }
            break;
        case Stage::catching_up:
            screen.detail = "Catching up with the other players";
            if (rejoin.fence_tick) screen.detail += " (to tick " + std::to_string(rejoin.fence_tick) + ")";
            if (rejoin.base_tick) screen.timing = "The match you receive was saved at tick " + std::to_string(rejoin.base_tick) + ".";
            break;
        case Stage::syncing: screen.detail = "Checking that every game agrees, then returning to the match..."; break;
        case Stage::none: break;
        }
        screen.timing += std::string(screen.timing.empty() ? "" : " ") + "Elapsed: " + seconds(rejoin.elapsed_ms);
        return screen;
    }
    // Who keeps the campaign when two are left: the host, or the player who took its place when the host left earlier.
    const auto holder = [&] { return rejoin.holder == 0 ? std::string("The host") : name_of(rejoin.holder); };
    if (view.phase == GalacticLanPhase::ended && rejoin.can_continue_alone) {
        // Two players left: the host keeps the campaign. Also shown without a Rejoin (no save to return from, a failed return): the
        // notice says why, and the choice to go on alone stays.
        screen.shown = screen.quit = screen.lost = screen.alone = true;
        screen.button = rejoin.offered;
        screen.detail = holder() + (rejoin.offered ? " keeps the campaign. Rejoin to return to it, or continue" : " keeps the campaign. Continue")
            + " alone in a campaign of your own: the two can not be joined again.";
        return screen;
    }
    if (view.phase == GalacticLanPhase::ended && rejoin.offered
        && (view.reason == GalacticLanReason::link_lost || view.reason == GalacticLanReason::stalled)) {
        screen.shown = screen.button = screen.quit = screen.lost = true;
        screen.detail = "The other players keep playing. Rejoin to return to the match, or quit.";
        return screen;
    }
    if (view.phase != GalacticLanPhase::ended && rejoin.can_continue_alone) {
        // Two players left online (#11358, #11439): the guest's match still waits, and for the first minute the host's does too.
        screen.shown = screen.quit = screen.lost = screen.alone = true;
        screen.button = rejoin.offered;
        screen.detail = holder() + (rejoin.host_waits ? " waits up to 60 s for you. " : " keeps the campaign. ");
        screen.detail += !rejoin.offered ? "Continue" : rejoin.retrying ? "Your network is not back yet: keep waiting, or continue"
            : "Rejoin to reconnect now, wait for the connection to return, or continue";
        screen.detail += " alone in a campaign of your own.";
        return screen;
    }
    if (view.phase != GalacticLanPhase::ended && rejoin.offered) {
        // Online: the player's own match has not given the others up yet, so the entry is there before it ended. It cannot
        // know whether they still wait for it (#11147: they play on after about a minute), so it does not say so.
        screen.shown = screen.button = screen.quit = screen.lost = true;
        screen.detail = rejoin.retrying
            ? "Still trying to reconnect: your network is not back yet."
            : "Rejoin to reconnect now, or wait for the connection to return.";
        return screen;
    }
    if (synced_recent && view.phase != GalacticLanPhase::ended && rejoin.synced_count) {
        screen.shown = true;
        screen.title = joined ? "You joined the game" : "Back in the match";
        screen.detail = "Synchronised with the other players at tick " + std::to_string(rejoin.synced_tick) + ".";
        screen.timing = (joined ? "Joining took " : "Rejoin took ") + seconds(rejoin.synced_elapsed_ms) + ".";
    }
    return screen;
}

// #11147: the words of a removal by the host (the text table's; the defaults are its built-in ones).
struct LanRemovalWords {
    std::string removed{"%s was removed"}, you_removed{"You were removed from this game"};
};
[[nodiscard]] inline std::string lan_notice(
    const presentation::godot_backend::GalacticLanView& view, std::span<const LanPlayer> players,
    const std::vector<sim::SeatId>* departure_lines = nullptr, const LanRemovalWords& words = {},
    const std::vector<sim::SeatId>* removal_lines = nullptr) {
    using namespace presentation::godot_backend;
    const auto seat_name = [&](sim::SeatId seat) {
        const auto at = std::find_if(players.begin(), players.end(), [&](const auto& p) { return p.seat == seat; });
        return at != players.end() && !at->player.empty() ? at->player : "Player " + std::to_string(seat.value);
    };
    if (view.phase == GalacticLanPhase::ended) {
        // The removed player reads why, and no more: there is no way back.
        if (view.reason == GalacticLanReason::removed) return words.you_removed;
        // A player who may still come back has lost a connection, not the match: the screen under this line says what can be done.
        const bool returnable = view.rejoin.offered || view.rejoin.can_continue_alone || view.rejoin.stage != GalacticLanRejoinStage::none;
        if (returnable && (view.reason == GalacticLanReason::link_lost || view.reason == GalacticLanReason::stalled)) {
            std::string text = "Connection lost.";
            if (view.recovery_ended && !view.recovery_refusal.empty()) text += "\n" + lan_recovery_refusal_line(view.recovery_refusal);
            if (const auto line = lan_rejoin_unavailable_line(view.rejoin.unavailable); !line.empty()) text += "\n" + line;
            return text;
        }
        std::string reason;
        switch (view.reason) {
        case GalacticLanReason::completed: reason = "Galactic match completed."; break;
        case GalacticLanReason::local_left: reason = "You left the Galactic match."; break;
        case GalacticLanReason::desync: reason = "Galactic match ended: players' states diverged."; break;
        case GalacticLanReason::stalled: reason = "Galactic match ended: a peer stopped responding."; break;
        case GalacticLanReason::link_lost: reason = "Galactic match ended: connection lost."; break;
        default: reason = "Galactic match ended."; break;
        }
        if (!view.message.empty()) reason += "\n" + view.message;
        // Only when recovery itself ended the match: a plain quit (which also carries a message) or a completion does
        // not repeat a standing refusal.
        if (view.recovery_ended && !view.recovery_refusal.empty()) reason += "\n" + lan_recovery_refusal_line(view.recovery_refusal);
        // A lost connection says whether the player may come back (the Rejoin screen offers the way).
        if (view.reason == GalacticLanReason::link_lost || view.reason == GalacticLanReason::stalled) {
            if (const auto line = lan_rejoin_unavailable_line(view.rejoin.unavailable); !line.empty()) reason += "\n" + line;
        }
        return reason;
    }
    std::string text;
    if (view.phase == GalacticLanPhase::connecting) text = "Connecting to Galactic match";
    if (view.phase == GalacticLanPhase::waiting_for_peer) {
        text = "Waiting for ";
        bool first = true;
        for (const auto peer : view.waiting_for) {
            if (!first) text += ", ";
            first = false;
            const auto at = std::find_if(players.begin(), players.end(), [&](const auto& p) { return p.peer == peer; });
            text += at != players.end() && !at->player.empty() ? at->player : "peer " + std::to_string(peer + 1);
        }
    }
    const auto removed = [&](const sim::SeatId seat) {
        return std::find(view.removed_by_host.begin(), view.removed_by_host.end(), seat) != view.removed_by_host.end();
    };
    // #11147: a seat the host removed says so instead of how it left.
    for (const auto seat : view.removed_by_host) {
        if (removal_lines && std::find(removal_lines->begin(), removal_lines->end(), seat) == removal_lines->end()) continue;
        if (!text.empty()) text += '\n';
        const std::string name = seat_name(seat);
        text += expand_printf_notice(words.removed, std::span<const std::string>(&name, 1));
        const auto at = std::find_if(players.begin(), players.end(), [&](const auto& p) { return p.seat == seat; });
        if (at != players.end() && !at->departure_control.empty()) text += "; " + at->departure_control;
    }
    for (const auto seat : view.departed) {
        // #11148: the model lets a departure line expire (the model times them out); null shows all of them.
        if (removed(seat)) continue;
        if (departure_lines && std::find(departure_lines->begin(), departure_lines->end(), seat) == departure_lines->end()) continue;
        if (!text.empty()) text += '\n';
        // #8889: a deliberate leave says so at once; a closed link, a silent peer or a timeout says the connection was lost.
        const auto listed = [&](const std::vector<sim::SeatId>& seats) { return std::find(seats.begin(), seats.end(), seat) != seats.end(); };
        text += seat_name(seat) + (listed(view.departed_quit) ? " left the game" : listed(view.departed_lost) ? " lost connection" : " left");
        const auto at = std::find_if(players.begin(), players.end(), [&](const auto& p) { return p.seat == seat; });
        if (at != players.end() && !at->departure_control.empty()) text += "; " + at->departure_control;
        else text += "; the computer plays the faction";
    }
    if (!view.departed.empty() && (!departure_lines || !departure_lines->empty())) {
        if (view.split)
            text += "\nYou continue alone: the two games are separate campaigns now.";
        // A player who lost the connection can come back; a deliberate leave is final.
        else if (std::any_of(view.departed_lost.begin(), view.departed_lost.end(),
                [&](const auto seat) { return !removed(seat); })) text += "\nA player who lost the connection can rejoin.";
    }
    return text;
}


// A leaver must never stop the match: the shared pause belongs to nobody once the seat that took it has left. The lowest
// remaining human seat resumes it, as an ordinary seat-issued Resume in the agreed input (no new rule, no new wire frame).
[[nodiscard]] inline bool lan_releases_departed_pause(const presentation::godot_backend::GalacticLanView& view,
    std::span<const LanPlayer> players, sim::SeatId local) {
    using namespace presentation::godot_backend;
    if (view.phase == GalacticLanPhase::ended || !view.clock_paused) return false;
    const auto departed = [&](sim::SeatId seat) {
        return std::find(view.departed.begin(), view.departed.end(), seat) != view.departed.end();
    };
    if (!departed(view.clock_actor)) return false;
    const LanPlayer* lowest = nullptr;
    for (const auto& player : players)
        if (!departed(player.seat) && (!lowest || player.seat.value < lowest->seat.value)) lowest = &player;
    return lowest && lowest->seat == local;
}

// #5355: the clock bar's fast-forward tooltip in a LAN match. 2x is a request: lockstep runs at the slowest seat.
[[nodiscard]] inline std::string lan_speed_tooltip() {
    return "Shared clock: any active human may set 2x or back to 1x; " + std::to_string(net::ClockThrottle::speed_changes_per_window)
        + " speed changes per " + std::to_string(net::ClockThrottle::window_seconds)
        + " session seconds per player. 2x is a request: the slowest player's computer sets the real pace.";
}

// #5355: measures the agreed galactic tick rate that really runs, from the completed session tick against the
// presentation clock. Fixed storage takes at most one sample per 100 ms. A new requested speed, a pause, a battle
// or a gap in the samples starts a new measurement.
class LanPaceMeter final {
public:
    static constexpr std::uint64_t window_ms = 3000;
    static constexpr std::uint64_t min_span_ms = 1000;
    static constexpr std::uint64_t max_gap_ms = 1000;

    static constexpr std::uint64_t sample_ms = 100;
    static constexpr std::size_t capacity = window_ms / sample_ms + 2;

    void sample(std::uint64_t completed_tick, std::uint64_t now_ms, std::int64_t requested_raw, bool running) noexcept {
        if (count_ != 0) {
            const auto& last = at(count_ - 1);
            if (!running || requested_raw != requested_raw_ || now_ms < last.ms || now_ms - last.ms > max_gap_ms
                || completed_tick < last.tick) first_ = count_ = 0;
            else if (now_ms - last.ms < sample_ms) return;
        }
        requested_raw_ = requested_raw;
        if (!running) return;
        if (count_ == capacity) drop_first();
        ring_[(first_ + count_) % capacity] = {completed_tick, now_ms};
        ++count_;
        while (count_ > 2 && now_ms - at(1).ms >= window_ms) drop_first();
    }
    // Ticks per wall second over the window, once it spans at least min_span_ms.
    [[nodiscard]] std::optional<double> ticks_per_second() const noexcept {
        if (count_ < 2) return std::nullopt;
        const auto& first = at(0);
        const auto& last = at(count_ - 1);
        const auto span = last.ms - first.ms;
        if (span < min_span_ms) return std::nullopt;
        return static_cast<double>(last.tick - first.tick) * 1000.0 / static_cast<double>(span);
    }
    [[nodiscard]] std::size_t samples() const noexcept { return count_; }
private:
    struct Sample { std::uint64_t tick{}, ms{}; };
    [[nodiscard]] const Sample& at(std::size_t index) const noexcept { return ring_[(first_ + index) % capacity]; }
    void drop_first() noexcept { first_ = (first_ + 1) % capacity; --count_; }
    std::array<Sample, capacity> ring_{};
    std::size_t first_{}, count_{};
    std::int64_t requested_raw_{};
};

// #5355: the persistent clock line while the shared galactic speed is not 1x. It says what really runs: the requested
// factor, and the measured one when the slowest seat holds the match below it. Nominal pace is 30 ticks a second.
[[nodiscard]] inline std::string lan_speed_line(std::int64_t requested_raw, std::optional<double> ticks_per_second) {
    using presentation::godot_backend::speed_factor_text;
    constexpr std::int64_t scale = std::int64_t{1} << 24;
    if (requested_raw == scale || requested_raw <= 0) return {};
    const auto requested = speed_factor_text(requested_raw);
    if (!ticks_per_second) return "Galactic speed " + requested + " requested; measuring the real pace";
    const double requested_rate = static_cast<double>(requested_raw) * 30.0 / static_cast<double>(scale);
    if (*ticks_per_second >= requested_rate * 0.95) return "Galactic speed " + requested;
    // Tenths are enough to read; the slowest seat bounds every peer in lockstep (MP-31: no tick is skipped).
    const auto tenths = static_cast<std::int64_t>(*ticks_per_second / 3.0 + 0.5);
    const auto running = tenths < 1 ? std::string("under 0.1x") : speed_factor_text(tenths * scale / 10);
    return "Galactic speed " + requested + " requested, running at " + running + ": the slowest player's computer sets the pace";
}

// A new refusal of the local seat ends that seat's request of the same kind: a refused pause leaves a speed request in
// flight alone, and the reverse (#7992). The refusal carries no request number, so one that arrives after a newer press
// also ends the newer press's latch. That is harmless: LAN pause, resume and speed commands are absolute, so the newer
// command still lands as sent, and a repeated one changes nothing. Presentation only.
class LanClockRefusalRelease final {
public:
    void release(const presentation::godot_backend::GalacticLanView& view, sim::SeatId local,
        PauseToggleGuard& pause, SpeedToggleGuard& speed) {
        using Request = presentation::godot_backend::GalacticLanClockRequest;
        for (const auto& refusal : view.clock_refusals) {
            if (refusal.seat != local) continue;
            auto& seen = refusal.request == Request::pause ? pause_seen_ : speed_seen_;
            if (refusal.completed_tick <= seen) continue;
            seen = refusal.completed_tick;
            if (refusal.request == Request::pause) pause.reset();
            else speed.reset();
        }
    }
private:
    std::uint64_t pause_seen_{}, speed_seen_{};
};

// Clock messages expire on the presentation clock even when the agreed frontier is stopped.
// Persistent driver receipts remain available to release pending input hints independently.
class LanNoticeModel final {
public:
    static constexpr std::uint64_t clock_notice_ms = 5000;
    static constexpr std::uint64_t refusal_notice_ms = 10000;
    // #11148: the player-left notice is our own addition (retail has none): it expires like the other timed notices here.
    static constexpr std::uint64_t departure_notice_ms = clock_notice_ms;

    LanRemovalWords removal_words; // from the text table once it is loaded
    [[nodiscard]] std::string notice(const presentation::godot_backend::GalacticLanView& view,
        std::span<const LanPlayer> players, std::uint64_t now_ms) {
        if (view.phase == presentation::godot_backend::GalacticLanPhase::ended) return lan_notice(view, players, nullptr, removal_words);
        // Each seat's departure line is shown from the moment this model first sees it departed, then expires.
        std::erase_if(departed_since_, [&](const auto& row) {
            return std::find(view.departed.begin(), view.departed.end(), row.first) == view.departed.end();
        });
        std::vector<sim::SeatId> departure_lines;
        for (const auto seat : view.departed) {
            // To a new person on the way in nobody's departure is news, and its own seat is one that has nobody yet.
            const auto since = departed_since_.try_emplace(seat, view.entering ? std::nullopt : std::optional{now_ms}).first->second;
            if (since && (now_ms < *since || now_ms - *since < departure_notice_ms)) departure_lines.push_back(seat);
        }
        // #11147: a removal's line lives as long, from the moment this model first hears of it.
        std::vector<sim::SeatId> removal_lines;
        for (const auto seat : view.removed_by_host) {
            const auto at = removed_since_.try_emplace(seat, now_ms).first;
            if (now_ms < at->second || now_ms - at->second < departure_notice_ms) removal_lines.push_back(seat);
        }
        auto text = lan_notice(view, players, &departure_lines, removal_words, &removal_lines);
        // A refusal is shown when it changes, for a few seconds. The value the model first sees is the match's standing
        // state (no checkpoint at start), not an event, so it is not announced.
        if (!refusal_seen_) refusal_seen_ = view.recovery_refusal;
        else if (*refusal_seen_ != view.recovery_refusal) {
            refusal_seen_ = view.recovery_refusal;
            refusal_since_ = now_ms;
        }
        const auto name = [&](sim::SeatId seat) {
            const auto at = std::find_if(players.begin(), players.end(), [&](const auto& p) { return p.seat == seat; });
            return at != players.end() && !at->player.empty() ? at->player : "Player " + std::to_string(seat.value);
        };
        const auto append = [&](const std::string& line) {
            if (!text.empty()) text += '\n';
            text += line;
        };
        std::erase_if(refusals_, [&](const auto& row) {
            return std::none_of(view.clock_refusals.begin(), view.clock_refusals.end(),
                [&](const auto& refusal) { return RefusalKey{refusal.seat, refusal.request} == row.first; });
        });
        for (const auto& refusal : view.clock_refusals) {
            auto [at, inserted] = refusals_.try_emplace(RefusalKey{refusal.seat, refusal.request},
                Stamp{refusal.completed_tick, now_ms});
            if (!inserted && at->second.tick != refusal.completed_tick) at->second = {refusal.completed_tick, now_ms};
            if (refusal.completed_tick < view.clock_change_tick || !visible(at->second.since, now_ms)) continue;
            if (refusal.request == ClockRequest::pause) append(name(refusal.seat) + " pause refused: repeated too quickly");
            else append(name(refusal.seat) + " speed change refused: " + std::to_string(net::ClockThrottle::speed_changes_per_window)
                    + " per " + std::to_string(net::ClockThrottle::window_seconds) + " session seconds");
        }
        if (!action_ || action_->tick != view.clock_change_tick || action_->seat != view.clock_actor
            || action_->text != view.clock_action)
            action_ = Action{view.clock_change_tick, now_ms, view.clock_actor, view.clock_action};
        // An agreed resume or release of a system hold clears a stale paused line immediately.
        if (view.clock_action == "paused" && !view.clock_paused) action_->cleared = true;
        if (view.clock_paused && view.clock_action == "paused" && !action_->cleared) append("Paused by " + name(view.clock_actor));
        else if (!view.clock_action.empty() && !action_->cleared && visible(action_->since, now_ms))
            append(name(view.clock_actor) + " " + view.clock_action);
        if (!view.recovery_refusal.empty() && refusal_since_ && now_ms >= *refusal_since_
            && now_ms - *refusal_since_ < refusal_notice_ms)
            append(lan_recovery_refusal_line(view.recovery_refusal));
        return text;
    }
private:
    using ClockRequest = presentation::godot_backend::GalacticLanClockRequest;
    using RefusalKey = std::pair<sim::SeatId, ClockRequest>;
    struct Stamp { std::uint64_t tick{}, since{}; };
    struct Action { std::uint64_t tick{}, since{}; sim::SeatId seat{}; std::string text; bool cleared{}; };
    [[nodiscard]] static bool visible(std::uint64_t since, std::uint64_t now) {
        return now >= since && now - since < clock_notice_ms;
    }
    std::optional<Action> action_;
    std::optional<std::string> refusal_seen_;
    std::optional<std::uint64_t> refusal_since_;
    std::map<RefusalKey, Stamp> refusals_;
    std::map<sim::SeatId, std::optional<std::uint64_t>> departed_since_; // empty: no news
    std::map<sim::SeatId, std::uint64_t> removed_since_;
};

} // namespace eawr::viewer::galactic
