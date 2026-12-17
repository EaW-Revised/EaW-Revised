#pragma once

#include "battle_click_state.hpp"
#include "eawr/platform/live_game_session.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <algorithm>
#include <span>
#include <string>
#include <vector>

// #8353: a log trace of the multiplayer battle vote, so a slow Begin can be told apart: the prompt wait (who is
// required, who voted, when, which route the session chose) versus the battle's own staging and load. Pure view of the
// published frame: nothing here touches the simulation, and a line is produced only when something it reports changes.
namespace eawr::viewer::galactic {

[[nodiscard]] inline std::string vote_trace_utc() {
    const auto now = std::chrono::system_clock::now();
    const auto seconds = std::chrono::system_clock::to_time_t(now);
    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &seconds);
#else
    gmtime_r(&seconds, &utc);
#endif
    char text[32];
    std::snprintf(text, sizeof text, "%02d:%02d:%02d.%03d", utc.tm_hour, utc.tm_min, utc.tm_sec, static_cast<int>(millis));
    return text;
}

// #8802: a seat with the battle player it ends up with (the side a joiner chose, 0 = read-only), for the join lines.
struct BattleSeatJoin {
    sim::galactic::SeatId seat{};
    sim::galactic::PlayerId side{};
};

class VoteTrace final {
public:
    // Lines for this frame (empty most frames). `stamp` is the wall clock, `seat`/`local` the local seat and player.
    [[nodiscard]] std::vector<std::string> observe(const platform::LiveGameFrame& frame, sim::galactic::SeatId seat,
        sim::galactic::PlayerId local, const std::string& stamp) {
        std::vector<std::string> lines;
        const auto head = [&](const char* event, std::uint64_t conflict) {
            return std::string("EAWR gc-vote: ") + event + " utc=" + stamp + " tick=" + std::to_string(frame.session_tick)
                + " conflict=" + std::to_string(conflict) + " seat=" + std::to_string(seat.value)
                + " player=" + std::to_string(local);
        };
        const auto pending = frame.pending_conflict;
        if (!pending) {
            if (open_) {
                const char* next = frame.conflict ? "battle-child" : frame.auto_resolve_progress || frame.auto_resolve_outcome
                    ? "auto-resolve" : "none";
                lines.push_back(head("prompt-closed", conflict_) + " next=" + next);
                reset();
            }
            // #8802: the roles at battle start, once per battle, then the join-a-side story of the same battle.
            if (!frame.conflict) { battle_ = 0; join_opened_ = join_resolved_ = 0; join_waiting_ = false; }
            else {
                const auto id = frame.conflict->id;
                if (battle_ != id) {
                    battle_ = id;
                    lines.push_back(head("battle-roles", id) + battle_roles(frame));
                }
                join_lines(frame, seat, local, stamp, lines);
            }
            return lines;
        }
        const auto& entry = pending->conflict;
        const auto votes = pending->votes;
        const auto route = static_cast<int>(pending->arbitration.route);
        const auto tail = [&] {
            std::string text = " required=" + list(pending->required) + " votes=";
            for (std::size_t i = 0; i < votes.size(); ++i)
                text += (i ? "," : "") + std::to_string(votes[i].first) + (votes[i].second ? ":begin" : ":auto");
            if (votes.empty()) text += "-";
            return text;
        };
        if (!open_ || conflict_ != entry.id) {
            reset(); open_ = true; conflict_ = entry.id; route_ = route; ready_ = pending->choice_ready; votes_ = votes;
            const auto prompt = battle_prompt_state(frame, seat, local);
            std::string text = head("prompt-open", entry.id) + " invader=" + std::to_string(entry.invader) + " defender="
                + std::to_string(entry.defender) + " route=" + route_name(route) + " ready=" + (ready_ ? "1" : "0") + tail()
                + " role=" + std::string(battle_role_name(prompt.role))
                + " begin=" + button(prompt.begin_shown, prompt.begin_enabled, prompt.begin_refusal)
                + " auto=" + button(prompt.auto_shown, prompt.auto_enabled, prompt.auto_refusal);
            if (!ready_) text += not_ready_reason(*pending, frame);
            if (pending->vote_started) text += " vote_started=" + std::to_string(*pending->vote_started);
            if (pending->alert) text += " timeout_ms=" + std::to_string(pending->alert->timeout_ms)
                + " elapsed_ms=" + std::to_string(pending->alert->elapsed_wall_ms) + (pending->alert->untimed ? " untimed" : "");
            lines.push_back(std::move(text));
        } else {
            if (route != route_) { route_ = route; lines.push_back(head("route", entry.id) + " route=" + route_name(route) + tail()); }
            if (pending->choice_ready != ready_) {
                ready_ = pending->choice_ready;
                lines.push_back(head("choice-ready", entry.id) + " ready=" + (ready_ ? "1" : "0")
                    + (ready_ ? std::string{} : not_ready_reason(*pending, frame)) + tail());
            }
            if (votes != votes_) { votes_ = votes; lines.push_back(head("votes", entry.id) + tail()); }
        }
        for (const auto& row : frame.battle_choice_responses)
            if (row.seat == seat && row.conflict == entry.id && (row.revision != revision_ || row.refusal != refusal_)) {
                revision_ = row.revision; refusal_ = row.refusal;
                lines.push_back(head("response", entry.id) + " revision=" + std::to_string(row.revision)
                    + (row.refusal.empty() ? " accepted" : " refused=\"" + row.refusal + "\""));
            }
        return lines;
    }
    // The local press on the prompt, whether the session accepted it for dispatch or not. `reason` says why a press did
    // nothing (read-only, not ready, side already voted, timeout passed, forced tactical), `none` when it counts.
    // `already_sent` marks a press the dialog's own latch swallowed (a choice is already on its way).
    [[nodiscard]] static std::string click(const platform::LiveGameFrame& frame, sim::galactic::SeatId seat,
        sim::galactic::PlayerId local, std::uint64_t conflict, bool begin, bool dispatched, const std::string& stamp,
        bool already_sent = false) {
        const auto state = battle_prompt_state(frame, seat, local);
        const auto reason = already_sent ? BattleClickRefusal::already_sent : begin ? state.begin_refusal : state.auto_refusal;
        return std::string("EAWR gc-vote: click utc=") + stamp + " tick=" + std::to_string(frame.session_tick)
            + " conflict=" + std::to_string(conflict) + " seat=" + std::to_string(seat.value) + " player=" + std::to_string(local)
            + " choice=" + (begin ? "begin" : "auto") + " dispatched=" + (dispatched ? "1" : "0")
            + " role=" + std::string(battle_role_name(state.role)) + " reason=" + std::string(battle_refusal_name(reason));
    }
    // D11 join-a-side activity. observe() prints the opening, the default and the resolve from the published join; the
    // join click (it returns before click() above) is printed by the click sink. `side` is the player the seat joins.
    // Each line carries the same head as the vote lines, so one grep orders the story.
    [[nodiscard]] static std::string join_dialog_open(const platform::LiveGameFrame& frame, sim::galactic::SeatId seat,
        sim::galactic::PlayerId local, std::uint64_t conflict, const std::string& stamp, std::uint64_t timeout_ms) {
        return join_head("join-open", frame, seat, local, conflict, stamp) + " timeout_ms=" + std::to_string(timeout_ms);
    }
    [[nodiscard]] static std::string join_click(const platform::LiveGameFrame& frame, sim::galactic::SeatId seat,
        sim::galactic::PlayerId local, std::uint64_t conflict, sim::galactic::PlayerId side, bool dispatched,
        const std::string& stamp, BattleClickRefusal reason = BattleClickRefusal::none) {
        return join_head("join-click", frame, seat, local, conflict, stamp) + " side=" + std::to_string(side)
            + " dispatched=" + (dispatched ? "1" : "0") + " reason=" + std::string(battle_refusal_name(reason))
            + " deadline_tick=" + std::to_string(frame.battle_join ? frame.battle_join->deadline_tick : 0U); // #9966
    }
    // The deadline passed and the session applied the default side for a seat that had not chosen.
    [[nodiscard]] static std::string join_default(const platform::LiveGameFrame& frame, sim::galactic::SeatId seat,
        sim::galactic::PlayerId local, std::uint64_t conflict, sim::galactic::PlayerId side, const std::string& stamp) {
        return join_head("join-default", frame, seat, local, conflict, stamp) + " side=" + std::to_string(side);
    }
    // The resolve: every seat with the battle player it ends up with (0 = read-only), in the order given.
    [[nodiscard]] static std::string join_resolve(const platform::LiveGameFrame& frame, sim::galactic::SeatId seat,
        sim::galactic::PlayerId local, std::uint64_t conflict, const std::vector<BattleSeatJoin>& seats, const std::string& stamp) {
        std::string text;
        for (const auto& row : seats) text += (text.empty() ? "" : ",") + std::to_string(row.seat.value) + ":" + std::to_string(row.side);
        return join_head("join-resolve", frame, seat, local, conflict, stamp) + " seats=" + (text.empty() ? "-" : text);
    }
private:
    static std::string join_head(const char* event, const platform::LiveGameFrame& frame, sim::galactic::SeatId seat,
        sim::galactic::PlayerId local, std::uint64_t conflict, const std::string& stamp) {
        return std::string("EAWR gc-vote: ") + event + " utc=" + stamp + " tick=" + std::to_string(frame.session_tick)
            + " conflict=" + std::to_string(conflict) + " seat=" + std::to_string(seat.value) + " player=" + std::to_string(local);
    }
    static std::string button(bool shown, bool enabled, BattleClickRefusal reason) {
        if (!shown) return reason == BattleClickRefusal::forced_tactical ? "hidden:forced-tactical" : "hidden";
        return enabled ? "enabled" : "disabled:" + std::string(battle_refusal_name(reason));
    }
    // Who fights, who watches and who stays on the map, from the conflict's own seat assignment (a seat bound to a player
    // fights for that side; a seat bound to none watches read-only) plus every active human seat the assignment leaves
    // out (it stays on the map). A seat bound to a side other than its own faction is a joiner (D11): `joined` lists it
    // with the side it fights for (the player team until its choice or the deadline resolves it).
    [[nodiscard]] static std::string battle_roles(const platform::LiveGameFrame& frame) {
        const auto& record = *frame.conflict;
        std::string fights, watches, map, joined;
        const auto add = [](std::string& target, std::uint64_t value) { target += (target.empty() ? "" : ",") + std::to_string(value); };
        const auto seats = frame.latest ? frame.latest->seats() : std::span<const sim::galactic::Seat>{};
        for (const auto& row : record.seats) {
            add(row.player ? fights : watches, row.seat.value);
            const auto own = std::find_if(seats.begin(), seats.end(), [&](const auto& seat) { return seat.seat_id == row.seat; });
            if (row.player && own != seats.end() && own->player != row.player)
                joined += (joined.empty() ? "" : ",") + std::to_string(row.seat.value) + "->" + std::to_string(row.player);
        }
        for (const auto& row : seats)
            if (row.active && row.kind == sim::galactic::SeatKind::human
                && std::none_of(record.seats.begin(), record.seats.end(), [&](const auto& seat) { return seat.seat == row.seat_id; }))
                add(map, row.seat_id.value);
        const auto show = [](const std::string& text) { return text.empty() ? std::string("-") : text; };
        return " invader=" + std::to_string(record.invader) + " defender=" + std::to_string(record.defender)
            + " fighting_seats=" + show(fights) + " watching_seats=" + show(watches) + " map_seats=" + show(map)
            + " joined=" + show(joined);
    }
    // The join-a-side story of the active battle (D11), from the published join: the dialog opening for the local seat,
    // the deadline default for a seat that never chose, and the resolve with every seat's battle player.
    void join_lines(const platform::LiveGameFrame& frame, sim::galactic::SeatId seat, sim::galactic::PlayerId local,
        const std::string& stamp, std::vector<std::string>& lines) {
        const auto& join = frame.battle_join;
        if (!join || join->conflict != frame.conflict->id) return;
        const auto mine = !join->resolved
            && std::find(join->pending.begin(), join->pending.end(), seat) != join->pending.end();
        if (mine && join_opened_ != join->conflict) {
            join_opened_ = join->conflict;
            constexpr std::uint64_t fps = sim::galactic::galactic_frames_per_second;
            lines.push_back(join_dialog_open(frame, seat, local, join->conflict, stamp,
                (join->deadline_tick - join->started_tick) * 1000 / fps));
        }
        if (mine) join_waiting_ = true;
        if (join->resolved && join_resolved_ != join->conflict) {
            join_resolved_ = join->conflict;
            // A seat still pending when the deadline passed was resolved by the default (battle_join_deadline_default); the
            // line names the battle player the seat ended up with (0: it stays on the galaxy).
            if (join_waiting_ && frame.session_tick >= join->deadline_tick) {
                const auto bound = std::find_if(frame.conflict->seats.begin(), frame.conflict->seats.end(),
                    [&](const auto& row) { return row.seat == seat; });
                lines.push_back(join_default(frame, seat, local, join->conflict,
                    bound == frame.conflict->seats.end() ? sim::galactic::PlayerId{} : bound->player, stamp));
            }
            join_waiting_ = false;
            std::vector<BattleSeatJoin> rows;
            for (const auto& row : frame.conflict->seats) rows.push_back({row.seat, row.player});
            lines.push_back(join_resolve(frame, seat, local, join->conflict, rows, stamp));
        }
    }
    // #10366: why the session offers no choice on an open prompt: the choice is already made (route), or the conflict
    // pause is not held yet. `zoom_wait` is a recorded Begin waiting for the camera flight's report.
    static std::string not_ready_reason(const campaign::PendingConflictView& pending, const platform::LiveGameFrame& frame) {
        const auto route = static_cast<int>(pending.arbitration.route);
        const auto offers = pending.arbitration.route == campaign::ConflictRoute::pending_tactical
            || pending.arbitration.route == campaign::ConflictRoute::vote;
        return std::string(" not_ready=") + (offers ? "conflict-pause-not-held" : "route-" + route_name(route))
            + " zoom_wait=" + (pending.zoom_wait ? "1" : "0")
            + " pause_depth=" + std::to_string(frame.latest ? frame.latest->clock().pause_depth : 0U);
    }
    static std::string route_name(int route) {
        static constexpr const char* names[] = {"instant_auto", "dialog_auto", "vote", "pending_tactical", "tactical"};
        return route >= 0 && route < 5 ? names[route] : "?";
    }
    static std::string list(const std::vector<sim::galactic::PlayerId>& values) {
        std::string text;
        for (std::size_t i = 0; i < values.size(); ++i) text += (i ? "," : "") + std::to_string(values[i]);
        return text.empty() ? "-" : text;
    }
    void reset() { open_ = false; conflict_ = 0; route_ = -1; ready_ = false; votes_.clear(); revision_ = 0; refusal_.clear(); }
    bool open_{}, ready_{};
    std::uint64_t conflict_{}, revision_{};
    int route_{-1};
    std::vector<std::pair<sim::galactic::PlayerId, bool>> votes_;
    std::string refusal_;
    std::uint64_t battle_{}, join_opened_{}, join_resolved_{};
    bool join_waiting_{};
};

} // namespace eawr::viewer::galactic
