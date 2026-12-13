#pragma once

#include "galaxy_snapshot_stub.hpp"

#include "eawr/sim/galactic/types.hpp"

#include <algorithm>
#include <limits>
#include <span>
#include <vector>

namespace eawr::viewer::galactic {
// #9794: the seats of an online campaign are the LIVE seat table of the agreed session (a restored save's own table plus the seats
// taken back or admitted at the load), the same table the lobby checks before Start (#9637). The plan's setup table is the
// campaign as it started: a seat that joined later is not in it, so reading it refused the players who held those seats.
[[nodiscard]] inline std::vector<StubSeat> live_campaign_seats(const std::span<const sim::galactic::Seat> rows) {
    std::vector<StubSeat> result;
    result.reserve(rows.size());
    for (const auto& row : rows)
        result.push_back({row.seat_id.value, row.player, row.kind == sim::SeatKind::human, row.active});
    return result;
}
// The call site of galactic_mode.cpp: an online campaign takes the live seat table into the view snapshot and the local seat must be an
// active human row of it (the observer). No such row: nullopt, and the screen refuses to open with the lobby's seat detail.
[[nodiscard]] inline std::optional<StubSeat> lan_campaign_observer(
    GalaxySnapshotStub& snapshot, const std::span<const sim::galactic::Seat> live, const SeatId local) {
    snapshot.seats = live_campaign_seats(live);
    for (const auto& seat : snapshot.seats)
        if (seat.id == local && seat.active && seat.human) return seat;
    return std::nullopt;
}
// Authored campaigns are single-player unless the preview explicitly opts into
// co-op. Seat and player IDs remain independent; an AI is added once per player.
[[nodiscard]] inline std::optional<StubSeat> configure_campaign_seats(
    GalaxySnapshotStub& snapshot, SeatId selected, bool coop_preview) {
    const StubSeat* observer = nullptr;
    for (const auto& seat : snapshot.seats) {
        if (!seat.active || !seat.human) continue;
        if (selected ? seat.id == selected : (!observer || seat.id < observer->id)) observer = &seat;
    }
    if (!observer) return std::nullopt;
    const auto local = *observer;
    if (!coop_preview) snapshot.seats = {local};
    SeatId next{};
    for (const auto& seat : snapshot.seats) next = std::max(next, seat.id);
    for (const auto& player : snapshot.players) {
        if (std::any_of(snapshot.seats.begin(), snapshot.seats.end(), [&](const auto& seat) {
            return seat.active && seat.player == player.id;
        })) continue;
        if (next == std::numeric_limits<SeatId>::max()) return std::nullopt;
        snapshot.seats.push_back({++next, player.id, false, true});
    }
    return local;
}
} // namespace eawr::viewer::galactic
