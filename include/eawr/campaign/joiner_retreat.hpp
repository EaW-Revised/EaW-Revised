#pragma once

#include "eawr/campaign/conflict.hpp"
#include "eawr/sim/galactic/types.hpp"

#include <algorithm>
#include <span>

namespace eawr::campaign {

// #8823 (owner rule 1): "A joiner may not choose to retreat unless they play as an AI faction that otherwise has no player."
// A joiner is a human seat whose own faction takes no part in the fight and that is bound to a fighting side (D11/D12). It may
// start or cancel a retreat only when no active human of the side's own faction is on that side, i.e. when it took over a side
// the AI would otherwise run. Every other seat (a native seat, a co-op mate of the side's faction) keeps today's authority.
// Read from the seat table and the conflict's seat bindings alone, so every peer reaches the same answer at the same tick.
[[nodiscard]] inline bool seat_may_order_retreat(const std::span<const sim::galactic::Seat> seats,
    const ConflictRecord& conflict, const sim::galactic::SeatId seat) noexcept {
    const auto issuer = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == seat; });
    const auto binding = std::find_if(conflict.seats.begin(), conflict.seats.end(), [&](const auto& row) { return row.seat == seat; });
    if (issuer == seats.end() || binding == conflict.seats.end() || binding->player == 0) return true; // no join to judge
    const bool joiner = issuer->kind == sim::galactic::SeatKind::human && issuer->player != binding->player
        && issuer->player != conflict.invader && issuer->player != conflict.defender;
    if (!joiner) return true;
    return std::none_of(seats.begin(), seats.end(), [&](const auto& row) {
        return row.active && row.kind == sim::galactic::SeatKind::human && row.player == binding->player;
    });
}

} // namespace eawr::campaign
