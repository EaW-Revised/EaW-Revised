#pragma once

#include "eawr/platform/live_game_session.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <optional>
#include <span>

namespace eawr::viewer::galactic {
// #9475: use the resolved battle player and team, including a seat that joined another side.
[[nodiscard]] inline bool battle_objective_defender(std::span<const sim::tactical::Player> players,
    const sim::tactical::PlayerId view_player, const sim::tactical::PlayerId defender) {
    if (view_player == 0 || defender == 0) return false;
    if (view_player == defender) return true;
    const auto local = std::find_if(players.begin(), players.end(),
        [view_player](const auto& player) { return player.player_id == view_player; });
    const auto defending = std::find_if(players.begin(), players.end(),
        [defender](const auto& player) { return player.player_id == defender; });
    return local != players.end() && defending != players.end() && local->team_id == defending->team_id;
}
// #8182 / D11: what the battle child of `frame` is to one seat. A seat bound to a battle player enters it and commands:
// its own faction, or the side it joined (owner rules D11-D13, legacy #8082). Every other seat (no battle player, so a
// join that is still open included) does not enter: it stays on the galaxy, where the join dialog is shown. While any join is
// open (#8821, a legacy row) no seat enters, the fighters included, and they see the waiting variant of the dialog. #9635: a
// seat enters the view-only battle view when its agreed join row says `spectate` and the battle has started; it may switch
// the view back to the galaxy locally (`on_map`, presentation only), the choice itself is the session's.
struct BattleSeatView {
    bool enter{};
    // The battle player whose perspective the view follows.
    sim::tactical::PlayerId view_player{};
    // Whether the seat may select units and issue orders in the view.
    bool commandable{};
    friend constexpr bool operator==(const BattleSeatView&, const BattleSeatView&) noexcept = default;
};

// #10375: the agreed join row of a human seat with no battle player while the battle runs (stay_out or spectate): the seats
// that may watch it. Empty before the battle starts, for every seat in the battle and for any other seat.
[[nodiscard]] inline std::optional<sim::galactic::BattleJoinSide> battle_bystander_side(const platform::LiveGameFrame& frame,
    const sim::SeatId seat) {
    if (!frame.conflict || !frame.latest || !frame.battle_join || !frame.battle_join->resolved || !frame.battle_join->ready_resolved
        || !frame.battle_join->first_player ||
        frame.battle_join->conflict != frame.conflict->id) return {};
    if (std::none_of(frame.latest->seats().begin(), frame.latest->seats().end(), [&](const auto& row) {
        return row.seat_id == seat && row.active && row.kind == sim::SeatKind::human;
    })) return {};
    const auto& control = frame.latest->seat_control();
    if (!control || !control->battle || control->battle->conflict != frame.conflict->id) return {};
    const auto binding = std::find_if(frame.conflict->seats.begin(), frame.conflict->seats.end(),
        [&](const auto& row) { return row.seat == seat; });
    if (binding == frame.conflict->seats.end() || binding->player != 0) return {};
    for (const auto& row : control->battle->joins)
        if (row.seat == seat && (row.side == sim::galactic::BattleJoinSide::stay_out || row.side == sim::galactic::BattleJoinSide::spectate))
            return row.side;
    return {};
}

// The seat is a spectator of the running battle: its view may mount it.
[[nodiscard]] inline bool battle_can_watch(const platform::LiveGameFrame& frame, const sim::SeatId seat) {
    return battle_bystander_side(frame, seat) == sim::galactic::BattleJoinSide::spectate;
}

// #10375: the running battle offers this seat "Watch battle": it watches already, or it stayed out and may start to.
[[nodiscard]] inline bool battle_offers_watch(const platform::LiveGameFrame& frame, const sim::SeatId seat) {
    return battle_bystander_side(frame, seat).has_value();
}

// #10375: where a watcher's view opens, in source units: the ship of the followed side that stands closest to an enemy (the
// front of the fight; the side's first ship when it has no enemy), else any ship. Presentation only.
[[nodiscard]] inline std::optional<std::array<float, 2>> battle_watch_focus(const std::span<const sim::tactical::TacticalInstance> units,
    const std::span<const sim::tactical::SnapshotPlayer> players, const sim::tactical::PlayerId view_player) {
    const auto point = [](const sim::tactical::TacticalInstance& unit) {
        const auto axis = [&](const std::size_t row) {
            return static_cast<float>(static_cast<double>(unit.fixed_transform.rows[row][3].raw()) / static_cast<double>(sim::math::Fixed::scale));
        };
        return std::array<float, 2>{axis(0), axis(1)};
    };
    const sim::tactical::TacticalInstance* chosen{};
    double closest = std::numeric_limits<double>::infinity();
    for (const auto& unit : units) {
        if (!unit.durability || unit.owner != view_player) continue;
        if (!chosen) chosen = &unit;
        const auto from = point(unit);
        for (const auto& other : units) {
            if (!other.durability || !sim::tactical::players_hostile(players, unit.owner, other.owner)) continue;
            const auto to = point(other);
            const double x = static_cast<double>(from[0]) - to[0], y = static_cast<double>(from[1]) - to[1];
            if (const double distance = x * x + y * y; distance < closest) { closest = distance; chosen = &unit; }
        }
    }
    if (!chosen) for (const auto& unit : units) if (unit.durability) { chosen = &unit; break; }
    if (!chosen) return std::nullopt;
    return point(*chosen);
}

[[nodiscard]] inline BattleSeatView battle_seat_view(const platform::LiveGameFrame& frame, const sim::SeatId seat,
    const bool on_map = false) {
    if (!frame.conflict) return {};
    // #8821: while a join is open nobody enters, fighters included; every seat enters together once it is decided.
    if (platform::battle_join_open(frame)) return {};
    const auto binding = std::find_if(frame.conflict->seats.begin(), frame.conflict->seats.end(),
        [&](const auto& row) { return row.seat == seat; });
    if (binding == frame.conflict->seats.end()) return {};
    if (binding->player == 0)
        return !on_map && battle_can_watch(frame, seat) ? BattleSeatView{true, frame.battle_join->first_player, false} : BattleSeatView{};
    return {true, binding->player, true};
}

// #12690: whether `seat` is on its way into a battle, so its galaxy map takes no input: from the accepted Begin (the camera flight
// and its fade, then the set-up of the battle) until the battle view is up. The caller drops the hold once that view exists. An open
// prompt or vote and an open join do not hold, nor does a seat outside the fight: other players act on. A Begin that was refused, a
// battle that ended and one whose view failed (`failed_view`) open the map again, because the rule reads only the publication.
// A battle that starts without a prompt has no Begin; it holds from its active conflict on.
[[nodiscard]] inline bool battle_load_closes_galaxy(const platform::LiveGameFrame& frame, const sim::SeatId seat,
    const bool on_map = false, const sim::EntityId failed_view = 0) {
    if (frame.pending_conflict) {
        const auto& pending = *frame.pending_conflict;
        const bool accepted = pending.zoom_wait || (!pending.choice_ready && !pending.votes.empty()
            && pending.arbitration.route == campaign::ConflictRoute::tactical);
        if (!accepted || !frame.latest) return false;
        const auto seats = frame.latest->seats();
        return std::any_of(seats.begin(), seats.end(), [&](const auto& row) {
            return row.seat_id == seat && row.active && row.kind == sim::SeatKind::human
                && (row.player == pending.conflict.invader || row.player == pending.conflict.defender);
        });
    }
    return frame.conflict && frame.conflict->id != failed_view && battle_seat_view(frame, seat, on_map).enter;
}
// What the closed map does with one input event. The loading screen, once it is up, has its own input rules (its Begin button and
// error box must work), and an open window (the game menu, a network dialog) keeps its input: nobody else can answer it.
struct BattleLoadGate final {
    bool closed{}, loading_screen{}, window_open{};
    [[nodiscard]] constexpr bool takes(const bool button_release) const noexcept {
        // A button release passes: its press came before the gate closed and must not leave a control held down.
        return closed && !loading_screen && !window_open && !button_release;
    }
};

// #9283: this seat stays out of the running battle (no battle player): the galaxy stays held for the clock, but the seat's own
// orders are open. The viewer reads it once per publication; the session admits the same orders.
[[nodiscard]] inline bool stayout_orders_open(const platform::LiveGameFrame& frame, const sim::SeatId seat, const sim::galactic::PlayerId local_player) {
    if (!frame.conflict || !frame.battle || frame.pending_conflict || frame.summary_hold != 0 || local_player == 0) return false;
    const auto& seats = frame.conflict->seats;
    const auto binding = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.seat == seat; });
    return binding == seats.end() || binding->player == 0;
}
// #10375: whether a battle flow holds the seat's fleet orders on the paused galaxy. A battle the seat stays out of does not:
// its orders are those of a paused galaxy, and the order funnel refuses the ones that name the contested planet. A pending
// prompt (the co-op vote), a summary, an auto-resolve and a battle the seat is in all hold.
[[nodiscard]] inline bool fleet_orders_held(const platform::LiveGameFrame& frame, const sim::SeatId seat, const sim::galactic::PlayerId local_player) {
    return frame.pending_conflict || frame.summary_hold != 0 || frame.auto_resolve_progress
        || (frame.conflict && !stayout_orders_open(frame, seat, local_player));
}
// #10364: whether a visible battle prompt still takes the galaxy's own orders (drag, select, deploy). A bystander's join
// prompt that was not answered stays up for the whole running battle (#9966): while the seat's orders are open it must not hold them.
[[nodiscard]] constexpr bool battle_prompt_holds_orders(const bool prompt_visible, const bool orders_open) noexcept {
    return prompt_visible && !orders_open;
}

// The live handoff uses the same resolved perspective for the objective as for the battle view.
[[nodiscard]] inline bool handoff_objective_defender(const platform::LiveGameFrame& frame, const sim::SeatId seat,
    const bool on_map, std::span<const sim::tactical::Player> players) {
    const auto view = battle_seat_view(frame, seat, on_map);
    return view.enter && battle_objective_defender(players, view.view_player, frame.conflict->defender);
}

// Whether the loaded child battle of `frame` is still waited for by `seat`: the seat will mount it (a battle player is
// bound) or its join is still open, so the outcome is not known yet. Evaluated on every look, not once at load: a save
// taken while the join was open resolves later, and a seat that resolves to stay-out never mounts, so a load must not
// wait for it (the readiness signal comes from mounting).
[[nodiscard]] inline bool battle_mount_awaited(const platform::LiveGameFrame& frame, const sim::SeatId seat) {
    return frame.conflict && (platform::battle_join_open(frame) || battle_seat_view(frame, seat).enter);
}
} // namespace eawr::viewer::galactic
