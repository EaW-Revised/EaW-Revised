#pragma once

#include "eawr/sim/galactic/types.hpp"
#include "eawr/sim/tactical/instance.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace eawr::presentation::ui {

using BattleRgb = std::array<std::uint8_t, 3>;

[[nodiscard]] inline std::optional<BattleRgb> gc_model_colour(const bool participant_units,
        const std::optional<BattleRgb> faction, const std::optional<BattleRgb> participant) {
    return participant_units && participant ? participant : faction;
}

// GCC-08 (owner decision 11-25, legacy #8359): the order of a faction's human players is their lobby position in that
// faction's slot: ascending `lobby_slot` (the lobby's seat order, sealed into the roster every peer shares), then seat ID
// (a co-op seat admitted mid-campaign shares the faction's slot and joins behind it). Seats that left (`active` off) drop
// out, so when #1 leaves the next player becomes #1. Nothing here reads the host or the local seat.
[[nodiscard]] inline bool gc_slot_before(const sim::galactic::Seat& a, const sim::galactic::Seat& b) noexcept {
    return a.lobby_slot != b.lobby_slot ? a.lobby_slot < b.lobby_slot : a.seat_id < b.seat_id;
}

// Owner rule (11-28, #8822, table v3; replaces #8825): the viewer sees the split of its OWN battle side only (viewer-relative,
// as #8355: the opponent's units keep the plain look on hull, icons and minimap). The side is the battle player a controller seat
// is bound to in the agreed controller policy, so a joiner (#8337) is on the side it joined and its viewer sees that side's
// split. A side with two or more humans is split: its humans take its FACTION's colours in order, #1 the faction's main colour
// (Factions.xml `Color`), then the faction's co-op palette (`Coop_Player_Colours`, per-faction data, #8554/#8359), then shades
// of its colour-off colour past the list. Who counts as human #n: the side faction's own humans first in GCC-08 order (lobby
// slot, then seat ID), then the joiners of that side by seat ID. A joiner's own lobby faction colour is never used. AI seats
// follow the humans: the side's own, then the allied AI of other factions on its team. Presentation only.
struct GcSideLook {
    std::optional<BattleRgb> main;  // the faction's coloured main colour (`Color`): the side's #1
    std::optional<BattleRgb> plain; // the faction's colour-off colour: the base of the shades past the list
    std::vector<BattleRgb> coop;    // `Coop_Player_Colours`: entry n is the side's human #(n + 2)
};
struct GcSideColours {
    std::map<sim::SeatId, BattleRgb> seats;
    // The seat that speaks for a unit of the side with no recorded controller: the side's #1.
    std::map<sim::galactic::PlayerId, sim::SeatId> leads;
    friend bool operator==(const GcSideColours&, const GcSideColours&) = default;
};

// The one switch for a side with a SINGLE human (owner answer pending, #8822): false keeps the faction's plain look for it
// (today's behaviour); true gives that human the side's #1 colour too.
inline constexpr bool gc_single_human_side_tinted = false;

namespace detail {
// Ranks 1-3 move toward the far endpoint (white for a dark base) in clearly separated steps, ranks 4-6 toward the
// near one, rank 7 almost all the way; so a mate is tellable from the base and from the other mates, whatever the base.
[[nodiscard]] inline BattleRgb gc_shade(BattleRgb colour, const std::size_t rank) {
    const auto total = static_cast<unsigned>(colour[0]) + colour[1] + colour[2];
    const bool light = total > 382U;
    const bool far_side = rank <= 3 || rank >= 7;
    const bool toward_white = light ? !far_side : far_side;
    const unsigned percent = rank <= 3 ? 30U + 25U * static_cast<unsigned>(rank - 1)
        : rank <= 6 ? 35U + 25U * static_cast<unsigned>(rank - 4) : 92U;
    for (auto& channel : colour) {
        channel = toward_white ? static_cast<std::uint8_t>(channel + (255U - channel) * percent / 100U)
                               : static_cast<std::uint8_t>(channel - channel * percent / 100U);
    }
    return colour;
}
} // namespace detail

// A battle with no published controller policy: every seat fights for its own lobby faction (the co-op room of #8554 before
// joiners existed). Deterministic from the saved seats; seats of faction zero are left out.
[[nodiscard]] inline sim::tactical::BattleControllerPolicy gc_lobby_policy(const std::span<const sim::galactic::Seat> seats) {
    sim::tactical::BattleControllerPolicy policy;
    for (const auto& seat : seats) {
        if (seat.player == 0 || (seat.kind != sim::SeatKind::human && seat.kind != sim::SeatKind::ai)) continue;
        policy.seats.push_back({seat.seat_id, seat.player, seat.kind, seat.active});
        if (std::none_of(policy.factions.begin(), policy.factions.end(), [&](const auto& row) { return row.player == seat.player; }))
            policy.factions.push_back({seat.player, sim::tactical::FactionController::humans});
    }
    return policy;
}

