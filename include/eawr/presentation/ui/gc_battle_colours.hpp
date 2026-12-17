#pragma once

#include "eawr/sim/galactic/types.hpp"
#include "eawr/sim/tactical/instance.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cmath>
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
// follow the humans: the side's own, then the allied AI of other factions on its team. Past the faction's co-op list a human
// takes a colour of the data's multiplayer lobby palette (`MP_Color_*`, the base colours retail gives each lobby player) that is
// FREE: not within `gc_mate_min_delta_e` of any colour in play (the look of every other faction of the match, the side's own #1
// and earlier mates), and at least `gc_enemy_min_delta_e` from every other faction's look. Of those, the lightest within
// `gc_mate_hue_band_degrees` of the nearest hue to the side's #1 wins (a dark colour remains eligible). With no such colour: the free colour farthest from the other factions, then a shade of the faction's colour-off
// colour. A human of the side's own faction reads its colour from `gc_match_colours` (one colour per player for the whole match).
// Presentation only; docs/ui/gc-mate-colours.md.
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

// Project values (owner rule 12-02, not retail data): a palette colour is free for a mate only when its CIELAB distance (deltaE
// 1976) to every colour already in play is at least `gc_mate_min_delta_e`. The pale red the owner could not tell from the first
// player's red was 30.9 away; the palette red beside a pure red is 36.8, the palette orange 57. A colour within
// `gc_enemy_min_delta_e` of another faction's look is not offered while another one is.
inline constexpr double gc_mate_min_delta_e = 40.0;
inline constexpr double gc_enemy_min_delta_e = 50.0;
inline constexpr double gc_mate_hue_band_degrees = 20.0;

