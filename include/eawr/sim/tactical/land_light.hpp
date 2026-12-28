#pragma once

#include "eawr/sim/tactical/combat.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace eawr::sim::tactical {

// What the pick reads of one light (environment record) of a land map, in the map's order.
struct LandLight {
    std::int32_t weather{1}; // category, mini 0x13 with its default (R-DEC-09)
    bool cinematic{};        // named exactly `Cinematic`
    friend bool operator==(const LandLight&, const LandLight&) = default;
};

inline constexpr std::uint32_t land_light_slot = 0xfffe001bU; // R-SEL-03, coordinator-reserved
inline constexpr std::int32_t land_light_weathers = 5;        // R-SEL-05: the categories 0..4 a request can name

// The light a land battle starts in: an index into `lights`, a pure function of the battle's seed. Every peer, a replay and
// the view draw the same one. R-SEL-03: uniform over all lights; a drawn `Cinematic` gives its place to the next one, and the
// first follows the last. One light (or none) is index 0 without a draw. R-SEL-05: a requested weather category draws among
// the lights of that category; none, or a category outside 0..4, is the ordinary draw. No start of the original requests one.
[[nodiscard]] inline std::uint32_t land_start_light(const std::uint64_t seed, const std::span<const LandLight> lights,
    const std::optional<std::int32_t> weather = std::nullopt) {
    if (lights.size() < 2) return 0;
    CombatRandom random(seed, 0, 0, land_light_slot);
    if (weather && *weather >= 0 && *weather < land_light_weathers) {
        std::vector<std::uint32_t> matching;
        for (std::uint32_t i = 0; i < lights.size(); ++i) if (lights[i].weather == *weather) matching.push_back(i);
        if (matching.size() == 1) return matching.front();
        if (!matching.empty()) return matching[random.uniform(0, static_cast<std::uint32_t>(matching.size() - 1))];
    }
    const auto last = static_cast<std::uint32_t>(lights.size() - 1);
    const auto drawn = random.uniform(0, last);
    if (!lights[drawn].cinematic) return drawn;
    return drawn == last ? 0 : drawn + 1;
}

} // namespace eawr::sim::tactical
