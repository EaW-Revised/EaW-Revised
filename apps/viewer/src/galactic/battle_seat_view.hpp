#pragma once

#include "eawr/platform/live_game_session.hpp"

#include <algorithm>

namespace eawr::viewer::galactic {
// #8182 / D11: what the battle child of `frame` is to one seat. A seat bound to a battle player enters it and commands:
// its own faction, or the side it joined (owner rules D11-D13, legacy #8082). Every other seat (no battle player, so a
// join that is still open included) does not enter: it stays on the galaxy, where the join dialog is shown. While any join is
// open (#8821) no seat enters, the fighters included, and they see the waiting variant of the dialog. The view-only
// battle view is kept for the later spectate mode (D13); no seat gets it today.
struct BattleSeatView {
    bool enter{};
    // The battle player whose perspective the view follows.
    sim::tactical::PlayerId view_player{};
    // Whether the seat may select units and issue orders in the view.
    bool commandable{};
    friend constexpr bool operator==(const BattleSeatView&, const BattleSeatView&) noexcept = default;
};

[[nodiscard]] inline BattleSeatView battle_seat_view(const platform::LiveGameFrame& frame, const sim::SeatId seat) {
    if (!frame.conflict) return {};
    // #8821: while a join is open nobody enters, fighters included; every seat enters together once it is decided.
    if (platform::battle_join_open(frame)) return {};
    const auto binding = std::find_if(frame.conflict->seats.begin(), frame.conflict->seats.end(),
        [&](const auto& row) { return row.seat == seat; });
    if (binding == frame.conflict->seats.end() || binding->player == 0) return {};
    return {true, binding->player, true};
}

// Whether the loaded child battle of `frame` is still waited for by `seat`: the seat will mount it (a battle player is
// bound) or its join is still open, so the outcome is not known yet. Evaluated on every look, not once at load: a save
// taken while the join was open resolves later, and a seat that resolves to stay-out never mounts, so a load must not
// wait for it (the readiness signal comes from mounting).
[[nodiscard]] inline bool battle_mount_awaited(const platform::LiveGameFrame& frame, const sim::SeatId seat) {
    return frame.conflict && (platform::battle_join_open(frame) || battle_seat_view(frame, seat).enter);
}
} // namespace eawr::viewer::galactic