namespace detail {
// Fixed point: linear sRGB and XYZ use millionths; Lab components use thousandths.
struct GcLab { std::int64_t l, a, b; };
inline constexpr std::array<std::int64_t, 256> gc_linear = {0, 304, 607, 911, 1214, 1518, 1821, 2125, 2428, 2732, 3035, 3347, 3677, 4025, 4391, 4777, 5182, 5605, 6049, 6512, 6995, 7499, 8023, 8568, 9134, 9721, 10330, 10960, 11612, 12286, 12983, 13702, 14444, 15209, 15996, 16807, 17642, 18500, 19382, 20289, 21219, 22174, 23153, 24158, 25187, 26241, 27321, 28426, 29557, 30713, 31896, 33105, 34340, 35601, 36889, 38204, 39546, 40915, 42311, 43735, 45186, 46665, 48172, 49707, 51269, 52861, 54480, 56128, 57805, 59511, 61246, 63010, 64803, 66626, 68478, 70360, 72272, 74214, 76185, 78187, 80220, 82283, 84376, 86500, 88656, 90842, 93059, 95307, 97587, 99899, 102242, 104616, 107023, 109462, 111932, 114435, 116971, 119538, 122139, 124772, 127438, 130136, 132868, 135633, 138432, 141263, 144128, 147027, 149960, 152926, 155926, 158961, 162029, 165132, 168269, 171441, 174647, 177888, 181164, 184475, 187821, 191202, 194618, 198069, 201556, 205079, 208637, 212231, 215861, 219526, 223228, 226966, 230740, 234551, 238398, 242281, 246201, 250158, 254152, 258183, 262251, 266356, 270498, 274677, 278894, 283149, 287441, 291771, 296138, 300544, 304987, 309469, 313989, 318547, 323143, 327778, 332452, 337164, 341914, 346704, 351533, 356400, 361307, 366253, 371238, 376262, 381326, 386429, 391572, 396755, 401978, 407240, 412543, 417885, 423268, 428690, 434154, 439657, 445201, 450786, 456411, 462077, 467784, 473531, 479320, 485150, 491021, 496933, 502886, 508881, 514918, 520996, 527115, 533276, 539479, 545724, 552011, 558340, 564712, 571125, 577580, 584078, 590619, 597202, 603827, 610496, 617207, 623960, 630757, 637597, 644480, 651406, 658375, 665387, 672443, 679542, 686685, 693872, 701102, 708376, 715694, 723055, 730461, 737910, 745404, 752942, 760525, 768151, 775822, 783538, 791298, 799103, 806952, 814847, 822786, 830770, 838799, 846873, 854993, 863157, 871367, 879622, 887923, 896269, 904661, 913099, 921582, 930111, 938686, 947307, 955973, 964686, 973445, 982251, 991102, 1000000};

[[nodiscard]] inline GcLab gc_lab(const BattleRgb& c) {
    const auto r = gc_linear[c[0]], g = gc_linear[c[1]], b = gc_linear[c[2]];
    const auto x = (4124564*r + 3575761*g + 1804375*b) / 9504700;
    const auto y = (2126729*r + 7151522*g + 721750*b) / 10000000;
    const auto z = (193339*r + 1191920*g + 9503041*b) / 10888300;
    const auto f = [](const std::int64_t t) {
        if (t * 24389 <= 216000000) return (24389 * t / 27 + 16000000) / 116;
        std::int64_t lo = 0, hi = 1100000;
        const auto target = t * 1000000000000LL;
        while (lo + 1 < hi) { const auto m = (lo + hi) / 2; if (m*m*m <= target) lo = m; else hi = m; }
        return lo;
    };
    const auto fx = f(x), fy = f(y), fz = f(z);
    return {(116*fy-16000000)/1000, 500*(fx-fy)/1000, 200*(fy-fz)/1000};
}
[[nodiscard]] inline std::int64_t gc_distance_sq(const BattleRgb& first, const BattleRgb& second) {
    const auto p = gc_lab(first), q = gc_lab(second);
    return (p.l-q.l)*(p.l-q.l)+(p.a-q.a)*(p.a-q.a)+(p.b-q.b)*(p.b-q.b);
}
// Test convenience only; selection compares squared integers.
[[nodiscard]] inline double gc_delta_e(const BattleRgb& first, const BattleRgb& second) {
    return std::sqrt(static_cast<double>(gc_distance_sq(first, second))) / 1000.0;
}
[[nodiscard]] inline std::int64_t gc_nearest_distance_sq(const BattleRgb& colour, const std::vector<BattleRgb>& others) {
    auto nearest = INT64_MAX;
    for (const auto& other : others) nearest = std::min(nearest, gc_distance_sq(colour, other));
    return nearest;
}
[[nodiscard]] inline std::optional<BattleRgb> gc_pick_mate(const std::span<const BattleRgb> palette,
        const std::optional<BattleRgb>& reference, const std::vector<BattleRgb>& in_play, const std::vector<BattleRgb>& enemies) {
    std::optional<BattleRgb> by_hue, by_distance;
    std::int64_t best_away = -1;
    double nearest_angle = 181.0;
    const auto angle_gap = [&](const BattleRgb& candidate) {
        if (!reference) return 0.0;
        const auto p = gc_lab(candidate), q = gc_lab(*reference);
        const auto cross = static_cast<double>(p.a * q.b - p.b * q.a);
        const auto dot = static_cast<double>(p.a * q.a + p.b * q.b);
        return std::abs(std::atan2(cross, dot)) * 180.0 / std::acos(-1.0);
    };
    for (const auto& candidate : palette) {
        if (gc_nearest_distance_sq(candidate, in_play) < 40000LL * 40000) continue;
        const auto away = gc_nearest_distance_sq(candidate, enemies);
        if (away > best_away) { best_away = away; by_distance = candidate; }
        if (away >= 50000LL * 50000) nearest_angle = std::min(nearest_angle, angle_gap(candidate));
    }
    std::int64_t best_lightness = -1;
    for (const auto& candidate : palette) {
        if (gc_nearest_distance_sq(candidate, in_play) < 40000LL * 40000
                || gc_nearest_distance_sq(candidate, enemies) < 50000LL * 50000
                || angle_gap(candidate) > nearest_angle + gc_mate_hue_band_degrees) continue;
        const auto lightness = gc_lab(candidate).l;
        if (lightness > best_lightness) { best_lightness = lightness; by_hue = candidate; }
    }
    return by_hue ? by_hue : by_distance;
}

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

// The saved seats of a battle with its departures and returns applied from the agreed `policy`. A bound human seat plays
// exactly when its binding is active: a seat that had left before the battle started is saved as inactive and counts again
// once it rejoins. A bound AI seat also has to be active in the saved roster.
[[nodiscard]] inline std::vector<sim::galactic::Seat> gc_live_seats(const std::span<const sim::galactic::Seat> seats,
        const sim::tactical::BattleControllerPolicy& policy) {
    std::vector<sim::galactic::Seat> live(seats.begin(), seats.end());
    for (auto& seat : live) {
        const auto binding = std::find_if(policy.seats.begin(), policy.seats.end(),
            [&](const auto& row) { return row.seat == seat.seat_id; });
        if (binding == policy.seats.end()) continue;
        seat.active = binding->active && (seat.kind == sim::SeatKind::human || seat.active);
    }
    return live;
}

// `seats` are the saved galactic seats with the live departures applied; `policy` is the agreed controller policy (binding.player
// is the side the seat fights for); `view_side` is the viewer's own battle side, the only one that gets a table (zero: none);
// `looks` holds each side's faction look by battle player; `team_of` the battle teams (for the allied AI seats). The table of a
// side does not read the local seat or the host: every peer on that side builds the same one. `palette` is the data's multiplayer
// lobby palette (empty: none is read, the mates past the co-op list take shades).
[[nodiscard]] inline GcSideColours gc_side_colours(const std::span<const sim::galactic::Seat> seats,
        const sim::tactical::BattleControllerPolicy& policy, const sim::galactic::PlayerId view_side,
        const std::map<sim::galactic::PlayerId, GcSideLook>& looks,
        const std::map<sim::galactic::PlayerId, sim::tactical::TeamId>& team_of = {},
        const bool single_human_tinted = gc_single_human_side_tinted, const std::span<const BattleRgb> palette = {},
        const std::map<sim::SeatId, BattleRgb>& fixed = {}, const std::vector<BattleRgb>& claimed = {}) {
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
        // The colours in play: the look of EVERY other faction of the match, ally or enemy (all of them count as the enemy of the
        // away-kit rule), the colours other factions' mates already hold (`claimed`), then this side's own as they go out.
        std::vector<BattleRgb> enemies;
        for (const auto& [other, other_look] : looks) {
            const auto shown = other_look.plain ? other_look.plain : other_look.main;
            if (other != player && shown) enemies.push_back(*shown);
        }
        std::vector<BattleRgb> in_play(enemies);
        in_play.insert(in_play.end(), claimed.begin(), claimed.end());
        const auto reference = look->second.main ? look->second.main : base;
        if (reference) in_play.push_back(*reference);
        for (std::size_t rank = 0; rank < order.size(); ++rank) {
            std::optional<BattleRgb> colour;
            const auto decided = rank < side.own.size() ? fixed.find(order[rank]->seat_id) : fixed.end();
            if (rank == 0) colour = look->second.main;
            else if (decided != fixed.end()) colour = decided->second; // a human of this faction: the colour the match gave it
            else if (rank <= look->second.coop.size()) colour = look->second.coop[rank - 1];
            else if (rank < side.own.size() + side.joiners.size()) {
                if (const auto free = detail::gc_pick_mate(palette, reference, in_play, enemies)) colour = free;
                else if (base) colour = detail::gc_shade(*base, rank);
            }
            else if (base) colour = detail::gc_shade(*base, rank);
            if (colour) {
                result.seats.emplace(order[rank]->seat_id, *colour);
                if (rank != 0) in_play.push_back(*colour);
            }
        }
        result.leads.emplace(player, order.front()->seat_id);
    }
    return result;
}