// `seats` are the saved galactic seats with the live departures applied; `policy` is the agreed controller policy (binding.player
// is the side the seat fights for); `view_side` is the viewer's own battle side, the only one that gets a table (zero: none);
// `looks` holds each side's faction look by battle player; `team_of` the battle teams (for the allied AI seats). The table of a
// side does not read the local seat or the host: every peer on that side builds the same one.
[[nodiscard]] inline GcSideColours gc_side_colours(const std::span<const sim::galactic::Seat> seats,
        const sim::tactical::BattleControllerPolicy& policy, const sim::galactic::PlayerId view_side,
        const std::map<sim::galactic::PlayerId, GcSideLook>& looks,
        const std::map<sim::galactic::PlayerId, sim::tactical::TeamId>& team_of = {},
        const bool single_human_tinted = gc_single_human_side_tinted) {
    using SeatRow = const sim::galactic::Seat*;
    GcSideColours result;
    struct Side { std::vector<SeatRow> own, joiners, ai; };
    std::map<sim::galactic::PlayerId, Side> sides;
    const auto row_of = [&](const sim::SeatId seat) -> SeatRow {
        const auto found = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id == seat; });
        return found == seats.end() ? nullptr : &*found;
    };
    for (const auto& binding : policy.seats) {
        const auto* row = row_of(binding.seat);
        if (!binding.active || row == nullptr || !row->active || binding.player == 0) continue;
        if (binding.kind == sim::SeatKind::human && row->kind == sim::SeatKind::human)
            (row->player == binding.player ? sides[binding.player].own : sides[binding.player].joiners).push_back(row);
        else if (binding.kind == sim::SeatKind::ai && row->kind == sim::SeatKind::ai) sides[binding.player].ai.push_back(row);
    }
    const auto by_seat = [](const SeatRow a, const SeatRow b) { return a->seat_id < b->seat_id; };
    for (auto& [player, side] : sides) {
        std::sort(side.own.begin(), side.own.end(), [](const SeatRow a, const SeatRow b) { return gc_slot_before(*a, *b); });
        std::sort(side.joiners.begin(), side.joiners.end(), by_seat);
        std::sort(side.ai.begin(), side.ai.end(), by_seat);
    }
    const std::size_t needed = single_human_tinted ? 1U : 2U;
    const auto split = [&](const Side& side) { return side.own.size() + side.joiners.size() >= needed; };
    // The allied AI of a side without humans of its own join the first split side of its team (lowest battle player).
    std::map<sim::galactic::PlayerId, std::vector<SeatRow>> allied;
    for (const auto& [player, side] : sides) {
        if (!side.own.empty() || !side.joiners.empty() || side.ai.empty()) continue;
        const auto team = team_of.find(player);
        if (team == team_of.end()) continue;
        for (const auto& [other, candidate] : sides) {
            const auto other_team = team_of.find(other);
            if (other == player || !split(candidate) || other_team == team_of.end() || other_team->second != team->second) continue;
            allied[other].insert(allied[other].end(), side.ai.begin(), side.ai.end());
            break;
        }
    }
    for (const auto& [player, side] : sides) {
        const auto look = looks.find(player);
        if (player != view_side || !split(side) || look == looks.end()) continue;
        std::vector<SeatRow> order(side.own);
        order.insert(order.end(), side.joiners.begin(), side.joiners.end());
        order.insert(order.end(), side.ai.begin(), side.ai.end());
        if (const auto extra = allied.find(player); extra != allied.end())
            order.insert(order.end(), extra->second.begin(), extra->second.end());
        const auto base = look->second.plain ? look->second.plain : look->second.main;
        for (std::size_t rank = 0; rank < order.size(); ++rank) {
            std::optional<BattleRgb> colour;
            if (rank == 0) colour = look->second.main;
            else if (rank <= look->second.coop.size()) colour = look->second.coop[rank - 1];
            else if (base) colour = detail::gc_shade(*base, rank);
            if (colour) result.seats.emplace(order[rank]->seat_id, *colour);
        }
        result.leads.emplace(player, order.front()->seat_id);
    }
    return result;
}

// The table colour of a seat, or of the unit owner's #1 when no controller is recorded (seat zero); nothing when the seat or
// side has no entry (a side with one human keeps the normal look).
[[nodiscard]] inline std::optional<BattleRgb> gc_seat_colour(const GcSideColours& table, sim::SeatId seat,
        const sim::galactic::PlayerId owner) {
    if (seat.value == 0) {
        const auto lead = table.leads.find(owner);
        if (lead == table.leads.end()) return std::nullopt;
        seat = lead->second;
    }
    const auto colour = table.seats.find(seat);
    return colour == table.seats.end() ? std::nullopt : std::optional<BattleRgb>{colour->second};
}

// The 3D model look: read the live controller every frame (a gift changes the seat without changing its owner). A unit with
// no entry, or with participant colours off, keeps the faction look.
[[nodiscard]] inline std::optional<BattleRgb> gc_unit_model_colour(const bool participant_units,
        const sim::tactical::TacticalInstance& instance, const std::optional<BattleRgb> faction, const GcSideColours& table) {
    if (!participant_units) return faction;
    if (const auto colour = gc_seat_colour(table, instance.controller_seat, instance.owner)) return colour;
    return faction;
}

// The minimap blip of a unit: its controller's colour; nothing otherwise (the minimap then keeps its normal look).
[[nodiscard]] inline std::optional<BattleRgb> gc_unit_minimap_colour(const bool participant_units,
        const sim::tactical::TacticalInstance& instance, const GcSideColours& table) {
    if (!participant_units) return std::nullopt;
    return gc_seat_colour(table, instance.controller_seat, instance.owner);
}

} // namespace eawr::presentation::ui
