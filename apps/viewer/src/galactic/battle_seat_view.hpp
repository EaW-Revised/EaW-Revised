#pragma once

#include "eawr/platform/live_game_session.hpp"

#include <algorithm>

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

[[nodiscard]] inline bool battle_can_watch(const platform::LiveGameFrame& frame, const sim::SeatId seat) {
    if (!frame.conflict || !frame.latest || !frame.battle_join || !frame.battle_join->resolved || !frame.battle_join->ready_resolved
        || !frame.battle_join->first_player ||
        frame.battle_join->conflict != frame.conflict->id) return false;
    if (std::none_of(frame.latest->seats().begin(), frame.latest->seats().end(), [&](const auto& row) {
        return row.seat_id == seat && row.active && row.kind == sim::SeatKind::human;
    })) return false;
    const auto& control = frame.latest->seat_control();
    if (!control || !control->battle || control->battle->conflict != frame.conflict->id) return false;
    const auto binding = std::find_if(frame.conflict->seats.begin(), frame.conflict->seats.end(),
        [&](const auto& row) { return row.seat == seat; });
    return binding != frame.conflict->seats.end() && binding->player == 0 &&
        std::any_of(control->battle->joins.begin(), control->battle->joins.end(), [&](const auto& row) {
            return row.seat == seat && row.side == sim::galactic::BattleJoinSide::spectate;
        });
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
