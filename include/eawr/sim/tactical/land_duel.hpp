#pragma once

#include "eawr/sim/tactical/types.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace eawr::sim::tactical {

// LR7-30/31 and LDU-03. Admission precedes the first displacement by two ticks.
// Close pairs pause after the walk, then correct the residual spacing.
inline constexpr std::uint32_t duel_start_delay = 2;
inline constexpr std::uint32_t duel_walk_steps = 15;
inline constexpr std::uint32_t duel_direct_ticks = duel_start_delay + duel_walk_steps;
inline constexpr std::uint32_t duel_close_ticks = duel_direct_ticks + 2;
inline constexpr std::uint32_t duel_correction_steps = 29;
inline constexpr std::uint32_t duel_settle_ticks = 3;

// LR7-13/14. Outcomes are first wins, second wins and draw, in that order.
struct LandDuelRule {
    struct Clip {
        std::uint32_t frames{};
        math::Fixed fps{};
        friend bool operator==(const Clip&, const Clip&) = default;
    };
    std::array<TypeId, 2> types{};
    math::Fixed range{}, spacing{}, amount{}, percentage{};
    std::array<math::Fixed, 2> multipliers{};
    std::array<math::Fixed, 3> weights{};
    std::array<std::array<std::string, 2>, 3> names{};
    std::array<std::vector<Clip>, 3> exchanges{};
    friend bool operator==(const LandDuelRule&, const LandDuelRule&) = default;
};

struct LandDuelPose {
    std::string name;
    std::uint32_t variant{}, elapsed{};
};

// LDU-04. One duelist died and the other lives. Tick output, never state, snapshot or hash.
struct LandDuelWin {
    EntityId winner{}, loser{}; // the two bodies
    TypeId winner_type{}, loser_type{};
    friend bool operator==(const LandDuelWin&, const LandDuelWin&) = default;
};

} // namespace eawr::sim::tactical