// One colour per human for the whole MATCH (owner 12-02): the colours of the humans of every faction that has two or more, computed
// from the saved seats (lobby slot order, the departed out), every faction's look and the lobby palette, with every other faction of
// the match counted as an enemy of the away-kit rule. The galaxy map's Players list and each battle's own-faction humans read this
// same table, so a player's colour never differs between the list and a battle, or between battles. Factions go by player ID; the
// mates of a faction add their colours to what the next faction avoids, so two split factions never hand out the same colour. The
// opponent still sees a faction's humans plain in a battle (viewer-relative, GCC-01), and a joiner on another faction's side takes
// that side's next free colour in the battle (a joiner's own faction colour is never used), so only those two differ in a battle.
[[nodiscard]] inline std::map<sim::SeatId, BattleRgb> gc_match_colours(const std::span<const sim::galactic::Seat> seats,
        const std::map<sim::galactic::PlayerId, GcSideLook>& looks, const std::span<const BattleRgb> palette,
        const bool single_human_tinted = gc_single_human_side_tinted) {
    const auto policy = gc_lobby_policy(seats);
    std::map<sim::SeatId, BattleRgb> all;
    std::vector<BattleRgb> claimed;
    std::vector<sim::galactic::PlayerId> factions;
    for (const auto& faction : policy.factions) factions.push_back(faction.player);
    std::sort(factions.begin(), factions.end());
    for (const auto player : factions) {
        const auto look = looks.find(player);
        if (look == looks.end()) continue;
        const auto table = gc_side_colours(seats, policy, player, looks, {}, single_human_tinted, palette, {}, claimed);
        for (const auto& [seat, colour] : table.seats) {
            const auto row = std::find_if(seats.begin(), seats.end(), [&](const auto& value) { return value.seat_id == seat; });
            if (row == seats.end() || row->player != player || row->kind != sim::SeatKind::human) continue;
            all.emplace(seat, colour);
            if (colour != look->second.main) claimed.push_back(colour);
        }
    }
    return all;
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
